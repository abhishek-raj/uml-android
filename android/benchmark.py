"""Exercise the running viewer without a browser. Only use on a disposable guest."""
import http.client
from pathlib import Path
import statistics
import sys
import time
from urllib.parse import urlsplit

from viewer import wake_guest


def command(share, action):
    result = share / "stats"
    result.unlink(missing_ok=True)
    if (share / "event").exists():
        raise RuntimeError("Guest input busy; close the viewer tab")
    tmp = share / "next"
    tmp.write_text(action + "\n")
    tmp.replace(share / "event")
    wake_guest(share)
    return result


def request(url, path, headers):
    conn = http.client.HTTPConnection("127.0.0.1", url.port, timeout=5)
    try:
        conn.request("GET", url.path + path, headers=headers)
        response = conn.getresponse()
        return response, response.read()
    finally:
        conn.close()


def measure(url, share, mode, quick=False):
    (share / "active").unlink(missing_ok=True)
    raw = share / "raw"
    if mode == "raw":
        raw.touch()
    else:
        raw.unlink(missing_ok=True)
    current = share / ("frame.rgba" if mode == "raw" else "frame.jpg")
    headers = {}
    if current.exists():
        stat = current.stat()
        headers["If-None-Match"] = f'"{stat.st_ino}-{stat.st_mtime_ns}"'
    received = []
    total_bytes = 0
    deadline = time.monotonic() + 40
    result = command(share, "stats")
    while not result.exists():
        if time.monotonic() >= deadline:
            raise TimeoutError("No stats from GuestDisplay; check boot.log")
        time.sleep(0.02)
    before = list(map(int, result.read_text().split()))
    if mode == "shm":
        # Exclude the previous run's cached snapshot from the new sample.
        headers["If-None-Match"] = f'"shm-{before[3]}"'
    result = command(share, "animate-quick" if quick else "animate")
    while not result.exists():
        if time.monotonic() >= deadline:
            raise TimeoutError("Guest animation timed out; check boot.log")
        if mode == "mirror":
            time.sleep(0.05)
            continue
        response, body = request(url, "frame", headers)
        if result.exists():
            break
        if response.status == 200:
            tag = response.getheader("ETag")
            if mode in ("raw", "shm"):
                valid = response.getheader("Content-Type") == "application/octet-stream" and len(body) == 480 * 800 * 4
            else:
                valid = response.getheader("Content-Type") == "image/jpeg" and body.startswith(b"\xff\xd8")
            if not valid or tag == headers.get("If-None-Match"):
                raise RuntimeError(f"Expected a new {mode} frame from the guest mirror")
            headers["If-None-Match"] = tag
            received.append(time.monotonic())
            total_bytes += len(body)
        elif response.status == 204:
            time.sleep(0.05)
        elif response.status != 304:
            raise RuntimeError(response.status)
    after = list(map(int, result.read_text().split()))
    ns, callbacks, acquired, published, encode_ns, posted = (b - a for a, b in zip(before, after))
    seconds = ns / 1e9
    print(f"{mode} ({seconds:.2f}s): "
          f"{posted} posted ({posted/seconds:.2f}/s), "
          f"{callbacks} notifications ({callbacks/seconds:.2f}/s), "
          f"{acquired} acquired, {published} published, "
          f"{len(received)} received ({len(received)/seconds:.2f}/s), "
          f"{total_bytes / seconds / 1e6:.2f} MB/s", flush=True)
    if published:
        print(f"Mean encode/copy + publish: {encode_ns / published / 1e6:.1f} ms")
    if len(received) > 1:
        gaps = [1000 * (b - a) for a, b in zip(received, received[1:])]
        print(f"Delivery gaps: median {statistics.median(gaps):.1f} ms, max {max(gaps):.1f} ms")
    if mode != "mirror" and not received:
        raise RuntimeError("No frames delivered during animation")


if __name__ == "__main__":
    work = Path(__file__).resolve().parents[1] / "build/android"
    shares = list(work.glob("boot.*/share"))
    if len(shares) != 1:
        raise SystemExit("Expected exactly one active guest overlay")
    url = urlsplit(next(line.split()[2] for line in sys.stdin if line.startswith("Guest viewer:")))
    if url.hostname != "127.0.0.1" or not url.port:
        raise SystemExit("Expected a local UML viewer")
    share = shares[0]
    page, _ = request(url, "", {})
    if page.status != 200:
        raise SystemExit("Invalid viewer URL")
    shared = page.getheader("X-UML-Transport") == "shm"
    defaults = ["mirror", "shm", "shm"] if shared else ["mirror", "jpeg", "raw", "raw", "jpeg"]
    quick = "--quick" in sys.argv[1:]
    modes = [arg for arg in sys.argv[1:] if arg != "--quick"]
    if quick:
        print("Quick sample (3 seconds per mode); not a final benchmark.")
        modes = modes or ["shm" if shared else "raw" if (share / "raw").exists() else "jpeg"]
    else:
        modes = modes or defaults
    if not set(modes) <= set(defaults):
        raise SystemExit(f"Available modes for this guest: {', '.join(sorted(set(defaults)))}")
    raw = share / "raw"
    was_raw = raw.exists()
    try:
        for mode in modes:
            measure(url, share, mode, quick)
    finally:
        (share / "active").unlink(missing_ok=True)
        if was_raw:
            raw.touch()
        else:
            raw.unlink(missing_ok=True)
