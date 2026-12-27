#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Describes a volume mounted by Linux, in the same format as tests/core_dump.c."""
import hashlib
import os
import stat
import sys

top = os.fsencode(sys.argv[1])
out = sys.stdout.buffer
seen = set()


def line(*parts):
    out.write(b" ".join(p if isinstance(p, bytes) else str(p).encode() for p in parts) + b"\n")


def time(ns):
    return "%d.%09d" % divmod(ns, 10**9)


def walk(path, shown):
    s = os.lstat(path)
    line("N", shown, s.st_ino)
    if s.st_ino not in seen:
        seen.add(s.st_ino)
        data = b""
        if stat.S_ISREG(s.st_mode):
            with open(path, "rb") as f:
                data = hashlib.file_digest(f, "sha1").hexdigest().encode()
        elif stat.S_ISLNK(s.st_mode):
            data = os.readlink(path)
        line("I", s.st_ino, "%o" % s.st_mode, s.st_nlink, s.st_uid, s.st_gid, s.st_size,
             s.st_blocks, time(s.st_mtime_ns), time(s.st_ctime_ns), data)
    if stat.S_ISDIR(s.st_mode):
        for n in os.listdir(path):
            walk(path + b"/" + n, shown + b"/" + n)


v = os.statvfs(top)
line("V", v.f_bsize, v.f_blocks, sys.argv[2] if len(sys.argv) > 2 else "")
walk(top, b".")
