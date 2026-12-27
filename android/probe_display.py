"""Check a real UML guest write against the monitor's shared-memory reader."""
import os
import subprocess
import sys

from framebuffer import Framebuffer


display = Framebuffer()
try:
    display.frame(None)
    command = sys.argv[1:]
    command.insert(command.index("--"), f"uml_display_fd={display.fd}")
    subprocess.run(command, pass_fds=(display.fd,), check=True,
                   env={**os.environ, "UML_RAM_MEMFD": "1"})
    _, pixels = display.frame(None)
    if pixels != b"\xa5" * (480 * 800 * 4):
        raise SystemExit("Shared frame missing or corrupt")
    print("probe: host readback PASS")
finally:
    display.close()
