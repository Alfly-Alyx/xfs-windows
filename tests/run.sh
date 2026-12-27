#!/bin/bash
# Controle les executables Windows avec les outils et le noyau Linux.
# A lancer en root sous Linux : xfsprogs 6.6, wine et le module xfs requis.
# N'ecrit que dans des fichiers image d'un dossier temporaire.
set -u
here=$(cd "$(dirname "$0")" && pwd)
build=$here/../build
T=$(mktemp -d "${TMPDIR:-/tmp}/openxfs.XXXXXX") || exit 1
mkdir "$T/mnt" "$T/xdg"
trap 'umount "$T/mnt" 2>/dev/null; rm -rf "${T:?}"' EXIT
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-openxfs}
WINE=/usr/lib/wine/wine64
[ -x $WINE ] || WINE=$(command -v wine64 || command -v wine)
UUID=0a1b2c3d-1111-4222-8333-444455556666
pass=0 fail=0

win()
{
	local exe=$1; shift
	env -i PATH="$PATH" HOME="$HOME" XDG_RUNTIME_DIR="$T/xdg" WINEDEBUG=-all \
		WINEPREFIX="$WINEPREFIX" WINELOADER="$WINE" "$WINE" "$build/$exe" "$@"
}
# Les outils Windows recoivent un nom relatif au dossier temporaire.
wmkfs()   { (cd "$T" && win mkfs.xfs.exe "$@"); }
wrepair() { (cd "$T" && win xfs_repair.exe "$@"); }
clean_images() { rm -f "${T:?}"/*.img; }
ok()    { pass=$((pass + 1)); echo "OK     $*"; }
ko()    { fail=$((fail + 1)); echo "ECHEC  $*"; tail -5 "$T/log"; }
check() { local n=$1; shift; if "$@" >"$T/log" 2>&1; then ok "$n"; else ko "$n"; fi; }
mount_ro() { mount -o loop,ro "$1" "$T/mnt"; }
hashes()   { (cd "$T/mnt" && find . -type f -print0 | sort -z | xargs -0 sha256sum); }

write_ok()
{
	mount -o loop "$1" "$T/mnt" || return 1
	mkdir "$T/mnt/d" && head -c 3000000 /dev/urandom >"$T/mnt/d/f"
	local r=$?
	umount "$T/mnt" && [ $r = 0 ] && xfs_repair -n -f "$1"
}

# --- mkfs : comparaison avec le mkfs Linux, relecture, montage et ecriture
mkfs_case()
{
	local size=$1; shift
	local n="mkfs $size${*:+ $*}" i="$T/w.img"
	# Ubuntu desactive nrext64 par defaut, pas xfsprogs : on l'impose.
	case "$*" in *nrext64*|*crc=0*) ;; *) set -- -i nrext64=1 "$@";; esac
	clean_images
	truncate -s "$size" "$i" "$T"/l{1,2,3}.img
	mkfs.xfs -q -m uuid=$UUID "$@" "$T/l1.img" >"$T/log" 2>&1 || { ko "$n (reference)"; return; }
	sleep 5
	mkfs.xfs -q -m uuid=$UUID "$@" "$T/l2.img" >/dev/null 2>&1
	wmkfs -q -m uuid=$UUID "$@" w.img >"$T/log" 2>&1 || { ko "$n"; return; }
	mkfs.xfs -q -m uuid=$UUID "$@" "$T/l3.img" >/dev/null 2>&1
	check "$n : identique a Linux" python3 -I "$here/compare.py" "$i" "$T"/l{1,2,3}.img
	check "$n : xfs_repair -n Linux" xfs_repair -n -f "$i"
	check "$n : xfs_repair -n Windows" wrepair -n w.img
	# Le noyau de test peut etre compile sans l'ancien format V4 (crc=0).
	if [[ "$*" == *crc=0* ]] && ! mount_ro "$T/l1.img" 2>/dev/null; then
		echo "SAUTE  $n : ce noyau ne monte pas le format V4"
		return
	fi
	umount "$T/mnt" 2>/dev/null
	check "$n : montage et ecriture Linux" write_ok "$i"
}
mkfs_case 300M
mkfs_case 1G
mkfs_case 20G
mkfs_case 8T
mkfs_case 1G -b size=1024
mkfs_case 1G -b size=65536
mkfs_case 1G -s size=4096
mkfs_case 1G -n size=16384 -i size=1024
mkfs_case 1G -m reflink=0,rmapbt=0 -i nrext64=0
mkfs_case 1G -m crc=0
mkfs_case 4G -d su=64k,sw=4 -l su=64k
mkfs_case 8G -L openxfs -d agcount=16

# --- mkfs -p : fichiers copies dans l'image a la creation
clean_images
head -c 5000000 /dev/urandom >"$T/gros"; printf bonjour >"$T/petit"
cat >"$T/proto" <<'P'
/
0 0
d--755 0 0
petit ---644 0 0 petit
gros ---600 1000 1000 gros
lien l--777 0 0 petit
sous d--755 0 0
autre ---644 0 0 petit
$
$
P
proto()
{
	truncate -s 1G "$T/p.img"
	wmkfs -q -p proto p.img && xfs_repair -n -f "$T/p.img" && mount_ro "$T/p.img" || return 1
	cmp "$T/gros" "$T/mnt/gros" && cmp "$T/petit" "$T/mnt/sous/autre" &&
	[ "$(readlink "$T/mnt/lien")" = petit ] &&
	[ "$(stat -c %u:%a "$T/mnt/gros")" = 1000:600 ]
	local r=$?
	umount "$T/mnt"; return $r
}
check "mkfs -p : fichiers relus par Linux" proto

# --- xfs_repair : image remplie par le noyau Linux, puis abimee
clean_images
truncate -s 2G "$T/base.img"
mkfs.xfs -q -m uuid=$UUID "$T/base.img"
mount -o loop "$T/base.img" "$T/mnt" || exit 1
for d in $(seq 40); do
	mkdir "$T/mnt/d$d"
	for f in $(seq 50); do head -c $((d * f * 37)) /dev/urandom >"$T/mnt/d$d/f$f"; done
done
mkdir "$T/mnt/grand"
(cd "$T/mnt/grand" && seq -f 'fichier-au-nom-assez-long-%g' 8000 | xargs touch)
head -c 60000000 /dev/urandom >"$T/mnt/gros"
cp --reflink=always "$T/mnt/gros" "$T/mnt/clone"
ln "$T/mnt/gros" "$T/mnt/dur"; ln -s gros "$T/mnt/symb"
grand=$(stat -c %i "$T/mnt/grand")
root=$(stat -c %i "$T/mnt")
hashes >"$T/sommes"
umount "$T/mnt"

sums() { mount_ro "$1" || return 1; hashes | cmp - "$T/sommes"; local r=$?; umount "$T/mnt"; return $r; }
copy() { cp --sparse=always "$T/$1" "$T/$2"; }

copy base.img w.img
check "repair : image Linux saine, -n" wrepair -n w.img
check "repair : image Linux saine, reparation" wrepair w.img
check "repair : image Linux saine, fichiers intacts" sums "$T/w.img"

# $1 nom, $2 fichiers attendus intacts (1/0), le reste : commandes xfs_db
damage()
{
	local n="repair, $1" keep=$2 c a=() l w rl rw; shift 2
	for c in "$@"; do a+=(-c "$c"); done
	copy base.img w.img
	xfs_db -x "${a[@]}" "$T/w.img" >"$T/log" 2>&1
	xfs_repair -n -f "$T/w.img" >/dev/null 2>&1 && { ko "$n (degat sans effet)"; return; }
	copy w.img l.img
	xfs_repair -f "$T/l.img" >/dev/null 2>&1; rl=$?
	wrepair w.img >"$T/log" 2>&1; rw=$?
	[ $rl = $rw ] || { ko "$n : code $rw au lieu de $rl"; return; }
	check "$n : Linux la juge saine" xfs_repair -n -f "$T/w.img"
	mount_ro "$T/l.img" && { l=$(hashes | sha256sum); umount "$T/mnt"; }
	mount_ro "$T/w.img" && { w=$(hashes | sha256sum); umount "$T/mnt"; }
	if [ -n "${l:-}" ] && [ "$l" = "${w:-}" ]; then
		ok "$n : meme contenu que la reparation Linux"
	else
		ko "$n : contenu different de la reparation Linux"
	fi
	[ "$keep" = 0 ] || check "$n : tous les fichiers intacts" sums "$T/w.img"
}
damage "superbloc principal efface" 1 "sb 0" "write -d magicnum 0"
damage "compteurs du superbloc" 1 "sb 0" "write -d fdblocks 5"
damage "AGF 0" 1 "agf 0" "write -d magicnum 0" "write -d freeblks 1"
damage "AGI 1" 1 "agi 1" "write -d magicnum 0" "write -d root 99999"
damage "arbre d'espace libre" 1 "agf 1" "addr bnoroot" "write -d magic 0"
damage "arbre des inodes" 1 "agi 0" "addr root" "write -d magic 0"
damage "arbre rmap" 1 "agf 0" "addr rmaproot" "write -d magic 0"
damage "inode racine" 0 "inode $root" "write -d core.mode 0"
damage "bloc d'un grand repertoire" 0 "inode $grand" "dblock 0" "write -d dhdr.hdr.magic 0"

# --- journal non rejoue : refus attendu, sans toucher a l'image
copy base.img w.img
mount -o loop "$T/w.img" "$T/mnt"
mkdir "$T/mnt/nouveau"; touch "$T/mnt/nouveau/"{a,b,c}
xfs_io -x -c "shutdown -f" "$T/mnt"; umount "$T/mnt"
sha256sum "$T/w.img" >"$T/avant"
xfs_repair -f "$T/w.img" >/dev/null 2>&1; rl=$?
wrepair w.img >"$T/log" 2>&1; rw=$?
if [ $rl = 2 ] && [ $rw = 2 ]; then ok "journal non rejoue : refus"
else ko "journal non rejoue : code Linux $rl, Windows $rw"; fi
check "journal non rejoue : image inchangee" sha256sum -c "$T/avant"

# --- reparation au-dela de 4 Gio : AGF et AGI du dernier groupe d'une image de 8 Tio
clean_images
truncate -s 8T "$T/w.img"
mkfs.xfs -q "$T/w.img"
last=$(($(xfs_db -r -c "sb 0" -c "p agcount" "$T/w.img" | awk '{print $3}') - 1))
xfs_db -x -c "agf $last" -c "write -d magicnum 0" -c "agi $last" -c "write -d magicnum 0" "$T/w.img" >/dev/null 2>&1
if xfs_repair -n -f "$T/w.img" >"$T/log" 2>&1; then ko "repair 8T (degat sans effet)"
else
	check "repair 8T, groupe $last : reparation Windows" wrepair w.img
	check "repair 8T, groupe $last : Linux la juge saine" xfs_repair -n -f "$T/w.img"
fi

# --- garde-fous
truncate -s 1G "$T/x.img"; echo donnees | dd of="$T/x.img" conv=notrunc 2>/dev/null
if wmkfs -q x.img >"$T/log" 2>&1; then ko "image non vide sans -f"
else ok "image non vide refusee sans -f"; fi
check "disques et volumes refuses a l'ouverture" win open_test.exe

echo; echo "$pass reussis, $fail echoues"
[ $fail = 0 ]
