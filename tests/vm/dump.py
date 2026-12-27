#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""dump.py minidump xfsfsd-debug.sys: stop code and stack, without WinDbg."""
import struct
import subprocess
import sys

d = open(sys.argv[1], "rb").read()
u32 = lambda o: struct.unpack_from("<I", d, o)[0]
u64 = lambda o: struct.unpack_from("<Q", d, o)[0]
print("arret 0x%x (%s)" % (u32(0x38), ", ".join("0x%x" % u64(0x40 + 8 * i) for i in range(4))))
t = 0x2000
stack, size, drivers, count, pool, pool_size = (u32(t + 4 * i) for i in (10, 11, 12, 13, 14, 15))
names = {}
o = pool
while o < pool + pool_size - 4 and u32(o) < 300:
    n = u32(o)
    names[o] = d[o + 4:o + 4 + 2 * n].decode("utf-16-le", "replace")
    o += (4 + 2 * (n + 1) + 7) & ~7
mods = []
for o in range(drivers, pool, 8):
    if u32(o) in names and u64(o + 0x38) >> 47:
        mods.append((u64(o + 0x38), u32(o + 0x48), names[u32(o)]))
print(len(mods), "modules sur", count)
# unloaded drivers: name in place, start, end
o = u32(t + 4 * 6)
for i in range(min(u64(o), 50)):
    r = o + 8 + 56 * i
    print("  decharge : %s %x-%x" % (d[r + 16:r + 40].decode("utf-16-le", "replace").split("\0")[0], u64(r + 40), u64(r + 48)))
shown = 0
for o in range(stack, stack + size, 8):
    a = u64(o)
    for base, length, name in mods:
        if base <= a < base + length and (shown < 60 or "xfsfsd" in name.lower()):
            where = ""
            if "xfsfsd" in name.lower():
                where = subprocess.run(["llvm-symbolizer", "--obj=" + sys.argv[2], hex(0x140000000 + a - base - 1)],
                                       stdout=subprocess.PIPE, text=True).stdout.split("\n\n")[0].replace("\n", " ")
            print("  %s+0x%x %s" % (name, a - base, where))
            shown += 1
