"""Stream raw shared-buffer frames to UML Display over one loopback connection."""
from collections import deque
import secrets
import select
import socket
import socketserver
import subprocess
import threading

from framebuffer import HEADER, IDLE, READY, REQUESTED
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
                client.sendall(b"S")
                print("Surface connected", flush=True)
                self.stream(client)
            except (OSError, UnicodeError):
                return

        def stream(self, client):
            events = deque(["cancel"] if self.server.cancel_owed else [])
            # Don't leave the guest holding a finger down after a disconnect.
            self.server.cancel_owed = True
            self.exchange(client, events)

        def exchange(self, client, events):
            pending = False
            data = b""
            # A static guest sends no new frame, so a new connection shows the last
            # one again. Only release the slot after drawing a frame that was ready.
            again = self.server.drawn
            taken = False
            memory = framebuffer.memory
            while not stopping.is_set():
                readable, _, _ = select.select([client], [], [], 0.004 if pending or events else 0.25)
                if readable:
                    chunk = client.recv(512)
                    if not chunk:
                        break
                    data += chunk
                    while b"\n" in data:
                        line, data = data.split(b"\n", 1)
                        if line == b"next" and not pending:
                            if taken or memory[0] == IDLE:
                                memory[0] = REQUESTED
                            pending = True
                            taken = False
                        elif line == b"stop":
                            halt()
                            return
                        else:
                            event = line.decode("ascii")
                            # The guest only needs the latest position of a drag.
                            if events and event.startswith("move ") and events[-1].startswith("move "):
                                events[-1] = event
                            else:
                                events.append(event)
                    if len(data) > 128 or len(events) > 256:
                        return
                # Keep input ordered while the guest is still reading the last event.
                if events and publish_event(share, events[0]) != 409:
                    events.popleft()
                ready = memory[0] == READY
                if pending and (ready or again):
                    client.sendall(b"F")
                    with memoryview(memory)[HEADER:] as pixels:
                        client.sendall(pixels)
                    self.server.drawn = True
                    pending = again = False
                    taken = ready

    class Server(socketserver.TCPServer):
        cancel_owed = False
        drawn = False

        def service_actions(self):
            # Runs between connections. Retry until the guest has room for it.
            if self.cancel_owed and publish_event(share, "cancel") != 409:
                self.cancel_owed = False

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
