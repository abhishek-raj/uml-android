"""Watch the UML console and control the lifetime of a disposable guest."""
from pathlib import Path
import os
import signal
import socket
import struct
import subprocess
import sys
import threading
import time


def mconsole(command):
    # Linux arch/um/drivers/mconsole.h, version 2 local datagram protocol.
    with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as console:
        console.settimeout(10)
        console.bind("")
        console.connect("run/android/mconsole")
        console.send(struct.pack("=III512s", 0xCAFEBABE, 2, len(command), command))
        reply = bytearray()
        while True:
            packet = console.recv(524)
            error, more, size = struct.unpack_from("=III", packet)
            reply.extend(packet[12:12+size].rstrip(b"\0"))
            if error:
                raise RuntimeError(reply.decode(errors="replace"))
            if not more:
                return bytes(reply)


def halt(persistent=False):
    if persistent:
        # ReDroid ignores the usual Android powerctl request. Drain writes
        # and verify the guest kernel's read-only remount before halting.
        mconsole(b"sysrq s")
        mconsole(b"sysrq u")
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            mounts = mconsole(b"proc 1/mounts").splitlines()
            if any(line.startswith(b"/dev/ubdb /data ext4 ro,") for line in mounts):
                print("uml-android: /data remounted read-only", flush=True)
                break
            time.sleep(0.25)
        else:
            raise RuntimeError("Cannot verify read-only /data")
    mconsole(b"halt")


def parse_cpus(text):
    cpus = set()
    for part in text.split(","):
        span, _, step = part.partition(":")
        first, _, last = span.partition("-")
        cpus.update(range(int(first), int(last or first) + 1, int(step or 1)))
    return cpus


def keep_cpus(pid, cpus, stop):
    """Android resets affinity when it moves Termux between cpusets on app switches."""
    repeat = False
    while not stop.wait(1):
        try:
            changed = not os.sched_getaffinity(pid) <= cpus
            if not changed and not repeat:
                continue
            threads = [int(task) for task in os.listdir(f"/proc/{pid}/task")]
        except OSError:
            continue
        # A second pass catches guest processes created during the first.
        repeat = changed
        for entry in os.listdir("/proc"):
            try:
                if entry.isdigit() and int(entry) != pid and os.getsid(int(entry)) == pid:
                    threads.append(int(entry))
            except OSError:
                pass
        for thread in threads:
            try:
                os.sched_setaffinity(thread, cpus)
            except OSError:
                pass  # It exited, or these CPUs are currently unavailable.


def run():
    separator = sys.argv.index("--")
    limit = int(sys.argv[2])
    options = sys.argv[3:separator]
    persistent = "--persistent" in options
    cpus = [parse_cpus(option[7:]) for option in options if option.startswith("--cpus=")]
    command = sys.argv[separator + 1:]
    framebuffer = server = process = wake = None
    completed = False
    mounted = False
    started = time.monotonic()
    stop = threading.Event()
    failure = []

    def shutdown():
        stop.wait(limit)
        if process.poll() is not None:
            return
        try:
            halt(persistent and mounted)
            process.wait(timeout=15)
        except (RuntimeError, OSError, subprocess.TimeoutExpired) as error:
            failure.append(str(error))
            print(f"Unclean shutdown: {error}", file=sys.stderr)
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()

    signal.signal(signal.SIGINT, lambda *_: stop.set())
    signal.signal(signal.SIGTERM, lambda *_: stop.set())
    worker = None
    try:
        if "--shm" in options:
            from framebuffer import Framebuffer
            framebuffer = Framebuffer()
            command.insert(command.index("--"), f"uml_display_fd={framebuffer.fd}")
            os.environ["UML_RAM_MEMFD"] = "1"
        inherited = [8] if persistent else []
        if framebuffer:
            inherited.append(framebuffer.fd)
        if "--viewer" in options or "--surface" in options:
            # A guest serial line lets the input thread sleep between events.
            path = Path(sys.argv[1]).parent / "wake"
            os.mkfifo(path, 0o600)
            wake = os.open(path, os.O_RDWR | os.O_NONBLOCK)
            command.insert(command.index("--"), f"ssl1=fd:{wake},null")
            inherited.append(wake)
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   start_new_session=True, pass_fds=inherited)
        worker = threading.Thread(target=shutdown)
        worker.start()
        if cpus:
            threading.Thread(target=keep_cpus, args=(process.pid, cpus[0], stop), daemon=True).start()
        if "--viewer" in options or "--surface" in options:
            if "--surface" in options:
                from surface import start
                server = start(Path(sys.argv[1]), stop.set, framebuffer, persistent)
            else:
                from viewer import start
                server = start(Path(sys.argv[1]), stop.set, framebuffer)
        with open("boot.log", "wb", buffering=0) as log:
            for line in process.stdout:
                log.write(line)
                if not server or line.startswith(b"uml-android:"):
                    sys.stdout.buffer.write(line)
                if line.startswith(b"uml-android: persistent /data mounted"):
                    mounted = True
                if not completed and line.strip() == b"uml-android: sys.boot_completed=1":
                    if persistent and not mounted:
                        raise SystemExit("Persistent /data was not mounted")
                    completed = True
                    print(f"Boot completed in {time.monotonic() - started:.1f}s", flush=True)
                    if not server:
                        stop.set()
                if framebuffer and line.strip() == b"uml-android: shared display failed":
                    raise SystemExit("Shared display failed; see build/android/boot.log")
        status = process.wait()
        stop.set()
        worker.join()
        if failure:
            raise SystemExit(f"Guest shutdown failed: {failure[0]}")
        if status:
            raise SystemExit(f"Guest exited with status {status}")
        if not completed:
            raise SystemExit("Android did not report boot completion; see build/android/boot.log")
    finally:
        stop.set()
        if worker:
            worker.join()
            process.wait()
        if server:
            server.shutdown()
            server.server_close()
        if framebuffer:
            framebuffer.close()
        if wake is not None:
            os.close(wake)


if __name__ == "__main__":
    run()
