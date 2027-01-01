"""Measure allocated backing, not just the guest's idea of its free RAM."""
import os
from pathlib import Path
import subprocess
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


with subprocess.Popen(sys.argv[1:], stdout=subprocess.PIPE) as guest:
    try:
        peak = low = reused = 0
        for line in guest.stdout:
            print(line.decode(errors="replace").rstrip(), flush=True)
            if line.startswith(b"probe: working set allocated"):
                ram = backing(guest.pid)
                peak = low = ram.stat().st_blocks // 2
            elif line.startswith(b"probe: working set released"):
                for _ in range(37):
                    low = min(low, ram.stat().st_blocks // 2)
                    if peak - low >= 8192:
                        break
                    time.sleep(.1)
            elif line.startswith(b"probe: working set reused"):
                reused = ram.stat().st_blocks // 2
        if guest.wait() or not peak or peak - low < 8192 or reused - low < 8192:
            raise SystemExit(f"Expected release and reuse: {peak} -> {low} -> {reused} KiB")
        print(f"probe: RAM backing {peak} -> {low} -> {reused} KiB")
    finally:
        if guest.poll() is None:
            guest.kill()
