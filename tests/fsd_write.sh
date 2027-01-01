#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Writes by xfsfsd.sys without Windows (see fsd.sh), checked by Linux, then
# simulated power cuts. As root. NB: operations; COUPURES: cuts; GRAINE: seed.
# MASQUE=1: the first sector is disguised and restored all along, as when BitLocker is turned on;
# after each cut, the driver mounts the disk before Linux, and can be cut off as well.
# RETAILLE=1: the volume changes its size all along.
# REFUS=1: from time to time the disk refuses writes, then accepts them again.
# FAIM=1: Windows often refuses all memory for a while, in the middle of anything.
# MORCEAUX=n: instead, n files in very many pieces, cut shorter and deleted while others take their blocks.
# PLEINS=n: instead, n times to the last free block, directories and files being created there.
# With PLEINS, also large writes waiting in the cache when the free blocks are all apart.
# MOTIF=1: the disk is full of a mark before mkfs; no file may ever show it, after a cut either.
# GARDE=directory: leave the files of the failures there.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/xfs-windows.XXXXXX") || exit 1
trap 'umount "$T"/*/mnt 2>/dev/null; rm -rf "${T:?}"' EXIT
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-xfs}
WINE=/usr/lib/wine/wine64
[ -x $WINE ] || WINE=$(command -v wine64 || command -v wine)
NB=${NB:-900} COUPURES=${COUPURES:-20} G=${GRAINE:-1}
P="python3 $here/fsd_write.py"
cp "$here/../build/fsd_test.exe" "$here/../build/xfsfsd.sys" "$T" || exit 1
lance()	# image operations trace sector [external]
{
	env -i LANG=C.UTF-8 PATH="$PATH" HOME="$HOME" XDG_RUNTIME_DIR="$PWD" WINEDEBUG=-all ${GARDE_MEMOIRE:+GARDE_MEMOIRE=1} ${VISIBLE:+VISIBLE=1} \
		WINEPREFIX="$WINEPREFIX" WINELOADER="$WINE" timeout ${DELAI:-100} "$WINE" ../fsd_test.exe \
		../xfsfsd.sys "$1" ecrire "${@:2}"
}
one()	# seed sector external free-space mkfs options
{
	local g=$1 sector=$2 ext=$3 left=$4 code bs; shift 4
	mkdir -p "$T/$g/mnt" "$T/$g/cut"; cd "$T/$g" || return 1
	if [ -n "${OPS:-}" ]; then
		$P $OPS >ops
	elif [ -n "${MORCEAUX:-}${PLEINS:-}" ]; then
		bs=$(grep -o 'size=1024' <<<"$*"); bs=${bs#size=}; $P $([ -n "${PLEINS:-}" ] && echo full || echo pieces) "$g" "${PLEINS:-$MORCEAUX}" "$sector" "${bs:-4096}" >ops
	else
		$P ops "$g" "$NB" "$sector" >ops
	fi || return 1
	if [ -n "${MASQUE:-}${RETAILLE:-}" ]; then
		export -f lance
		printf '#!/bin/bash\ncd "%s"; echo commit >rien; lance "$1" rien "$2" %s\n' "$T/$g" "$sector" >reprise; chmod +x reprise
		export WINE WINEPREFIX DELAI T
	fi
	[ -z "${RETAILLE:-}" ] || export COPIES=$T/$g/reprise
	if [ -n "${MASQUE:-}" ]; then
		awk '{ print } $1 != "have" && NR % 5 == 0 { print "mask", (n++ % 5 == 4 ? 2 : n % 2) }' ops >o && mv o ops
		export REPRISE=$T/$g/reprise VISIBLE=1
	fi
	if [ -n "${REFUS:-}" ]; then
		awk -v g="$g" 'BEGIN { srand(g) } { print } $1 != "have" && ++n > 250 && rand() < .01 {
			split("1 1 2 5 40", many); print "flaky", int(rand() * 40), many[int(rand() * 5) + 1] }' ops >o && mv o ops
	fi
	if [ -n "${RETAILLE:-}" ] && [ -z "${OPS:-}" ]; then
		awk -v g="$g" 'BEGIN { srand(g) } { print } $1 != "have" && NR % 40 == 0 {
			r = rand(); n = 520 + int(rand() * 500)
			print r < .5 ? "size " n : r < .75 ? "ready " n : r < .95 ? "cut" : "give-up" }' ops >o && mv o ops
	fi
	if [ -n "${FAIM:-}" ]; then
		awk '$1 != "have" && !n++ { print "hungry 1" } { print }' ops >o && mv o ops
	fi
	# the driver always keeps 2048 blocks
	bs=$(grep -o 'size=1024' <<<"$*" | head -1); bs=${bs#size=}
	[ -z "$left" ] || [ -n "${OPS:-}" ] || left=$((left + 2048 * ${bs:-4096}))
	truncate -s ${TAILLE:-1G} base.img
	[ -z "${MOTIF:-}" ] || yes ANCIENNE-DONNEE | head -c ${TAILLE:-1G} >base.img
	mkfs.xfs -q "$@" base.img && mount -o loop base.img mnt || return 1
	PLEIN=$left $P prepare ops mnt; code=$?; umount mnt; [ $code = 0 ] || return 1
	cp --sparse=always base.img v.img
	lance v.img ops trace "$sector" ${ext:+externe} >win.raw 2>err
	code=$?; tr -d '\r' <win.raw >win.log
	[ $code = 0 ] || { echo "code $code"; grep -av '^[HF] ' win.log | head -12; return 1; }
	[ -n "${REFUS:-}" ] || $P check v.img ops win.log || return 1
	$P cut base.img trace ops win.log cut "$g" "$COUPURES"
}
essai()
{
	if (one "$@") >"$T/$1.log" 2>&1; then
		echo "OK     $* : $(tr '\n' ' ' <"$T/$1.log")"
	else
		echo "ECHEC  $*"; cut -c1-300 "$T/$1.log" | head -20; touch "$T/echec"
		[ -n "${GARDE:-}" ] && cp -r --sparse=always "$T/$1" "$GARDE"
	fi
}
if [ -n "${PLEINS:-}" ]; then
	# hardly any room: only names and directories fit; then, around the room that the driver keeps for them
	essai $G 512 "" 200000 -b size=1024 & essai $((G + 1)) 512 "" 700000 &
	essai $((G + 2)) 512 oui 400000 -b size=1024 -m rmapbt=1 & essai $((G + 3)) 4096 "" 900000 -s size=4096 -m rmapbt=1 &
	wait
	essai $((G + 4)) 512 oui 2500000 -b size=1024 -m reflink=0,rmapbt=0,finobt=0 & essai $((G + 5)) 512 "" 300000 -i size=1024 -d agcount=8 &
	essai $((G + 6)) 512 "" 2800000 -b size=1024 & essai $((G + 7)) 512 "" 9500000 -n size=16384 &
	wait
	OPS="promised 1500000 9000" essai $((G + 8)) 512 "" 4200000 -b size=1024 &
	OPS="promised 4000000 16000" essai $((G + 9)) 512 "" 14000000 &
	OPS="holes 3000 1024 9000" essai $((G + 12)) 512 "" 12500000 -b size=1024 &
	OPS="holes 1500 4096 16000" essai $((G + 13)) 512 "" 28500000 &
	wait
	OPS="promised 90000000 9000" EMIETTE=100000 essai $((G + 14)) 512 "" 1000000 -b size=1024 -m rmapbt=1 -d agcount=2 &
	OPS="promised 172000000 16000" EMIETTE=45000 essai $((G + 15)) 512 "" 1000000 &
	wait
	OPS="rounds $G 4096 190000000" TAILLE=320M DELAI=500 essai $((G + 16)) 512 "" "" &
	OPS="rounds $((G + 1)) 1024 190000000" TAILLE=320M DELAI=500 essai $((G + 17)) 512 "" "" -b size=1024 &
	wait
	OPS="cloned 18500000" essai $((G + 10)) 512 "" 20000000 -b size=1024 &
	OPS="cloned 10000000" essai $((G + 11)) 512 oui 20000000 &
	wait
	[ ! -e "$T/echec" ]; exit
fi
if [ -n "${MORCEAUX:-}" ]; then
	essai $G 512 "" 4000000 -b size=1024 & essai $((G + 1)) 512 "" 15000000 &
	essai $((G + 2)) 512 oui 3500000 -b size=1024 -m rmapbt=1 & essai $((G + 3)) 4096 "" 17000000 -s size=4096 -m rmapbt=1 &
	wait
	essai $((G + 4)) 512 oui 5000000 -b size=1024 -m reflink=0,rmapbt=0,finobt=0 & essai $((G + 5)) 512 "" "" -b size=1024 -d agcount=2 &
	wait
	[ ! -e "$T/echec" ]; exit
fi
# the disk changes under open files: nothing more may reach it (no cut: these files come and go)
if [ -z "${REFUS:-}${MASQUE:-}${FAIM:-}" ]; then
	ETRANGER=$COUPURES COUPURES=0
	OPS="strangers $G" essai $((G + 8)) 512 "" "" & OPS="strangers $((G + 1))" essai $((G + 9)) 4096 oui "" -s size=4096 -b size=4096 &
	OPS="strangers $((G + 2))" essai $((G + 10)) 512 "" "" -b size=1024 -m rmapbt=1 -d agcount=3 &
	wait
	COUPURES=$ETRANGER
fi
essai $G 512 "" "" & essai $((G + 1)) 512 "" "" -b size=1024 -m rmapbt=1 &
essai $((G + 2)) 4096 oui "" -s size=4096 & essai $((G + 3)) 512 oui "" -m reflink=0,rmapbt=0,finobt=0 &
wait
essai $((G + 4)) 512 "" 12000000 & essai $((G + 5)) 512 "" 3000000 -b size=1024 -m reflink=0,rmapbt=0 &
essai $((G + 6)) 512 oui 12000000 -m rmapbt=1 -d agcount=8 & essai $((G + 7)) 512 "" "" -n size=16384 -d agcount=2 &
wait
[ ! -e "$T/echec" ]
