"""Check a real UML guest write against the monitor's shared-memory reader."""
import mmap
import os
import select
import socket
import struct
import subprocess
import sys
import time

from framebuffer import Framebuffer, HEADER, SIZE, create_fd


def check_events(command):
    frame = SIZE - HEADER
    fd = create_fd()
    ready = os.eventfd(0, os.EFD_NONBLOCK)
    host, guest = socket.socketpair(type=socket.SOCK_SEQPACKET)
    os.ftruncate(fd, HEADER + 3 * frame)
    separator = command.index("--")
    command[separator:separator] = [
        f"uml_display_fd={fd}", f"uml_ready_fd={ready}", f"uml_input_fd={guest.fileno()}"]
    front = 1
    with host, guest, mmap.mmap(fd, HEADER + 3 * frame) as memory, subprocess.Popen(
            command, pass_fds=(fd, ready, guest.fileno()), stdout=subprocess.PIPE,
            env={**os.environ, "UML_RAM_MEMFD": "1"}) as process:
        # Swap only while the producer is blocked for input or has exited.
        def take(latest):
            nonlocal front
            if not select.select([ready], [], [], 1)[0] or os.eventfd_read(ready) != 1:
                raise SystemExit("Missing or duplicate frame signal")
            middle = struct.unpack_from("=I", memory)[0]
            if middle not in (4, 5, 6) or middle - 4 == front:
                raise SystemExit("Invalid frame slot")
            struct.pack_into("=I", memory, 0, front)
            front = middle - 4
            start = HEADER + front * frame
            if memory[start:start + frame] != bytes([latest]) * frame:
                raise SystemExit("Expected latest complete frame")

        sent = 0
        for line in process.stdout:
            print(line.decode(errors="replace").rstrip())
            if not line.startswith(b"probe: sent "):
                continue
            if sent and memory[HEADER + front * frame:HEADER + (front + 1) * frame] != b"\x01" * frame:
                raise SystemExit("Producer overwrote the displayed frame")
            take(int(line.split()[-1]))
            if select.select([ready], [], [], .05)[0]:
                raise SystemExit("Idle display signalled")
            struct.pack_into("56s", memory, 72 + sent * 56, b"HOME")
            sent += 1
            struct.pack_into("=I", memory, 64, sent)
            host.sendall(b"i")
        if process.wait() or sent != 2:
            raise SystemExit("Event probe failed")
        take(5)
    os.close(ready)
    os.close(fd)
    print("probe: event readback PASS")


def check_keyboard(command):
    fd = create_fd()
    ready = os.eventfd(0, os.EFD_NONBLOCK)
    host, guest = socket.socketpair(type=socket.SOCK_SEQPACKET)
    size = HEADER + 3 * 1280 * 720 * 4
    os.ftruncate(fd, size)
    i = command.index("--")
    command[i:i] = ["uml_desktop", "uml_size=1280x720", f"uml_display_fd={fd}",
                    f"uml_ready_fd={ready}", f"uml_input_fd={guest.fileno()}"]
    with host, guest, mmap.mmap(fd, size) as memory, subprocess.Popen(
            command, pass_fds=(fd, ready, guest.fileno()), stdout=subprocess.PIPE) as process:
        for line in process.stdout:
            print(line.decode(errors="replace").rstrip())
            if line.startswith(b"probe: keyboard ready"):
                # Losing focus must release the held modifier, not just a touch.
                keys = [b"key 42 1", b"key 30 1", b"key 30 0", b"mouse 1500 333 3",
                        b"wheel -2 1", b"cancel"]
                for index, text in enumerate(keys):
                    struct.pack_into("56s", memory, 72 + index * 56, text)
                struct.pack_into("=I", memory, 64, len(keys))
                host.sendall(b"i")
        if process.wait():
            raise SystemExit("Keyboard probe failed")
    os.close(ready)
    os.close(fd)


if sys.argv[-1] == "--keyboard":
    check_keyboard(sys.argv[1:])
    sys.exit()

if sys.argv[-1] == "--events":
    check_events(sys.argv[1:])
    sys.exit()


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
