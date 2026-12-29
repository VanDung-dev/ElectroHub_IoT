import sqlite3
import threading
import time


MAX_SAMPLE_AGE = 3
ALERT_TYPES = ("near", "far", "depth")


class TelemetryStore:
    def __init__(self, path):
        path.parent.mkdir(parents=True, exist_ok=True)
        self.connection = sqlite3.connect(path, check_same_thread=False)
        self.lock = threading.Lock()
        self.connection.execute("PRAGMA journal_mode=WAL")
        self.connection.execute("""
            CREATE TABLE IF NOT EXISTS telemetry (
                id INTEGER PRIMARY KEY,
                received_at REAL NOT NULL,
                device_id TEXT,
                source TEXT NOT NULL DEFAULT 'iphone',
                depth_cm REAL,
                obstacle_cm REAL,
                depth_alert INTEGER,
                obstacle_alert INTEGER,
                packet BLOB NOT NULL
            )
        """)
        columns = self.connection.execute("PRAGMA table_info(telemetry)").fetchall()
        existing = {column[1] for column in columns}
        for name, definition in (
            ("source", "TEXT NOT NULL DEFAULT 'iphone'"),
            ("depth_cm", "REAL"), ("obstacle_cm", "REAL"),
            ("depth_alert", "INTEGER"), ("obstacle_alert", "INTEGER"),
        ):
            if name not in existing:
                self.connection.execute(f"ALTER TABLE telemetry ADD COLUMN {name} {definition}")
        self.connection.commit()
        self._initialize_alerts()

    def _initialize_alerts(self):
        with self.connection:
            self.connection.execute("BEGIN IMMEDIATE")
            self.connection.execute("""
                CREATE INDEX IF NOT EXISTS telemetry_stream ON telemetry(source, device_id, id)
            """)
            if self.connection.execute(
                "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'alert_events'"
            ).fetchone():
                return
            self.connection.execute("""
                CREATE TABLE alert_events (
                    id INTEGER PRIMARY KEY,
                    sample_id INTEGER NOT NULL REFERENCES telemetry(id),
                    kind TEXT NOT NULL,
                    distance_cm REAL,
                    threshold_cm INTEGER NOT NULL,
                    UNIQUE (sample_id, kind)
                )
            """)
            for row in self.connection.execute(
                "SELECT id, received_at, device_id, source, packet FROM telemetry ORDER BY id"
            ):
                self._record_alerts(*row)

    def record(self, device_id, source, packet):
        received_at = time.time()
        depth, obstacle, depth_alert, obstacle_alert = self._measurements(packet)
        with self.lock, self.connection:
            cursor = self.connection.execute(
                """INSERT INTO telemetry
                   (received_at, device_id, source, depth_cm, obstacle_cm, depth_alert, obstacle_alert, packet)
                   VALUES (?, ?, ?, ?, ?, ?, ?, ?)""",
                (received_at, device_id, source, depth, obstacle, depth_alert, obstacle_alert, packet),
            )
            self._record_alerts(cursor.lastrowid, received_at, device_id, source, packet)
            return self._sample(cursor.lastrowid, received_at, device_id, source, packet)

    @staticmethod
    def _alert_bits(packet):
        if len(packet) not in (16, 17) or not packet[2] & 1:
            return 0
        bits = packet[10] & 3
        if not packet[11] & 8 or packet[:2] == b"\xff\xff":
            bits &= ~2
        return bits

    def _record_alerts(self, sample_id, received_at, device_id, source, packet):
        active = self._alert_bits(packet)
        if not active:
            return
        previous = self.connection.execute("""
            SELECT received_at, packet FROM telemetry
            WHERE source = ? AND device_id IS ? AND id < ?
            ORDER BY id DESC LIMIT 1
        """, (source, device_id, sample_id)).fetchone()
        if previous and received_at - previous[0] <= MAX_SAMPLE_AGE:
            active &= ~self._alert_bits(previous[1])
        if not active:
            return

        depth, obstacle, _, _ = self._measurements(packet)
        events = []
        if active & 1:
            threshold = int.from_bytes(packet[12:14], "little")
            events.append((sample_id, "depth", depth, threshold))
        if active & 2:
            threshold = int.from_bytes(packet[14:16], "little")
            kind = "near" if obstacle * 2 <= threshold else "far"
            events.append((sample_id, kind, obstacle, threshold))
        self.connection.executemany("""
            INSERT INTO alert_events (sample_id, kind, distance_cm, threshold_cm)
            VALUES (?, ?, ?, ?)
        """, events)

    def alerts(self, before=None, limit=20):
        counts = {kind: {"total": 0, "last24h": 0} for kind in ALERT_TYPES}
        with self.lock:
            for kind, total, recent in self.connection.execute("""
                SELECT a.kind, COUNT(*), SUM(t.received_at >= ?)
                FROM alert_events a JOIN telemetry t ON t.id = a.sample_id
                GROUP BY a.kind
            """, (time.time() - 86400,)):
                counts[kind] = {"total": total, "last24h": recent}
            rows = self.connection.execute("""
                SELECT a.id, t.received_at, t.device_id, t.source, a.kind, a.distance_cm, a.threshold_cm
                FROM alert_events a JOIN telemetry t ON t.id = a.sample_id
                WHERE a.id < COALESCE(?, (SELECT MAX(id) + 1 FROM alert_events))
                ORDER BY a.id DESC LIMIT ?
            """, (before, limit + 1)).fetchall()
        return {
            "counts": counts,
            "events": [
                {"id": event_id, "receivedAt": received_at, "deviceId": device_id, "source": source,
                 "kind": kind, "distanceCm": distance, "thresholdCm": threshold}
                for event_id, received_at, device_id, source, kind, distance, threshold in rows[:limit]
            ],
            "nextBefore": rows[limit - 1][0] if len(rows) > limit else None,
        }

    def recent(self, limit=20):
        with self.lock:
            rows = self.connection.execute(
                "SELECT id, received_at, device_id, source, packet FROM telemetry ORDER BY id DESC LIMIT ?",
                (limit,),
            ).fetchall()
        return [self._sample(*row) for row in rows]

    @staticmethod
    def _measurements(packet):
        obstacle_mm = int.from_bytes(packet[:2], "little")
        obstacle = obstacle_mm / 10 if obstacle_mm != 0xffff else None
        depth = depth_alert = obstacle_alert = None
        if len(packet) >= 12:
            tof = int.from_bytes(packet[6:8], "little")
            ground = int.from_bytes(packet[8:10], "little")
            if packet[11] & 7 == 7 and tof != 0xffff and ground != 0xffff:
                depth = (tof - ground) / 10
            if not packet[11] & 8:
                obstacle = None
        if len(packet) in (16, 17):
            depth_alert = bool(packet[10] & 1)
            obstacle_alert = bool(packet[10] & 2)
        return depth, obstacle, depth_alert, obstacle_alert

    @staticmethod
    def _sample(sample_id, received_at, device_id, source, packet):
        return {"id": sample_id, "receivedAt": received_at, "deviceId": device_id, "source": source, "packet": list(packet)}

    def close(self):
        with self.lock:
            self.connection.close()
