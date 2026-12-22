#!/usr/bin/env python3
import argparse
import hmac
import secrets
import threading
import time
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit


WEB_ROOT = Path(__file__).resolve().parent / "web"
TELEMETRY_PATH = "/api/telemetry"
PACKET_SIZE = 5
MAX_SAMPLE_AGE = 3
ASSETS = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/iphone": ("index.html", "text/html; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
}


class RelayServer(ThreadingHTTPServer):
    def __init__(self, port, token):
        self.authorization = f"Bearer {token}".encode()
        self.sample = None
        self.sample_lock = threading.Lock()
        super().__init__(("127.0.0.1", port), RelayHandler)

    def store_sample(self, packet):
        with self.sample_lock:
            self.sample = (time.monotonic(), packet)

    def latest_sample(self):
        with self.sample_lock:
            if self.sample is not None:
                received_at, packet = self.sample
                if time.monotonic() - received_at <= MAX_SAMPLE_AGE:
                    return packet
        return None


class RelayHandler(BaseHTTPRequestHandler):
    def setup(self):
        self.request.settimeout(5)
        super().setup()

    def do_GET(self):
        path = urlsplit(self.path).path
        if path == TELEMETRY_PATH:
            packet = self.server.latest_sample()
            if packet is None:
                self.reply(HTTPStatus.NO_CONTENT)
            else:
                self.reply(HTTPStatus.OK, packet)
            return

        asset = ASSETS.get(path)
        if asset is None:
            self.reply(HTTPStatus.NOT_FOUND)
            return
        filename, content_type = asset
        self.reply(HTTPStatus.OK, (WEB_ROOT / filename).read_bytes(), content_type)

    def do_POST(self):
        if urlsplit(self.path).path != TELEMETRY_PATH:
            self.reply(HTTPStatus.NOT_FOUND)
            return
        authorization = self.headers.get("Authorization", "").encode()
        if not hmac.compare_digest(authorization, self.server.authorization):
            self.reply(HTTPStatus.UNAUTHORIZED)
            return
        if self.headers.get("Content-Length") != str(PACKET_SIZE):
            self.reply(HTTPStatus.BAD_REQUEST)
            return

        packet = self.rfile.read(PACKET_SIZE)
        if len(packet) != PACKET_SIZE or packet[3] not in (0, 1, 2, 3, 255):
            self.reply(HTTPStatus.BAD_REQUEST)
            return

        self.server.store_sample(packet)
        self.reply(HTTPStatus.NO_CONTENT)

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
        if getattr(self, "path", "") != TELEMETRY_PATH or code not in (HTTPStatus.OK, HTTPStatus.NO_CONTENT):
            super().log_request(code, size)


def main():
    parser = argparse.ArgumentParser(description="Receive ESP32-S3 readings relayed by an iPhone.")
    parser.add_argument("--port", type=int, default=8765)
    args = parser.parse_args()

    token = secrets.token_urlsafe(24)
    with RelayServer(args.port, token) as server:
        port = server.server_port
        print(f"Trang theo dõi trên Mac: http://127.0.0.1:{port}/iphone", flush=True)
        print(f"Mã gửi dữ liệu của phiên này: {token}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
