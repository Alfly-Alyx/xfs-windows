#!/bin/bash
# Compare la lecture d'un volume par core/ (core_dump.exe, sous wine) a celle du
# noyau Linux : noms, inodes, tailles, dates, contenus et liens. En root.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/openxfs.XXXXXX") || exit 1
mkdir "$T/mnt" "$T/xdg"
trap 'umount "$T/mnt" 2>/dev/null; rm -rf "${T:?}"' EXIT
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-openxfs}
WINE=/usr/lib/wine/wine64
[ -x $WINE ] || WINE=$(command -v wine64 || command -v wine)
cp "$here/../build/core_dump.exe" "$T" || exit 1
cd "$T" || exit 1
pass=0 fail=0
dump()
{
	env -i LANG=C.UTF-8 PATH="$PATH" HOME="$HOME" XDG_RUNTIME_DIR="$T/xdg" WINEDEBUG=-all \
		WINEPREFIX="$WINEPREFIX" WINELOADER="$WINE" "$WINE" core_dump.exe v.img >win.raw 2>err
	code=$?
	tr -d '\r' <win.raw | sort >win.txt
}
ok() { pass=$((pass + 1)); echo "OK     $*"; }
ko() { fail=$((fail + 1)); echo "ECHEC  $*"; head -5 err; }

fill()	# remplit mnt avec toutes les formes de dossiers et de fichiers
{
	cd "$T/mnt" || exit 1
	local n i
	for n in 0 3 40 400 6000 $1; do
		mkdir "dossier$n"
		python3 -I - "dossier$n" "$n" <<-'P'
		import os, sys
		d, n = sys.argv[1], int(sys.argv[2])
		for i in range(n):
		    open(f"{d}/{'nom-assez-long-' * (i % 9)}{i}", "w").close()
		for i in range(0, n, 3):
		    os.unlink(f"{d}/{'nom-assez-long-' * (i % 9)}{i}")
		P
	done
	mkdir -p "é à/日本/..x"; echo bonjour >"é à/日本/Ünï.txt"; ln "é à/日本/Ünï.txt" lien-dur
	touch "$(printf 'n%.0s' {1..255})" 'CON' 'a:b*c?' 'point.' 'A' 'a'
	ln -s court lien; ln -s "$(printf 'x/%.0s' {1..500})" lien-long
	mkfifo tube; mknod nul c 1 3; mknod bloc b 8 1
	head -c 5000000 /dev/urandom >donnees; cp --reflink=always donnees reflink 2>/dev/null
	printf x | dd of=reflink bs=1 seek=1000000 conv=notrunc status=none
	truncate -s 300M creux; printf fin | dd of=creux bs=1 seek=299999997 conv=notrunc status=none
	fallocate -l 3M reserve; printf abc | dd of=reserve bs=1 seek=1000000 conv=notrunc status=none
	: >vide; printf 1 >un; printf 2 >apres-la-fin; fallocate -n -l 1M apres-la-fin
	python3 -I - <<-'P'
	import os
	f = open("fragments", "wb")
	for i in range(3000):
	    f.seek(i * 16384); f.write(bytes([i % 251]) * 4096)
	P
	for i in {1..40}; do setfattr -n "user.a$i" -v "$(printf 'v%.0s' {1..200})" donnees 2>/dev/null; done
	touch -d '1901-12-14' vieux; touch -d '2100-01-01 12:34:56.789' futur
	chown 1234:5678 un; chmod 4711 un
	cd "$T" || exit 1
}
compare()
{
	mount -o loop,ro v.img mnt || { ko "$1 : montage"; return; }
	python3 "$here/core_tree.py" mnt "$(blkid -p -o value -s LABEL v.img)" | sort >lin.txt
	umount mnt
	cp v.img avant.img 2>/dev/null; local s; s=$(sha256sum <v.img)
	dump
	if [ $code = 0 ] && cmp -s lin.txt win.txt; then
		ok "$1 : $(grep -c ^N win.txt) noms identiques"
	else
		ko "$1 (code $code)"; diff lin.txt win.txt | head -10
	fi
	[ "$s" = "$(sha256sum <v.img)" ] || ko "$1 : image modifiee"
	rm -f avant.img
}
volume()	# gros-dossier options de mkfs
{
	local big=$1; shift
	rm -f v.img; truncate -s 2G v.img
	mkfs.xfs -q "$@" v.img && mount -o loop v.img mnt || { ko "$* : preparation"; return; }
	(fill "$big"); umount mnt
	compare "${*:-defaut}"
}
# refus : code 10 + classe (xfs_core.h)
refuse() { dump; [ $code = $2 ] && ok "refus, $1" || ko "refus, $1 : code $code au lieu de $2"; }
if [ -z "${SEUL:-}" ]; then
volume 60000 -L Essai
volume 20000 -b size=1024
volume 20000 -n size=16384 -i size=1024
volume 6001 -b size=16384
volume 6001 -s size=4096 -m rmapbt=1 -d agcount=16
volume 6001 -m reflink=0,rmapbt=0,finobt=0,bigtime=0 -i sparse=0,nrext64=0 -n ftype=1

# --- v4 : ce noyau ne le monte pas, on compare aux fichiers d'origine
rm -rf src; mkdir -p src/d; head -c 300000 /dev/urandom >src/d/f; echo a >src/a
cat >proto <<P
x
0 0
d--755 0 0
a ---644 0 0 src/a
d d--755 0 0
f ---644 0 0 src/d/f
$
$
P
rm -f v.img; truncate -s 1G v.img; mkfs.xfs -q -m crc=0 -p proto v.img; dump
if [ $code = 0 ] && grep -q "$(sha1sum <src/d/f | cut -d' ' -f1)" win.txt &&
   grep -q "$(sha1sum <src/a | cut -d' ' -f1)" win.txt; then ok "format v4"; else ko "format v4 ($code)"; fi

# --- refus
rm -f v.img; truncate -s 1G v.img; refuse "image vide" 11
mkfs.ext4 -q -F v.img; refuse "ext4" 11
mkfs.xfs -q -f v.img; printf '\1' | dd of=v.img bs=1 seek=126 conv=notrunc status=none; refuse "formatage inacheve" 14
mkfs.xfs -q -f v.img; printf 'Z' | dd of=v.img bs=1 seek=110 conv=notrunc status=none; refuse "superbloc abime" 14
mkfs.xfs -q -f v.img; truncate -s 900M v.img; refuse "volume tronque" 14
rm -f v.img; truncate -s 1G v.img; mkfs.xfs -q -f v.img; xfs_db -x -c 'sb 0' -c 'write -d features_incompat 0x8000001b' v.img >/dev/null; refuse "option inconnue" 13
fi

# --- disque debranche sans demontage : Linux rejoue le journal sur une copie, le
# coeur le rejoue en memoire
debranche()	# graine duree processus drapeau options de mkfs
{
	local seed=$1 secs=$2 procs=$3 flag=$4 i s; shift 4
	rm -f v.img; truncate -s 2G v.img
	mkfs.xfs -q "$@" v.img && mount -o loop v.img mnt || { ko "$* : preparation"; return; }
	for ((i = 0; i < procs; i++)); do
		(cd / && exec python3 "$here/journal_workload.py" "$T/mnt" $((seed * 100 + i))) &
	done
	sleep "$secs"; xfs_io -x -c "shutdown $flag" mnt; wait; umount mnt
	s=$(sha256sum <v.img); cp --sparse=always v.img lin.img
	# lecture seule : Linux rejoue, mais garde les blocs reserves en fin de fichier
	local dev; dev=$(losetup -f --show lin.img)
	mount -o ro "$dev" mnt || { losetup -d "$dev"; ko "debranche $* : montage par Linux"; return; }
	python3 "$here/core_tree.py" mnt "$(blkid -p -o value -s LABEL lin.img)" | sort >lin.txt; umount mnt; losetup -d "$dev"
	dump
	if [ $code = 0 ] && cmp -s lin.txt win.txt && grep -q "rejoue en memoire" err; then
		ok "debranche $flag $* : $(grep -c ^N win.txt) noms identiques"
	else
		ko "debranche $flag $* (code $code)"; diff lin.txt win.txt | head -10
	fi
	[ "$s" = "$(sha256sum <v.img)" ] || ko "debranche $* : image modifiee"
}
debranche 1 3 2 ""
debranche 2 3 3 -f -m rmapbt=1
debranche 3 3 2 -f -b size=1024 -m rmapbt=1
debranche 4 3 2 "" -s size=4096
debranche 5 2 6 -f -n size=16384 -i size=1024 -d agcount=16
debranche 6 20 4 -f -l size=64m
rm -f v.img; truncate -s 1G v.img; mkfs.xfs -q v.img; mount -o loop v.img mnt; touch mnt/x; sync
cp --sparse=always v.img w.img; umount mnt; mv w.img v.img
xfs_db -x -c 'sb 0' -c 'write -d qflags 0x3' v.img >/dev/null; refuse "journal a rejouer avec quotas" 12

echo; echo "$pass reussis, $fail echoues"
[ $fail = 0 ]
