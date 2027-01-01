"""Measure allocated backing, not just the guest's idea of its free RAM."""
import os
from pathlib import Path
import subprocess
import socket
import sys
import time


def backing(pid):
    for fd in Path(f"/proc/{pid}/fd").iterdir():
        try:
            if "memfd:uml-ram" in os.readlink(fd) and fd.stat().st_size >= 128 << 20:
                return fd
        except FileNotFoundError:
            continue
    raise RuntimeError("UML RAM memfd not found")


host, channel = socket.socketpair()
command = sys.argv[1:]
command.insert(command.index("--"), f"ssl0=fd:{channel.fileno()}")
with host, channel, subprocess.Popen(command, pass_fds=(channel.fileno(),), stdout=subprocess.PIPE) as guest:
    try:
        peak = low = reused = 0
        for line in guest.stdout:
            print(line.decode(errors="replace").rstrip(), flush=True)
            if line.startswith(b"probe: working set allocated"):
                ram = backing(guest.pid)
                peak = low = ram.stat().st_blocks // 2
                host.sendall(b"1\n")
            elif line.startswith(b"probe: working set released"):
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline:
                    low = min(low, ram.stat().st_blocks // 2)
                    if peak - low >= 8192:
                        break
                    time.sleep(.05)
                host.sendall(b"2\n")
            elif line.startswith(b"probe: working set reused"):
                reused = ram.stat().st_blocks // 2
                host.sendall(b"3\n")
        if guest.wait() or not peak or peak - low < 8192 or reused - low < 8192:
            raise SystemExit(f"Expected release and reuse: {peak} -> {low} -> {reused} KiB")
        print(f"probe: RAM backing {peak} -> {low} -> {reused} KiB")
    finally:
        if guest.poll() is None:
            guest.kill()
