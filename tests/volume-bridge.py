#!/usr/bin/env python3
"""Play the device behind a mounted volume, for tests/files-volume.sh.

volume-bridge.py fill FILE BLOCKS
    Fill FILE with BLOCKS marked blocks, so its place in the volume's image
    can be found.
volume-bridge.py run IMAGE OUT IN
    Find the blocks of the files that OUT and IN are copies of in IMAGE, then
    copy changes until killed: OUT's from the image to OUT, and IN's from IN
    to the image. OUT and IN are named as the files in the volume are. The
    system that mounted IMAGE isn't told of the changes, just as with storage
    that a device changes.
"""
import os
import sys
import time

BLOCK = 4096  # bytes, the default slot size
SECTOR = 512  # bytes; a volume's files start on a sector, not on a block
PAUSE = 0.002  # s between passes


def marker(name, index):
    return f"JBVOL {name} {index:08d}\n".encode()


def fill(path, blocks):
    name = os.path.basename(path)
    with open(path, "wb") as f:
        for i in range(blocks):
            f.write(marker(name, i).ljust(BLOCK, b"."))
        f.flush()
        os.fsync(f.fileno())


def find_blocks(image, path):
    """Map each block of the file named as path to its offset in image."""
    prefix = marker(os.path.basename(path), 0)[:-9]
    data = os.pread(image, os.fstat(image).st_size, 0)
    found = {}
    for at in range(0, len(data) - BLOCK + 1, SECTOR):
        if data.startswith(prefix, at):
            found[int(data[at + len(prefix):at + len(prefix) + 8])] = at
    if sorted(found) != list(range(os.path.getsize(path) // BLOCK)):
        sys.exit(f"{path}: {len(found)} blocks found in the image")
    return found


def run(image_path, out_path, in_path):
    image = os.open(image_path, os.O_RDWR)
    copies = []
    for path, to_image in (out_path, False), (in_path, True):
        file = os.open(path, os.O_RDWR)
        for index, at in find_blocks(image, path).items():
            there, here = (image, at), (file, index * BLOCK)
            copies.append((here, there) if to_image else (there, here))
    last = [None] * len(copies)
    print("ready", flush=True)
    while True:
        for i, ((from_fd, from_at), (to_fd, to_at)) in enumerate(copies):
            block = os.pread(from_fd, BLOCK, from_at)
            if block != last[i]:
                os.pwrite(to_fd, block, to_at)
                last[i] = block
        time.sleep(PAUSE)


if sys.argv[1] == "fill":
    fill(sys.argv[2], int(sys.argv[3]))
else:
    run(*sys.argv[2:])
