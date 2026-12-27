#!/usr/bin/env python3
"""Compares a Windows mkfs image with Linux mkfs images of the same UUID.

Two identical mkfs always differ by the time, random generation numbers and the
CRCs that depend on them. These 4-byte words are found by comparing the Linux
images with each other; any other difference is an error.
Usage: compare.py windows.img linux1.img linux2.img [...]
"""
import os
import sys

STEP = 1 << 20


def chunks_of(fd, size):
    pos = 0
    while pos < size:
        try:
            start = os.lseek(fd, pos, os.SEEK_DATA)
        except OSError:
            return
        pos = os.lseek(fd, start, os.SEEK_HOLE)
        yield from range(start // STEP, (pos + STEP - 1) // STEP)


def main():
    fds = [os.open(p, os.O_RDONLY) for p in sys.argv[1:]]
    sizes = {os.fstat(fd).st_size for fd in fds}
    if len(sizes) != 1:
        sys.exit(f"tailles differentes : {sizes}")
    size = sizes.pop()
    chunks = set()
    for fd in fds:
        chunks.update(chunks_of(fd, size))
    volatile, bad = 0, []
    for c in sorted(chunks):
        win, ref, *others = [os.pread(fd, STEP, c * STEP) for fd in fds]
        if win == ref and all(o == ref for o in others):
            continue
        for i in range(0, len(ref), 4):
            if any(o[i:i + 4] != ref[i:i + 4] for o in others):
                volatile += 1
            elif win[i:i + 4] != ref[i:i + 4]:
                bad.append(c * STEP + i)
    print(f"{len(chunks)} Mio compares, {volatile} mots variables, {len(bad)} ecarts")
    for off in bad[:10]:
        print(f"  ecart a l'octet {off:#x}")
    sys.exit(bool(bad))


main()
