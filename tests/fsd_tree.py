#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Describes a volume mounted by Linux as Windows must see it (tests/fsd/test.c)."""
import hashlib
import os
import stat
import sys

top = os.fsencode(sys.argv[1])
out = sys.stdout.buffer
hashes = {}


def wide(name):
    """XFS name (bytes) -> Windows name."""
    dots = name in (b".", b"..")
    res, i = "", 0
    while i < len(name):
        for n in range(1, 5):
            try:
                c = name[i:i + n].decode()
                break
            except UnicodeDecodeError:
                c = ""
        if len(c) != 1 or 0xf000 <= ord(c) <= 0xf0ff:
            res += chr(0xf000 + name[i])
            i += 1
            continue
        if ord(c) < 32 or c in '"*:<>?|\\' or (i == len(name) - 1 and c in ". " and not dots):
            c = chr(0xf000 + ord(c))
        res += c
        i += n
    return res


def target(link):
    return ("\\" if link[:1] == b"/" else "") + "\\".join(wide(p) for p in link.split(b"/") if p)


def follow(path):
    """Target of a link, without leaving the volume; None if it does not exist."""
    done, todo, links = [], path[len(top):].split(b"/"), 0
    while todo:
        p = todo.pop(0)
        if p in (b"", b"."):
            continue
        if p == b"..":
            done = done[:-1]
            continue
        try:
            s = os.lstat(b"/".join([top] + done + [p]))
        except OSError:
            return None
        if stat.S_ISLNK(s.st_mode):
            links += 1
            if links > 40:
                return None
            link = os.readlink(b"/".join([top] + done + [p]))
            if link[:1] == b"/":
                done = []
            todo = link.split(b"/") + todo
            continue
        if todo and any(todo) and not stat.S_ISDIR(s.st_mode):
            return None
        done.append(p)
    return os.lstat(b"/".join([top] + done))


def walk(path, shown):
    for n in os.listdir(path):
        p, w = path + b"/" + n, shown + "\\" + wide(n)
        s = os.lstat(p)
        attr = 0 if s.st_mode & 0o222 else 1
        kind, size, extra = "F", 0, ""
        if stat.S_ISDIR(s.st_mode):
            kind, attr = "D", 0x10
        elif stat.S_ISLNK(s.st_mode):
            to = follow(p)
            kind = "L"
            attr = 0x400 | (0x10 if to and stat.S_ISDIR(to.st_mode) else 0)
            extra = " %s -> %s" % (target(os.readlink(p)), to.st_ino if to else "rien")
        else:
            if stat.S_ISREG(s.st_mode):
                size = s.st_size
                if s.st_ino not in hashes:
                    with open(p, "rb") as f:
                        hashes[s.st_ino] = hashlib.file_digest(f, "sha1").hexdigest()
                extra = " " + hashes[s.st_ino]
            else:
                attr |= 4
                extra = " " + hashlib.sha1().hexdigest()
        if kind != "L":
            try:                # hidden and system, as Samba stores them
                attr |= int(os.getxattr(p, "user.DOSATTRIB"), 16) & 6
            except OSError:
                pass
        out.write(("%s %s %d %x %d %d %d%s\n" % (
            kind, w, s.st_ino, attr or 0x80, size,
            s.st_mtime_ns // 100 + 116444736000000000, 1 if kind == "D" else s.st_nlink, extra)).encode())
        if kind == "D":
            walk(p, w)


v = os.statvfs(top)
out.write(("V %s %d %d\n" % (sys.argv[2] if len(sys.argv) > 2 else "", v.f_blocks, v.f_bsize)).encode())
walk(top, "")
