import argparse
import json
import re
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

try:
    import serial
except ImportError as error:
    raise SystemExit(
        "pyserial is required; run this with PlatformIO's Python environment"
    ) from error


ROOT = Path(__file__).resolve().parents[1]
STATUS_PREFIX = b"WATER_STATUS_JSON:"
STALE_AFTER_SECONDS = 90


def embedded_asset(function_name, delimiter):
    source = (ROOT / "src" / "dashboard_assets.cpp").read_text(
        encoding="utf-8"
    )
    pattern = (
        rf"{re.escape(function_name)}\(\)\s*\{{\s*return "
        rf'R"{re.escape(delimiter)}\((.*?)\){re.escape(delimiter)}";'
    )
    match = re.search(pattern, source, re.DOTALL)
    if not match:
        raise RuntimeError(f"Could not find embedded dashboard asset: {function_name}")
    return match.group(1).encode("utf-8")


class LiveStatus:
    def __init__(self):
        self._lock = threading.Lock()
        self._payload = None
        self._received_at = 0.0

    def publish(self, payload):
        required = {
            "flow_rate_lpm",
            "today_liters",
            "lifetime_liters",
            "pressure_status",
            "wifi_status",
            "sd_status",
            "last_updated",
        }
        if not isinstance(payload, dict) or not required.issubset(payload):
            raise ValueError("ESP32 status frame is missing required fields")
        with self._lock:
            self._payload = payload
            self._received_at = time.monotonic()

    def current(self):
        with self._lock:
            if self._payload is None:
                return None, "Waiting for ESP32 status over USB"
            if time.monotonic() - self._received_at > STALE_AFTER_SECONDS:
                return None, "ESP32 USB status is stale"
            return self._payload, None


def read_serial(connection, status, stop_event):
    while not stop_event.is_set():
        try:
            line = connection.readline()
        except serial.SerialException as error:
            if not stop_event.is_set():
                print(f"Serial read failed: {error}", file=sys.stderr)
            return
        if not line.startswith(STATUS_PREFIX):
            continue
        try:
            payload = json.loads(line[len(STATUS_PREFIX) :].decode("utf-8"))
            status.publish(payload)
        except (UnicodeDecodeError, json.JSONDecodeError, ValueError) as error:
            print(f"Ignoring invalid ESP32 status frame: {error}", file=sys.stderr)


def make_handler(status):
    class DashboardHandler(BaseHTTPRequestHandler):
        def do_GET(self):
            path = urlsplit(self.path).path
            if path == "/api/status":
                payload, error = status.current()
                if error:
                    self.send_json(503, {"error": error})
                else:
                    self.send_json(200, payload)
                return
            if path == "/api/history":
                self.send_json(
                    503,
                    {"error": "SD history is unavailable over the USB serial bridge"},
                )
                return
            if path == "/":
                self.send_bytes(200, "text/html; charset=utf-8", embedded_asset(
                    "dashboardIndexHtml", "HTML"
                ))
                return
            if path == "/chart.js":
                self.send_bytes(
                    200,
                    "application/javascript; charset=utf-8",
                    embedded_asset("dashboardChartJs", "JS"),
                )
                return
            self.send_json(404, {"error": "not found"})

        def send_json(self, status_code, payload):
            self.send_bytes(
                status_code,
                "application/json; charset=utf-8",
                json.dumps(payload, separators=(",", ":")).encode("utf-8"),
            )

        def send_bytes(self, status_code, content_type, body):
            self.send_response(status_code)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format_string, *args):
            print(f"HTTP {self.address_string()} {format_string % args}")

    return DashboardHandler


def main():
    parser = argparse.ArgumentParser(
        description="Serve live ESP32 status from its USB serial connection."
    )
    parser.add_argument("--port", default="COM3", help="ESP32 serial port")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--http-port", type=int, default=8000)
    args = parser.parse_args()

    status = LiveStatus()
    connection = serial.Serial(port=None, baudrate=args.baud, timeout=1)
    connection.dtr = False
    connection.rts = False
    connection.port = args.port
    try:
        connection.open()
    except serial.SerialException as error:
        connection.close()
        raise SystemExit(f"Cannot open {args.port}: {error}") from error
    print(f"Reading live status from {args.port} at {args.baud} baud", flush=True)

    stop_event = threading.Event()
    reader = threading.Thread(
        target=read_serial,
        args=(connection, status, stop_event),
        daemon=True,
    )
    reader.start()

    server = ThreadingHTTPServer(
        ("127.0.0.1", args.http_port), make_handler(status)
    )
    print(
        f"Live USB dashboard: http://127.0.0.1:{args.http_port}/ "
        "(history requires an SD card)",
        flush=True,
    )
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        stop_event.set()
        connection.close()
        reader.join(timeout=2)


if __name__ == "__main__":
    main()
