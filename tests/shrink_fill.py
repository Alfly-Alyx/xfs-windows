#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""shrink_fill.py fill folder megabytes [seed]: files of all kinds, made by Linux.
shrink_fill.py list folder: everything that can be read there, to be compared."""
import hashlib
import os
import random
import stat
import subprocess
import sys


def fill(top, megabytes, seed):
    r = random.Random(seed)
    dirs = [top]
    for i in range(60):
        d = os.path.join(r.choice(dirs[-20:]), f"dossier{i}" + "x" * r.choice((0, 0, 30, 200)))
        os.mkdir(d)
        dirs.append(d)
    left, files = megabytes << 20, []
    while left > 0:
        p = os.path.join(r.choice(dirs), f"f{len(files)}")
        n = min(left, r.choice((10, 3000, 70000, 1 << 20, 9 << 20)) + r.randrange(5000))
        with open(p, "wb") as f:
            f.write(r.randbytes(n))
        left -= max(n, 4096)
        files.append(p)
    # a very fragmented file, and one with holes and reserved blocks
    a, b = os.path.join(dirs[7], "morceaux"), os.path.join(dirs[8], "autre")
    with open(a, "wb", 0) as f, open(b, "wb", 0) as g:
        for i in range(3000):
            for h in (f, g):
                os.pwrite(h.fileno(), r.randbytes(4096), i * 8192)
            if i % 50 == 0:
                os.fsync(f.fileno())
                os.fsync(g.fileno())
    os.unlink(b)
    p = os.path.join(dirs[9], "trous")
    with open(p, "wb") as f:
        os.posix_fallocate(f.fileno(), 0, 6 << 20)
        os.pwrite(f.fileno(), b"milieu" * 1000, 3 << 20)
    # large directories: blocks, leaves, nodes
    for n in (300, 9000):
        d = os.path.join(r.choice(dirs), f"grand{n}")
        os.mkdir(d)
        for i in range(n):
            open(os.path.join(d, f"nom-assez-long-pour-remplir-{i}"), "wb").close()
        for i in range(0, n, 7):
            os.unlink(os.path.join(d, f"nom-assez-long-pour-remplir-{i}"))
        for i in range(12):
            os.mkdir(os.path.join(d, f"sous{i}"))
    for i in range(80):
        os.link(r.choice(files), os.path.join(r.choice(dirs), f"lien{i}"))
    p = r.choice(files)
    for i in range(200):
        os.link(p, os.path.join(r.choice(dirs), f"encore{i}"))
    for i in range(40):
        os.symlink("../" * r.randrange(1, 5) + "cible" * r.choice((1, 20, 200)), os.path.join(r.choice(dirs), f"sym{i}"))
    for i in range(60):
        p = r.choice(files + dirs)
        for j in range(r.choice((1, 3, 40))):
            os.setxattr(p, f"user.a{j}", r.randbytes(r.choice((5, 300, 3000, 20000))))
    os.mkfifo(os.path.join(dirs[3], "tube"))
    for i in range(40):
        p = r.choice(files)
        q = os.path.join(r.choice(dirs), f"copie{i}")
        if subprocess.run(["cp", "--reflink=always", p, q], stderr=subprocess.DEVNULL).returncode:
            break
        if i % 3 == 0 and os.path.getsize(q) > 20000:
            with open(q, "r+b") as f:
                f.seek(8192)
                f.write(b"change" * 1000)


def listing(top):
    inos = {}
    for d, ds, fs in os.walk(top):
        ds.sort()
        for x in [""] + sorted(ds + fs):
            p = os.path.join(d, x) if x else d
            st = os.lstat(p)
            rel = os.path.relpath(p, top)
            out = [rel, oct(st.st_mode), st.st_uid, st.st_gid, st.st_nlink, st.st_mtime_ns, inos.setdefault(st.st_ino, rel)]
            if stat.S_ISREG(st.st_mode):
                with open(p, "rb") as f:
                    out += [st.st_size, hashlib.sha1(f.read()).hexdigest()]
            elif stat.S_ISLNK(st.st_mode):
                out.append(os.readlink(p))
            for a in sorted(os.listxattr(p, follow_symlinks=False)):
                out.append((a, hashlib.sha1(os.getxattr(p, a, follow_symlinks=False)).hexdigest()))
            print(*out)


if sys.argv[1] == "fill":
    fill(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]) if len(sys.argv) > 4 else 1)
else:
    listing(sys.argv[2])
