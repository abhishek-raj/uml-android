"""Loopback-only bridge for a single guest display."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import threading
import time


def wake_guest(share):
    try:
        fd = os.open(share.parent / "wake", os.O_WRONLY | os.O_NONBLOCK)
    except OSError:
        return
    try:
        os.write(fd, b"\n")
    except BlockingIOError:
        pass  # Unread wakeups are already queued.
    finally:
        os.close(fd)


def publish_event(share, event):
    if not re.fullmatch(r"HOME|BACK|APP_SWITCH|WAKEUP|tap [0-9]{1,4} [0-9]{1,4}|swipe(?: [0-9]{1,4}){5}|"
                        r"(?:down|move|up) [0-9]{1,4} [0-9]{1,4} [0-9]{1,7}|cancel", event):
        return 400
    if (share / "event").exists():
        return 409
    tmp = share / "next"
    tmp.write_text(event + "\n")
    tmp.replace(share / "event")
    wake_guest(share)
    return 200


def start(share, halt, framebuffer=None):
    prefix = "/" + secrets.token_urlsafe(24) + "/"
    page = Path(__file__).with_name("viewer.html").read_bytes()
    event_lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def reply(self, status, stream=None, mime="text/plain", tag=None, size=0):
            self.send_response(status)
            self.send_header("Content-Type", mime)
            self.send_header("X-UML-Transport", "shm" if framebuffer else "file")
            if status not in (204, 304):
                self.send_header("Content-Length", str(size))
            self.send_header("Cache-Control", "no-store")
            self.send_header("Referrer-Policy", "no-referrer")
            self.send_header("X-Frame-Options", "DENY")
            if tag:
                self.send_header("ETag", tag)
            self.end_headers()
            if isinstance(stream, bytes):
                self.wfile.write(stream)
            elif stream is not None:
                self.connection.sendfile(stream)

        def do_GET(self):
            if self.path == prefix:
                return self.reply(200, page, "text/html; charset=utf-8", size=len(page))
            if self.path != prefix + "frame":
                return self.reply(404)
            previous = self.headers.get("If-None-Match")
            deadline = time.monotonic() + 1
            if framebuffer:
                while True:
                    tag, image = framebuffer.frame(previous)
                    if image is not None:
                        return self.reply(200, image, "application/octet-stream", tag, len(image))
                    if time.monotonic() >= deadline or tag is None:
                        return self.reply(304 if previous else 204, tag=tag)
                    time.sleep(0.003)
            active = share / "active"
            if not active.exists():
                active.touch()
            while True:
                frame = share / ("frame.rgba" if (share / "raw").exists() else "frame.jpg")
                if not frame.exists():
                    frame = share / "frame.png"
                try:
                    with frame.open("rb") as stream:
                        stat = os.fstat(stream.fileno())
                        tag = f'"{stat.st_ino}-{stat.st_mtime_ns}"'
                        if tag != previous:
                            mime = {".jpg": "image/jpeg", ".png": "image/png",
                                    ".rgba": "application/octet-stream"}[frame.suffix]
                            return self.reply(200, stream, mime, tag, stat.st_size)
                except FileNotFoundError:
                    return self.reply(204)
                if time.monotonic() >= deadline:
                    return self.reply(304, tag=tag)
                time.sleep(0.003)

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
            with event_lock:
                result = publish_event(share, event)
            self.reply(result)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_port}{prefix}"
    print("Guest viewer:", url, flush=True)
    if os.getenv("UML_OPEN", "1") == "1" and shutil.which("termux-open-url"):
        subprocess.run(["termux-open-url", url], check=False)
    return server
