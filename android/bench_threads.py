"""Time multithreaded Alpine programs on the normal and the parallel test kernel.

Runs them in a RAM-only guest, on the same input every time, and checks what they wrote.
Alpine only keeps the latest packages, so compare results only if the versions match.
Usage: python3 -B android/bench_threads.py [CPUS] [--swap]
"""
import hashlib
import io
import os
from pathlib import Path
import random
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request

ALPINE = "https://dl-cdn.alpinelinux.org/alpine/v3.25/"
ROOTFS = "alpine-minirootfs-3.25.1-aarch64.tar.gz"
ROOTFS_SHA256 = "ec3045bc27d4fdb0a6f4405f7f8a71058477832225c03f853f062e949d442964"
PROGRAMS = ("pigz", "xz", "7zip", "zstd")
BUILD = Path(__file__).resolve().parent.parent / "build"
WORK = BUILD / "bench-threads"

INIT = r"""#!/bin/sh
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc
mount -t tmpfs tmpfs /tmp
now() { cut -d' ' -f1 /proc/uptime | tr -d . | sed 's/^0*\(.\)/\1/'; }
run() {
    name=$1 threads=$2 unpack=$3
    shift 3
    start=$(now)
    "$@" < /input > /tmp/out 2> /tmp/err && state=ok || state=FAILED
    end=$(now)
    $unpack < /tmp/out | cmp -s - /input || state=WRONG
    echo "bench: $name $threads $(((end - start) * 10)) $state"
}
for n in COUNTS; do
    run pigz $n "pigz -dc" pigz -c -p $n
    run xz $n "xz -dc" xz -c -2 -T$n --block-size=3MiB
    run 7z $n "xz -dc" 7z a -mx=3 -mmt=$n -si -so -txz x
    run zstd $n "zstd -dc" zstd -q -c -9 -T$n
done
echo "bench: done"
poweroff -f
"""


def counts(cpus):
    return sorted({1, 2, cpus})


def fetch(path):
    with urllib.request.urlopen(ALPINE + path, timeout=120) as response:
        return response.read()


def unpack(data, root):
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
        skip = (".PKGINFO", ".SIGN", ".p", ".tr")
        members = [m for m in archive if not m.isdev() and not m.name.startswith(skip)]
        for member in members:  # packages replace links to BusyBox
            if (root / member.name).is_symlink():
                (root / member.name).unlink()
        archive.extractall(root, members, filter="tar")


def packages():
    """The programs and everything they need, in the current release of this branch."""
    index, provides = {}, {}
    for repo in ("main", "community"):
        with tarfile.open(fileobj=io.BytesIO(fetch(f"{repo}/aarch64/APKINDEX.tar.gz"))) as archive:
            text = archive.extractfile("APKINDEX").read().decode()
        for entry in text.split("\n\n"):
            fields = dict(line.split(":", 1) for line in entry.splitlines() if ":" in line)
            if "P" not in fields:
                continue
            index.setdefault(fields["P"], (repo, fields))
            for item in fields.get("p", "").split():
                provides.setdefault(item.split("=")[0], fields["P"])
    wanted, todo = {}, list(PROGRAMS)
    while todo:
        name = re.split("[<>=~]", todo.pop())[0]
        name = name if name in index else provides.get(name)
        if name and name not in wanted:
            repo, fields = wanted[name] = index[name]
            todo += fields.get("D", "").split()
    return [f"{repo}/aarch64/{f['P']}-{f['V']}.apk" for repo, f in wanted.values()]


def build(image, cpus):
    root = WORK / "root"
    shutil.rmtree(root, ignore_errors=True)
    root.mkdir(parents=True)
    rootfs = fetch("releases/aarch64/" + ROOTFS)
    if hashlib.sha256(rootfs).hexdigest() != ROOTFS_SHA256:
        raise SystemExit("Alpine root filesystem checksum mismatch")
    unpack(rootfs, root)
    # Before the packages, which Alpine updates: the input has to stay the same.
    files = sorted(p for d in ("usr", "lib", "bin") for p in (root / d).rglob("*") if p.is_file() and not p.is_symlink())
    data = b"".join(p.read_bytes() for p in files) * 3 + random.Random(1).randbytes(4_000_000)
    for path in packages():
        print(path.rsplit("/", 1)[1])
        unpack(fetch(path), root)
    (root / "input").write_bytes(data)
    (root / "init").write_text(INIT.replace("COUNTS", " ".join(map(str, counts(cpus)))))
    (root / "init").chmod(0o755)
    names = "\n".join(str(p.relative_to(root)) for p in sorted(root.rglob("*")))
    with image.open("wb") as out:
        subprocess.run(["cpio", "-o", "-H", "newc", "--owner=0:0", "--quiet"], cwd=root, input=names.encode(), stdout=out, check=True)
    shutil.rmtree(root)
    print(f"input: {len(data)} bytes, SHA-256 {hashlib.sha256(data).hexdigest()[:16]}")


def boot(kernel, image, cpus, *extra):
    folder = BUILD / kernel
    command = [folder / "libvmlinux.so", "mem=512M", f"uml_dir={BUILD / 'run'}", "seccomp=auto", "seccomp_spin=100",
               f"ncpus={cpus}", f"stub_exe={folder / 'libuml-stub.so'}", f"initrd={image}", *extra, "rdinit=/init",
               "con=null", "con0=null,fd:1", "ssl=null", "panic=1"]
    result = subprocess.run(command, env=os.environ | {"UML_RAM_MEMFD": "1"}, stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=900)
    log = result.stdout.decode(errors="replace").replace("\r", "")
    times = {(n, int(t)): int(ms) for n, t, ms in re.findall(r"^bench: (\S+) (\d+) (\d+) ok$", log, re.M)}
    if extra and "parallel probe: execution lanes ready" not in log:
        raise SystemExit(f"{kernel}: the lanes are not active")
    if result.returncode or "bench: done" not in log or len(times) != 4 * len(counts(cpus)):
        raise SystemExit(log[-3000:] + f"\n{kernel}: a program failed or wrote wrong data")
    return times


cpus = next((int(a) for a in sys.argv[1:] if a.isdigit()), 4)
if not 2 <= cpus <= 4:
    raise SystemExit("CPUS must be 2 to 4")
version = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()[:8]
image = WORK / f"init-{cpus}-{version}.cpio"
if not image.exists():
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True, exist_ok=True)
    partial = image.with_suffix(".part")
    build(partial, cpus)
    partial.replace(image)
# Whatever runs second may find a warmer phone. Swap the order if the results are close.
order = ["binder", "parallel"]
if "--swap" in sys.argv:
    order.reverse()
results = {k: boot(k, image, cpus, *(["uml_parallel_probe=1"] if k == "parallel" else [])) for k in order}
print(f"Seconds by number of threads, {order[0]} first")
print(" " * 8 + "".join(f"{label + ' x' + str(n):>12}" for label in ("normal", "parallel") for n in counts(cpus)) + "   best/best")
for name in ("pigz", "xz", "7z", "zstd"):
    rows = [[results[k][name, n] / 1000 for n in counts(cpus)] for k in ("binder", "parallel")]
    print(f"{name:8}" + "".join(f"{t:12.2f}" for row in rows for t in row) + f"{min(rows[0]) / min(rows[1]):11.1f}x")
