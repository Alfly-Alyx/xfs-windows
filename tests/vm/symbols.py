#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""symbols.py folder file.exe...: put Microsoft's public symbols of these files into folder, laid out for kd."""
import os, struct, subprocess, sys

for path in sys.argv[2:]:
    try:
        d = open(path, "rb").read()
        pe = struct.unpack_from("<I", d, 0x3C)[0]
        count, optional = struct.unpack_from("<H", d, pe + 6)[0], struct.unpack_from("<H", d, pe + 20)[0]
        rva, size = struct.unpack_from("<II", d, pe + 24 + 112 + 6 * 8)
        for i in range(count):      # where this address is in the file
            _, at, raw_size, raw = struct.unpack_from("<IIII", d, pe + 24 + optional + 40 * i + 8)
            if at <= rva < at + raw_size:
                rva += raw - at
                break
        for i in range(size // 28):
            kind, length, _, raw = struct.unpack_from("<IIII", d, rva + 28 * i + 12)
            if kind == 2 and d[raw:raw + 4] == b"RSDS":
                a, b, c = struct.unpack_from("<IHH", d, raw + 4)
                age = struct.unpack_from("<I", d, raw + 20)[0]
                name = os.path.basename(d[raw + 24:raw + length].split(b"\0")[0].decode().replace("\\", "/"))
                key = f"{a:08X}{b:04X}{c:04X}{d[raw + 12:raw + 20].hex().upper()}{age:X}"
                to = os.path.join(sys.argv[1], name, key)
                os.makedirs(to, exist_ok=True)
                r = subprocess.run(["curl", "-sSfL", "--retry", "3", "-o", os.path.join(to, name),
                                    f"https://msdl.microsoft.com/download/symbols/{name}/{key}/{name}"])
                print(f"symboles : {name} {key}, code {r.returncode}")
    except (OSError, struct.error) as e:
        print(f"symboles : {path} : {e}")
