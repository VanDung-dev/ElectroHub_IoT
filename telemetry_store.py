import sqlite3
import threading
import time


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
            return self._sample(cursor.lastrowid, received_at, device_id, source, packet)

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
