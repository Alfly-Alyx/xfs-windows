#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# volume_luks.sh directory: LUKS disks for tests/vm/volume_luks.ps1, made by cryptsetup and by the
# XFS of Linux. As root. NAME.vhdx, and NAME.sum: the content of its files.
set -eu
# a program of the machine can look at a disk that has just appeared
umount() { local i; for i in 1 2 3 4 5; do command umount "$@" && return; sleep 1; done; return 1; }
out=$(cd "$1" && pwd); T=$(mktemp -d); k=/dev/mapper/xfs$$
trap 'umount "$T/m" 2>/dev/null || :; cryptsetup close "${k##*/}" 2>/dev/null || :; rm -rf "${T:?}"' EXIT; mkdir "$T/m"
printf 'essai \303\251\342\202\254 long' >"$out/luks.key"

disk() {	# name type_of_partition mkfs cryptsetup_options...
	local n=$1 type=$2 mkfs=$3 dev=$k group=; shift 3
	truncate -s "${size}M" "$T/f"; cryptsetup luksFormat -q "$@" "$T/f" "$out/luks.key"
	cryptsetup open --key-file "$out/luks.key" "$T/f" "${k##*/}"
	$mkfs "$k"; mount "$dev" "$T/m"; mkdir -p "$T/m/dossier/autre"
	for i in {1..150}; do head -c $((RANDOM * (i % 9 + 1))) /dev/urandom >"$T/m/dossier/f$i"; done
	head -c 60000000 /dev/urandom >"$T/m/dossier/autre/grand"; cp /bin/ls "$T/m/programme"; ln -s dossier/f1 "$T/m/lien"
	(cd "$T/m"; find . -type f -printf '%P\n' | sort | xargs sha256sum) >"$out/$n.sum"
	umount "$T/m"; [ -z "$group" ] || lvs --segments -o lv_name,seg_start_pe,seg_pe_ranges "$group"
	[ -z "$group" ] || vgchange -q -an "$group"; cryptsetup close "${k##*/}"; truncate -s $((size + 2))M "$T/d"
	case $type in
	disque)	dd if="$T/f" of="$T/d" bs=1M conv=notrunc status=none;;
	7)	echo "2048,$((size * 2048)),7" | sfdisk -q "$T/d"; dd if="$T/f" of="$T/d" bs=1M seek=1 conv=notrunc status=none;;
	linux)	printf 'label: gpt\n2048,688128,0FC63DAF-8483-4772-8E79-3D69D8477DE4\n' | sfdisk -q "$T/d"; dd if="$T/f" of="$T/d" bs=1M seek=1 conv=notrunc status=none;;
	esac
	qemu-img convert -f raw -O vhdx -o subformat=dynamic "$T/d" "$out/$n.vhdx"; rm "$T/f" "$T/d"
}
xfs='mkfs.xfs -q -L SECRET' size=336
# LVM as the installers of Linux do: a volume made larger later, and a swap; then two XFS and no swap
one() { group=fedora dev=/dev/fedora/root; pvcreate -q "$1"; vgcreate -q $group "$1"; lvcreate -q -y -L 8M -n swap $group; lvcreate -q -y -L 100M -n root $group
	lvcreate -q -y -L 4M -n autre $group; lvextend -q -L 304M $dev; lvremove -q -y $group/autre; mkswap -q /dev/$group/swap; $xfs $dev; }
two() { group=deux dev=/dev/deux/home; pvcreate -q "$1"; vgcreate -q $group "$1"; lvcreate -q -y -L 304M -n root $group; lvcreate -q -y -L 304M -n home $group; mkfs.xfs -q -L RACINE /dev/deux/root; $xfs $dev; }
mirror() { group=miroir dev=/dev/miroir/simple; pvcreate -q "$1"; vgcreate -q $group "$1"; lvcreate -q -y -L 304M -n simple $group; lvcreate -q -y --type raid1 -m 1 --alloc anywhere -L 20M -n double $group; $xfs $dev; }
fast=(--pbkdf pbkdf2 --pbkdf-force-iterations 1000)
disk LARGON 7 "$xfs" --type luks2 --sector-size 4096 --pbkdf argon2id --pbkdf-memory 1048576 --pbkdf-force-iterations 4 --pbkdf-parallel 4
disk LUN linux "$xfs" --type luks1 --cipher aes-xts-plain64 --key-size 256 --iter-time 500
disk LCBC 7 "$xfs" --type luks2 --cipher aes-cbc-essiv:sha256 --key-size 256 "${fast[@]}"
disk LSERPENT 7 "$xfs" --type luks2 --cipher serpent-xts-plain64 "${fast[@]}"
disk LEXT 7 "mkfs.ext4 -q" --type luks2 "${fast[@]}"
disk LENTIER disque "$xfs" --type luks2 "${fast[@]}"
disk LVM1 7 one --type luks2 "${fast[@]}"
size=650; disk LVM2 7 two --type luks1 --cipher aes-xts-plain64 --key-size 512 --iter-time 500; size=400; disk LVM3 7 mirror --type luks2 "${fast[@]}"
# not encrypted, in a partition of a Linux type, as Linux makes them
truncate -s 336M "$T/f"; mkfs.xfs -q -L LINUX "$T/f"; mount "$T/f" "$T/m"; cp /bin/ls "$T/m/programme"; umount "$T/m"
truncate -s 338M "$T/d"; printf 'label: gpt\n2048,688128,0FC63DAF-8483-4772-8E79-3D69D8477DE4\n' | sfdisk -q "$T/d"; dd if="$T/f" of="$T/d" bs=1M seek=1 conv=notrunc status=none
qemu-img convert -f raw -O vhdx -o subformat=dynamic "$T/d" "$out/LINUX.vhdx"
chmod a+rw "$out"/*
