#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Essaie openxfs.sys dans une machine virtuelle Windows Server 2022, jetable :
#   lecture comparee a Linux, volume debranche, secteurs de 4 Kio, arrachage USB,
#   Driver Verifier. En root, avec KVM. VHD=fichier : ne pas telecharger Windows.
set -ux
here=$(cd "$(dirname "$0")" && pwd); top=$here/../..; cd "$top" || exit 1
rm -rf out; mkdir out; out=$PWD/out
W=${W:-/mnt/w}; mkdir -p "$W/m" "$W/x"
export DEBIAN_FRONTEND=noninteractive
apt-get update >/dev/null
apt-get install -y make clang lld llvm gcc-mingw-w64-x86-64-posix osslsigncode openssl fdisk parted qemu-system-x86 qemu-utils \
	ntfs-3g xfsprogs socat imagemagick python3 attr >/dev/null || exit 1
[ -w /dev/kvm ] || { echo "pas de KVM"; exit 1; }
df -h / /mnt; free -g | head -2; nproc

# --- driver, signe avec un certificat d'essai cree pour l'occasion
make -j"$(nproc)" driver build/win_tree.exe build/load.exe build/xfsdefrag.exe build/xfs_check.exe build/uxfs.dll build/uxfs_test.exe >"$out/build.log" 2>&1 || { tail -30 "$out/build.log"; exit 1; }
rm -rf "$W/t"; mkdir "$W/t"
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$W/k.pem" -out "$W/c.pem" -days 30 -subj "/CN=openXFS essai" \
	-addext extendedKeyUsage=codeSigning 2>/dev/null
openssl x509 -in "$W/c.pem" -outform DER -out "$W/t/essai.cer"
sign() { osslsigncode sign -h sha256 -certs "$W/c.pem" -key "$W/k.pem" "$@" >/dev/null || exit 1; }
sign -ph -in build/openxfs.sys -out "$W/t/openxfs.sys"
rm "$W/k.pem"
cp build/win_tree.exe build/load.exe build/xfsdefrag.exe build/xfs_check.exe build/uxfs.dll build/uxfs_test.exe "$here"/guest/* "$W/t"

# --- disques XFS, chacun dans une partition MBR
T=$W; . "$top/tests/fill.sh"
disk()	# nom Mio secteur options de mkfs
{
	local n=$1 mb=$2 sector=$3; shift 3
	truncate -s $((mb + 2))M "$W/$n.raw"
	python3 - "$W/$n.raw" $((1048576 / sector)) $((mb * 1048576 / sector)) <<-'E'
	import os, struct, sys
	start, count = map(int, sys.argv[2:])
	with open(sys.argv[1], "r+b") as f:
	    f.seek(440)
	    f.write(os.urandom(4) + bytes(2) + struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 7, b"\xfe\xff\xff", start, count))
	    f.seek(510)
	    f.write(b"\x55\xaa")
	E
	truncate -s "${mb}M" "$W/fs.img"
	mkfs.xfs -q -L "$n" "$@" "$W/fs.img" && mount -o loop "$W/fs.img" "$W/mnt"
}
expected()	# nom : ce que Windows doit montrer, puis copie dans la partition
{
	local dev; cp --sparse=always "$W/fs.img" "$W/lin.img"
	dev=$(losetup -f --show "$W/lin.img"); mount -o ro "$dev" "$W/mnt"
	python3 "$top/tests/fsd_tree.py" "$W/mnt" "$1" | LC_ALL=C sort >"$W/$1.lin"
	umount "$W/mnt"; losetup -d "$dev"; rm "$W/lin.img"
	dd if="$W/fs.img" of="$W/$1.raw" bs=1M seek=1 conv=notrunc,sparse status=none; rm "$W/fs.img"
	sha256sum <"$W/$1.raw" >"$W/$1.sha"
}
mkdir -p "$W/mnt"
disk ARBRE 2048 512
(fill 20000; cd "$W/mnt" || exit; ln -s /dossier3 absolu; ln -s boucle boucle; ln -s absolu/0 par-un-lien)
umount "$W/mnt"; expected ARBRE
disk DEBRANCHE 2048 512 -m rmapbt=1
for i in 1 2; do (cd / && exec python3 "$top/tests/journal_workload.py" "$W/mnt" $i) & done
sleep 2; xfs_io -x -c "shutdown -f" "$W/mnt"; wait; umount "$W/mnt"; expected DEBRANCHE
disk SECTEUR4K 1024 4096 -s size=4096
(cd "$W/mnt" && cp -r "$top/driver" "$top/core" . && head -c 30000001 /dev/urandom >gros); umount "$W/mnt"; expected SECTEUR4K
disk USB 1024 512
(cd "$W/mnt" && head -c 400M /dev/urandom >gros && mkdir d && touch d/{1..500}); umount "$W/mnt"; expected USB
# celui-ci garde ce que Windows y ecrit
disk ECRIRE 2048 512 -m rmapbt=1
(cd "$W/mnt" && mkdir linux && head -c 5M /dev/urandom >linux/a && cp --reflink=always linux/a linux/b && ln linux/a linux/a2 && ln -s ../linux/a linux/lien)
umount "$W/mnt"; expected ECRIRE

# --- Windows : le VHD reste intact, les ecritures vont dans un fichier a part
if [ -z "${VHD:-}" ]; then
	VHD=$W/win.vhd
	curl -sL --retry 3 -o "$VHD" 'https://go.microsoft.com/fwlink/p/?linkid=2195166&clcid=0x409&culture=en-us&country=us'
fi
ls -lh "$VHD"; df -h "$W"
F=$(qemu-img info "$VHD" | sed -n 's/^file format: //p'); [ "$F" = raw ] && F=vpc
qemu-img create -q -f qcow2 -b "$VHD" -F "$F" "$W/win.qcow2" || exit 1
windows()	# monter|demonter la partition de Windows sur $W/m, par FUSE et une boucle
{
	if [ "$1" = monter ]; then
		touch "$W/win.raw"
		qemu-storage-daemon --blockdev driver=file,node-name=f,filename="$W/win.qcow2" --blockdev driver=qcow2,node-name=q,file=f \
			--export type=fuse,id=e,node-name=q,mountpoint="$W/win.raw",writable=on --daemonize --pidfile "$W/qsd.pid" || return 1
		L=$(losetup -fP --show "$W/win.raw"); partprobe "$L"; sleep 1
		P=$(lsblk -bnro NAME,SIZE "$L"p* | sort -k2 -n | tail -1 | cut -d' ' -f1)
		ntfs-3g -o remove_hiberfile "/dev/$P" "$W/m"
	else
		sync; umount "$W/m"; losetup -d "$L"; sleep 2; kill "$(cat "$W/qsd.pid")"
		while kill -0 "$(cat "$W/qsd.pid" 2>/dev/null)" 2>/dev/null; do sleep 1; done
	fi
}
windows monter || exit 1
cp -r "$W/t" "$W/m/t"; mkdir -p "$W/m/Windows/Panther"
cp "$here/guest/unattend.xml" "$W/m/Windows/Panther/unattend.xml"
GPT=$(blkid -p -s PTTYPE -o value "$L"); windows demonter

fw=()
if [ "$GPT" = gpt ]; then
	apt-get install -y ovmf >/dev/null; cp /usr/share/OVMF/OVMF_VARS_4M.fd "$W/v.fd"
	fw=(-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd -drive if=pflash,format=raw,file="$W/v.fd")
fi
mon() { echo "$*" | socat - "unix-connect:$W/mon" >/dev/null; }
# -blockdev pour la cle : une option -drive disparait avec le premier arrachage.
qemu-img create -q -f qcow2 -b "$W/USB.raw" -F raw "$W/USB.qcow2"
# Les disques XFS ne sont jamais ouverts en ecriture : snapshot garde les ecritures a part
qemu-system-x86_64 -enable-kvm -machine pc -cpu host -smp "$(nproc)" -m 4G "${fw[@]}" \
	-drive if=ide,index=0,format=qcow2,file="$W/win.qcow2",cache=unsafe -device ich9-ahci,id=ahci \
	-drive if=none,id=d0,format=raw,file="$W/ARBRE.raw",snapshot=on,discard=unmap -device ide-hd,bus=ahci.0,drive=d0,serial=ARBRE,rotation_rate=1 \
	-drive if=none,id=d1,format=raw,file="$W/DEBRANCHE.raw",snapshot=on -device ide-hd,bus=ahci.1,drive=d1,serial=DEBRANCHE \
	-drive if=none,id=d2,format=raw,file="$W/SECTEUR4K.raw",snapshot=on \
	-device nvme,drive=d2,serial=SECTEUR4K,logical_block_size=4096,physical_block_size=4096 \
	-drive if=none,id=d4,format=raw,file="$W/ECRIRE.raw",cache=unsafe,discard=unmap -device ide-hd,bus=ahci.2,drive=d4,serial=ECRIRE,rotation_rate=7200 \
	-device qemu-xhci -blockdev driver=qcow2,node-name=d3,file.driver=file,file.filename="$W/USB.qcow2" \
	-nic none -vga std -display none -serial "file:$out/serie.log" -monitor "unix:$W/mon,server,nowait" -rtc base=utc &
Q=$!
asked() { grep -c "HOTE $1" "$out/serie.log" 2>/dev/null; }
plugged=0 unplugged=0
for ((t = 1; t <= 1100; t++)); do		# 30 minutes au plus
	sleep 3; kill -0 $Q 2>/dev/null || break
	# le systeme invite demande de brancher ou d'arracher la cle USB
	if [ "$(asked brancher)" -gt $plugged ]; then plugged=$((plugged + 1)); mon "device_add usb-storage,drive=d3,id=u3,serial=USB"; fi
	if [ "$(asked arracher)" -gt $unplugged ]; then unplugged=$((unplugged + 1)); mon "device_del u3"; fi
	if [ $((t % 60)) = 0 ]; then
		mon "screendump $W/s.ppm"; sleep 1; convert "$W/s.ppm" -resize 50% "$out/ecran-$(printf %04d $t).png"; tail -2 "$out/serie.log"
	fi
done
if kill -0 $Q 2>/dev/null; then
	mon "screendump $W/s.ppm"; sleep 1; convert "$W/s.ppm" "$out/ecran-fin.png"; mon quit; sleep 3; kill -9 $Q 2>/dev/null
fi
set +x
echo "==== journal"; cat "$out/serie.log"

# --- resultats laisses sur le disque de Windows
windows monter && { cp -r "$W/m/t/out/." "$out/"; cp "$W"/m/Windows/Minidump/*.dmp "$out/" 2>/dev/null; windows demonter; }
fail=0
# ce que Windows a ecrit, vu par Linux
for n in ECRIRE USB; do
	[ $n = USB ] && qemu-img convert -O raw "$W/USB.qcow2" "$W/USB-fin.raw" && img=$W/USB-fin.raw || img=$W/$n.raw
	dev=$(losetup -f --show -o 1M "$img")
	mount "$dev" "$W/mnt" || { echo "ECHEC  $n : Linux ne le monte pas"; fail=1; }
	if [ $n = ECRIRE ]; then
		python3 "$top/tests/fsd_tree.py" "$W/mnt" "$n" | LC_ALL=C sort >"$W/$n.lin"
		(cd "$W/mnt" && ls -la liens; getfattr -d -m user -R liens 2>/dev/null)
	else
		(cd "$W/mnt" && [ -f garde.sha ] && sha256sum -c garde.sha | sort | uniq -c) || { echo "ECHEC  $n : fichiers enregistres"; fail=1; }
	fi
	umount "$W/mnt"
	xfs_repair -n "$dev" >"$out/repair" 2>&1 && echo "OK     $n : xfs_repair" || { echo "ECHEC  $n : xfs_repair"; grep -v "^ *- \|^Phase" "$out/repair" | head -20; fail=1; }
	losetup -d "$dev"
done
for n in ARBRE DEBRANCHE SECTEUR4K USB ECRIRE; do
	f=$out/$n.txt
	if [ ! -f "$f" ]; then echo "ECHEC  $n : pas de resultat"; fail=1; continue; fi
	LC_ALL=C sort "$f" >"$f.trie"
	# les liens absolus et les jonctions n'ont pas le meme texte des deux cotes
	[ $n = ECRIRE ] && sed -i /liens/d "$f.trie" "$W/$n.lin"
	if cmp -s "$W/$n.lin" "$f.trie"; then echo "OK     $n : $(wc -l <"$f") noms identiques a Linux"
	else echo "ECHEC  $n"; diff "$W/$n.lin" "$f.trie" | cut -c1-200 | head -20; fail=1; fi
	rm "$f.trie"
	[ $n = ECRIRE ] || [ "$(sha256sum <"$W/$n.raw")" = "$(cat "$W/$n.sha")" ] || { echo "ECHEC  $n : disque modifie"; fail=1; }
done
for f in "$out"/*.dmp; do
	[ -f "$f" ] || continue
	echo "ECHEC  ecran bleu : $f"; fail=1
	python3 "$here/dump.py" "$f" build/openxfs-debug.sys
done
grep -q "FIN" "$out/serie.log" || { echo "ECHEC  essais interrompus"; fail=1; }
grep "ECHEC" "$out/serie.log" && fail=1
exit $fail
