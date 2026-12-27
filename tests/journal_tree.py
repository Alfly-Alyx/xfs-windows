#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Describes everything a mounted volume contains, to compare two replays."""
import hashlib
import os
import stat
import sys

top = sys.argv[1]
names, inodes = [], {}
for base, dirs, files in os.walk(top):
    for n in dirs + files + ["."]:
        p = os.path.join(base, n)
        s = os.lstat(p)
        names.append((os.path.relpath(p, top), s.st_ino))
        if s.st_ino in inodes:
            continue
        data = b""
        if stat.S_ISREG(s.st_mode):
            with open(p, "rb") as f:
                data = hashlib.file_digest(f, "sha1").digest()
        elif stat.S_ISLNK(s.st_mode):
            data = os.readlink(p).encode()
        xattrs = [(x, hashlib.sha1(os.getxattr(p, x, follow_symlinks=False)).hexdigest())
                  for x in sorted(os.listxattr(p, follow_symlinks=False))]
        inodes[s.st_ino] = (oct(s.st_mode), s.st_nlink, s.st_uid, s.st_gid, s.st_size,
                            s.st_blocks, s.st_mtime_ns, s.st_ctime_ns, data.hex(), xattrs)
for n in sorted(names):
    print(n)
for i in sorted(inodes.items()):
    print(i)
v = os.statvfs(top)
print("#", len(names), "noms,", len(inodes), "inodes", file=sys.stderr)
print("libre", v.f_bfree, "inodes utilises", v.f_files - v.f_ffree)
