"""Boot the small test guest from a new image on a user-selected filesystem."""
from pathlib import Path
import os
import signal
import subprocess
import sys
import tempfile


def test(directory):
    if not directory.is_dir():
        raise SystemExit("Select an existing, writable directory, not an image or device")
    with tempfile.TemporaryDirectory(dir=directory, prefix="uml-test-") as folder, \
            tempfile.TemporaryDirectory(dir=".") as staging:
        image = Path(folder) / "root.img"
        root = Path(staging)
        (root / "dev").mkdir()
        (root / "init").write_bytes(Path("root/init").read_bytes())
        (root / "init").chmod(0o755)
        with image.open("xb") as disk:
            disk.truncate(32 << 20)
        subprocess.run(["mkfs.ext4", "-q", "-F", "-d", staging, image], check=True)
        with image.open("r+b") as disk:
            os.fsync(disk.fileno())
            args = [arg for arg in sys.argv[2:] if not arg.startswith(("initrd=", "rdinit="))]
            args += [f"ubd0=/proc/self/fd/{disk.fileno()}", "root=/dev/ubda", "rootfstype=ext4",
                     "rw", "devtmpfs.mount=0", "init=/init"]
            subprocess.run(args, pass_fds=(disk.fileno(),), check=True)


# The time limit of probe.sh must not leave the image behind.
signal.signal(signal.SIGTERM, lambda *_: sys.exit("Stopped before the guest finished."))
test(Path(sys.argv[1]))
