#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# resize_disk.sh directory: RESIZE.vhdx for tests/vm/volume_resize.ps1. As root.
#   A disk of 1000 MiB with one XFS partition of 500 MiB; files in all the groups, and their sums.
set -eu
out=$(cd "$1" && pwd); T=$(mktemp -d); trap 'umount "$T/m" 2>/dev/null || :; rm -rf "${T:?}"' EXIT; mkdir "$T/m"
truncate -s 500M "$T/f"; mkfs.xfs -q -L RESIZE "$T/f"; mount -o loop "$T/f" "$T/m"
for d in {0..7}; do mkdir "$T/m/d$d"; for i in {0..15}; do head -c 2M /dev/urandom >"$T/m/d$d/$i"; done; done
(cd "$T/m"; sha256sum d*/* >sums.txt); sync; xfs_info "$T/m"; df -m "$T/m"
last=$(xfs_db -r -c 'sb 0' -c 'p agblocks agcount' "$T/f" | tr '\n' ' '); echo "$last"
for f in "$T"/m/d*/*; do xfs_bmap -v "$f" | awk 'NR>2{print $4}'; done | sort | uniq -c
umount "$T/m"
truncate -s 1000M "$T/d"; printf 'label: gpt\n2048,1024000,EBD0A0A2-B9E5-4433-87C0-68B6B72699C7\n' | sfdisk -q "$T/d"
dd if="$T/f" of="$T/d" bs=1M seek=1 conv=notrunc status=none
qemu-img convert -f raw -O vhdx -o subformat=dynamic "$T/d" "$out/RESIZE.vhdx"
chmod a+rw "$out/RESIZE.vhdx"
