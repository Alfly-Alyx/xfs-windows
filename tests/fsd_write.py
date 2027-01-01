#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Ecritures par xfsfsd.sys (tests/fsd/write.c), verifiees par Linux.

fsd_write.py ops graine nombre secteur >operations
fsd_write.py pieces graine nombre secteur bloc >operations : fichiers tres morceles,
    raccourcis puis supprimes pendant que d'autres prennent leurs blocs
fsd_write.py full graine nombre secteur bloc >operations : jusqu'au dernier bloc libre
fsd_write.py promised octets noms >operations : ecritures acceptees par le cache, puis des
    noms qui veulent toute la place, avant que le cache n'ecrive
fsd_write.py holes morceaux bloc noms >operations : pareil, dans un fichier creux puis dans un
    fichier deja tres morcele
fsd_write.py rounds graine bloc octets >operations : volume rempli puis vide plusieurs fois
fsd_write.py cloned octets >operations : fichier copie par reflink, puis modifie sans place
fsd_write.py prepare operations dossier : fichiers deja la, dont des copies par
    reflink (lignes « have ») ; laisse peu de place si PLEIN=octets, et en
    plus EMIETTE=n blocs libres isoles
fsd_write.py check image operations journal-de-fsd_test
fsd_write.py cut base trace operations journal-de-fsd_test dossier graine essais

check : l'arbre lu par Linux est celui du modele, xfs_repair ne trouve rien.
cut : le disque tel qu'une coupure l'aurait laisse. Ce qui a ete enregistre
(« commit ») et que rien n'a touche depuis doit etre la, intact.
"""
import ctypes
import hashlib
import os
import random
import stat
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from journal_cut import geometry, read_trace, run  # noqa: E402

DIR = "dossier"
PATTERN = b"".join(bytes([i]) * 509 for i in range(256))


def pattern(off, n, seed):
    start = (seed * 509 + off) % len(PATTERN)
    return (PATTERN * ((start + n) // len(PATTERN) + 1))[start:start + n]


class Model:
    def __init__(self, failed={}):
        self.failed = failed        # line: size of the file afterwards, or -1
        self.t = {}         # path: DIR, ("lien", target for Linux, kind) or number
        self.f = {}         # number: [content, attributes, date, content unknown]
        self.n = 0
        self.line = 0
        self.label = None

    def drop(self, p):
        v = self.t.pop(p)
        if isinstance(v, int) and v not in self.t.values():
            del self.f[v]

    def new(self, p):
        self.n += 1
        self.t[p] = self.n
        self.f[self.n] = [bytearray(), 0, None, False]

    def write(self, p, off, n, seed):
        f = self.f[self.t[p]]
        if n and len(f[0]) < off + n:
            f[0].extend(bytes(off + n - len(f[0])))
        f[0][off:off + n] = pattern(off, n, seed)
        f[2] = None

    def found(self, p):
        """After a refused change of case, the file answers to both names."""
        return p if p in self.t or not self.failed else next((q for q in self.t if q.lower() == p.lower()), p)

    def apply(self, line):
        """Returns the paths involved."""
        self.line += 1
        op, *a = line.split()
        t = self.t
        if a and op != "symlink":
            a[0] = self.found(a[0])
        if self.line in self.failed:        # disk full
            size = self.failed[self.line]
            if size >= 0 and op in ("write", "append", "truncate", "replace") and not isinstance(t.get(a[0]), tuple):
                if a[0] not in t:
                    self.new(a[0])
                f = self.f[t[a[0]]]
                f[0], f[2], f[3] = bytearray(size), None, True
            return a[:2]
        if op == "mkdir":
            t[a[0]] = DIR
        elif op == "create":
            self.new(a[0])
        elif op == "have":
            self.new(a[0])
            self.write(a[0], 0, int(a[1]), int(a[2]))
        elif op == "write":
            if a[0] not in t:
                self.new(a[0])
            self.write(a[0], int(a[1]), int(a[2]), int(a[3]))
        elif op == "append":            # at the end, whatever the expected position
            f = self.f[t[a[0]]]
            f[0].extend(pattern(int(a[1]), int(a[2]), int(a[3])))
            f[2] = None
        elif op == "truncate":
            f = self.f[t[a[0]]]
            size = int(a[1])
            if size != len(f[0]):
                f[2] = None
            del f[0][size:]
            f[0].extend(bytes(size - len(f[0])))
        elif op == "replace":
            if a[0] not in t:
                self.new(a[0])
            f = self.f[t[a[0]]]
            f[:] = bytearray(), 0, None, False
            self.write(a[0], 0, int(a[1]), int(a[2]))
        elif op == "rm":
            self.drop(a[0])
        elif op == "mv":
            old = self.found(a[1])          # the file there, perhaps in another case
            if old in t and a[0] != old:
                self.drop(old)
            for p in [p for p in t if p == a[0] or p.startswith(a[0] + "/")]:
                t[a[1] + p[len(a[0]):]] = t.pop(p)
            return [a[0], a[1]]
        elif op == "link":
            t[a[1]] = t[a[0]]
            return a[:2]
        elif op == "symlink":
            target = a[0]
            if target.lower().startswith("x:"):
                target = target[2:]
            t[a[1]] = ("lien", target, a[2])
            return [a[1]]
        elif op == "unlink":
            kind = t[a[0]][2]
            self.t[a[0]] = DIR
            if kind == "f":
                self.new(a[0])
        elif op == "attr":
            f = self.f[t[a[0]]]
            f[1], f[2] = int(a[1], 16), self.line
        elif op == "label":
            self.label = a[0]
            return []
        elif op in ("hash", "sync", "commit", "remount", "lock", "move", "trim", "size", "ready", "cut", "give-up", "part", "settle", "quiet", "stranger"):
            return []
        return a[:1]


def make_ops(seed, count, sector):
    r = random.Random(seed)
    m, n = Model(), 0

    def out(*a):
        line = " ".join(map(str, a))
        print(line)
        m.apply(line)

    def path():
        nonlocal n
        n += 1
        d = r.choice([""] + [p for p, v in m.t.items() if v == DIR])
        if d.count("/") > 6:
            d = ""
        return (d + "/" if d else "") + r.choice(("f", "Fichier-", "z.")) + str(n) + "x" * r.choice((0, 0, 3, 40, 200))

    def ro(p):
        return m.f[m.t[p]][1] & 1

    def under(q, p):
        return q == p or q.startswith(p + "/")

    if seed % 2:
        for i in range(6):          # original, then copies
            size, s = r.choice((3000, 70000, 4000000)), r.randrange(256)
            out("have", f"ref{i}", size, s, "-")
            for j in range(r.randrange(4)):
                out("have", f"ref{i}-{j}", size, s, f"ref{i}")
    for i in range(count):
        k = r.random()
        files = [p for p, v in m.t.items() if isinstance(v, int)]
        rw = [p for p in files if not ro(p)]
        links = [p for p, v in m.t.items() if isinstance(v, tuple)]
        dirs = [p for p, v in m.t.items() if v == DIR]
        if k < .10 or len(rw) < 3:
            out("create", path())
        elif k < .15 and len(dirs) < 40:
            out("mkdir", path())
        elif k < .45:
            p = r.choice(rw + [path()])
            size = len(m.f[m.t[p]][0]) if p in m.t else 0
            mode = r.choice("ccccddt")
            off = r.choice((0, size, size, r.randrange(size + 1), size + r.randrange(200000)))
            length = r.choice((1, 100, 511, 4096, 5000, 65536, 70001, 300000, 1500000 if size < 3000000 else 9))
            if mode == "d":
                off, length = off // sector * sector, (length + sector - 1) // sector * sector
            out("write", p, off, length, r.randrange(256), mode)
        elif k < .49:
            p = r.choice(rw)
            out("append", p, len(m.f[m.t[p]][0]), r.choice((1, 80, 3000, 100000)), r.randrange(256))
        elif k < .56:
            p = r.choice(rw)
            size = len(m.f[m.t[p]][0])
            new = r.choice((0, r.randrange(size + 1), size + r.randrange(100000), size + 10_000_000 if size < 100 else size))
            out("truncate", p, new)
            if 0 < new < size and r.random() < .7:      # longer again: zeros, not the old content
                if r.random() < .5:
                    out("truncate", p, new + r.randrange(1, 100000))
                else:
                    out("write", p, new + r.randrange(1, 20000), r.choice((1, 5000)), r.randrange(256), "c")
        elif k < .59:
            # Windows refuses to replace a hidden or system file without saying so
            p = r.choice(rw)
            if m.f[m.t[p]][1] & 6:
                continue
            out("replace", p, r.choice((0, 10, 9000, 200000)), r.randrange(256))
        elif k < .69:
            p = r.choice(rw + links)
            out("rm", p, r.choice("dch"))
        elif k < .75:
            p = r.choice(files + links)
            q = r.choice([p for p in rw + links if not (p in m.t and False)]) if r.random() < .3 else path()
            if r.random() < .15 and "/" not in p:
                q = p.swapcase()
            if q == p or m.t.get(q) == m.t[p] and not isinstance(m.t[p], tuple):
                continue
            out("mv", p, q)
        elif k < .78 and dirs:
            p, q = r.choice(dirs), path()
            if not under(q, p):
                out("mv", p, q)
        elif k < .81:
            out("link", r.choice(files), path())
        elif k < .85:
            kind = r.choice("fdj")
            target = "X:/a/b" if kind == "j" else r.choice(("a", "../b/c", "/d/e", "x:/Program/f", "e/" * r.randrange(1, r.choice((60, 500))) + "z"))
            if kind == "j" and r.random() < .3:
                target = "D:/ailleurs"
            out("symlink", target, path(), kind)
        elif k < .86 and links:
            out("unlink", r.choice(links))
        elif k < .89:
            out("attr", r.choice(files), "%x" % r.choice((0x80, 1, 2, 3, 6, 0x20, 0x80)))
        elif k < .91:
            free = [d for d in dirs if not any(x.startswith(d + "/") for x in m.t)]
            if free:
                out("rm", r.choice(free), r.choice("dc"))
        elif k < .95:
            out("hash", r.choice(files))
        elif k < .96:
            out("sync", r.choice(rw))
        elif k < .972:
            out("move", r.choice(files))
        elif k < .974:
            out("trim", r.choice((0, 0, 100000)))
        elif k < .977:
            out("label", "x" * r.randrange(12) + str(r.randrange(10)))
        elif k < .985:
            out("commit")
        elif k < .993:
            out("remount")
        else:
            out("lock")
        if r.random() < .08:
            big = sorted((p for p in m.t if isinstance(m.t[p], int)), key=lambda p: -len(m.f[m.t[p]][0]))
            out("move", r.choice(big[:12]))
        if r.random() < .01:        # burst in a single directory, then cleanup
            d = r.choice([""] + [d for d in dirs if m.t.get(d) == DIR])
            made = []
            for j in range(r.choice((30, 300))):
                n += 1
                made.append((d + "/" if d else "") + f"serie-{n}")
                out("create", made[-1])
            for p in made[::2]:
                out("rm", p, "d")
    out("commit")


def make_pieces(seed, count, sector, bs):
    """Files in so many pieces that their list needs blocks of its own, cut shorter, then deleted,
    while other files take the blocks that they gave back. The volume is nearly full."""
    r = random.Random(seed)
    print("create premier")
    kept = ["premier"]
    for i in range(count):
        a, step = f"morceaux{i}", max(bs, sector)
        n = r.choice((30, 300, 1500, 3000))
        places = list(range(n))
        if r.random() < .4:
            r.shuffle(places)
        for j in places:
            print("write", a, 2 * j * step, step, r.randrange(256), r.choice("dddddc") if i % 2 else "d")

        def pause():
            print(r.choice(("commit", "remount", "commit", f"sync {a}", "trim 0", f"hash {a}", f"hash {a}")))

        def take(what):
            p = f"{what}{i}"
            print("write", p, 0, int(n * step * r.choice((.3, .9, 1.2))), r.randrange(256), r.choice("cd") if step == sector else "c")
            kept.append(p)
        pause()
        size = 2 * n * step
        for part in sorted((r.choice((0, .01, .1, .5, .9, .99)) for _ in range(r.choice((1, 1, 2, 3)))), reverse=True):
            size = int(size * part) // r.choice((1, step)) * 1
            print("truncate", a, size)
            if r.random() < .6:
                pause()
            take("prend" + str(len(kept)) + "-")
            if r.random() < .6:
                pause()
        end = r.random()
        if end < .6:
            print("rm", a, r.choice("dch"))
        elif end < .8:
            print("replace", a, r.choice((0, 9000)), 7)
            print("rm", a, "d")
        else:
            print("mv", "premier", a)
            print("create premier")
        if r.random() < .6:
            pause() if end >= .8 else print(r.choice(("commit", "remount")))
        take("suit")
        for p in kept[1:]:
            print("hash", p)
        while len(kept) > 5:
            print("rm", kept.pop(r.randrange(1, len(kept))), "d")
    print("commit")


def make_full(seed, count, sector, bs):
    """Up to the last block: directories are created, then so many names that each one leaves its
    inode; writes accepted by the cache, whose place others then want. Some room comes back at times."""
    r = random.Random(seed)
    files, dirs, n = [], [], 0

    def out(*a):
        print(*a)
        if r.random() < .03:
            print(r.choice(("commit", "commit", "remount", "sync " + files[-1] if files else "commit")))

    def fill():
        nonlocal n
        for size in (3000000, 300000, 50000, 5 * bs, bs, bs, bs, bs, 1):
            for _ in range(2):
                n += 1
                files.append(f"bouchon{n}")
                out("write", files[-1], 0, size, r.randrange(256), r.choice("cct" if size % sector else "cctd"))

    def names(many):
        nonlocal n
        for _ in range(many):
            n += 1
            d = r.choice(dirs)
            files.append(f"{d}/{'n' * r.choice((3, 30, 120, 200))}{n}")
            if r.random() < .6:
                out("create", files[-1])
            else:
                out("write", files[-1], 0, r.choice((1, bs, 3 * bs, 40000)), r.randrange(256), r.choice("cccct"))
            if r.random() < .15:            # an attribute, or another name, can also want a block
                n += 1
                f = r.choice(files[-9:])
                if r.random() < .6:
                    out("attr", f, r.choice(("2", "4", "6", "80")))     # 0 would mean "no change"
                elif r.random() < .5:
                    files.append(f"{r.choice(dirs)}/{'m' * 90}{n}")
                    out("link", f, files[-1])
                else:
                    files.remove(f)
                    files.append(f"{r.choice(dirs)}/{'m' * 90}{n}")
                    out("mv", f, files[-1])
    for i in range(count):
        for _ in range(r.randrange(3)):         # accepted, perhaps not written yet
            n += 1
            files.append(f"attente{n}")
            out("write", files[-1], r.choice((0, 0, 5 * bs)), r.choice((bs, 30000, 200000)), r.randrange(256), "c")
        if r.random() < .8:
            fill()
        for _ in range(r.choice((3, 30, 80))):
            n += 1
            dirs.append((r.choice(dirs) + "/" if dirs and r.random() < .2 else "") + f"d{n}")
            dirs[-1] = dirs[-1] if dirs[-1].count("/") < 5 else f"d{n}"
            out("mkdir", dirs[-1])
        names(r.choice((40, 200)))
        for f in r.sample(files, min(3, len(files))):
            out("append", f, 0, r.choice((1, bs, 100000)), r.randrange(256))
        for f in r.sample(files, min(3, len(files))):
            out("hash", f)
        for _ in range(r.randrange(1, 12)):     # some room comes back
            f = files.pop(r.randrange(len(files)))
            out(*(("rm", f, r.choice("dch")) if r.random() < .7 else ("truncate", f, r.choice((0, 1, bs)))))
        names(r.choice((10, 60)))
    print("commit")


def too_long(top):
    """Files with blocks after their end."""
    out, bs = [], os.statvfs(top).f_bsize
    for d, _, fs in os.walk(top):
        for f in fs:
            p = os.path.join(d, f)
            st = os.lstat(p)
            if not stat.S_ISREG(st.st_mode) or st.st_blocks * 512 <= st.st_size:
                continue
            for line in run("xfs_bmap", p).stdout.splitlines()[1:]:
                part = line.split()
                if part[2] != "hole" and (int(part[1].strip("[]:").split("..")[1]) + 1) * 512 > -(-st.st_size // bs) * bs:
                    out.append(f"{f[-40:]} : blocs apres la fin, {line.strip()}, {st.st_size} octets")
                    break
    return out


OLD = b"ANCIENNE-DONNEE\n"     # MOTIF=1: all over the disk before mkfs


def sha(b):
    return hashlib.sha1(b).hexdigest()


def read_tree(top, old):
    res = {}
    for d, ds, fs in os.walk(top):
        rel = os.path.relpath(d, top)
        rel = "" if rel == "." else rel + "/"
        for x in ds + fs:
            p = os.path.join(d, x)
            st = os.lstat(p)
            if stat.S_ISLNK(st.st_mode):
                res[rel + x] = ("lien", os.readlink(p))
            elif stat.S_ISDIR(st.st_mode):
                res[rel + x] = DIR
            else:
                with open(p, "rb") as f:
                    b = f.read()
                if OLD in b:
                    old.append(f"{rel + x} : ancien contenu du disque a {b.index(OLD)} sur {len(b)}")
                try:
                    dos = int(os.getxattr(p, "user.DOSATTRIB"), 16)
                except OSError:
                    dos = 0
                res[rel + x] = (st.st_ino, st.st_nlink, len(b), sha(b), dos | (not st.st_mode & 0o222), st.st_mtime_ns)
    return res


def differences(m, tree, paths, links=True):
    out = []
    inos = {}
    for p in paths:
        v, w = m.t[p], tree.get(p)
        if w is None:
            out.append(f"{p} : absent")
        elif v == DIR:
            if w != DIR:
                out.append(f"{p} : {w} au lieu d'un dossier")
        elif isinstance(v, tuple):
            if w != v[:2]:
                out.append(f"{p} : {w} au lieu de {v}")
        elif w == DIR or w[0] == "lien":
            out.append(f"{p} : {w} au lieu d'un fichier")
        else:
            data, dos, date, unknown = m.f[v]
            if w[2] != len(data) or not unknown and w[3] != sha(data):
                out.append(f"{p} : contenu ({w[2]} octets au lieu de {len(data)})")
            if w[4] != dos & 7:
                out.append(f"{p} : attributs {w[4]} au lieu de {dos & 7}")
            if date and w[5] != (978307200 + date) * 10**9 + 123450000:
                out.append(f"{p} : date {w[5]}")
            if links and (w[1] != sum(x == v for x in m.t.values()) or inos.setdefault(v, w[0]) != w[0]):
                out.append(f"{p} : {w[1]} noms")
    return out


def repair(img):
    if "COPIES" in os.environ and geometry(img, 0) != geometry(img, 1):
        # a resize was cut after the superblock, before its copies: the driver writes them when it mounts
        run(os.environ["COPIES"], img, img + ".trace")
    x = run("xfs_repair", "-n", img)
    return [l for l in x.stdout.splitlines() if "Phase" not in l and " - " not in l][:8] if x.returncode else []


def check(img, opsfile, logfile):
    ops = open(opsfile).read().splitlines()
    log = [l.split() for l in open(logfile) if l[:2] == "H "]
    seen = {int(f[1]): f[2:] for f in log}
    m, bad = Model(refusals(logfile)), []
    for i, line in enumerate(ops, 1):
        m.apply(line)
        if line.startswith("hash") and i not in m.failed and not m.f[m.t[m.found(line.split()[1])]][3]:
            v = m.t[m.found(line.split()[1])]
            want = [str(len(m.f[v][0])), str(sum(x == v for x in m.t.values())), sha(m.f[v][0])]
            if seen.get(i) != want:
                bad.append(f"ligne {i}, relecture : {seen.get(i)} au lieu de {want}")
    bad += repair(img)
    label = run("xfs_db", "-r", "-c", "sb 0", "-c", "p fname", img).stdout.split('"')[1].split("\\0")[0]
    if m.label is not None and label != m.label:
        bad.append(f"etiquette : {label} au lieu de {m.label}")
    mnt = img + ".mnt"
    os.makedirs(mnt, exist_ok=True)
    x = run("mount", "-o", "loop,ro,norecovery,nouuid", img, mnt)
    if x.returncode:
        bad.append("montage : " + x.stdout)
    else:
        tree = read_tree(mnt, bad)
        bad += too_long(mnt)
        run("umount", mnt)
        bad += [f"{p} : en trop" for p in tree if p not in m.t and p != "bourrage"]
        bad += differences(m, tree, m.t)
    print("\n".join(bad[:12]) or f"{len(ops)} operations, {len(m.t)} noms, {len(seen)} relectures, {len(m.failed)} refus")
    return bool(bad)


def fallocate(fd, mode, off, size):
    f = ctypes.CDLL(None, use_errno=True).fallocate64
    if f(fd, mode, ctypes.c_int64(off), ctypes.c_int64(size)):
        raise OSError(ctypes.get_errno(), "fallocate")


def prepare(opsfile, mnt):
    for line in open(opsfile):
        op, *a = line.split()
        if op != "have":
            break
        if a[3] != "-":
            subprocess.check_call(["cp", "--reflink=auto", f"{mnt}/{a[3]}", f"{mnt}/{a[0]}"])
        else:
            with open(f"{mnt}/{a[0]}", "wb") as f:
                f.write(pattern(0, int(a[1]), int(a[2])))
    left = int(os.environ.get("PLEIN") or 0)
    if left:
        run("xfs_io", "-x", "-c", "resblks 0", mnt)     # internal reserve of Linux
        os.sync()
        with open(mnt + "/bourrage", "wb") as f:
            for _ in range(4):
                s = os.statvfs(mnt)
                n = s.f_bavail * s.f_bsize - left
                if n > 0:
                    os.posix_fallocate(f.fileno(), f.seek(0, 2), n)
                    os.sync()
            bs = os.statvfs(mnt).f_bsize
            for i in range(int(os.environ.get("EMIETTE") or 0)):    # one free block out of two
                fallocate(f.fileno(), 3, 2 * i * bs, bs)


def refusals(log):
    return {int(f[1]): int(f[2]) for f in (l.split() for l in open(log)) if f and f[0] == "F"}


def recover(img, work, r, sector):
    """REPRISE=program: a mount by the driver before Linux; sometimes it is cut off, too."""
    with open(img, "rb") as f:
        masked = f.read(11)[3:] == b"NTFS    "
    for last in ((False, True) if r.random() < .5 else (True,)):
        other = work + "/reprise.img"
        subprocess.check_call(["cp", "--sparse=always", img, other])
        x = run(os.environ["REPRISE"], other, work + "/reprise.trace")
        if x.returncode:
            return masked, ["reprise : " + x.stdout[:1500]]
        if last:
            os.rename(other, img)
            break
        t = read_trace(work + "/reprise.trace")
        with open(img, "r+b", 0) as f:
            for k, off, data in t[:r.randrange(len(t) + 1)]:
                if k == b"W":
                    os.pwrite(f.fileno(), data, off)
    with open(img, "rb") as f:
        return masked, [] if f.read(4) == b"XFSB" else ["en-tete XFS pas revenu"]


def cut(base, trace, opsfile, log, work, seed, tries):
    r = random.Random(seed)
    trace = read_trace(trace)
    ops = open(opsfile).read().splitlines()
    out = run("xfs_db", "-r", "-c", "sb 0", "-c", "p sectsize", base).stdout
    sector = int(out.split(" = ")[1])
    img, mnt = work + "/coupe.img", work + "/mnt"
    os.makedirs(mnt, exist_ok=True)
    places = [i for i, e in enumerate(trace) if e[0] in b"WF"]
    cuts = sorted(r.choice(places) + 1 for _ in range(tries))
    subprocess.check_call(["cp", "--sparse=always", base, work + "/cumul.img"])
    cumul, done = open(work + "/cumul.img", "r+b", 0), 0
    m, kept, bad, masks = Model(refusals(log)), 0, 0, 0
    if "REPRISE" in os.environ:     # half of the cuts around the changes of the mask
        near = [i + d for i in places if trace[i][0] == b"W" and not trace[i][1] for d in (0, 1)]
        cuts = sorted(r.sample(near, min(len(near), tries // 2)) + cuts[::2])
    refused = [i for i, e in enumerate(trace) if e[0] == b"X"]
    if refused:                     # half of the cuts soon after the disk accepts writes again
        near = [i for x in refused for i in [i for i in places if i > x][:80]]
        cuts = sorted([r.choice(near) + 1 for _ in cuts[::2]] + cuts[1::2])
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
                for at in range(0, len(data), sector) if k == b"W" else ():
                    if r.random() < keep:
                        os.pwrite(f.fileno(), data[at:at + sector], off + at)
        low = max((e[1] for e in trace[:c] if e[0] == b"C"), default=0)
        high = min(max((e[1] for e in trace[:c] if e[0] in b"CO"), default=0) + 1, len(ops))
        while m.line < low:
            m.apply(ops[m.line])
        touched = set()
        later = Model(m.failed)
        later.__dict__.update(t=dict(m.t), f={k: [bytearray(v[0]), *v[1:]] for k, v in m.f.items()}, n=m.n, line=m.line)
        for i in range(low, high):
            inodes = [later.t.get(p) for p in ops[i].split()[1:3]]
            try:
                ps = later.apply(ops[i])
            except KeyError:        # an operation before it was refused
                ps = ops[i].split()[1:3]
            touched.update(ps)
            touched.update(p for p, v in m.t.items() if isinstance(v, int) and v in inodes)
        safe = [p for p in m.t if not any(p == q or p.startswith(q + "/") for q in touched)]
        was, wrong = recover(img, work, r, sector) if "REPRISE" in os.environ else (False, [])
        masks += was
        x = run("mount", "-o", "loop,nouuid", img, mnt)
        if wrong:
            run("umount", mnt)
        elif x.returncode:
            wrong = ["montage : " + x.stdout]
        else:
            tree = read_tree(mnt, wrong)
            run("umount", mnt)
            wrong += differences(m, tree, safe, False) + repair(img)
        kept += len(safe)
        if wrong:
            bad += 1
            os.rename(img, f"{work}/echec{c}.img")
            print(f"ECHEC coupure {c}/{len(trace)}, operations {low} a {high}, {keep:.0%} conserve\n   " + "\n   ".join(wrong[:8]))
            if bad > 3:
                break
    print(f"{len(cuts)} coupures{f', dont {masks} avec le faux en-tete' if masks else ''}, {kept} noms enregistres verifies, {bad} echecs")
    return bad


def make_promised(data, names):
    size = 500000
    print("create rien\nquiet 1")
    parts = range((data + size - 1) // size)
    for k in parts:
        print(f"write promis{k} 0 {min(size, data - k * size)} {k} c")
    for i in range(names):
        if i % 150 == 0:
            print(f"mkdir d{i // 150}")
        print(f"create d{i // 150}/{'n' * 150}{i}")
    print("quiet 0\ncommit")
    for again in ("remount", "commit"):
        for k in parts:
            print(f"hash promis{k}")
        print(again)


def make_holes(pieces, bs, names):
    print("create creux\ncreate morcele")
    for i in range(pieces):
        print(f"write morcele {i * 4 * bs} {bs} {i % 250} c")
    print("commit\nquiet 1")
    for i in range(pieces):
        print(f"write creux {(i * 2 + 1) * bs} {bs} {i % 251} c")
        print(f"write morcele {(i * 4 + 2) * bs} {bs} {i % 249} c")
    for i in range(names):
        if i % 150 == 0:
            print(f"mkdir d{i // 150}")
        print(f"create d{i // 150}/{'n' * 150}{i}")
    print("quiet 0\ncommit")
    for again in ("remount", "commit"):
        print(f"hash creux\nhash morcele\n{again}")


def make_rounds(seed, bs, room):
    """A volume filled then emptied several times: its free blocks end up in pieces, and so do the
    groups of inodes. room: free bytes at the beginning."""
    r, mb, size = random.Random(seed), 1 << 20, 60000000
    print(f"have source {size} 9 -\nhave clone {size} 9 source")
    for turn in range(1, 4):
        for what in ("fichiers", "creux", "clone"):
            left = 21000 * bs * turn // 2 if what == "creux" else 12 * mb * turn
            dirs, names, files, off = [], [], ["bourrage"], 0
            while off < room - left - 9 * mb:
                print("write bourrage", off, mb, 3, "c")
                off += mb
            if what == "fichiers":
                data = [(f"promis{turn}-{i}", o, 50000, i) for i in range(left // 1000000 + 1) for o in range(0, 1000000, 50000)]
            elif what == "creux":
                data = [("creux", (2 * i + 1) * bs, bs, i % 250) for i in range(20000)]
            else:
                data = [("clone", r.randrange(size - 70000), 1 + r.randrange(66000), i % 250) for i in range(600)]
            files += sorted({d[0] for d in data} - {"clone"})
            many = 3 * r.choice((300, 3000, 9000))
            step = max(1, len(data) // (many + 1))
            for i in range(max(many, -(-len(data) // step))):
                for name, *d in data[i * step:(i + 1) * step]:
                    print("write", name, *d, "c")
                if i >= many:
                    continue
                if i % 450 < 3:
                    dirs.append(f"d{i % 3}-{turn}{what}{i // 3}")
                    print("mkdir", dirs[-1])
                names.append(f"d{i % 3}-{turn}{what}{i // 450 * 150}/{'n' * 150}{i // 3}")
                print("create", names[-1])
                if i % 60 < 3:
                    print("attr", names[-1], 2)
            print("commit\nremount")
            for p in names + dirs:
                print("rm", p, "d")
            for p in files:
                print("rm", p, "c")
        print("remount")


def make_cloned(filler):
    print("have source 4000000 9 -\nhave clone 4000000 9 source\nquiet 1\ncreate gros")
    for off in range(0, filler, 500000):
        print(f"write gros {off} 500000 {off // 500000 + 50} c")
    print("commit")
    for i in range(12):
        print(f"write clone {i * 300000} 200000 {i + 1} c")
    print("write clone 3999000 9000 77 c\nquiet 0\ncommit")
    for again in ("remount", "commit"):
        print(f"hash clone\nhash source\n{again}")


def make_strangers(seed):
    """Files before and after each way of losing the disk, or of fearing so."""
    r, n = random.Random(seed), 0
    hows = ["dismount", "invalidate"] + [s + w for s in ("", "swap-", "silent-") for w in ("sector", "after", "before", "same")]
    for turn in range(12):
        for how in r.sample(hows, len(hows)):
            for i in range(r.randrange(1, 12)):
                n += 1
                if r.random() < .2:         # something for a TRIM
                    print(f"write parti 0 200000 1 c\ncommit\nrm parti d")
                print("write", f"f{r.randrange(20)}", r.randrange(300000), r.randrange(1, 200000), n % 250, r.choice("ct"))
            print("commit")
            print("stranger", how)
    print("commit\nremount")


if __name__ == "__main__":
    if sys.argv[1] == "ops":
        make_ops(int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]))
    elif sys.argv[1] == "pieces":
        make_pieces(*map(int, sys.argv[2:6]))
    elif sys.argv[1] == "full":
        make_full(*map(int, sys.argv[2:6]))
    elif sys.argv[1] == "promised":
        make_promised(*map(int, sys.argv[2:4]))
    elif sys.argv[1] == "holes":
        make_holes(*map(int, sys.argv[2:5]))
    elif sys.argv[1] == "rounds":
        make_rounds(*map(int, sys.argv[2:5]))
    elif sys.argv[1] == "strangers":
        make_strangers(int(sys.argv[2]))
    elif sys.argv[1] == "cloned":
        make_cloned(int(sys.argv[2]))
    elif sys.argv[1] == "prepare":
        prepare(*sys.argv[2:4])
    elif sys.argv[1] == "check":
        sys.exit(check(*sys.argv[2:5]))
    else:
        sys.exit(1 if cut(*sys.argv[2:7], int(sys.argv[7]), int(sys.argv[8])) else 0)
