"""Stop the disposable UML smoke test when Android reports boot completion."""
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


completed = False
with open("boot.log", "wb", buffering=0) as log:
    for line in sys.stdin.buffer:
        log.write(line)
        sys.stdout.buffer.write(line)
        if not completed and line.strip() == b"uml-android: sys.boot_completed=1":
            halt()
            completed = True
if not completed:
    raise SystemExit("Android did not report boot completion; see build/android/boot.log")
