#!/usr/bin/env python3
"""Compare une image mkfs Windows a des images mkfs Linux de meme UUID.

Deux mkfs identiques different toujours par l'heure, des numeros de generation
aleatoires et les CRC qui en dependent. Ces mots de 4 octets sont reperes en
comparant les images Linux entre elles ; tout autre ecart est une erreur.
Usage : compare.py windows.img linux1.img linux2.img [...]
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
