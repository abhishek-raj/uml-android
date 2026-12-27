"""Stream raw shared-buffer frames to UML Display over one loopback connection."""
import secrets
import select
import socket
import socketserver
import subprocess
import threading

from framebuffer import HEADER, READY, REQUESTED
from viewer import publish_event


def start(share, halt, framebuffer, persistent):
    session = secrets.token_hex(32)
    stopping = threading.Event()

    class Display(socketserver.BaseRequestHandler):
        def handle(self):
            client = self.request
            client.settimeout(3)
            try:
                client.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                hello = bytearray()
                while len(hello) < 65:
                    chunk = client.recv(65 - len(hello))
                    if not chunk:
                        return
                    hello.extend(chunk)
                if not secrets.compare_digest(hello, session.encode() + b"\n"):
                    return
                # A static guest may have no pending frame after activity recreation.
                (share / "redraw").touch()
                client.sendall(b"S")
                print("Surface connected", flush=True)
                self.stream(client)
            except (OSError, UnicodeError):
                return

        def stream(self, client):
            pending = False
            data = b""
            # A reconnect can immediately draw the last stable frame. Don't
            # release a ready slot until the activity has copied its pixels.
            first = True
            memory = framebuffer.memory
            while not stopping.is_set():
                readable, _, _ = select.select([client], [], [], 0.004 if pending else 0.25)
                if readable:
                    chunk = client.recv(512)
                    if not chunk:
                        break
                    data += chunk
                    while b"\n" in data:
                        line, data = data.split(b"\n", 1)
                        if line == b"next" and not pending:
                            if not first or memory[0] != READY:
                                memory[0] = REQUESTED
                            pending = True
                            first = False
                        elif line == b"stop":
                            halt()
                            return
                        else:
                            publish_event(share, line.decode("ascii"))
                    if len(data) > 128:
                        return
                if pending and memory[0] == READY:
                    client.sendall(b"F")
                    with memoryview(memory)[HEADER:] as pixels:
                        client.sendall(pixels)
                    pending = False

    class Server(socketserver.TCPServer):
        def shutdown(self):
            stopping.set()
            super().shutdown()

    server = Server(("127.0.0.1", 0), Display)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    # Give this session its own base intent. Android can otherwise
    # resurrect the previous task's expired port after a low-memory kill.
    result = subprocess.run(["am", "start", "-f", "0x10008000",
                             "-n", "dev.rajab.umlviewer/.DisplayActivity",
                             "--ez", "persistent", str(persistent).lower(),
                             "--ei", "port", str(server.server_address[1]),
                             "--es", "session", session], capture_output=True, timeout=12)
    if result.returncode or b"Error" in result.stderr:
        server.shutdown()
        server.server_close()
        raise RuntimeError("Could not open UML Display. Install build/surface/uml-display.apk first.")
    return server
