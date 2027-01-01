#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Power cuts during the writes of core/ (tests/journal_write.c).

journal_cut.py ops seed count block-size >operations
journal_cut.py cut base trace operations directory seed tries [--nous command...]

Each try rebuilds the disk as a power cut would have left it: everything before
the last flush, and a random part of what follows it. Linux mounts it, and thus
replays the journal. The tree must be the one after a whole operation, not older
than the last finished batch, and xfs_repair must find nothing. --nous: replay
first with core/, itself cut every other time.
"""
import hashlib
import json
import os
import random
import stat
import struct
import subprocess
import sys


def make_ops(seed, count, bs):
    """The model follows each operation: they are thus always allowed."""
    r = random.Random(seed)
    m, n = Model(), 0

    def path():
        nonlocal n
        n += 1
        d = r.choice([""] + [p for p, v in m.t.items() if v == DIR])
        return (d + "/" if d else "") + f"f{n}" + "x" * r.choice((0, 0, 3, 40, 200))

    def out(*a):
        line = " ".join(map(str, a))
        print(line)
        m.apply(line)

    for i in range(count):
        k = r.random()
        files = [p for p, v in m.t.items() if isinstance(v, int)]
        names = [p for p, v in m.t.items() if v != DIR]
        dirs = [p for p, v in m.t.items() if v == DIR]
        if k < .24 or len(files) < 3:
            out("create", path())
        elif k < .30 and len(dirs) < 40:
            out("mkdir", path())
        elif k < .56:
            p = r.choice(files)
            size = (m.f[m.t[p]][0] + bs - 1) // bs * bs
            out("write", p, size + r.choice((0, 0, 0, 1, 7)) * bs,
                r.choice((1, 100, bs, 3 * bs + 5, 20 * bs, 90 * bs)), r.randrange(256))
        elif k < .62:
            p = r.choice(files)
            out("truncate", p, r.randrange(m.f[m.t[p]][0] // bs + 1) * bs)
        elif k < .74:
            out("rm", r.choice(names))
        elif k < .81:
            p, q = r.choice(names), r.choice(names) if r.random() < .3 else path()
            if m.t[p] != m.t[q] if q in m.t else True:
                out("mv", p, q)
        elif k < .84 and dirs:
            p, q = r.choice(dirs), path()
            if not q.startswith(p + "/"):
                out("mv", p, q)
        elif k < .87:
            out("link", r.choice(files), path())
        elif k < .90:
            out("symlink", r.choice(("a", "../b/c", "/d" * 60, "e/" * r.randrange(100, 500))), path())
        elif k < .92:
            out("chmod", r.choice(files), oct(r.randrange(0o1000))[2:])
        elif k < .94:
            out("xattr", r.choice(files + dirs or files), "v" * r.choice((1, 60, 400, 3000)))
        elif k < .96:
            free = [d for d in dirs if not any(x.startswith(d + "/") for x in m.t)]
            if free:
                out("rm", r.choice(free))
        else:
            out("commit")
        if r.random() < .02:       # burst in a single directory
            d = r.choice([""] + dirs)
            for j in range(r.choice((30, 300))):
                n += 1
                out("create", (d + "/" if d and m.t.get(d) == DIR else "") + f"serie-{n}")
    print("commit")


DIR = "dossier"


class Model:
    def __init__(self, other=None):
        self.t = dict(other.t) if other else {}     # path: DIR, ("lien", target) or number
        self.f = dict(other.f) if other else {}     # number: (size, pieces, rights, attribute)
        self.x = dict(other.x) if other else {}     # directory: attribute
        self.n = other.n if other else 0

    def drop(self, p):
        v = self.t.pop(p)
        self.x.pop(p, None)
        if isinstance(v, int) and v not in self.t.values():
            del self.f[v]

    def apply(self, line):
        op, *a = line.split()
        t = self.t
        if op == "mkdir":
            t[a[0]] = DIR
        elif op == "create":
            self.n += 1
            t[a[0]] = self.n
            self.f[self.n] = (0, (), 0o644, "")
        elif op == "symlink":
            t[a[1]] = ("lien", a[0])
        elif op == "link":
            t[a[1]] = t[a[0]]
        elif op == "rm":
            self.drop(a[0])
        elif op == "mv":
            if a[1] in t:
                self.drop(a[1])
            for d in (t, self.x):
                for p in [p for p in d if p == a[0] or p.startswith(a[0] + "/")]:
                    d[a[1] + p[len(a[0]):]] = d.pop(p)
        elif op == "xattr" and t[a[0]] == DIR:
            self.x[a[0]] = a[1]
        elif op not in ("commit", "resize"):
            size, parts, mode, attr = self.f[t[a[0]]]
            if op == "write":
                off, n, seed = map(int, a[1:])
                size, parts = off + n, parts + ((off, n, seed),)
            elif op == "truncate":
                size = int(a[1])
                parts = tuple((o, min(n, size - o), s) for o, n, s in parts if o < size)
            elif op == "chmod":
                mode = int(a[1], 8)
            elif op == "xattr":
                attr = a[1]
            self.f[t[a[0]]] = (size, parts, mode, attr)

    @staticmethod
    def digest(v, cache={}):
        if v not in cache:
            b = bytearray(v[0])
            for o, n, s in v[1]:
                b[o:o + n] = b"".join(bytes([(s + q) & 255]) * 509 for q in range(o // 509, (o + n) // 509 + 1))[o % 509:o % 509 + n]
            cache[v] = hashlib.sha1(b).digest()
        return cache[v]

    def same(self, tree):
        """tree: read_tree(); the files have their inode number there."""
        if tree.keys() != self.t.keys():
            return False
        inos = {}
        links = {}
        for p, v in self.t.items():
            links[v] = links.get(v, 0) + 1
        for p, v in self.t.items():
            w = tree[p]
            if v == DIR:
                if w != (DIR, self.x.get(p, "")):
                    return False
            elif not isinstance(v, int):
                if w != v:
                    return False
            else:
                f = self.f[v]
                if len(w) != 6 or w[1:3] != (links[v], f[0]) or w[4:] != f[2:] or inos.setdefault(v, w[0]) != w[0]:
                    return False
        return all(self.digest(self.f[v][:2]) == tree[p][3] for p, v in self.t.items() if isinstance(v, int))


def read_tree(top):
    res = {}

    def attr(p):
        try:
            return os.getxattr(p, "user.essai", follow_symlinks=False).decode()
        except OSError:
            return ""

    for d, ds, fs in os.walk(top):
        rel = os.path.relpath(d, top)
        rel = "" if rel == "." else rel + "/"
        for x in ds + fs:
            p = os.path.join(d, x)
            st = os.lstat(p)
            if stat.S_ISLNK(st.st_mode):
                res[rel + x] = ("lien", os.readlink(p))
            elif stat.S_ISDIR(st.st_mode):
                res[rel + x] = (DIR, attr(p))
            else:
                with open(p, "rb") as f:
                    b = f.read()
                res[rel + x] = (st.st_ino, st.st_nlink, len(b), hashlib.sha1(b).digest(), st.st_mode & 0o7777, attr(p))
    return res


def read_trace(path):
    out = []
    with open(path, "rb") as f:
        while h := f.read(13):
            kind, off, n = struct.unpack("<cQI", h)
            out.append((kind, off, f.read(n)))
    return out


def run(*cmd):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")


def geometry(img, group):
    return run("xfs_db", "-r", "-c", f"sb {group}", "-c", "p dblocks agcount logstart", img).stdout


def cut(base, trace, opsfile, work, seed, tries, ours):
    r = random.Random(seed)
    trace = read_trace(trace)
    ops = open(opsfile).read().splitlines()
    log = run("xfs_db", "-r", "-c", "sb 0", "-c", "p sectsize", base).stdout
    sb = {k: int(v) for k, v in (x.split(" = ") for x in log.splitlines())}
    sector = sb["sectsize"]
    img, mnt = work + "/coupe.img", work + "/mnt"
    os.makedirs(mnt, exist_ok=True)
    places = [i for i, e in enumerate(trace) if e[0] in b"WF"]
    if os.environ.get("CIBLE"):         # only during the operations of this kind
        lines = {n + 1 for n, x in enumerate(ops) if x.split()[0] == os.environ["CIBLE"]}
        marks = {e[1]: i for i, e in enumerate(trace) if e[0] in b"CO"}
        places = [i for i in places if any(marks[n - 1] < i <= marks[n] + 40 for n in lines)]
        print(len(places), "places")
    bad = replays = late = 0
    # cumulative: go through the trace only once
    cuts = sorted(r.choice(places) + 1 for _ in range(tries))
    subprocess.check_call(["cp", "--sparse=always", base, work + "/cumul.img"])
    cumul, done = open(work + "/cumul.img", "r+b", 0), 0
    model, applied = Model(), 0
    for c in cuts:
        last = max((i for i in range(c) if trace[i][0] == b"F"), default=-1) + 1
        for k, off, data in trace[done:last]:
            if k == b"W":
                os.pwrite(cumul.fileno(), data, off)
        done = max(done, last)
        subprocess.check_call(["cp", "--sparse=always", work + "/cumul.img", img])
        keep = r.choice((0, .5, .9, 1))
        with open(img, "r+b", 0) as f:
            for k, off, data in trace[last:c]:
                if k != b"W":
                    continue
                unit = int(os.environ.get("DECHIRE", sector))
                for i in range(0, len(data), unit):
                    if r.random() < keep:
                        os.pwrite(f.fileno(), data[i:i + unit], off + i)
        low = max((e[1] for e in trace[:c] if e[0] == b"C"), default=0)
        high = max((e[1] for e in trace[:c] if e[0] in b"CO"), default=0) + 1
        what = f"coupure {c}/{len(trace)}, operations {low} a {high}, {keep:.0%} conserve"
        if ours:
            again = r.random() < .5
            if again:           # second cut, during the replay
                run("cp", "--sparse=always", img, work + "/rejeu.img")
            x = run(*ours, img, "/dev/null", work + "/rejeu.trace")
            if not x.returncode and again and "rejoue" in x.stdout:
                t2 = read_trace(work + "/rejeu.trace")
                c2 = r.randrange(len(t2) + 1)
                f2 = max((i for i in range(c2) if t2[i][0] == b"F"), default=-1) + 1
                with open(work + "/rejeu.img", "r+b", 0) as f:
                    for i, (k, off, data) in enumerate(t2[:c2]):
                        for at in range(0, len(data), sector) if k == b"W" else ():
                            if i < f2 or r.random() < keep:
                                os.pwrite(f.fileno(), data[at:at + sector], off + at)
                os.replace(work + "/rejeu.img", img)
                run("cp", "--sparse=always", img, work + "/second.img")
                what += f", puis {c2}/{len(t2)} du rejeu"
                x = run(*ours, img)
            if x.returncode:
                print("ECHEC", what, f"rejeu par core, retour {x.returncode:#x} :", x.stdout[-300:])
                if again and os.path.exists(work + "/second.img"):
                    os.rename(work + "/second.img", f"{work}/echec{c}.img")
                    print("   le meme disque, de nouveau :", run("cp", "--sparse=always", f"{work}/echec{c}.img", img).returncode,
                          f"retour {run(*ours, img).returncode:#x}")
                bad += 1
                continue
            replays += "rejoue" in x.stdout
        x = run("mount", "-o", "loop,nouuid", img, mnt)
        if x.returncode:
            print("ECHEC", what, "montage :", x.stdout, run("sh", "-c", "dmesg | tail -15").stdout)
            bad += 1
            continue
        tree = read_tree(mnt)
        run("umount", mnt)
        while applied < low:
            model.apply(ops[applied])
            applied += 1
        m, at, found = Model(model), low, None
        while True:
            if m.same(tree):
                found = at
                break
            if at >= min(high, len(ops)):
                break
            m.apply(ops[at])
            at += 1
        x = run("xfs_repair", "-n", img)
        if x.returncode and not ours and "NOUS" in os.environ and geometry(img, 0) != geometry(img, 1):
            # copies of the superblock not written yet, as with xfs_growfs; core/ does it when it mounts
            run(*json.loads(os.environ["NOUS"]), img)
            late += 1
            x = run("xfs_repair", "-n", img)
        if found is None or x.returncode:
            bad += 1
            os.rename(img, f"{work}/echec{c}.img")
            print("ECHEC", what, "arbre", found, "xfs_repair", x.returncode)
            if found is None:
                a, b = set(tree), set(model.t)
                print("   en trop", list(a - b)[:3], "absents", list(b - a)[:3])
            if x.returncode:
                print("   " + "\n   ".join([l for l in x.stdout.splitlines() if "Phase" not in l and " - " not in l][:8]))
            if bad > 5:
                break
    print(f"{tries} coupures, {bad} echecs" + (f", {replays} rejeux par core" if ours else "") +
          (f", {late} avec des copies en retard" if late else ""))
    return bad


if __name__ == "__main__":
    if sys.argv[1] == "ops":
        make_ops(int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]))
    else:
        base, trace, ops, work, seed, tries = sys.argv[2:8]
        ours = sys.argv[9:] if len(sys.argv) > 8 else None
        sys.exit(1 if cut(base, trace, ops, work, int(seed), int(tries), ours) else 0)
