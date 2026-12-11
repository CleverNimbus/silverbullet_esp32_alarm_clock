from datetime import datetime
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from zoneinfo import ZoneInfo

TZ = ZoneInfo("Europe/Madrid")

FILE = Path("/data/events.txt")
WEEK = 604800


class Handler(BaseHTTPRequestHandler):
    def reply(self, code, body=b"OK"):
        self.send_response(code)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        try:
            events = [int(x) for x in FILE.read_text().split()]
            t = datetime.now(TZ)
            now = t.weekday() * 86400 + t.hour * 3600 + t.minute * 60 + t.second
            delta = min(e + WEEK if e <= now else e for e in events) - now
        except (OSError, ValueError):
            self.reply(404, b"")
            return
        self.reply(200, str(delta).encode())

    def do_POST(self):
        length = int(self.headers.get("Content-Length", 0))
        try:
            events = [int(x) for x in self.rfile.read(length).decode("utf-8", errors="ignore").split()]
            assert events and all(0 <= e < WEEK for e in events)
        except (ValueError, AssertionError):
            self.reply(400, b"")
            return
        FILE.write_text(" ".join(map(str, events)))
        self.reply(200)


HTTPServer(("0.0.0.0", 8080), Handler).serve_forever()
