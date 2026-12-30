"""Watch the UML console and control the lifetime of a disposable guest."""
from pathlib import Path
import fcntl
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


def start_network(passt):
    """Connect the guest's network card to passt, which needs no root."""
    guest, host = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    for end in (guest, host):
        for option in (socket.SO_SNDBUF, socket.SO_RCVBUF):
            end.setsockopt(socket.SOL_SOCKET, option, 1 << 20)
    env = dict(os.environ, PASST_RAW_L2="1", PASST_NO_SANDBOX="1", PASST_FORCE_LOCAL="1")
    dns = []
    try:
        for line in open(os.environ["PREFIX"] + "/etc/resolv.conf"):
            if line.startswith("nameserver ") and ":" not in line:
                dns.append(line.split()[1])
    except (KeyError, OSError):
        pass
    dns = dns[:2] or ["1.1.1.1", "8.8.8.8"]
    # No inbound ports, and no route to services on the phone's own loopback.
    command = [passt, "--fd", str(host.fileno()), "--foreground", "--quiet", "--ipv4-only",
               "--address", "10.0.2.15", "--netmask", "24", "--gateway", "10.0.2.2",
               "--no-map-gw", "--tcp-ports", "none", "--udp-ports", "none"]
    for server in dns:
        command += ["--dns", server]
    with open("passt.log", "wb") as log:
        process = subprocess.Popen(command, env=env, pass_fds=[host.fileno()],
                                   stdin=subprocess.DEVNULL, stdout=log, stderr=log,
                                   start_new_session=True)  # Ctrl+C must not cut it off early.
    host.close()
    return process, guest, dns


def record_sound(path):
    """Save the guest's sound as the app would play it, with silence where it arrives late.

    The file is raw 44.1 kHz stereo, 16-bit."""
    rate = 44100 * 4
    host, guest = os.pipe()
    fcntl.fcntl(guest, 1031, 16384)  # F_SETPIPE_SZ, the same delay as in the app

    def run():
        end = 0  # When everything received so far has been played.
        with open(path, "wb", buffering=0) as output:
            while data := os.read(host, 4096):
                late = time.monotonic() - end
                if late > 1:  # A new sound: the app fills its buffer before it starts.
                    end = time.monotonic() + 0.1
                elif late > 0:
                    output.write(bytes(int(late * 44100) * 4))
                    end = time.monotonic()
                output.write(data)
                end += len(data) / rate
                time.sleep(max(0, end - 0.1 - time.monotonic()))

    threading.Thread(target=run, daemon=True).start()
    return guest


def start_gpu(folder, screen=()):
    """Run the guest's virtual GPU on the phone's real one.

    With the shared display and its frame eventfd, it also gives the guest a monitor."""
    path = Path("run/gpu.sock")
    with open("gpu.log", "wb") as log:
        process = subprocess.Popen([f"{folder}/gpu_device", f"{folder}/libvirglrenderer.so", path,
                                    *map(str, screen)], pass_fds=screen,
                                   stdin=subprocess.DEVNULL, stdout=log, stderr=log,
                                   start_new_session=True)
    for _ in range(200):
        if path.exists():
            return process
        if process.poll() is not None:
            break
        time.sleep(0.05)
    process.kill()
    process.wait()
    raise SystemExit(f"The GPU helper did not start; see {Path.cwd() / 'gpu.log'}")


def run():
    separator = sys.argv.index("--")
    limit = int(sys.argv[2])
    options = sys.argv[3:separator]
    persistent = "--persistent" in options
    verify16 = "--verify16" in options
    verified = False
    cpus = [parse_cpus(option[7:]) for option in options if option.startswith("--cpus=")]
    command = sys.argv[separator + 1:]
    framebuffer = server = process = wake = passt = guest_net = gpu = None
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
        for option in options:
            if option.startswith("--sound="):
                sound = record_sound(option[8:])
                inherited.append(sound)
                command.insert(command.index("--"), f"uml_audio_fd={sound}")
                command.append("androidboot.uml_audio=1")
            if option.startswith("--gpu="):
                gpu = start_gpu(option[6:])
            if option.startswith("--passt="):
                passt, guest_net, dns = start_network(option[8:])
                inherited.append(guest_net.fileno())
                command.insert(command.index("--"), f"vec0:transport=fd,fd={guest_net.fileno()},depth=128,gro=0")
                command += ["androidboot.uml_net=1", f"androidboot.redroid_net_ndns={len(dns)}"]
                command += [f"androidboot.redroid_net_dns{i + 1}={ip}" for i, ip in enumerate(dns)]
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   start_new_session=True, pass_fds=inherited)
        worker = threading.Thread(target=shutdown)
        worker.start()

        def watch_network():
            # The guest's network driver spins on a closed socket, so don't run on without passt.
            status = passt.wait()
            if not stop.is_set() and process.poll() is None:
                failure.append(f"network helper exited with status {status}; see {Path.cwd() / 'passt.log'}")
                stop.set()

        def watch_gpu():
            status = gpu.wait()
            # It normally exits when UML does.
            if not stop.wait(1) and process.poll() is None:
                failure.append(f"GPU helper exited with status {status}; see {Path.cwd() / 'gpu.log'}")
                stop.set()

        if gpu:
            threading.Thread(target=watch_gpu, daemon=True).start()
        if passt:
            threading.Thread(target=watch_network, daemon=True).start()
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
                    if not server and (not verify16 or verified):
                        stop.set()
                if verify16 and line.strip() == b"uml-android: Android 16 services passed":
                    verified = True
                    if completed and not server:
                        stop.set()
                if verify16 and line.startswith(b"uml-android: Android 16 check failed:"):
                    stop.set()
                if framebuffer and line.strip() == b"uml-android: shared display failed":
                    raise SystemExit(f"Shared display failed; see {Path.cwd() / 'boot.log'}")
        status = process.wait()
        stop.set()
        worker.join()
        if failure:
            raise SystemExit(f"Guest stopped with an error: {failure[0]}")
        if status:
            raise SystemExit(f"Guest exited with status {status}")
        if not completed:
            raise SystemExit(f"Android did not report boot completion; see {Path.cwd() / 'boot.log'}")
        if verify16 and not verified:
            raise SystemExit("Android 16 service check failed; see build/android-16/boot.log")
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
        if gpu:
            gpu.terminate()
            gpu.wait()
        if passt:
            guest_net.close()
            passt.terminate()
            passt.wait()


if __name__ == "__main__":
    run()
