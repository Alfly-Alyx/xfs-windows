#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Charge aleatoire sur un volume XFS monte, jusqu'a l'arret brutal.

journal_workload.py REPERTOIRE GRAINE : cree, ecrit, tronque, renomme, relie,
clone et supprime des fichiers jusqu'a la premiere erreur d'entree-sortie.
"""
import errno
import fcntl
import os
import random
import sys

FICLONERANGE = 0x4020940D


def clone(src, dst, off, length, dst_off):
    import struct
    s = os.open(src, os.O_RDONLY)
    d = os.open(dst, os.O_WRONLY | os.O_CREAT)
    try:
        fcntl.ioctl(d, FICLONERANGE, struct.pack("qQQQ", s, off, length, dst_off))
    finally:
        os.close(s)
        os.close(d)


def main():
    top, seed = sys.argv[1], int(sys.argv[2])
    r = random.Random(seed)
    top = os.path.join(top, "w%d" % seed)
    os.mkdir(top)
    dirs, files, held = [top], [], []
    n = 0
    while True:
        op = r.random()
        n += 1
        try:
            if op < 0.30 or not files:
                p = os.path.join(r.choice(dirs), "f%d" % n + "x" * r.choice([0, 9, 120]))
                with open(p, "wb") as f:
                    f.write(os.urandom(64) * r.choice([0, 1, 60, 300, 5000]))
                files.append(p)
            elif op < 0.42:        # ecritures dispersees : nombreux extents
                fd = os.open(r.choice(files), os.O_RDWR)
                for _ in range(r.choice([1, 5, 60])):
                    os.pwrite(fd, b"D" * 4096, r.randrange(2000) * 8192)
                if r.random() < 0.3:
                    os.fsync(fd)
                os.close(fd)
            elif op < 0.50:
                os.truncate(r.choice(files), r.randrange(1 << 20))
            elif op < 0.62:
                os.unlink(files.pop(r.randrange(len(files))))
            elif op < 0.69:        # supprime mais encore ouvert
                p = files.pop(r.randrange(len(files)))
                held.append(os.open(p, os.O_RDWR))
                os.unlink(p)
                if len(held) > 40:
                    os.close(held.pop(r.randrange(len(held))))
            elif op < 0.76:
                i = r.randrange(len(files))
                p = os.path.join(r.choice(dirs), "r%d" % n)
                os.rename(files[i], p)
                files[i] = p
            elif op < 0.80:
                p = os.path.join(r.choice(dirs), "d%d" % n)
                os.mkdir(p)
                dirs.append(p)
            elif op < 0.85:
                p = os.path.join(r.choice(dirs), "l%d" % n)
                os.symlink("c" * r.choice([10, 400, 1000]), p)
                if r.random() < 0.6:
                    os.unlink(p)
            elif op < 0.89:
                p = os.path.join(r.choice(dirs), "h%d" % n)
                os.link(r.choice(files), p)
                files.append(p)
            elif op < 0.95:
                p = r.choice(files)
                for i in range(r.choice([1, 4, 30])):
                    os.setxattr(p, "user.a%d" % i, b"v" * r.choice([5, 200, 3000]))
                if r.random() < 0.3:
                    os.removexattr(p, "user.a0")
            elif op < 0.998:
                p = os.path.join(r.choice(dirs), "c%d" % n)
                src = r.choice(files)
                size = os.stat(src).st_size & ~65535
                if size:
                    clone(src, p, 0, size, 0)
                    files.append(p)
            else:
                os.sync()
        except OSError as e:
            if e.errno in (errno.EIO, errno.EUCLEAN):
                break
            if e.errno in (errno.ENOSPC, errno.EMLINK, errno.EOPNOTSUPP):
                for _ in range(min(len(files), 20)):
                    try:
                        os.unlink(files.pop(r.randrange(len(files))))
                    except OSError:
                        break
                continue
            if e.errno == errno.EINVAL:
                continue
            raise


main()
