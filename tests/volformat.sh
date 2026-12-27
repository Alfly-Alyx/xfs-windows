#!/bin/bash
# Controle xfsfmt.dll, la bibliotheque de VolFormat, sur des volumes simules par
# des fichiers image (tests/volume_mock.c). Memes besoins que run.sh.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/openxfs.XXXXXX") || exit 1
mkdir "$T/mnt" "$T/xdg"
trap 'umount "$T/mnt" 2>/dev/null; rm -rf "${T:?}"' EXIT
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-openxfs}
WINE=/usr/lib/wine/wine64
[ -x $WINE ] || WINE=$(command -v wine64 || command -v wine)
cp "$here"/../build/{xfsfmt_test.dll,volfmt_test.exe} "$T" || exit 1
cd "$T" || exit 1
pass=0 fail=0
QUICK=1 FORCE=2 FULL=0

# fmt "VAR=valeur ..." etiquette bloc drapeaux [annulation] [repetitions]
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

good()	# taille env etiquette bloc drapeaux secteur-attendu
{
	local n="$1 bloc=$4 ${2:-secteur 512} drapeaux=$5"
	fresh "$1"; fmt "$2" "$3" "$4" "$5"
	check "$n : code 0, 100 %" eval 'code_is 0 && grep -q "progression=100" log'
	check "$n : etiquette, bloc, secteur" eval \
		'[ "$(blkid -p -o value -s LABEL v.img)" = "'"$3"'" ] && field blocksize '"$([ "$4" = 0 ] && echo 4096 || echo "$4")"' && field sectsize '"$6"
	check "$n : xfs_repair, montage, ecriture" usable
}
good 300M "" "" 0 $QUICK 512
good 1G "" "openXFS" 0 $QUICK 512
good 1G "" "abcdefghijkl" 1024 $QUICK 512
good 1G "" "é1" 2048 $QUICK 512
good 1G "" "b" 65536 $QUICK 512
good 1G MOCK_SECTOR=4096 "s4k" 0 $QUICK 4096
good 1G MOCK_SECTOR=4096 "s4k" 16384 $QUICK 4096
good 1G "" "full" 0 $FULL 512
good 8T "" "grand" 0 $QUICK 512
good 1073742336 "" "impair" 0 $QUICK 512

# --- volumes qui contenaient un autre systeme de fichiers
over()	# nom commande...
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
# un ancien XFS a secteurs de 512 sur un disque a secteurs de 4096
fresh 1G; mkfs.xfs -q -s size=512 -b size=1024 -d agcount=7 v.img
fmt MOCK_SECTOR=4096 x 0 $QUICK
check "sur XFS 512, secteur 4096" code_is 0
check "sur XFS 512, secteur 4096 : utilisable" usable
# un ancien XFS plus grand que le volume actuel
fresh 4G; mkfs.xfs -q v.img; truncate -s 1G v.img
fmt "" x 0 $QUICK
check "sur XFS tronque" code_is 0
check "sur XFS tronque : utilisable" usable

# --- formatage complet : rien ne reste de l'ancien contenu
fresh 320M; tr '\0' 'Z' </dev/zero | dd of=v.img bs=1M count=320 iflag=fullblock conv=notrunc status=none
fmt "" x 0 $FULL
check "complet : ancien contenu efface" eval 'code_is 0 && ! grep -qa ZZZZZZZZ v.img'

# --- refus sans rien ecrire
refuse()	# nom code env etiquette bloc drapeaux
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

# --- interruptions : jamais un volume qui ressemble a XFS
for p in 1 50 90 96; do
	for f in $QUICK $FULL; do
		# un formatage rapide de 1 Gio finit avant 96 %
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
	# l'ecriture 1 echoue avant tout changement : l'ancien contenu reste
	[ $w = 1 ] && t='code_is 29' || t='code_is 29 && no_fs'
	check "panne a l'ecriture $w/$last : code 29" eval "$t"
done
fresh 1G; fmt "" x 0 $QUICK
check "nouvel essai apres une panne" usable
fresh 1G; fmt "" x 0 $QUICK 0 10
check "10 formatages dans le meme processus" code_is 0

echo; echo "$pass reussis, $fail echoues"
[ $fail = 0 ]
