#!/usr/bin/env python3
import argparse
import json
import os
import shutil
import subprocess
import threading
import time
import uuid
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

from telemetry_store import MAX_SAMPLE_AGE, TelemetryStore


WEB_ROOT = Path(__file__).resolve().parent / "web"
TELEMETRY_PATH = "/api/telemetry"
ALERTS_PATH = "/api/alerts"
LOCAL_TELEMETRY_PATH = "/api/local-telemetry"
PACKET_SIZES = (5, 12, 16, 17)
COMMAND_TIMEOUT = 120
DATABASE_PATH = Path(__file__).resolve().parent / "data" / "telemetry.sqlite3"
ASSETS = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
}


def tailscale_owner_login():
    cli = shutil.which("tailscale") or "/Applications/Tailscale.app/Contents/MacOS/Tailscale"
    try:
        result = subprocess.run(
            [cli, "status", "--json"],
            env={**os.environ, "TAILSCALE_BE_CLI": "1"},
            capture_output=True, text=True, check=True, timeout=5,
        )
        status = json.loads(result.stdout)
        if status.get("BackendState") == "Running":
            owner_id = str(status.get("Self", {}).get("UserID"))
            return status.get("User", {}).get(owner_id, {}).get("LoginName")
    except (OSError, subprocess.SubprocessError, ValueError):
        pass
    return None


def valid_thresholds(depth, obstacle):
    return type(depth) is int and type(obstacle) is int and 4 <= depth <= 400 and 4 <= obstacle <= 200


def packet_thresholds(packet):
    if len(packet) not in (16, 17) or packet[5] != len(packet) - 13:
        return None
    if len(packet) == 17 and packet[16] > 100 and packet[16] != 255:
        return None
    return (packet[12] | packet[13] << 8, packet[14] | packet[15] << 8)


class RelayServer(ThreadingHTTPServer):
    daemon_threads = False

    def __init__(self, port, store):
        self.owner_login = tailscale_owner_login()
        self.owner_checked_at = time.monotonic()
        self.owner_lock = threading.Lock()
        self.sample = None
        self.sample_lock = threading.Lock()
        self.store = store
        self.command = None
        self.command_expires_at = 0
        super().__init__(("127.0.0.1", port), RelayHandler)

    def authorize(self, login):
        if not login:
            return HTTPStatus.UNAUTHORIZED
        with self.owner_lock:
            if self.owner_login is None and time.monotonic() - self.owner_checked_at >= 5:
                self.owner_login = tailscale_owner_login()
                self.owner_checked_at = time.monotonic()
            if self.owner_login is None:
                return HTTPStatus.SERVICE_UNAVAILABLE
            return HTTPStatus.OK if login == self.owner_login else HTTPStatus.FORBIDDEN

    def _fresh_sample(self):
        if self.sample is not None:
            received_at, sample = self.sample
            if time.monotonic() - received_at <= MAX_SAMPLE_AGE:
                return sample
        return None

    def _expire_command(self):
        if self.command and self.command["status"] == "pending" and time.monotonic() >= self.command_expires_at:
            self.command["status"] = "timeout"

    def store_sample(self, packet, device_id, source, failed_command_id):
        with self.sample_lock:
            self.sample = (time.monotonic(), self.store.record(device_id, source, packet))
            self._expire_command()
            if not self.command or self.command["status"] != "pending":
                return None
            if source not in ("iphone", "android") or self.command["deviceId"] != device_id:
                self.command["status"] = "cancelled"
            elif packet_thresholds(packet) == (self.command["depthCm"], self.command["obstacleCm"]):
                self.command["status"] = "applied"
            elif failed_command_id == self.command["id"]:
                self.command["status"] = "failed"
            elif packet_thresholds(packet) is not None:
                return dict(self.command)
            return None

    def latest_sample(self):
        with self.sample_lock:
            sample = self._fresh_sample()
            return bytes(sample["packet"]) if sample else None

    def dashboard(self):
        with self.sample_lock:
            self._expire_command()
            return {
                "latest": self._fresh_sample(),
                "history": self.store.recent(),
                "command": dict(self.command) if self.command else None,
            }

    def queue_settings(self, request):
        if not isinstance(request, dict) or not valid_thresholds(request.get("depthCm"), request.get("obstacleCm")):
            return HTTPStatus.BAD_REQUEST, {"error": "Hai ngưỡng phải nằm trong khoảng cho phép."}
        with self.sample_lock:
            self._expire_command()
            sample = self._fresh_sample()
            if (not sample or sample["source"] not in ("iphone", "android")
                    or not sample["deviceId"] or sample["deviceId"] != request.get("deviceId")):
                return HTTPStatus.CONFLICT, {"error": "Thiết bị đang chọn không còn kết nối."}
            applied = packet_thresholds(sample["packet"])
            if applied is None:
                return HTTPStatus.CONFLICT, {"error": "Cần firmware và app hỗ trợ hai ngưỡng cảnh báo."}
            if self.command and self.command["status"] == "pending":
                return HTTPStatus.CONFLICT, {"error": "Đang chờ thiết bị xử lý cấu hình trước."}
            requested = (request["depthCm"], request["obstacleCm"])
            self.command = {
                "id": str(uuid.uuid4()), "deviceId": sample["deviceId"],
                "depthCm": requested[0], "obstacleCm": requested[1],
                "status": "applied" if applied == requested else "pending",
            }
            self.command_expires_at = time.monotonic() + COMMAND_TIMEOUT
            return HTTPStatus.OK, dict(self.command)


class RelayHandler(BaseHTTPRequestHandler):
    def setup(self):
        self.request.settimeout(5)
        super().setup()

    def do_GET(self):
        url = urlsplit(self.path)
        path = url.path
        if path == "/iphone":
            self.send_response(HTTPStatus.PERMANENT_REDIRECT)
            self.send_header("Location", "/")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path == TELEMETRY_PATH:
            packet = self.server.latest_sample()
            if packet is None:
                self.reply(HTTPStatus.NO_CONTENT)
            else:
                self.reply(HTTPStatus.OK, packet)
            return
        if path == ALERTS_PATH:
            if not self.is_dashboard_owner():
                self.reply(HTTPStatus.FORBIDDEN)
                return
            query = parse_qs(url.query, keep_blank_values=True)
            before = query.get("before", [None])[0]
            if before is not None:
                if not before.isascii() or not before.isdigit() or len(before) > 18 or int(before) == 0:
                    self.reply(HTTPStatus.BAD_REQUEST)
                    return
                before = int(before)
            self.json_reply(HTTPStatus.OK, self.server.store.alerts(before))
            return
        if path == "/api/dashboard":
            self.json_reply(HTTPStatus.OK, self.server.dashboard())
            return

        asset = ASSETS.get(path)
        if asset is None:
            self.reply(HTTPStatus.NOT_FOUND)
            return
        filename, content_type = asset
        body = (WEB_ROOT / filename).read_bytes()
        if filename == "index.html":
            body = body.replace(b'data-mode="bluetooth"', b'data-mode="dashboard"', 1)
        self.reply(HTTPStatus.OK, body, content_type)

    def do_POST(self):
        path = urlsplit(self.path).path
        if path == "/api/settings":
            self.post_settings()
            return
        if path not in (TELEMETRY_PATH, LOCAL_TELEMETRY_PATH):
            self.reply(HTTPStatus.NOT_FOUND)
            return
        if path == LOCAL_TELEMETRY_PATH:
            source = "mac"
            if not self.is_local_browser():
                self.reply(HTTPStatus.FORBIDDEN)
                return
        else:
            source = "android" if self.headers.get("X-Cane-Platform") == "android" else "iphone"
            # Tailscale Serve supplies this identity; the backend only listens on loopback.
            identity = self.server.authorize(self.headers.get("Tailscale-User-Login"))
            if identity != HTTPStatus.OK:
                self.reply(identity)
                return
        length = self.headers.get("Content-Length")
        if length not in tuple(str(size) for size in PACKET_SIZES):
            self.reply(HTTPStatus.BAD_REQUEST)
            return

        packet_size = int(length)
        packet = self.rfile.read(packet_size)
        if (len(packet) != packet_size or packet[3] not in (0, 1, 2, 3, 255)
                or (packet_size == 12 and (packet[5] != 2 or packet[10] > 5))
                or (packet_size == 16 and (packet[5] != 3 or packet[10] > 3
                    or not valid_thresholds(*packet_thresholds(packet))))
                or (packet_size == 17 and (packet[5] != 4 or packet[10] > 3
                    or not valid_thresholds(*packet_thresholds(packet))))):
            self.reply(HTTPStatus.BAD_REQUEST)
            return

        device_id = self.headers.get("X-Cane-Device-ID")
        if device_id and source != "mac":
            try:
                device_id = str(uuid.UUID(device_id))
            except ValueError:
                self.reply(HTTPStatus.BAD_REQUEST)
                return
        elif device_id and (not device_id.isascii() or not device_id.isprintable() or len(device_id) > 128):
            self.reply(HTTPStatus.BAD_REQUEST)
            return
        command = self.server.store_sample(packet, device_id, source, self.headers.get("X-Cane-Command-Failed"))
        if command:
            self.json_reply(HTTPStatus.OK, command)
        else:
            self.reply(HTTPStatus.NO_CONTENT)

    def is_local_host(self):
        port = self.server.server_port
        return self.headers.get("Host") in (f"127.0.0.1:{port}", f"localhost:{port}")

    def is_dashboard_owner(self):
        local = self.is_local_host() and not any(
            name.lower().startswith(("tailscale-", "x-forwarded-")) for name in self.headers
        )
        return local or self.server.authorize(self.headers.get("Tailscale-User-Login")) == HTTPStatus.OK

    def is_local_browser(self):
        origin = self.headers.get("Origin", "")
        host = self.headers.get("Host", "")
        return self.is_local_host() and origin == f"http://{host}"

    def post_settings(self):
        origin = self.headers.get("Origin", "")
        host = self.headers.get("Host", "")
        try:
            origin_host = urlsplit(origin).hostname
        except ValueError:
            origin_host = None
        remote = origin == f"https://{host}" and origin_host and origin_host.endswith(".ts.net")
        if not self.is_local_browser() and (not remote or self.server.authorize(self.headers.get("Tailscale-User-Login")) != HTTPStatus.OK):
            self.json_reply(HTTPStatus.FORBIDDEN, {"error": "Yêu cầu cấu hình không được xác thực."})
            return
        try:
            size = int(self.headers.get("Content-Length", "0"))
            if not 0 < size <= 1024 or self.headers.get_content_type() != "application/json":
                raise ValueError
            request = json.loads(self.rfile.read(size))
        except (ValueError, UnicodeError):
            self.json_reply(HTTPStatus.BAD_REQUEST, {"error": "Cấu hình không hợp lệ."})
            return
        status, result = self.server.queue_settings(request)
        self.json_reply(status, result)

    def json_reply(self, status, value):
        self.reply(status, json.dumps(value, ensure_ascii=False).encode(), "application/json; charset=utf-8")

    def reply(self, status, body=b"", content_type="application/octet-stream"):
        self.send_response(status)
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        if status != HTTPStatus.NO_CONTENT:
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if body:
            self.wfile.write(body)

    def log_request(self, code="-", size="-"):
        paths = (TELEMETRY_PATH, LOCAL_TELEMETRY_PATH, ALERTS_PATH, "/api/dashboard")
        if getattr(self, "path", "") not in paths or code not in (HTTPStatus.OK, HTTPStatus.NO_CONTENT):
            super().log_request(code, size)


def main():
    parser = argparse.ArgumentParser(description="Receive ESP32-S3 readings relayed by CaneRelay.")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--db", type=Path, default=DATABASE_PATH)
    args = parser.parse_args()

    store = TelemetryStore(args.db)
    try:
        with RelayServer(args.port, store) as server:
            port = server.server_port
            print(f"Trang theo dõi trên Mac: http://127.0.0.1:{port}/", flush=True)
            print(f"SQLite: {args.db}", flush=True)
            if server.owner_login is None:
                print("Đang chờ Tailscale trên MacBook nhận diện tài khoản.", flush=True)
            try:
                server.serve_forever()
            except KeyboardInterrupt:
                pass
    finally:
        store.close()


if __name__ == "__main__":
    main()
