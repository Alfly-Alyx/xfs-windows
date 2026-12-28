#!/bin/bash
# Checks xfsfmt.dll, the VolFormat library, on volumes simulated by image files
# (tests/volume_mock.c). Same requirements as run.sh.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/xfs-windows.XXXXXX") || exit 1
mkdir "$T/mnt" "$T/xdg"
trap 'umount "$T/mnt" 2>/dev/null; rm -rf "${T:?}"' EXIT
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-xfs}
WINE=/usr/lib/wine/wine64
[ -x $WINE ] || WINE=$(command -v wine64 || command -v wine)
cp "$here"/../build/{xfsfmt_test.dll,volfmt_test.exe} "$T" || exit 1
cd "$T" || exit 1
pass=0 fail=0
QUICK=1 FORCE=2 FULL=0

# fmt "VAR=value ..." label block flags [cancel] [repetitions]
fmt()
{
	local e=$1; shift
	env -i LANG=C.UTF-8 PATH="$PATH" HOME="$HOME" XDG_RUNTIME_DIR="$T/xdg" WINEDEBUG=-all \
		WINEPREFIX="$WINEPREFIX" WINELOADER="$WINE" $e "$WINE" volfmt_test.exe \
		"Z:${T//\//\\}\\xfsfmt_test.dll" v.img "$@" >log 2>&1
	code=$(sed -n 's/^code=\([0-9]*\).*/\1/p' log | tr -d '\r')
}
ok() { pass=$((pass + 1)); echo "OK     $*"; }
ko() { fail=$((fail + 1)); echo "ECHEC  $*"; tail -5 log; }
check() { local n=$1; shift; if "$@" >>log 2>&1; then ok "$n"; else ko "$n"; fi; }
code_is() { [ "$code" = "$1" ] && ! grep -q "MOCK:\|RECUL" log; }
fresh() { rm -f v.img; truncate -s "$1" v.img; }
sum() { sha256sum <v.img; }
usable()
{
	[ "$code" = 0 ] || return 1
	xfs_repair -n -f v.img || return 1
	mount -o loop v.img mnt || return 1
	mkdir mnt/d && head -c 3000000 /dev/urandom >mnt/d/f
	local r=$?
	umount mnt && [ $r = 0 ] && xfs_repair -n -f v.img
}
no_fs() { [ -n "$code" ] && [ -z "$(blkid -p -o value -s TYPE v.img)" ]; }
field() { [ "$(xfs_db -f -r -c 'sb 0' -c "p $1" v.img)" = "$1 = $2" ]; }

good()	# size env label block flags expected-sector
{
	local n="$1 bloc=$4 ${2:-secteur 512} drapeaux=$5"
	fresh "$1"; fmt "$2" "$3" "$4" "$5"
	check "$n : code 0, 100 %" eval 'code_is 0 && grep -q "progression=100" log'
	check "$n : etiquette, bloc, secteur" eval \
		'[ "$(blkid -p -o value -s LABEL v.img)" = "'"$3"'" ] && field blocksize '"$([ "$4" = 0 ] && echo 4096 || echo "$4")"' && field sectsize '"$6"
	check "$n : xfs_repair, montage, ecriture" usable
}
good 300M "" "" 0 $QUICK 512
good 1G "" "XFS Windows" 0 $QUICK 512
good 1G "" "abcdefghijkl" 1024 $QUICK 512
good 1G "" "é1" 2048 $QUICK 512
good 1G "" "b" 65536 $QUICK 512
good 1G MOCK_SECTOR=4096 "s4k" 0 $QUICK 4096
good 1G MOCK_SECTOR=4096 "s4k" 16384 $QUICK 4096
good 1G "" "full" 0 $FULL 512
good 8T "" "grand" 0 $QUICK 512
good 1073742336 "" "impair" 0 $QUICK 512

# --- BitLocker: parts of the volume that can't be written, in a file that nobody can change
areas()	# size block flags "MOCK_AREAS value"
{
	local n="zones reservees, $1 bloc=$2 drapeaux=$3 $4" r=0 a
	fresh "$1"; fmt "MOCK_AREAS=$4" zones "$2" "$3"
	check "$n : code 0" code_is 0
	mount -o loop v.img mnt || { ko "$n : montage"; return; }
	xfs_io -r -c 'fiemap -v' mnt/.bitlocker-reserved >map
	python3 - "$4" <<-'E' || r=1
	import re, sys
	have = []
	for l in open("map"):
	    m = re.search(r"\]: +(\d+)\.\.(\d+) ", l)
	    if m: have.append((int(m[1]) * 512, (int(m[2]) + 1) * 512))
	for a in sys.argv[1].split(","):
	    off, n = map(int, a.split(":"))
	    while n > 0:
	        part = [h for h in have if h[0] <= off < h[1]]
	        if not part: sys.exit("absent : %d" % off)
	        n -= part[0][1] - off; off = part[0][1]
	E
	check "$n : zones dans le fichier" [ $r = 0 ]
	check "$n : fichier protege" eval '! rm -f mnt/.bitlocker-reserved && ! (echo x >mnt/.bitlocker-reserved) && python3 -c "import os; assert os.getxattr(\"mnt/.bitlocker-reserved\", \"user.DOSATTRIB\") == b\"0x6\""'
	umount mnt
	case $1 in *[MG]) [ ${#1} -lt 4 ] || [ "${1%M}" != "$1" ] || return;; *) return;; esac
	# fill the volume: the areas must stay as they were
	for a in ${4//,/ }; do printf 'zone intacte' | dd of=v.img bs=1 seek="${a%:*}" conv=notrunc status=none; done
	mount -o loop v.img mnt; head -c 100G /dev/zero 2>/dev/null | tr '\0' z >mnt/plein; umount mnt
	r=0; for a in ${4//,/ }; do [ "$(dd if=v.img bs=1 skip="${a%:*}" count=12 status=none)" = "zone intacte" ] || r=1; done
	check "$n : intactes sur un volume plein" [ $r = 0 ]
	check "$n : xfs_repair" xfs_repair -n -f v.img
}
areas 599M 4096 $QUICK 67043328:73728,145338368:65536,223633408:65536
areas 599M 4096 $FULL 67043328:73728,145338368:65536,223633408:65536
areas 400M 1024 $QUICK 104857600:65536,209719296:8192,314572800:73728
areas 1G 65536 $QUICK 268500992:65536,536870912:65536,805306368:73728
areas 600G 4096 $QUICK 67043328:73728,161061273600:65536,322122547200:65536
areas 6T 4096 $QUICK 67043328:73728,1099511623680:65536,3298534883328:65536
areas 2G 2048 $FULL 536870912:65536,1073741824:73728,1610612736:65536
fresh 1G; fmt MOCK_AREAS=65536:65536 x 0 $QUICK
check "zone reservee trop pres du debut : refus" eval 'code_is 50 && no_fs'

# --- volumes that contained another filesystem
over()	# name command...
{
	local n=$1; shift
	fresh 1G; "$@" v.img >log 2>&1 || { ko "ancien $n"; return; }
	fmt "" "neuf" 0 $QUICK
	check "sur $n : code 0" code_is 0
	check "sur $n : seule signature XFS" [ "$(wipefs -n --noheadings -O TYPE v.img | tr -d ' ')" = xfs ]
	check "sur $n : utilisable" usable
}
command -v mkfs.vfat >/dev/null && over FAT32 mkfs.vfat -F 32
command -v mkfs.exfat >/dev/null && over exFAT mkfs.exfat
command -v mkfs.ntfs >/dev/null && over NTFS mkfs.ntfs -F -Q
over ext4 mkfs.ext4 -q -F
over swap mkswap
over XFS mkfs.xfs -q -f -b size=1024 -d agcount=8
# an old XFS with 512-byte sectors on a disk with 4096-byte sectors
fresh 1G; mkfs.xfs -q -s size=512 -b size=1024 -d agcount=7 v.img
fmt MOCK_SECTOR=4096 x 0 $QUICK
check "sur XFS 512, secteur 4096" code_is 0
check "sur XFS 512, secteur 4096 : utilisable" usable
# an old XFS larger than the current volume
fresh 4G; mkfs.xfs -q v.img; truncate -s 1G v.img
fmt "" x 0 $QUICK
check "sur XFS tronque" code_is 0
check "sur XFS tronque : utilisable" usable

# --- full format: nothing remains of the old content
fresh 320M; tr '\0' 'Z' </dev/zero | dd of=v.img bs=1M count=320 iflag=fullblock conv=notrunc status=none
fmt "" x 0 $FULL
check "complet : ancien contenu efface" eval 'code_is 0 && ! grep -qa ZZZZZZZZ v.img'

# --- refusals without writing anything
refuse()	# name code env label block flags
{
	local n=$1 want=$2 before; shift 2
	before=$(sum); fmt "$@"
	check "refus, $n : code $want, volume intact" eval \
		"code_is $want && [ '$before' = \"\$(sum)\" ]"
}
fresh 1G; mkfs.ext4 -q -F v.img
refuse "volume utilise" 5 MOCK_BUSY=1 x 0 $QUICK
refuse "etiquette de 13 octets" 154 "" abcdefghijklm 0 $QUICK
refuse "etiquette de 13 octets en UTF-8" 154 "" "ééééééé" 0 $QUICK
refuse "bloc de 512" 87 "" x 512 $QUICK
refuse "bloc de 3000" 87 "" x 3000 $QUICK
refuse "bloc de 128 Kio" 87 "" x 131072 $QUICK
refuse "bloc plus petit que le secteur" 87 MOCK_SECTOR=4096 x 1024 $QUICK
refuse "annulation immediate" 1223 "" x 0 $QUICK -1
fmt MOCK_BUSY=1 x 0 $((QUICK | FORCE))
check "volume utilise, force : code 0" code_is 0
fresh 299M; refuse "volume de 299 Mio" 112 "" x 0 $QUICK

# --- interruptions: never a volume that looks like XFS
for p in 1 50 90 96; do
	for f in $QUICK $FULL; do
		# a quick format of 1 GiB ends before 96 %
		[ $p = 96 ] && [ $f = $QUICK ] && continue
		fresh 1G; mkfs.xfs -q -f v.img; fmt "" x 0 $f $p
		check "annule a $p %, drapeaux=$f : code 1223, aucun systeme de fichiers" \
			eval 'code_is 1223 && no_fs'
	done
done
fresh 1G; fmt "" x 0 $QUICK
last=$(sed -n 's/^ecritures=\([0-9]*\).*/\1/p' log)
for w in 1 2 3 10 $((last / 2)) $((last - 1)) $last; do
	fresh 1G; mkfs.ext4 -q -F v.img; fmt MOCK_FAIL=$w x 0 $QUICK
	# write 1 fails before any change: the old content remains
	[ $w = 1 ] && t='code_is 29' || t='code_is 29 && no_fs'
	check "panne a l'ecriture $w/$last : code 29" eval "$t"
done
fresh 1G; fmt "" x 0 $QUICK
check "nouvel essai apres une panne" usable
fresh 1G; fmt "" x 0 $QUICK 0 10
check "10 formatages dans le meme processus" code_is 0

echo; echo "$pass reussis, $fail echoues"
[ $fail = 0 ]
