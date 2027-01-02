#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# volume_disks.sh directory: virtual disks for tests/vm/volumes.ps1. As root.
#   DOSSIER: one bad folder; RACINE: bad root, and a journal to replay; LUKS: XFS inside LUKS;
#   PETIT, GRAND: the partition is smaller, larger than XFS, with a journal to replay;
#   CLONE1024, CLONE4096: a file and its copy on the same blocks (full.ps1);
#   ATTR: files with large extended attributes (cut.ps1)
#   linux.img: an empty XFS made by Linux
set -eu
# a program of the machine can look at a disk that has just appeared
umount() { local i; for i in 1 2 3 4 5; do command umount "$@" && return; sleep 1; done; return 1; }
out=$(cd "$1" && pwd); T=$(mktemp -d); trap 'umount "$T/m" 2>/dev/null || :; rm -rf "${T:?}"' EXIT; mkdir "$T/m"
for n in DOSSIER RACINE LUKS PETIT GRAND; do
	truncate -s 320M "$T/f"; mkfs.xfs -q -L $n "$T/f"; mount -o loop "$T/f" "$T/m"
	mkdir "$T/m/bad"; echo good >"$T/m/good.txt"; for i in {1..50}; do echo "$i" >"$T/m/bad/$i.txt"; done
	bad=$(stat -c %i "$T/m/bad"); root=$(stat -c %i "$T/m"); umount "$T/m"
	case $n in
	DOSSIER) xfs_db -x -c "inode $bad" -c 'write -c core.format 7' "$T/f";;
	RACINE)	mount -o loop "$T/f" "$T/m"; touch "$T"/m/bad/new{1..99}; xfs_io -x -c "shutdown -f" "$T/m"; umount "$T/m"
		xfs_db -x -c "inode $root" -c 'write -c core.format 7' "$T/f";;
	PETIT | GRAND) mount -o loop "$T/f" "$T/m"; touch "$T"/m/bad/new{1..99}; xfs_io -x -c "shutdown -f" "$T/m"; umount "$T/m";;
	esac
	size=655360; [ $n != PETIT ] || size=614400; [ $n != GRAND ] || size=819200
	if [ $n = LUKS ]; then
		mv "$T/f" "$T/clear"; truncate -s 320M "$T/f"; echo -n essai >"$T/key"; k=/dev/mapper/xfs$$
		cryptsetup luksFormat -q --pbkdf pbkdf2 --pbkdf-force-iterations 1000 "$T/f" "$T/key"
		cryptsetup open --key-file "$T/key" "$T/f" "${k##*/}"; mkfs.xfs -q "$k"; cryptsetup close "${k##*/}"
	fi
	truncate -s 402M "$T/d"; echo "2048,$size,7" | sfdisk -q "$T/d"
	dd if="$T/f" of="$T/d" bs=1M seek=1 conv=notrunc status=none
	qemu-img convert -f raw -O vhdx -o subformat=dynamic "$T/d" "$out/$n.vhdx"; rm "$T/f" "$T/d"
done
for bs in 1024 4096; do
	truncate -s 320M "$T/f"; mkfs.xfs -q -L CLONE$bs -b size=$bs -m reflink=1 "$T/f"; mount -o loop "$T/f" "$T/m"
	head -c 60000000 /dev/urandom >"$T/m/source"; cp --reflink=always "$T/m/source" "$T/m/clone"; umount "$T/m"
	truncate -s 322M "$T/d"; echo "2048,655360,7" | sfdisk -q "$T/d"; dd if="$T/f" of="$T/d" bs=1M seek=1 conv=notrunc status=none
	qemu-img convert -f raw -O vhdx -o subformat=dynamic "$T/d" "$out/CLONE$bs.vhdx"; rm "$T/f" "$T/d"
done
# ATTR: files with large extended attributes, for cut.ps1
truncate -s 0 "$T/f"; truncate -s 320M "$T/f"; mkfs.xfs -q -L ATTR "$T/f"; mount -o loop "$T/f" "$T/m"
python3 - "$T/m" <<'END'
import os, sys
for i in range(60):
    p = f"{sys.argv[1]}/a{i}"; open(p, "wb").write(b"x" * 5000)
    for k in range(40): os.setxattr(p, f"user.n{k}", bytes([97 + k % 26]) * (3000 if k < 36 else 60000))
END
umount "$T/m"; truncate -s 322M "$T/d"; echo "2048,655360,7" | sfdisk -q "$T/d"; dd if="$T/f" of="$T/d" bs=1M seek=1 conv=notrunc status=none
qemu-img convert -f raw -O vhdx -o subformat=dynamic "$T/d" "$out/ATTR.vhdx"; rm "$T/f" "$T/d"
truncate -s 600M "$out/linux.img"; mkfs.xfs -q -L LINUX "$out/linux.img"
chmod a+rw "$out"/*.vhdx "$out/linux.img"
