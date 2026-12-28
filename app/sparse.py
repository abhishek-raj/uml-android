"""Pack the non-zero 4 KiB blocks of a disk image: size, then (block, data) records."""
import struct
import sys

with open(sys.argv[1], "rb") as disk, open(sys.argv[2], "wb") as out:
    size = disk.seek(0, 2)
    out.write(struct.pack(">Q", size))
    offset = 0
    while offset < size:
        try:
            offset = disk.seek(offset, 3)  # SEEK_DATA
        except OSError:
            break
        offset -= offset % 4096
        disk.seek(offset)
        block = disk.read(4096)
        if any(block):
            out.write(struct.pack(">I", offset // 4096) + block.ljust(4096, b"\0"))
        offset += 4096
