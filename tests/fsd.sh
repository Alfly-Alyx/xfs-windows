#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Tests xfsfsd.sys without Windows: tests/fsd loads it in a program (under
# wine) and sends it the same requests as Windows. What it shows is compared
# with the Linux kernel. As root.
# PARTIE: arbre, regles, luks or abimes (default: all); DEBUT and ABIMES: seeds.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/xfs-windows.XXXXXX") || exit 1
mkdir "$T/mnt" "$T/xdg"
trap 'umount "$T/mnt" 2>/dev/null; rm -rf "${T:?}"' EXIT
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-xfs}
WINE=/usr/lib/wine/wine64
[ -x $WINE ] || WINE=$(command -v wine64 || command -v wine)
cp "$here/../build/fsd_test.exe" "$here/../build/xfsfsd.sys" "$here"/../build/{xfsfmt_test.dll,volfmt_test.exe} "$T" || exit 1
cd "$T" || exit 1
pass=0 fail=0
fsd()	# test [4 KiB sectors]
{
	env -i LANG=C.UTF-8 PATH="$PATH" ${BITLOCKER:+BITLOCKER="$BITLOCKER"} ${TOGO:+TOGO="$TOGO"} HOME="$HOME" XDG_RUNTIME_DIR="$T/xdg" WINEDEBUG=-all ${GARDE_MEMOIRE:+GARDE_MEMOIRE=1} \
		WINEPREFIX="$WINEPREFIX" WINELOADER="$WINE" timeout ${DELAI:-120} "$WINE" fsd_test.exe xfsfsd.sys v.img "$@" >win.raw 2>err
	code=$?
	tr -d '\r' <win.raw >win.log
	grep -a '^[VDFL] ' win.log | sort >win.txt
}
ok() { pass=$((pass + 1)); echo "OK     $*"; }
ko() { fail=$((fail + 1)); echo "ECHEC  $*"; grep -av '^[VDFL] ' win.log | head -${LIGNES:-15}; }
. "$here/fill.sh"
sain() { grep -aq '^# abime : 0, signale 0 fois, alerte 0 fois' win.log; }
abime() { grep -aq "^# abime : 1, signale 1 fois, alerte $1 fois" win.log; }	# 0: Windows looks at the arrival of the disk
volume()	# large-directory sector mkfs options
{
	local big=$1 sector=$2 s; shift 2
	rm -f v.img; truncate -s 2G v.img
	mkfs.xfs -q "$@" v.img && mount -o loop v.img mnt || { ko "$* : preparation"; return; }
	(fill "$big"; cd mnt || exit; ln -s /dossier3 absolu; ln -s ../é\ à/../dossier3/. detour
	 ln -s boucle boucle; ln -s absolu/0 par-un-lien; ln -s vide/x impossible)
	python3 "$here/fsd_tree.py" mnt "$(blkid -p -o value -s LABEL "$(findmnt -no SOURCE mnt)")" | sort >lin.txt
	umount mnt
	s=$(sha256sum <v.img)
	if [ "$sector" = 4096 ]; then fsd arbre 4096; else fsd arbre; fi
	if [ $code = 0 ] && cmp -s lin.txt win.txt && sain; then
		ok "arbre, ${*:-defaut} : $(wc -l <win.txt) noms ;$(grep -a '^# pile' win.log | tr -d '#')"
	else
		ko "arbre, $* (code $code)"; diff lin.txt win.txt | cut -c1-300 | head -10
	fi
	[ "$s" = "$(sha256sum <v.img)" ] || ko "$* : image modifiee"
}
partie() { [ -z "${PARTIE:-}" ] || [ "$PARTIE" = "$1" ]; }
if partie arbre; then
volume 60000 512 -L Essai
volume 6001 512 -b size=1024 -n size=16384
volume 6001 4096 -s size=4096 -m rmapbt=1 -d agcount=16
[ -n "${GARDE:-}" ] && cp --sparse=always v.img lin.txt win.txt win.log "$GARDE"

fi
if partie luks && command -v cryptsetup >/dev/null; then
luks()	# what, cipher bits sector [4K disk], mkfs options...
{
	local cipher=$1 bits=$2 sector=$3 k4=$4 at s; shift 4
	rm -f c.img; truncate -s 320M c.img; mkfs.xfs -q -L Chiffre "$@" c.img && mount -o loop c.img mnt || { ko "LUKS $cipher : preparation"; return; }
	fill 300; mkdir -p mnt/dossier; head -c 9000 /dev/urandom >mnt/dossier/fichier; python3 "$here/fsd_tree.py" mnt Chiffre | sort >lin.txt; umount mnt
	rm -f v.img; truncate -s 340M v.img; head -c $((bits / 8)) /dev/urandom >lk; echo -n secret >mdp
	cryptsetup luksFormat -q --type luks2 --cipher "$cipher" --key-size "$bits" --sector-size "$sector" --volume-key-file lk --pbkdf pbkdf2 --pbkdf-force-iterations 1000 v.img mdp 2>/dev/null
	at=$(cryptsetup luksDump v.img | awk '/offset:/ { print $2; exit }'); python3 "$here/luks_encrypt.py" v.img c.img "$at" "$cipher" "$sector" lk
	cp "$here/../build/luks_test.exe" .; env -i PATH="$PATH" HOME="$HOME" WINEDEBUG=-all WINEPREFIX="$WINEPREFIX" WINELOADER="$WINE" "$WINE" luks_test.exe v.img mdp d.img cle >/dev/null 2>&1
	cmp -n 320M c.img d.img || ko "LUKS $cipher : contenu"
	s=$(sha256sum <v.img); if [ "$k4" = 4096 ]; then fsd unlock cle 4096; else fsd unlock cle; fi
	if [ $code = 0 ] && cmp -s lin.txt win.txt; then ok "LUKS $cipher $bits, secteurs $sector, disque ${k4} : $(wc -l <win.txt) noms ;$(grep -a refusees win.log | tr -d '#')"
	else ko "LUKS $cipher (code $code)"; diff lin.txt win.txt | head -5; fi
	[ "$s" = "$(sha256sum <v.img)" ] || ko "LUKS $cipher : image modifiee"
}
luks aes-xts-plain64 512 4096 512
luks aes-xts-plain64 256 512 512 -b size=1024
luks aes-cbc-essiv:sha256 256 512 512
luks aes-xts-plain64 512 4096 4096 -s size=4096
# the same in a logical volume of LVM, in several pieces out of order
if command -v lvcreate >/dev/null; then
	rm -f c.img p.img; truncate -s 700M p.img; dev=$(losetup -f --show p.img)
	{ lvm_() { "$@" --driverloaded n --config 'devices{use_devicesfile=0} backup{backup=0 archive=0}'; }
	lvm_ pvcreate "$dev"; lvm_ vgcreate -s 1M fedora "$dev"; lvm_ lvcreate -y -an -Zn -Wn -L 101M -n swap fedora; lvm_ lvcreate -y -an -Zn -Wn -L 7M -n root fedora
	for i in 5 60 1 150; do lvm_ lvcreate -y -an -Zn -Wn -L 1M -n "t$i" fedora; lvm_ lvextend -L "+${i}M" fedora/root; done
	lvm_ lvremove -y fedora/swap; lvm_ lvextend -L 320M fedora/root; } >lvm.log 2>&1
	places=$("$here/lvm_places.sh" "$dev" fedora/root); at=0
	truncate -s 320M c.img; mkfs.xfs -q -L Chiffre c.img; mount -o loop c.img mnt; fill 300; mkdir -p mnt/dossier; head -c 9000 /dev/urandom >mnt/dossier/fichier; python3 "$here/fsd_tree.py" mnt Chiffre | sort >lin.txt; umount mnt
	for p in $places; do dd if=c.img of="$dev" bs=1M iflag=skip_bytes,count_bytes oflag=seek_bytes skip=$((at * 512)) count=$((${p#*+} * 512)) seek=$((${p%+*} * 512)) conv=notrunc status=none; at=$((at + ${p#*+})); done
	losetup -d "$dev"; rm -f v.img; truncate -s 720M v.img; head -c 64 /dev/urandom >lk
	cryptsetup luksFormat -q --type luks2 --cipher aes-xts-plain64 --key-size 512 --sector-size 4096 --volume-key-file lk --pbkdf pbkdf2 --pbkdf-force-iterations 1000 v.img mdp 2>/dev/null
	at=$(cryptsetup luksDump v.img | awk '/offset:/ { print $2; exit }'); python3 "$here/luks_encrypt.py" v.img p.img "$at" aes-xts-plain64 4096 lk
	env -i PATH="$PATH" HOME="$HOME" WINEDEBUG=-all WINEPREFIX="$WINEPREFIX" WINELOADER="$WINE" "$WINE" luks_test.exe v.img mdp d.img cle fedora/root >/dev/null 2>&1 || ko "LUKS et LVM : volume introuvable"
	s=$(sha256sum <v.img); fsd unlock cle
	if [ $code = 0 ] && cmp -s lin.txt win.txt; then ok "LUKS et LVM, $(echo "$places" | wc -w) morceaux : $(wc -l <win.txt) noms ;$(grep -a refusees win.log | tr -d '#')"
	else ko "LUKS et LVM (code $code)"; diff lin.txt win.txt | head -5; fi
	[ "$s" = "$(sha256sum <v.img)" ] || ko "LUKS et LVM : image modifiee"
fi
fi
if partie regles; then
# disk cut off: the driver replays the journal in memory
rm -f v.img; truncate -s 2G v.img; mkfs.xfs -q -m rmapbt=1 v.img; mount -o loop v.img mnt
for i in 1 2; do (cd / && exec python3 "$here/journal_workload.py" "$T/mnt" $i) & done
sleep 2; xfs_io -x -c "shutdown -f" mnt; wait; umount mnt
cp --sparse=always v.img lin.img; dev=$(losetup -f --show lin.img); mount -o ro "$dev" mnt
python3 "$here/fsd_tree.py" mnt "" | sort >lin.txt; umount mnt; losetup -d "$dev"; s=$(sha256sum <v.img)
fsd arbre
if [ $code = 0 ] && cmp -s lin.txt win.txt && sain && [ "$s" = "$(sha256sum <v.img)" ]; then
	ok "disque debranche : $(wc -l <win.txt) noms"
else
	ko "disque debranche (code $code)"; diff lin.txt win.txt | cut -c1-300 | head
fi

rm -f v.img; truncate -s 300M v.img; mkfs.xfs -q -L Regles v.img; mount -o loop v.img mnt
(cd mnt; echo grand >A; echo petit >a; mkdir dossier; seq 5000 >dossier/fichier; ln -s dossier lien); umount mnt
# a repair is offered for a damaged volume, and only then
cp v.img sain.img; fsd arbre; sain && ok "volume sain : rien a reparer" || ko "volume sain"
ino=$(xfs_db -r -c 'sb 0' -c 'p rootino' v.img | sed 's/.*= //')
xfs_db -x -c "inode $ino" -c 'write -c core.format 7' v.img >/dev/null 2>&1; fsd arbre
abime 0 && ok "racine illisible : reparation proposee" || ko "racine illisible (code $code)"
grep -aq "unreadable XFS volume" win.log && ok "racine illisible : monte vide" || ko "racine illisible, montage"
cp sain.img v.img; ino=$(xfs_db -r -c 'path /dossier' -c 'inode' v.img | sed -n 's/.*inode number is \([0-9]*\).*/\1/p')
xfs_db -x -c "inode $ino" -c 'write -c core.format 7' v.img >/dev/null 2>&1; fsd arbre
abime 1 && ok "dossier illisible : reparation proposee" || ko "dossier illisible (code $code)"
cp sain.img v.img; xfs_db -x -c 'sb 0' -c 'write -d features_incompat 0x1b' v.img >/dev/null 2>&1; fsd arbre
abime 0 && ok "reparation interrompue : reparation proposee" || ko "reparation interrompue (code $code)"
# nothing to repair: not understood, or a part of a RAID
cp sain.img v.img; xfs_db -x -c 'sb 0' -c 'write -d features_incompat 0x800b' v.img >/dev/null 2>&1; fsd arbre
sain && ok "fonction inconnue : rien a reparer" || ko "fonction inconnue (code $code)"
cp sain.img v.img; truncate -s 200M v.img; fsd arbre
sain && ok "volume tronque : rien a reparer" || ko "volume tronque (code $code)"
# what other programs attached to a file is still there after Windows changed its attributes
marks() { python3 - "$@" <<'FIN'
import os, sys
want = {"user.un": b"bonjour", "user.grand": b"z" * 3000, "trusted.t": b"secret"}
for p in sys.argv[2:]:
    for k, v in want.items():
        if sys.argv[1] == "set":
            os.setxattr(p, k, v)
        elif os.getxattr(p, k) != v:
            sys.exit(f"{p} : {k}")
    if sys.argv[1] != "set":
        os.getxattr(p, "user.DOSATTRIB")
FIN
}
cp sain.img v.img; mount -o loop v.img mnt; echo x >mnt/marque; mkdir mnt/marques; marks set mnt/marque mnt/marques; umount mnt
printf 'attr marque 2\nattr marques 2\nattr marque 6\nwrite marque 0 5000 7 c\nmv marque ailleurs\ncommit\nremount\nattr ailleurs 3\n' >ops
fsd ecrire ops trace 512; mount -o loop v.img mnt
[ $code = 0 ] && marks get mnt/ailleurs mnt/marques && ok "attributs etendus des autres programmes : intacts" || ko "attributs etendus des autres programmes (code $code)"
umount mnt
# a name given through a link to a directory
cp sain.img v.img; mount -o loop v.img mnt; mkdir -p mnt/vrai/sous; echo un >mnt/un; echo deux >mnt/deux; ln -s vrai mnt/passage; ln -s ../vrai/sous mnt/vrai/bas; umount mnt
printf 'mv un passage/a\nlink deux passage/b\nmv deux vrai/bas/c\nmv vrai/a passage/d\ncommit\n' >ops
fsd ecrire ops trace 512; mount -o loop v.img mnt
[ $code = 0 ] && [ "$(cat mnt/vrai/d mnt/vrai/b mnt/vrai/sous/c 2>/dev/null | tr '\n' ' ')" = "un deux deux " ] && [ ! -e mnt/un ] && [ ! -e mnt/deux ] && ok "renommer et lier a travers un lien" || { ko "renommer et lier a travers un lien (code $code)"; ls -R mnt/vrai | head; grep -av '^[HF] ' win.log | head -5; }
umount mnt
# a directory never goes below itself: its files would be lost
cp sain.img v.img; mount -o loop v.img mnt; mkdir -p mnt/Haut/sous/bas mnt/x/y mnt/z/t; for i in Haut Haut/sous/bas x x/y z z/t; do echo $i >mnt/$i/f; done; ln -s Haut/sous mnt/passage; ln -s . mnt/Haut/ici; umount mnt
printf '%s\n' "dedans mv Haut Haut/n" "refuse mv Haut Haut/sous/n" "refuse mv Haut Haut/sous/bas/n" "refuse mv Haut HAUT/SOUS/n" "refuse mv haut Haut/sous/bas/n" "refuse mv Haut passage/n" "refuse mv Haut passage/bas/n" "refuse mv Haut Haut/sous/a|b" "invalide mv Haut a|b" "invalide mv x z/t/a?b" "invalide mv x z/.." "invalide mv x ." \
	"dedans mv Haut Haut/ici/n" "dedans mv x x/y" commit "cross x z" commit "mv Haut/sous/bas Haut/n" "mv Haut z/dedans" "refuse mv z z/dedans/sous/n" commit remount "refuse mv z z/dedans/sous/n" commit >ops
fsd ecrire ops trace 512; mount -o loop v.img mnt
[ $code = 0 ] && [ "$(find mnt -name f | sort | tr '\n' ' ')" = "mnt/z/croise/f mnt/z/croise/y/f mnt/z/dedans/f mnt/z/dedans/n/f mnt/z/f mnt/z/t/f " ] && ok "un dossier dans lui-meme : refuse, fichiers gardes" || { ko "un dossier dans lui-meme (code $code)"; find mnt -name f; grep -av '^[HF] ' win.log | head; }
umount mnt
# memory: the same during the first 35 times and the last 25 times the same work; check_clean() counts it after each dismount
python3 - >ops <<-'E2'
	import random
	r = random.Random(3)
	for t in range(60):
	    d = f"d{t}"; print("mkdir", d)
	    for i in range(80):
	        print(f"write {d}/f{i} 0 {r.randrange(1, 60000)} {i} c" if i % 4 else f"write {d}/f{i} 0 4096 {i} d")
	        if i % 7 == 0: print(f"link {d}/f{i} {d}/l{i}")
	        if i % 5 == 0: print(f"mv {d}/f{i} {d}/m{i}")
	        if i % 9 == 0: print(f"attr {d}/m0 {2 + i % 2 * 4}")
	    print(f"move {d}/f1\ntruncate {d}/f2 100\nreplace {d}/f3 9000 4" if t % 9 == 0 else f"move {d}/f1\nsync {d}/f4")
	    for i in range(80):
	        print(f"rm {d}/{'fm'[i % 5 == 0]}{i} s")
	        if i % 7 == 0: print(f"rm {d}/l{i} s")
	    print(f"rm {d} s\ncommit\nmemory")
E2
cp sain.img v.img; DELAI=300 fsd ecrire ops trace 512
sed -n 's/^# memoire : \([0-9]*\) blocs, libxfs \([0-9]*\) .*/\1 \2/p' win.log | awk '{ for (i = 1; i <= 2; i++) if (NR > 35) { if ($i > b[i]) b[i] = $i } else if ($i > a[i]) a[i] = $i } END { printf "%d puis %d, libxfs %d puis %d", a[1], b[1], a[2], b[2]; exit !(NR == 60 && b[1] < a[1] * 1.3 + 30 && b[2] < a[2] * 1.3) }' >mem && [ $code = 0 ] && ok "memoire stable, volume monte : $(cat mem) blocs" || { ko "memoire, volume monte : $(cat mem) (code $code)"; grep -a "ERREUR\|memoire" win.log | head; }
printf '%s\n' "mkdir vide" "create plein" commit absent >ops; cp sain.img v.img; fsd ecrire ops trace 512
[ $code = 0 ] && ok "$(sed -n 's/^# \(2500 ouv.*\)/\1/p' win.log)" || ko "ouvertures refusees (code $code)"
# unplugged during writes: 80 times, more than the volumes that can be mounted at the same time
python3 -c '
for i in range(80): print(f"create a{i}\nwrite a{i} 0 5000 7 c\ncommit\nflaky 0 1\nwrite a{i} 0 9000 8 c\ncreate b{i}\nremount")' >ops
cp sain.img v.img; fsd ecrire ops trace 512; n=$(grep -ac "^N .* c0000185" win.log)
[ $code = 0 ] && [ "$n" -gt 5 ] && ok "80 disques retires apres un refus : memoire rendue, disque remonte" || { ko "80 disques retires (code $code)"; grep -a "ERREUR\|attendu" win.log | head; }
# a file that changes while it is defragmented: nothing is damaged, and its content is right
i=0
for what in "rm d o" "truncate d 0" "truncate d 5000000" "truncate d 100" "mv d renomme" "refuse mv autre d" "link d second" "replace d 7000 9" "write d 3000000 6000000 9 c" "write d 3002368 6291456 9 d" "append d 12582912 3000000 1"; do
	set -- $what; i=$((i + 1))
	printf '%s\n' "write autre 0 50000 3 c" "write d 0 12582912 1 c" commit "during d $what" commit "hash d" >ops
	[ "$what" = "rm d o" ] || [ "$what" = "mv d renomme" ] && sed -i '/^hash/d' ops
	cp sain.img v.img; fsd ecrire ops trace 512; c1=$code; mount -o loop v.img mnt
	python3 - "$what" mnt <<-'E2' >contenu 2>&1; c2=$?
		import os, sys
		w, root = sys.argv[1].split(), sys.argv[2]
		pat = lambda seed, a, n: bytes((seed + o // 509) & 255 for o in range(a, a + n))
		f, name = bytearray(pat(1, 0, 12582912)), "d"
		n = [int(x) for x in w[2:] if x.isdigit()]
		if w[0] == "rm": f = None
		elif w[0] == "truncate": del f[n[0]:]
		elif w[:2] == ["mv", "d"]: name = "renomme"
		elif w[0] == "replace": f = pat(9, 0, 7000)
		elif w[0] in ("write", "append"): f[n[0]:n[0] + n[1]] = pat(n[2], n[0], n[1])
		p = os.path.join(root, name)
		sys.exit(os.path.exists(p) if f is None else open(p, "rb").read() != f)
	E2
	umount mnt; xfs_repair -n v.img >repair.log 2>&1; c3=$?
	[ $c1$c2$c3 = 000 ] && ok "pendant la defragmentation, $what" || { ko "pendant la defragmentation, $what ($c1 $c2 $c3)"; grep -a "ERREUR\|pendant la" win.log | head -5; head -3 contenu; }
done
# a disk that can be unplugged gets the data of a file that stays open; another one can wait
echo "broken perdu" >ops; cp sain.img v.img; fsd ecrire ops trace 512 externe; [ $code = 0 ] && ok "ecriture refusee par le disque : Windows previent" || { ko "ecriture refusee par le disque (code $code)"; grep -av '^[HF] ' win.log | head -5; }
for what in "" media; do
	echo "denied refuse $what" >ops; cp sain.img v.img; fsd ecrire ops trace 512 externe
	[ $code = 0 ] && ok "ajout refuse par le disque ${what:+(defaut du disque)}: aucun ancien contenu" || { ko "ajout refuse par le disque $what (code $code)"; grep -av '^[HF] ' win.log | head -12; }
done
echo "lost perdu" >ops
for u in "" cache; do cp sain.img v.img; fsd ecrire ops trace 512 $u; [ $code = 0 ] && ok "copie puis ecriture refusee, disque ${u:-interne} : dit a chaque moment" || { ko "copie puis ecriture refusee, disque ${u:-interne} (code $code)"; grep -av '^[HF] ' win.log | head -8; }; done
printf '%s\n' "kept ouvert" commit >ops
for u in "" externe cache; do cp sain.img v.img; fsd ecrire ops trace 512 $u; [ $code = 0 ] && ok "fichier garde ouvert, disque ${u:-interne}" || { ko "fichier garde ouvert, disque ${u:-interne} (code $code)"; grep -av '^[HF] ' win.log | head -5; }; done
# many reads and writes without the cache, in place, some of them without waiting
python3 - >sommes <<-'E2'
	import hashlib, random
	r = random.Random(5); size = 3 << 20; f = bytearray((1 + o // 509) & 255 for o in range(size)); ops = ["write d 0 %d 1 d" % size, "commit"]
	for i in range(400):
	    n = r.choice((1, 1, 2, 8, 64)) * 4096; off = r.randrange((size - n) // 4096 + 1) * 4096; seed = r.randrange(256)
	    ops.append("write d %d %d %d %s" % (off, n, seed, r.choice("dddn")))
	    f[off:off + n] = bytes((seed + o // 509) & 255 for o in range(off, off + n))
	    if i % 7 == 0: ops.append("hash d")
	open("ops", "w").write("\n".join(ops + ["commit", ""])); print(hashlib.sha256(f).hexdigest())
E2
cp sain.img v.img; fsd ecrire ops trace 512; n=$(sed -n 's/.*deplacements, \([0-9]*\) sans attente.*/\1/p' win.log); mount -o loop v.img mnt; s=$(sha256sum <mnt/d); umount mnt
[ $code = 0 ] && [ "${s%% *}" = "$(cat sommes)" ] && [ "$n" -gt 50 ] && ok "sans cache : $n demandes sans attente, contenu identique" || ko "sans cache (code $code, $n demandes)"
# the partition is smaller than XFS, by little or by much, with a journal to replay or not: nothing is
# written. Larger: XFS keeps its size, and nothing is written after it
cp sain.img sale.img; mount -o loop sale.img mnt; mkdir mnt/n; touch mnt/n/{1..300}; xfs_io -x -c "shutdown -f" mnt; umount mnt
printf '%s\n' "create n" "write a 0 100 1 n" "rm a 0" commit "mask 1" remount "write a 0 100 1 n" "trim 0" >ops
for f in sain sale; do for n in 314572288 314568704 209715200 16777216 65536; do
	cp $f.img v.img; truncate -s $n v.img; s=$(sha256sum <v.img)
	fsd arbre; sain && a=1 || a=0; for op in {1..8}; do sed -n "${op}p" ops >op; fsd ecrire op trace 512; ! grep -aq "GRAVE" win.log || a=0; [ $code -le 1 ] || a=0; done
	[ $a = 1 ] && [ "$s" = "$(sha256sum <v.img)" ] && ok "partition trop petite, $f, $n octets : rien n'est ecrit" || ko "partition trop petite, $f, $n octets (code $code)"
done; done
printf '%s\n' "create nouveau" "write a 0 90000000 1 n" commit remount "write b 0 90000000 2 n" "mask 1" "mask 0" "trim 0" >ops
for f in sain sale; do
	cp $f.img v.img; head -c 100000256 /dev/urandom >>v.img; s=$(tail -c 100000256 v.img | sha256sum); u=$(xfs_db -r -c 'sb 0' -c 'p dblocks' v.img)
	fsd ecrire ops trace 512; [ $code = 0 ] && [ "$s" = "$(tail -c 100000256 v.img | sha256sum)" ] && [ "$u" = "$(xfs_db -r -c 'sb 0' -c 'p dblocks' v.img)" ] && mount -o loop,ro v.img mnt &&
		[ "$(stat -c %s mnt/b)" = 90000000 ] && umount mnt && xfs_repair -n v.img >/dev/null 2>&1 && ok "partition plus grande, $f : ecriture, meme taille, rien apres XFS" || ko "partition plus grande, $f (code $code)"
done; rm -f sale.img
# an old XFS header under something else, with a readable root or not: neither mounted nor repaired
for n in raid1.2 raid1.0 raid0.90 lvm ext swap bcache btrfs zfs; do for racine in lisible detruite; do
	cp --sparse=always sain.img v.img
	python3 - v.img $n $racine <<-'E2'
	import os, struct, sys
	path, name, root = sys.argv[1:]
	f = open(path, "r+b")
	def put(off, data):
	    f.seek(off); f.write(data)
	def raid1(off):
	    put(off, struct.pack("<II", 0xa92b4efc, 1) + bytes(136) + struct.pack("<Q", off // 512))
	if root == "detruite" or name in ("btrfs", "zfs"):
	    put(65536, os.urandom(1 << 20))
	size = f.seek(0, 2)
	if name == "raid1.2": raid1(4096)
	if name.startswith("raid") and name != "raid1.2":	# the disk is larger than the array
	    size += 1 << 20; f.truncate(size)
	if name == "raid1.0": raid1((size // 512 - 16 & ~7) * 512)
	if name == "raid0.90": put((size & ~65535) - 65536, struct.pack("<III", 0xa92b4efc, 0, 90))
	if name == "lvm": put(512, b"LABELONE" + bytes(16) + b"LVM2 001")
	if name == "ext": put(1024, bytes(56) + b"\x53\xef" + bytes(18) + struct.pack("<I", 1))
	if name == "swap": put(4086, b"SWAPSPACE2")
	if name == "bcache": put(4096 + 24, bytes.fromhex("c68573f64e1a45ca8265f57f48ba6d81"))
	if name == "btrfs": put(65600, b"_BHRfS_M")
	if name == "zfs": put(131072, struct.pack("<Q", 0x00bab10c))
	E2
	cp --sparse=always v.img avant.img; fsd arbre
	[ $code = 10 ] && grep -aq "old XFS superblock" win.log && cmp -s v.img avant.img && remplaces=$((${remplaces:-0} + 1)) || ko "ancien en-tete sous $n, racine $racine (code $code)"
done; done
[ "${remplaces:-0}" = 18 ] && ok "ancien en-tete XFS sous un autre systeme : 18 cas, ni monte ni modifie"; rm avant.img
# "chattr +i" and "+a" on Linux: nothing changes, and the volume stays usable
cp sain.img v.img; mount -o loop v.img mnt
(cd mnt; mkdir fixe; echo 1 >fixe/f; for f in i j; do head -c 900000 /dev/urandom >$f; done; echo b >b; chattr +i i fixe; chattr +a j)
(cd mnt; find . -type f -exec sha256sum {} +; stat -c '%n %h %s %y' i j fixe fixe/f) | sort >avant; umount mnt
for f in i j; do printf 'refuse %s\n' "write $f 0 100 1 n" "append $f 900000 10 1" "truncate $f 10" "replace $f 10 1" "rm $f 0" "rm $f 1" "rm $f 2" \
	"mv $f k" "mv b $f" "link $f k" "attr $f 6" "move $f"; echo "hash $f"; done >ops
printf 'refuse %s\n' "create fixe/n" "mkdir fixe/d" "rm fixe/f 0" "rm fixe/f 2" "mv b fixe/b" "mv b fixe/f" "mv fixe/f k" "mv fixe k" "link b fixe/b" >>ops
printf '%s\n' commit remount "write nouveau 0 100 1 n" "rm nouveau 0" >>ops
fsd ecrire ops trace 512; mount -o loop v.img mnt
(cd mnt; find . -type f -exec sha256sum {} +; stat -c '%n %h %s %y' i j fixe fixe/f) | sort >apres; chattr -ia mnt/i mnt/j mnt/fixe; umount mnt
[ $code = 0 ] && cmp avant apres && ok "fichiers proteges par chattr : intacts" || ko "fichiers proteges par chattr (code $code)"
# BitLocker keeps places of the volume: without their file, or with a wrong one, nothing is written
Z="67043328 145338368 223633408" H=67108864:8192
zones() { BITLOCKER="$Z $H" fsd ecrire ops trace 512; }
rm -f v.img; truncate -s 300M v.img; env -i PATH="$PATH" HOME="$HOME" XDG_RUNTIME_DIR="$T/xdg" WINEDEBUG=-all WINEPREFIX="$WINEPREFIX" WINELOADER="$WINE" \
	MOCK_AREAS=67043328:73728,145338368:65536,223633408:65536 "$WINE" volfmt_test.exe "Z:${T//\//\\}\\xfsfmt_test.dll" v.img ZONES 0 1 >/dev/null 2>&1
cp v.img zones.img
{ for i in {1..12}; do echo "write f$i 0 25000000 $i n"; done; echo commit; echo remount; echo "hash f1"; } >ops
zones; r=$code; n=$(grep -ac "BitLocker, read-only" win.log); mount -o loop v.img mnt; u=$(du -sm mnt | cut -f1); umount mnt
[ "$n" = 0 ] && ! grep -aq "ecriture dans une zone" win.log && [ "$u" -gt 200 ] && xfs_repair -n v.img >/dev/null 2>&1 && ok "BitLocker, zones reservees : $u Mio ecrits, zones intactes" || ko "BitLocker, zones reservees (code $r, $u Mio)"
# BitLocker encrypts what was added to the partition after the request: XFS writes nothing there before that
cp zones.img v.img; truncate -s 700M v.img
{ printf '%s\n' "room 300" remount "write a 0 90000000 1 n" "room 500" "size 500" "grown 500 no" "write b 0 30000000 2 n" commit "grown 500 no" "coded 300" "grown 500"
	for i in {1..15}; do echo "write f$i 0 19000000 $i n"; done; printf '%s\n' commit remount "hash a" "hash f1" "hash f15" "size 320" "rm a 0" "rm b 0"
	for i in {5..15}; do echo "rm f$i 0"; done; printf '%s\n' commit "size 320" "room 320" remount "room 700" "size 700" "coded 320" "grown 700" remount "hash f1"; } >ops
zones; r=$code; mount -o loop v.img mnt; u=$(df -m --output=size mnt | tail -1); umount mnt; xfs_repair -n v.img >repair 2>&1 && [ $r = 0 ] && [ "$u" -gt 550 ] && ok "BitLocker, agrandir une fois la place chiffree :$u Mio" || { ko "BitLocker, agrandir (code $r, $u Mio)"; grep -a "^T " win.log; head -5 repair; }
# the same after a power cut: BitLocker comes back with a part of the partition not encrypted yet, or all of it
cp zones.img v.img; truncate -s 700M v.img
printf '%s\n' "room 300" "room 500" "raw 300" remount "write a 0 90000000 1 n" "size 500" "grown 500 no" commit "grown 500 no" "coded 300" "grown 500" \
	"write b 0 190000000 2 n" commit remount "hash a" "hash b" "room 700" "coded 500" remount "size 700" "grown 700" remount "hash b" >ops
zones; r=$code; mount -o loop v.img mnt; u=$(df -m --output=size mnt | tail -1); umount mnt; xfs_repair -n v.img >repair 2>&1 && [ $r = 0 ] && [ "$u" -gt 550 ] && ok "BitLocker, agrandir apres une coupure :$u Mio" || { ko "BitLocker, agrandir apres une coupure (code $r, $u Mio)"; grep -a "^T " win.log; head -5 repair; }
# the copies of BitLocker are late: what it has encrypted is seen on the disk, and XFS keeps its end
cp zones.img v.img; truncate -s 700M v.img
{ echo "room 300"; for i in 1 2 3; do echo "write a$i 0 70000000 $i n"; done; printf '%s\n' commit "room 500" "size 500" "coded 300" "grown 500"; for i in 4 5 6 7; do echo "write a$i 0 60000000 $i n"; done
	printf '%s\n' commit "lag 300" "room 700" "size 700" "grown 700 no" commit "lag 300" "grown 700" commit remount; for i in {1..7}; do echo "hash a$i"; done; } >ops
zones; r=$code; xfs_repair -n v.img >repair 2>&1 && [ $r = 0 ] && ok "BitLocker, copies en retard" || { ko "BitLocker, copies en retard (code $r)"; grep -a "^T " win.log; head -5 repair; }
# files and directories that stay open while the size changes, and while the volume is dismounted
rm -f v.img; truncate -s 700M v.img; mkfs.xfs -q -d agcount=7 v.img
printf '%s\n' "held 500" remount "held 320" remount "held 690" remount "held 310" commit "dropped 0" "held 600" "held 210" remount >ops
fsd ecrire ops trace 512; n=$(grep -a "^# tenus" win.log | awk '{ n += $4 } END { print n }'); xfs_repair -n v.img >repair 2>&1 && [ $code = 0 ] && [ "${n:-0}" -gt 9 ] && ok "fichiers et dossiers gardes ouverts, $n numeros d'inode changes" || { ko "fichiers et dossiers gardes ouverts (code $code, $n)"; head -5 repair; }
# BitLocker moves its places into files of its own: only Windows can change them, and they count as reserved
S=System~Volume~Information P=$S/FVE2.{e40ad34d}.1
{ printf '%s\n' "mkdir $S" "create autre" kernel "write $P 0 65536 1 t" "pin $P"
	for i in 1 2; do printf '%s\n' user; printf 'refuse %s\n' "write $P 0 100 1 n" "append $P 65536 10 1" "truncate $P 10" "replace $P 10 1" "rm $P 0" "rm $P 1" "rm $P 2" \
		"mv $P k" "mv autre $P" "link $P k" "attr $P 6" "move $P" "mv $S k" "rm $S 0"; printf '%s\n' "hash $P" "write $S/autre$i 0 100 1 n" remount; done; } >ops
cp zones.img v.img; zones; [ $code = 0 ] && ! grep -aq "BitLocker, read-only" win.log && ok "BitLocker, ses fichiers proteges" || ko "BitLocker, ses fichiers proteges (code $code)"
mount -o loop v.img mnt; at=$(filefrag -b512 -v "mnt/${P//\~/ }" | awk '$1 == "0:" { print $4 * 512; exit }'); umount mnt; Z0=$Z; Z="$at ${Z#* }"
echo "write apres 0 100 1 n" >ops; zones; [ $code = 0 ] && ! grep -aq "BitLocker, read-only" win.log && ok "BitLocker, zone deplacee a $at : ecriture permise" || ko "BitLocker, zone deplacee (code $code)"
cp v.img deplace.img; mount -o loop deplace.img mnt; mv "mnt/${P//\~/ }" mnt/ailleurs; umount mnt; printf 'refuse %s\n' "create n" >ops
mv v.img garde.img; mv deplace.img v.img; cp v.img avant.img; zones; [ $code = 0 ] && grep -aq "BitLocker, read-only" win.log && cmp -s v.img avant.img && ok "BitLocker, fichier de la zone deplace par Linux : lecture seule" || ko "BitLocker, fichier deplace par Linux (code $code)"; mv garde.img v.img
mount -o loop v.img mnt; rm "mnt/${P//\~/ }"; echo A >mnt/A; umount mnt; printf 'refuse %s\n' "create n" >ops
zones; [ $code = 0 ] && grep -aq "BitLocker, read-only" win.log && ok "BitLocker, zone deplacee puis fichier perdu : lecture seule" || ko "BitLocker, fichier perdu (code $code)"; Z=$Z0
printf 'refuse %s\n' "create n" "write A 0 100 1 n" "rm A 0" >ops
for n in absentes decalees modifiable; do
	cp sain.img v.img
	[ $n = absentes ] || cp zones.img v.img
	mount -o loop v.img mnt; case $n in modifiable) chattr -i mnt/.bitlocker-reserved;; esac; [ -e mnt/A ] || echo A >mnt/A; umount mnt
	cp v.img avant.img; Z0=$Z; [ $n != decalees ] || Z="67043328 145338368 223702944"
	zones; Z=$Z0; [ $code = 0 ] && grep -aq "BitLocker, read-only" win.log && cmp -s v.img avant.img && ok "BitLocker, zones $n : lecture seule, rien n'est ecrit" || ko "BitLocker, zones $n (code $code)"
done
# BitLocker To Go: other header, and a much larger place for the first sectors of the volume
rm -f v.img; truncate -s 300M v.img; env -i PATH="$PATH" HOME="$HOME" XDG_RUNTIME_DIR="$T/xdg" WINEDEBUG=-all WINEPREFIX="$WINEPREFIX" WINELOADER="$WINE" \
	MOCK_AREAS=67043328:5373952,145338368:65536,223633408:65536 "$WINE" volfmt_test.exe "Z:${T//\//\\}\\xfsfmt_test.dll" v.img ZONES 0 1 >/dev/null 2>&1
mv zones.img fixe.img; cp v.img zones.img; H0=$H H=67108864:5308416
{ for i in {1..12}; do echo "write f$i 0 25000000 $i n"; done; echo commit; echo remount; echo "hash f1"; } >ops
TOGO=1 zones; mount -o loop v.img mnt; u=$(du -sm mnt | cut -f1); umount mnt
! grep -aq "BitLocker, read-only\|ecriture dans une zone" win.log && [ "$u" -gt 200 ] && xfs_repair -n v.img >/dev/null 2>&1 && ok "BitLocker To Go : $u Mio ecrits, zones intactes" || ko "BitLocker To Go (code $code, $u Mio)"
printf 'refuse %s\n' "create n" "write f1 0 100 1 n" >ops
for n in "1 trop petites" "2 inconnu"; do	# only the size of a fixed disk is reserved; then an unknown identifier
	[ "$n" = "2 inconnu" ] && cp zones.img v.img || cp fixe.img v.img
	mount -o loop v.img mnt; echo 1 >mnt/f1; umount mnt; cp v.img avant.img; TOGO=${n%% *} zones
	[ $code = 0 ] && grep -aq "BitLocker, read-only" win.log && cmp -s v.img avant.img && ok "BitLocker To Go, ${n#* } : lecture seule, rien n'est ecrit" || ko "BitLocker To Go, ${n#* } (code $code)"
done; H=$H0
cp sain.img v.img; rm zones.img fixe.img avant.img
# deleted through a handle opened again from another one: this name only, never the one of the same name below
printf '%s\n' "mkdir d" "mkdir d/d" "write d/a 0 100000 1 n" "link d/a b" "link d/a d/c" "rm d/c r" "refuse rm d r" "hash b" "rm b r" "hash d/a" commit remount "hash d/a" "rm d/d r" >ops
fsd ecrire ops trace 512; mount -o loop v.img mnt; n=$(cd mnt && echo d/* && stat -c %h d/a); umount mnt
[ $code = 0 ] && [ "$n" = $'d/a\n1' ] && xfs_repair -n v.img >/dev/null 2>&1 && ok "supprimer par un objet rouvert sans nom" || ko "supprimer par un objet rouvert (code $code, $n)"
# the disk refuses two reads in a row, then answers: the volume stays writable
cp sain.img v.img; for i in {1..30}; do printf '%s\n' remount "deaf 2" "create n$i" "deaf 0" "write m$i 0 70000 $i n" "deaf 2" commit "deaf 0"; done >ops
fsd ecrire ops trace 512; mount -o loop v.img mnt; n=$(ls mnt | grep -c '^[nm][0-9]'); umount mnt
[ $code = 0 ] && [ "$n" = 60 ] && xfs_repair -n v.img >/dev/null 2>&1 && ok "lectures refusees deux fois de suite : volume toujours modifiable" || ko "lectures refusees deux fois (code $code, $n fichiers)"
# the disk refuses one of the writes of an append with FILE_FLAG_WRITE_THROUGH: the file keeps its size
truncate -s 300M r3.img; mkfs.xfs -q r3.img; bad=
for n in {0..9}; do
	cp r3.img v.img; printf '%s\n' "write g 0 65536 1 n" commit "grow g $n" remount "hash g" >ops
	fsd ecrire ops trace 512; [ $code = 0 ] && grep -aq "^# ajout, $n ecritures" win.log || bad="$bad $n"
done
[ -z "$bad" ] && ok "ajout refuse par le disque : taille d'avant" || ko "ajout refuse par le disque :$bad"
# allocation groups nearly full: what the map shows free can be given, as BitLocker needs
cp r3.img v.img; mount -o loop v.img mnt; head -c 65536 /dev/urandom >mnt/g; i=0
for s in 1M 64K 4K; do while fallocate -l $s mnt/p$i 2>/dev/null; do i=$((i + 1)); done; done; rm mnt/p3; umount mnt
printf '%s\n' "everywhere g" commit "everywhere g" remount >ops
fsd ecrire ops trace 512; [ $code = 0 ] && xfs_repair -n v.img >/dev/null 2>&1 && ok "groupes presque pleins :$(grep -a '^# places' win.log | head -1 | cut -c2-)" || ko "groupes presque pleins (code $code)"
rm r3.img
cp sain.img v.img
fsd regles; [ $code = 0 ] && ok "regles" || ko "regles (code $code)"
fsd memoire; [ $code = 0 ] && ok "$(grep -a '^memoire :' win.log)" || ko "memoire (code $code)"
[ -n "${GARDE:-}" ] && cp --sparse=always v.img "$GARDE/regles.img"

fi
if partie abimes; then
# damaged volumes: errors, never a crash. Without checksums (v4), nothing
# protects the driver except its own checks.
{
	printf 'x\n0 0\nd--755 0 0\n'
	for k in {1..700}; do echo "f$k ---644 0 0 $here/fsd.sh"; done
	printf 'd d--755 0 0\n'
	for k in {1..90}; do echo "g$k ---644 0 0 $here/fsd.sh"; done
	printf 'l l--777 0 0 ../f1\n$\n$\n'
} >proto
for ((i = ${DEBUT:-0}; i < ${DEBUT:-0} + ${ABIMES:-60}; i++)); do
	rm -f v.img; truncate -s 320M v.img
	if [ $((i % 3)) = 0 ]; then
		mkfs.xfs -q -L abime v.img; mount -o loop v.img mnt
		cp -r "$here/../driver" "$here" mnt; mkdir mnt/d; (cd mnt/d; touch {1..900}; ln -s ../driver l); umount mnt
	else
		mkfs.xfs -q -m crc=0 -p proto v.img
	fi
	xfs_db -x -c "blockget" -c "blocktrash -s $i -n $((5 + i)) -x 1 -y $((1 + i * 5))" v.img >/dev/null 2>&1
	fsd limite
	case $code in 0|1|10) ;; *) ko "volume abime, graine $i (code $code)"; [ -n "${GARDE:-}" ] && cp --sparse=always v.img "$GARDE/abime$i.img";; esac
	if grep -aq "GRAVE\|ERREUR fin" win.log; then ko "volume abime, graine $i"; fi
	! abime "[01]" || signales=$((${signales:-0} + 1))
	[ $code = 0 ] || abimes=$((${abimes:-0} + 1))
done
ok "volumes abimes, graines ${DEBUT:-0} a $((i - 1)) : dont ${abimes:-0} avec des erreurs signalees, ${signales:-0} avec une reparation proposee"
fi

echo; echo "$pass reussis, $fail echoues"
[ $fail = 0 ]
