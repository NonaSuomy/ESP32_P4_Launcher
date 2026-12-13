#!/usr/bin/env python3
"""Local LAN endpoint for the P4 Launcher Speedtest app.

The server discards upload bodies and serves generated download data in memory;
it does not save the test payload. Start it on a computer on the same LAN as
the P4, then select ``Mode: Local`` in the app.
"""

from __future__ import annotations

import argparse
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

DISCOVERY_PORT = 8766
HTTP_PORT = 8765
DISCOVERY_REQUEST = b"P4_SPEEDTEST_DISCOVER/1"
DISCOVERY_REPLY = "P4_SPEEDTEST/1 {port}"
DOWNLOAD_BYTES = 2 * 1024 * 1024
CHUNK = bytes(range(256)) * 256


class SpeedtestHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    trace_upload = False

    def log_message(self, fmt: str, *args: object) -> None:
        print(f"{self.client_address[0]} - {fmt % args}")

    def _reply(self, status: int, body: bytes = b"ok\n") -> None:
        self.send_response(status)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "close")
        self.end_headers()
        if body:
            self.wfile.write(body)
        self.close_connection = True

    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        path = urlsplit(self.path).path
        if path == "/speedtest/latency.txt":
            self._reply(200, b"test\n")
            return
        if path == "/speedtest/random2000x2000.jpg":
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(DOWNLOAD_BYTES))
            self.send_header("Cache-Control", "no-store")
            self.send_header("Connection", "close")
            self.end_headers()
            try:
                left = DOWNLOAD_BYTES
                while left:
                    part = CHUNK[: min(left, len(CHUNK))]
                    self.wfile.write(part)
                    left -= len(part)
            except (BrokenPipeError, ConnectionResetError):
                pass
            self.close_connection = True
            return
        self._reply(404, b"not found\n")

    def do_POST(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        if urlsplit(self.path).path != "/speedtest/upload.php":
            self._reply(404, b"not found\n")
            return
        try:
            remaining = int(self.headers.get("Content-Length", "-1"))
        except ValueError:
            remaining = -1
        if remaining < 0:
            self._reply(411, b"content length required\n")
            return
        # Drain the full request body before replying; do not retain test data.
        received = 0
        started = last_sample = time.monotonic()
        sample_received = 0
        while received < remaining:
            block = self.rfile.read(min(64 * 1024, remaining - received))
            if not block:
                self._reply(400, b"incomplete upload\n")
                return
            received += len(block)
            if self.trace_upload:
                now = time.monotonic()
                elapsed = now - last_sample
                if elapsed >= 0.5:
                    sample_bytes = received - sample_received
                    rate = sample_bytes * 8 / elapsed / 1_000_000
                    print(f"upload rx {received}/{remaining} B t={now - started:.2f}s "
                          f"window={rate:.2f} Mbps", flush=True)
                    last_sample = now
                    sample_received = received
        if self.trace_upload:
            elapsed = time.monotonic() - started
            rate = received * 8 / elapsed / 1_000_000 if elapsed > 0 else 0
            print(f"upload complete bytes={received} elapsed={elapsed:.2f}s avg={rate:.2f} Mbps",
                  flush=True)
        self._reply(200)


def discovery_loop(bind: str, port: int, http_port: int) -> None:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind((bind, port))
        print(f"LAN discovery listening on {bind}:{port}")
        while True:
            data, addr = sock.recvfrom(256)
            if data.strip() == DISCOVERY_REQUEST:
                sock.sendto(DISCOVERY_REPLY.format(port=http_port).encode("ascii"), addr)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="0.0.0.0", help="interface address to bind (default: all)")
    parser.add_argument("--port", type=int, default=HTTP_PORT, help=f"HTTP port (default: {HTTP_PORT})")
    parser.add_argument("--discovery-port", type=int, default=DISCOVERY_PORT,
                        help=f"UDP discovery port (default: {DISCOVERY_PORT})")
    parser.add_argument("--trace-upload", action="store_true",
                        help="log upload receive rate in 500 ms windows")
    args = parser.parse_args()

    SpeedtestHandler.trace_upload = args.trace_upload
    server = ThreadingHTTPServer((args.bind, args.port), SpeedtestHandler)
    server.daemon_threads = True
    thread = threading.Thread(target=discovery_loop,
                              args=(args.bind, args.discovery_port, args.port), daemon=True)
    thread.start()
    print(f"Local P4 speedtest server listening on http://{args.bind}:{args.port}")
    print("Allow inbound TCP and UDP on the selected ports in your computer firewall.")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("Stopping local speedtest server")
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
