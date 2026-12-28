"""Check a real UML guest write against the monitor's shared-memory reader."""
import os
import socket
import struct
import subprocess
import sys
import time

from framebuffer import Framebuffer


display = Framebuffer()
try:
    display.frame(None)
    command = sys.argv[1:]
    command.insert(command.index("--"), f"uml_display_fd={display.fd}")
    # Cross the ring boundary, coalesce adjacent moves, then wake a blocked reader.
    memory = display.memory
    struct.pack_into("=II", memory, 64, 66, 62)
    for index, text in enumerate((b"down 2 3 0", b"move 3 4 1", b"move 4 5 2", b"up 4 5 3"), 62):
        struct.pack_into("56s", memory, 72 + index % 64 * 56, text)
    host, guest = socket.socketpair(type=socket.SOCK_SEQPACKET)
    command.insert(command.index("--"), f"uml_input_fd={guest.fileno()}")
    with host, guest, subprocess.Popen(command, pass_fds=(display.fd, guest.fileno()),
                                        env={**os.environ, "UML_RAM_MEMFD": "1"}) as process:
        while process.poll() is None and struct.unpack_from("=I", memory, 68)[0] != 66:
            time.sleep(.01)
        time.sleep(.05)
        struct.pack_into("56s", memory, 72 + 2 * 56, b"HOME")
        struct.pack_into("=I", memory, 64, 67)
        host.sendall(b"i")
        if process.wait() or struct.unpack_from("=I", memory, 68)[0] != 67:
            raise SystemExit("Guest did not drain shared input")
    _, pixels = display.frame(None)
    if pixels != b"\xa5" * (480 * 800 * 4):
        raise SystemExit("Shared frame missing or corrupt")
    print("probe: host readback PASS")
finally:
    display.close()
