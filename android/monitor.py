"""Watch the UML console and control the lifetime of a disposable guest."""
from pathlib import Path
import socket
import struct
import sys


def halt():
    # Linux arch/um/drivers/mconsole.h, version 2 local datagram protocol.
    with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as console:
        console.settimeout(10)
        console.bind("")
        console.connect("run/android/mconsole")
        console.send(struct.pack("=III512s", 0xCAFEBABE, 2, 4, b"halt"))
        error, _, _ = struct.unpack_from("=III", console.recv(524))
        if error:
            raise RuntimeError("UML rejected the halt request")


server = None
if "--viewer" in sys.argv:
    from viewer import start
    server = start(Path(sys.argv[1]), halt)
completed = False
try:
    with open("boot.log", "wb", buffering=0) as log:
        for line in sys.stdin.buffer:
            log.write(line)
            if not server or line.startswith(b"uml-android:"):
                sys.stdout.buffer.write(line)
            if not completed and line.strip() == b"uml-android: sys.boot_completed=1":
                completed = True
                if not server:
                    halt()
finally:
    if server:
        server.shutdown()
        server.server_close()
if not completed:
    raise SystemExit("Android did not report boot completion; see build/android/boot.log")
