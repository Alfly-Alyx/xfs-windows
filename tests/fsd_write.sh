#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Ecritures par openxfs.sys sans Windows (voir fsd.sh), verifiees par Linux, puis
# coupures de courant simulees. En root. NB : operations ; COUPURES ; GRAINE.
# GARDE=dossier : y laisser les fichiers des echecs.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/openxfs.XXXXXX") || exit 1
trap 'umount "$T"/*/mnt 2>/dev/null; rm -rf "${T:?}"' EXIT
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-openxfs}
WINE=/usr/lib/wine/wine64
[ -x $WINE ] || WINE=$(command -v wine64 || command -v wine)
NB=${NB:-900} COUPURES=${COUPURES:-20} G=${GRAINE:-1}
P="python3 $here/fsd_write.py"
cp "$here/../build/fsd_test.exe" "$here/../build/openxfs.sys" "$T" || exit 1
one()	# graine secteur externe place-libre options de mkfs
{
	local g=$1 sector=$2 ext=$3 left=$4 code; shift 4
	mkdir -p "$T/$g/mnt" "$T/$g/cut"; cd "$T/$g" || return 1
	$P ops "$g" "$NB" "$sector" >ops || return 1
	truncate -s 1G base.img
	mkfs.xfs -q "$@" base.img && mount -o loop base.img mnt || return 1
	PLEIN=$left $P prepare ops mnt; code=$?; umount mnt; [ $code = 0 ] || return 1
	cp --sparse=always base.img v.img
	env -i LANG=C.UTF-8 PATH="$PATH" HOME="$HOME" XDG_RUNTIME_DIR="$T/$g" WINEDEBUG=-all \
		WINEPREFIX="$WINEPREFIX" WINELOADER="$WINE" timeout ${DELAI:-100} "$WINE" ../fsd_test.exe \
		../openxfs.sys v.img ecrire ops trace "$sector" ${ext:+externe} >win.raw 2>err
	code=$?; tr -d '\r' <win.raw >win.log
	[ $code = 0 ] || { echo "code $code"; grep -av '^[HF] ' win.log | head -12; return 1; }
	$P check v.img ops win.log && $P cut base.img trace ops win.log cut "$g" "$COUPURES"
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
essai $G 512 "" "" & essai $((G + 1)) 512 "" "" -b size=1024 -m rmapbt=1 &
essai $((G + 2)) 4096 oui "" -s size=4096 & essai $((G + 3)) 512 oui "" -m reflink=0,rmapbt=0,finobt=0 &
wait
essai $((G + 4)) 512 "" 12000000 & essai $((G + 5)) 512 "" 3000000 -b size=1024 -m reflink=0,rmapbt=0 &
essai $((G + 6)) 512 oui 12000000 -m rmapbt=1 -d agcount=8 & essai $((G + 7)) 512 "" "" -n size=16384 -d agcount=2 &
wait
[ ! -e "$T/echec" ]
