#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# volume_luks.sh directory: LUKS disks for tests/vm/volume_luks.ps1, made by cryptsetup and by the
# XFS of Linux. As root. NAME.vhdx, and NAME.sum: the content of its files.
set -eu
out=$(cd "$1" && pwd); T=$(mktemp -d); k=/dev/mapper/xfs$$
trap 'umount "$T/m" 2>/dev/null || :; cryptsetup close "${k##*/}" 2>/dev/null || :; rm -rf "${T:?}"' EXIT; mkdir "$T/m"
printf 'essai \303\251\342\202\254 long' >"$out/luks.key"

disk() {	# name type_of_partition mkfs cryptsetup_options...
	local n=$1 type=$2 mkfs=$3; shift 3
	truncate -s 336M "$T/f"; cryptsetup luksFormat -q "$@" "$T/f" "$out/luks.key"
	cryptsetup open --key-file "$out/luks.key" "$T/f" "${k##*/}"
	$mkfs "$k"; mount "$k" "$T/m"; mkdir -p "$T/m/dossier/autre"
	for i in {1..150}; do head -c $((RANDOM * (i % 9 + 1))) /dev/urandom >"$T/m/dossier/f$i"; done
	head -c 60000000 /dev/urandom >"$T/m/dossier/autre/grand"; cp /bin/ls "$T/m/programme"; ln -s dossier/f1 "$T/m/lien"
	(cd "$T/m"; find . -type f -printf '%P\n' | sort | xargs sha256sum) >"$out/$n.sum"
	umount "$T/m"; cryptsetup close "${k##*/}"; truncate -s 338M "$T/d"
	case $type in
	disque)	dd if="$T/f" of="$T/d" bs=1M conv=notrunc status=none;;
	7)	echo '2048,688128,7' | sfdisk -q "$T/d"; dd if="$T/f" of="$T/d" bs=1M seek=1 conv=notrunc status=none;;
	linux)	printf 'label: gpt\n2048,688128,0FC63DAF-8483-4772-8E79-3D69D8477DE4\n' | sfdisk -q "$T/d"; dd if="$T/f" of="$T/d" bs=1M seek=1 conv=notrunc status=none;;
	esac
	qemu-img convert -f raw -O vhdx -o subformat=dynamic "$T/d" "$out/$n.vhdx"; rm "$T/f" "$T/d"
}
xfs='mkfs.xfs -q -L SECRET'
fast=(--pbkdf pbkdf2 --pbkdf-force-iterations 1000)
disk LARGON 7 "$xfs" --type luks2 --sector-size 4096 --pbkdf argon2id --pbkdf-memory 1048576 --pbkdf-force-iterations 4 --pbkdf-parallel 4
disk LUN linux "$xfs" --type luks1 --cipher aes-xts-plain64 --key-size 256 --iter-time 500
disk LCBC 7 "$xfs" --type luks2 --cipher aes-cbc-essiv:sha256 --key-size 256 "${fast[@]}"
disk LSERPENT 7 "$xfs" --type luks2 --cipher serpent-xts-plain64 "${fast[@]}"
disk LEXT 7 "mkfs.ext4 -q" --type luks2 "${fast[@]}"
disk LENTIER disque "$xfs" --type luks2 "${fast[@]}"
# not encrypted, in a partition of a Linux type, as Linux makes them
truncate -s 336M "$T/f"; mkfs.xfs -q -L LINUX "$T/f"; mount "$T/f" "$T/m"; cp /bin/ls "$T/m/programme"; umount "$T/m"
truncate -s 338M "$T/d"; printf 'label: gpt\n2048,688128,0FC63DAF-8483-4772-8E79-3D69D8477DE4\n' | sfdisk -q "$T/d"; dd if="$T/f" of="$T/d" bs=1M seek=1 conv=notrunc status=none
qemu-img convert -f raw -O vhdx -o subformat=dynamic "$T/d" "$out/LINUX.vhdx"
chmod a+rw "$out"/*
