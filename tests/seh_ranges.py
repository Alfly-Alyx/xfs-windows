#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""seh_ranges.py driver.sys [-v]: looks at the __try blocks of a driver made by clang (x64).

Windows finds the block of a function that called another one from the return address. When a
block begins exactly there, an exception raised by the call before the block runs its __except or
its __finally, although the block was never entered. When one ends there, its last call is outside.
The build fails if there is one."""
import struct, subprocess, sys

path, talk = sys.argv[1], "-v" in sys.argv
d = open(path, "rb").read()
pe = struct.unpack_from("<I", d, 0x3C)[0]
count, optional = struct.unpack_from("<H", d, pe + 6)[0], struct.unpack_from("<H", d, pe + 20)[0]
base = struct.unpack_from("<Q", d, pe + 24 + 24)[0]
sections = [struct.unpack_from("<8sIIII", d, pe + 24 + optional + 40 * i) for i in range(count)]
def at(rva):
    for _, size, start, raw_size, raw in sections:
        if start <= rva < start + max(size, raw_size):
            return rva - start + raw
    raise ValueError(hex(rva))
table, length = struct.unpack_from("<II", d, pe + 24 + 112 + 3 * 8)
# return address of each call, and what is called
back = {}
last = None
for line in subprocess.run(["llvm-objdump", "-d", "--no-show-raw-insn", path], capture_output=True, text=True, check=True).stdout.splitlines():
    head, _, rest = line.strip().partition(":")
    try:
        here = int(head, 16) - base
    except ValueError:
        continue
    if last:
        back[here] = last
    last = rest.strip() if rest.strip().startswith("call") else None
scopes = bad = 0
for i in range(0, length, 12):
    begin, end, info = struct.unpack_from("<III", d, at(table) + i)
    o = at(info)
    flags, codes = d[o] >> 3, d[o + 2]
    if not flags & 3:       # no handler
        continue
    o += 4 + 2 * (codes + (codes & 1)) + 4
    n = struct.unpack_from("<I", d, o)[0]
    if n > 1000:
        continue            # another kind of handler
    for k in range(n):
        first, after, handler, target = struct.unpack_from("<IIII", d, o + 4 + 16 * k)
        if not begin <= first < after <= end + 1:
            break
        scopes += 1
        if first in back or after in back:
            bad += 1
        if talk:
            print(f"{base + first:x} to {base + after:x}", "BEGINS after " + back[first] if first in back else "",
                  "MISSES " + back[after] if after in back else "")
print(f"{path}: {len(back)} calls, {scopes} __try ranges, {bad} whose limits touch a return address")
sys.exit(bad != 0)
