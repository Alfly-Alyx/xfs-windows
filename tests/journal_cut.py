#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Coupures de courant pendant les ecritures de core/ (tests/journal_write.c).

journal_cut.py ops graine nombre taille-de-bloc >operations
journal_cut.py cut base trace operations dossier graine essais [--nous commande...]

Chaque essai reconstruit le disque tel qu'une coupure l'aurait laisse : tout ce
qui precede le dernier vidage, et une partie au hasard de ce qui le suit. Linux le
monte, donc rejoue le journal. L'arbre doit etre celui d'apres une operation
entiere, pas plus ancienne que le dernier lot termine, et xfs_repair ne doit rien
trouver. --nous : faire rejouer d'abord par core/, coupe lui aussi une fois sur deux.
"""
import hashlib
import os
import random
import struct
import subprocess
import sys


def make_ops(seed, count, bs):
    r = random.Random(seed)
    dirs, files, n = [""], {}, 0

    def path():
        nonlocal n
        n += 1
        d = r.choice(dirs)
        return (d + "/" if d else "") + f"f{n}" + "x" * r.choice((0, 0, 3, 40, 200))

    for i in range(count):
        k = r.random()
        if k < .30 or not files:
            p = path()
            files[p] = 0
            print("create", p)
        elif k < .36 and len(dirs) < 40:
            p = path()
            dirs.append(p)
            print("mkdir", p)
        elif k < .66:
            p = r.choice(list(files))
            start = files[p] + r.choice((0, 0, 0, 1, 7)) * bs
            size = r.choice((1, 100, bs, 3 * bs + 5, 20 * bs, 90 * bs))
            print("write", p, start, size, r.randrange(256))
            files[p] = (start + size + bs - 1) // bs * bs
        elif k < .72:
            p = r.choice(list(files))
            files[p] = r.randrange(files[p] // bs + 1) * bs
            print("truncate", p, files[p])
        elif k < .86:
            p = r.choice(list(files))
            del files[p]
            print("rm", p)
        elif k < .93:
            p = r.choice(list(files))
            q = r.choice(list(files)) if r.random() < .3 else path()
            size = files.pop(p)
            files[q] = size
            print("mv", p, q)
        elif k < .95:
            free = [d for d in dirs[1:] if not any(x.startswith(d + "/") for x in list(files) + dirs)]
            if free:
                d = r.choice(free)
                dirs.remove(d)
                print("rm", d)
        else:
            print("commit")
        if r.random() < .02:       # rafale dans un seul dossier
            d = r.choice(dirs)
            for j in range(r.choice((30, 300))):
                n += 1
                p = (d + "/" if d else "") + f"serie-{n}"
                files[p] = 0
                print("create", p)
    print("commit")


class Model:
    def __init__(self):
        self.t = {}                 # chemin : None (dossier) ou (taille, morceaux)

    def apply(self, line):
        op, *a = line.split()
        t = self.t
        if op == "mkdir":
            t[a[0]] = None
        elif op == "create":
            t[a[0]] = (0, ())
        elif op == "rm":
            del t[a[0]]
        elif op == "mv":
            if a[0] != a[1]:
                t[a[1]] = t.pop(a[0])
        elif op == "write":
            off, size, seed = map(int, a[1:])
            t[a[0]] = (off + size, t[a[0]][1] + ((off, size, seed),))
        elif op == "truncate":
            size = int(a[1])
            t[a[0]] = (size, tuple((o, min(n, size - o), s) for o, n, s in t[a[0]][1] if o < size))

    @staticmethod
    def digest(v, cache={}):
        if v not in cache:
            b = bytearray(v[0])
            for o, n, s in v[1]:
                b[o:o + n] = b"".join(bytes([(s + q) & 255]) * 509 for q in range(o // 509, (o + n) // 509 + 1))[o % 509:o % 509 + n]
            cache[v] = hashlib.sha1(b).digest()
        return cache[v]

    def same(self, tree):
        if tree.keys() != self.t.keys():
            return False
        return all((v is None) == (tree[p] is None) and (v is None or v[0] == tree[p][0]) for p, v in self.t.items()) and \
            all(v is None or self.digest(v) == tree[p][1] for p, v in self.t.items())


def read_tree(top):
    res = {}
    for d, ds, fs in os.walk(top):
        rel = os.path.relpath(d, top)
        rel = "" if rel == "." else rel + "/"
        for x in ds:
            res[rel + x] = None
        for x in fs:
            with open(os.path.join(d, x), "rb") as f:
                b = f.read()
            res[rel + x] = (len(b), hashlib.sha1(b).digest())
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
    bad = replays = 0
    # cumul : avancer une seule fois dans la trace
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
                unit = sector
                for i in range(0, len(data), unit):
                    if r.random() < keep:
                        os.pwrite(f.fileno(), data[i:i + unit], off + i)
        low = max((e[1] for e in trace[:c] if e[0] == b"C"), default=0)
        high = max((e[1] for e in trace[:c] if e[0] in b"CO"), default=0) + 1
        what = f"coupure {c}/{len(trace)}, operations {low} a {high}, {keep:.0%} conserve"
        if ours:
            again = r.random() < .5
            if again:           # deuxieme coupure, pendant le rejeu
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
                what += f", puis {c2}/{len(t2)} du rejeu"
                x = run(*ours, img)
            if x.returncode:
                print("ECHEC", what, "rejeu par core :", x.stdout[-300:])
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
        m, at, found = Model(), low, None
        m.t = dict(model.t)
        while True:
            if m.same(tree):
                found = at
                break
            if at >= min(high, len(ops)):
                break
            m.apply(ops[at])
            at += 1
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
    print(f"{tries} coupures, {bad} echecs" + (f", {replays} rejeux par core" if ours else ""))
    return bad


if __name__ == "__main__":
    if sys.argv[1] == "ops":
        make_ops(int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]))
    else:
        base, trace, ops, work, seed, tries = sys.argv[2:8]
        ours = sys.argv[9:] if len(sys.argv) > 8 else None
        sys.exit(1 if cut(base, trace, ops, work, int(seed), int(tries), ours) else 0)
