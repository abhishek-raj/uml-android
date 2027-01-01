"""Kill the newest stub whenever the guest asks. It must only cost that program."""
import os
from pathlib import Path
import random
import signal
import subprocess
import sys
import time


def stubs(kernel):
    found = []
    for stat in Path("/proc").glob("[0-9]*/stat"):
        try:
            name, rest = stat.read_text().split("(", 1)[1].rsplit(")", 1)
        except (OSError, IndexError):
            continue
        fields = rest.split()
        if name == "uml-userspace" and int(fields[1]) == kernel and fields[0] != "Z":
            found.append((int(fields[19]), int(stat.parent.name)))
    return [pid for _, pid in sorted(found)]


# A frozen guest must not outlive the time limit of probe.sh.
signal.signal(signal.SIGTERM, lambda *_: sys.exit("The guest froze."))
with subprocess.Popen(sys.argv[1:], stdout=subprocess.PIPE) as guest:
    try:
        for line in guest.stdout:
            print(line.decode(errors="replace").rstrip(), flush=True)
            if line.startswith(b"probe: stub loss ready"):
                time.sleep(random.random() / 50)
                os.kill(stubs(guest.pid)[-1], signal.SIGKILL)
        raise SystemExit(guest.wait())
    finally:
        if guest.poll() is None:
            guest.kill()
