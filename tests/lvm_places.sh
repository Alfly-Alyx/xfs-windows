#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# lvm_places.sh device group/volume: where this logical volume is on this disk, according to the LVM
# tools, without activating it: "start+length ", in sectors of 512 bytes. As root.
c="devices{use_devicesfile=0}"
first=$(pvs --driverloaded n --config "$c" --noheadings --units s --nosuffix -o pe_start "$1" 2>/dev/null | tr -d ' ')
lvs --driverloaded n --config "$c" --noheadings --units s --nosuffix --segments -o seg_start,seg_pe_ranges,vg_extent_size "$2" 2>/dev/null |
	sort -n | python3 -c "
import re, sys
first = int(sys.argv[1]); all = []
for l in sys.stdin:
    a, b, e = map(int, re.search(r':(\d+)-(\d+)\s+(\d+)', l).groups())
    s, n = first + a * e, (b - a + 1) * e
    if all and sum(all[-1]) == s: all[-1][1] += n
    else: all.append([s, n])
print(''.join('%d+%d ' % (s, n) for s, n in all))" "$first"
