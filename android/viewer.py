"""Loopback-only bridge for a single guest display."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import threading


def start(share, halt):
    prefix = "/" + secrets.token_urlsafe(24) + "/"
    page = Path(__file__).with_name("viewer.html").read_bytes()
    event_lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def reply(self, status, body=b"", mime="text/plain"):
            self.send_response(status)
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("Referrer-Policy", "no-referrer")
            self.send_header("X-Frame-Options", "DENY")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if self.path == prefix:
                return self.reply(200, page, "text/html; charset=utf-8")
            if self.path != prefix + "frame":
                return self.reply(404)
            (share / "active").touch()
            try:
                image = (share / "frame.png").read_bytes()
            except FileNotFoundError:
                return self.reply(204)
            self.reply(200, image, "image/png")

        def do_POST(self):
            if self.headers.get("X-UML") != "1" or not self.path.startswith(prefix):
                return self.reply(403)
            if self.path == prefix + "stop":
                try:
                    halt()
                except OSError:
                    return self.reply(503)
                return self.reply(200)
            event = self.path[len(prefix):].replace("/", " ")
            if not re.fullmatch(r"HOME|BACK|APP_SWITCH|WAKEUP|tap [0-9]{1,4} [0-9]{1,4}|swipe(?: [0-9]{1,4}){5}", event):
                return self.reply(400)
            with event_lock:
                if (share / "event").exists():
                    return self.reply(409)
                tmp = share / "next"
                tmp.write_text(event + "\n")
                tmp.replace(share / "event")
            self.reply(200)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_port}{prefix}"
    print("Guest viewer:", url, flush=True)
    if os.getenv("UML_OPEN", "1") == "1" and shutil.which("termux-open-url"):
        subprocess.run(["termux-open-url", url], check=False)
    return server
