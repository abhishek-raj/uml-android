"""Shared RGBA mailbox. The UML kernel maps the same anonymous file."""
import ctypes
import mmap
import os
import threading


HEADER = 4096
SIZE = HEADER + 480 * 800 * 4
IDLE, REQUESTED, READY = range(3)


def create_fd():
    if hasattr(os, "memfd_create"):
        return os.memfd_create("uml-display")
    # Termux Python doesn't always expose Bionic's memfd_create.
    libc = ctypes.CDLL(None, use_errno=True)
    fd = libc.memfd_create(b"uml-display", 1)  # MFD_CLOEXEC
    if fd < 0:
        err = ctypes.get_errno()
        raise OSError(err, os.strerror(err))
    return fd


class Framebuffer:
    def __init__(self):
        self.lock = threading.Lock()
        self.fd = create_fd()
        try:
            os.ftruncate(self.fd, SIZE)
            self.memory = mmap.mmap(self.fd, SIZE, flags=mmap.MAP_SHARED)
        except Exception:
            os.close(self.fd)
            raise
        self.image = None
        self.version = 0

    def frame(self, previous):
        with self.lock:
            if self.memory is None:
                return None, None
            fresh = self.memory[0] == READY
            if fresh:
                # Cache an immutable snapshot before letting the producer reuse the slot.
                self.image = self.memory[HEADER:]
                self.version += 1
                self.memory[0] = IDLE
            tag = f'"shm-{self.version}"'
            if self.image is not None and tag != previous:
                if previous is None and not fresh and self.memory[0] == IDLE:
                    self.memory[0] = REQUESTED
                return tag, self.image
            if self.memory[0] == IDLE:
                self.memory[0] = REQUESTED
            return tag, None

    def close(self):
        with self.lock:
            self.memory.close()
            self.memory = None
            os.close(self.fd)
