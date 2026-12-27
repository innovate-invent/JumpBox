#!/usr/bin/env python3
"""Join two pseudo-terminals like a serial line, optionally a noisy one.

Usage: serial-line.py LINK_A LINK_B [LOSS [CORRUPT [SEED [RATE]]]]

Opens two pseudo-terminal pairs, links LINK_A and LINK_B to their terminal
ends, and copies bytes between them until killed. Each byte is dropped with
probability LOSS and, if kept, replaced by a random byte with probability
CORRUPT. RATE is the most bytes/s it carries each way.
"""
import os
import random
import select
import sys
import time
import tty


def main():
    a, b = sys.argv[1], sys.argv[2]
    loss = float(sys.argv[3]) if len(sys.argv) > 3 else 0.0
    corrupt = float(sys.argv[4]) if len(sys.argv) > 4 else 0.0
    rng = random.Random(int(sys.argv[5]) if len(sys.argv) > 5 else 1)
    rate = int(sys.argv[6]) if len(sys.argv) > 6 else 0
    tick = 0.01  # s between copies at a limited rate
    ends = {}
    for link in (a, b):
        master, slave = os.openpty()
        tty.setraw(master)
        tty.setraw(slave)
        name = os.ttyname(slave)
        # Keep the terminal end open, so the line stays up between users.
        ends[master] = slave
        if os.path.lexists(link):
            os.unlink(link)
        os.symlink(name, link)
    masters = list(ends)
    other = {masters[0]: masters[1], masters[1]: masters[0]}
    while True:
        ready, _, _ = select.select(masters, [], [])
        for m in ready:
            try:
                data = os.read(m, int(rate * tick) or 4096)
            except OSError:
                continue
            out = bytearray()
            for byte in data:
                if rng.random() < loss:
                    continue
                out.append(rng.randrange(256) if rng.random() < corrupt else byte)
            if out:
                os.write(other[m], bytes(out))
        if rate:
            time.sleep(tick)


main()
