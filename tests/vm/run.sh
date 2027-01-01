#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Tests xfsfsd.sys in a disposable Windows Server 2022 virtual machine:
#   reading compared with Linux, disk cut off, 4 KiB sectors, unplugged USB,
#   Driver Verifier. As root, with KVM. VHD=file: do not download Windows.
set -ux
here=$(cd "$(dirname "$0")" && pwd); top=$here/../..; cd "$top" || exit 1
rm -rf out; mkdir out; out=$PWD/out
W=${W:-/mnt/w}; mkdir -p "$W/m" "$W/x"
export DEBIAN_FRONTEND=noninteractive
apt-get update >/dev/null
apt-get install -y make clang lld llvm gcc-mingw-w64-x86-64-posix osslsigncode openssl fdisk parted qemu-system-x86 qemu-utils \
	ntfs-3g xfsprogs socat imagemagick tesseract-ocr python3 attr >/dev/null || exit 1
[ -w /dev/kvm ] || { echo "pas de KVM"; exit 1; }
grep -m1 'model name' /proc/cpuinfo	# some hangs of Windows only happen on some processors
df -h / /mnt; free -g | head -2; nproc

# --- driver and tools, with a test signature
# COURT=1: only what is written and the restart, with a trace of the driver
make -j"$(nproc)" ${COURT:+TRACE=1} driver build/win_tree.exe build/load.exe build/xfsdefrag.exe build/xfs_check.exe build/uxfs.dll build/uxfs_test.exe files >"$out/build.log" 2>&1 || { tail -30 "$out/build.log"; exit 1; }
rm -rf "$W/t"; mkdir "$W/t"
cp -r build/win_tree.exe build/load.exe build/xfsdefrag.exe build/xfs_check.exe build/uxfs.dll build/uxfs_test.exe "build/XFS for Windows" "$here"/guest/* "$W/t"
[ -z "${COURT:-}" ] || touch "$W/t/court"

# --- XFS disks, each one in an MBR partition
T=$W; . "$top/tests/fill.sh"
disk()	# name MiB sector mkfs options; KIND: type of the partition, or gpt for a Linux one
{
	local n=$1 mb=$2 sector=$3; shift 3
	truncate -s $((mb + 2))M "$W/$n.raw"
	if [ "${KIND:-7}" = gpt ]; then
		truncate -s $((mb + 4))M "$W/$n.raw"
		printf 'label: gpt\n2048,%s,0FC63DAF-8483-4772-8E79-3D69D8477DE4\n' $((mb * 2048)) | sfdisk -q "$W/$n.raw"
	else python3 - "$W/$n.raw" $((1048576 / sector)) $((mb * 1048576 / sector)) "${KIND:-7}" <<-'E'
	import os, struct, sys
	start, count, kind = map(int, sys.argv[2:])
	with open(sys.argv[1], "r+b") as f:
	    f.seek(440)
	    f.write(os.urandom(4) + bytes(2) + struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", kind, b"\xfe\xff\xff", start, count))
	    f.seek(510)
	    f.write(b"\x55\xaa")
	E
	fi
	truncate -s "${mb}M" "$W/fs.img"
	mkfs.xfs -q -L "$n" "$@" "$W/fs.img" && mount -o loop "$W/fs.img" "$W/mnt"
}
expected()	# name: what Windows must show, then copy into the partition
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
# this one keeps what Windows writes to it
disk ECRIRE 2048 512 -m rmapbt=1
(cd "$W/mnt" && mkdir linux && head -c 5M /dev/urandom >linux/a && cp --reflink=always linux/a linux/b && ln linux/a linux/a2 && ln -s ../linux/a linux/lien)
umount "$W/mnt"; expected ECRIRE
# partitions of a Linux type, as Linux makes them; the user will take the letter of the last one
KIND=gpt disk LGPT 320 512; umount "$W/mnt"; expected LGPT
KIND=131 disk LMBR 320 512; umount "$W/mnt"; expected LMBR
KIND=gpt disk LSANS 320 512; umount "$W/mnt"; expected LSANS
# two damaged disks: unreadable from the mount (nobody may write to it), and one bad folder
damaged()	# name path: this folder becomes unreadable
{
	local ino
	(cd "$W/mnt" && mkdir casse && touch casse/{1..50} && echo bon >bon); ino=$(stat -c %i "$W/mnt$2"); umount "$W/mnt"
	xfs_db -x -c "inode $ino" -c 'write -c core.format 7' "$W/fs.img"
	dd if="$W/fs.img" of="$W/$1.raw" bs=1M seek=1 conv=notrunc,sparse status=none; rm "$W/fs.img"
	sha256sum <"$W/$1.raw" >"$W/$1.sha"; cp --sparse=always "$W/$1.raw" "$W/$1.avant"
}
disk ABIME 512 512; damaged ABIME /
disk BLESSE 512 512; damaged BLESSE /casse
# unplugged, and damaged: the driver can't replay its journal
disk JOURNAL 512 512
(cd "$W/mnt" && mkdir d && echo garde >d/garde); umount "$W/mnt"; mount -o loop "$W/fs.img" "$W/mnt"; ino=$(stat -c %i "$W/mnt")
touch "$W"/mnt/d/{1..200}; xfs_io -x -c "shutdown -f" "$W/mnt"; umount "$W/mnt"
xfs_db -x -c "inode $ino" -c 'write -c core.format 7' "$W/fs.img"
dd if="$W/fs.img" of="$W/JOURNAL.raw" bs=1M seek=1 conv=notrunc,sparse status=none; rm "$W/fs.img"

# --- Windows: the VHD stays intact, the writes go to a separate file
if [ -z "${VHD:-}" ]; then
	VHD=$W/win.vhd
	# the download is sometimes cut: it goes on where it stopped
	for i in 1 2 3 4 5; do
		curl -sL -C - -o "$VHD" 'https://go.microsoft.com/fwlink/p/?linkid=2195166&clcid=0x409&culture=en-us&country=us' && qemu-img info "$VHD" >/dev/null && break
		sleep 5
	done
fi
ls -lh "$VHD"; df -h "$W"
F=$(qemu-img info "$VHD" | sed -n 's/^file format: //p'); [ "$F" = raw ] && F=vpc
qemu-img create -q -f qcow2 -b "$VHD" -F "$F" "$W/win.qcow2" || exit 1
windows()	# mount (monter) or unmount (demonter) the Windows partition on $W/m, with FUSE and a loop
{
	if [ "$1" = monter ]; then
		touch "$W/win.raw"
		qemu-storage-daemon --blockdev driver=file,node-name=f,filename="$W/win.qcow2" --blockdev driver=qcow2,node-name=q,file=f \
			--export type=fuse,id=e,node-name=q,mountpoint="$W/win.raw",writable=on --daemonize --pidfile "$W/qsd.pid" || return 1
		L=$(losetup -fP --show "$W/win.raw"); partprobe "$L"; sleep 1
		P=$(lsblk -bnro NAME,SIZE "$L"p* | sort -k2 -n | tail -1 | cut -d' ' -f1)
		ntfs-3g -o remove_hiberfile "/dev/$P" "$W/m" || ntfs-3g -o ro "/dev/$P" "$W/m"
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
# -blockdev for the key: a -drive option disappears when it is first unplugged.
qemu-img create -q -f qcow2 -b "$W/USB.raw" -F raw "$W/USB.qcow2"
linux=(); for n in LGPT LMBR LSANS; do linux+=(-drive "if=none,id=$n,format=raw,file=$W/$n.raw,snapshot=on" -device "nvme,drive=$n,serial=$n"); done
# The XFS disks are never opened for writing: snapshot keeps the writes apart
qemu-system-x86_64 -enable-kvm -machine pc -cpu host -smp "$(nproc)" -m 4G "${fw[@]}" \
	-drive if=ide,index=0,format=qcow2,file="$W/win.qcow2",cache=unsafe -device ich9-ahci,id=ahci \
	-drive if=none,id=d0,format=raw,file="$W/ARBRE.raw",snapshot=on,discard=unmap -device ide-hd,bus=ahci.0,drive=d0,serial=ARBRE,rotation_rate=1 \
	-drive if=none,id=d1,format=raw,file="$W/DEBRANCHE.raw",snapshot=on -device ide-hd,bus=ahci.1,drive=d1,serial=DEBRANCHE \
	-drive if=none,id=d2,format=raw,file="$W/SECTEUR4K.raw",snapshot=on \
	-device nvme,drive=d2,serial=SECTEUR4K,logical_block_size=4096,physical_block_size=4096 \
	-drive if=none,id=d4,format=raw,file="$W/ECRIRE.raw",cache=unsafe,discard=unmap -device ide-hd,bus=ahci.2,drive=d4,serial=ECRIRE,rotation_rate=7200 \
	-drive if=none,id=d5,format=raw,file="$W/ABIME.raw",cache=unsafe -device ide-hd,bus=ahci.3,drive=d5,serial=ABIME \
	-drive if=none,id=d6,format=raw,file="$W/BLESSE.raw",cache=unsafe -device ide-hd,bus=ahci.4,drive=d6,serial=BLESSE \
	-drive if=none,id=d7,format=raw,file="$W/JOURNAL.raw",cache=unsafe -device ide-hd,bus=ahci.5,drive=d7,serial=JOURNAL \
	"${linux[@]}" -device qemu-xhci -blockdev driver=qcow2,node-name=d3,file.driver=file,file.filename="$W/USB.qcow2" \
	-nic none -vga std -display none -serial "file:$out/serie.log" -monitor "unix:$W/mon,server,nowait" -rtc base=utc \
	-debugcon "file:$out/trace.log" &
Q=$!
asked() { grep -c "HOTE $1" "$out/serie.log" 2>/dev/null; }
plugged=0 unplugged=0
# The Windows log is shown as it comes: it remains if the job is cut off.
tail --pid=$Q -n +1 -F "$out/serie.log" 2>/dev/null | sed -u 's/^/| /' &
set +x
size=0 last=$SECONDS begin=$SECONDS
while [ $((SECONDS - begin)) -lt 2400 ]; do
	n=$(stat -c %s "$out/serie.log" 2>/dev/null); [ "$n" = "$size" ] || { size=$n; last=$SECONDS; }
	[ $((SECONDS - last)) -lt 420 ] || { echo "ECHEC  plus rien depuis 7 minutes"; break; }
	[ "$(df --output=avail -m "$W" | tail -1)" -gt 1000 ] || { echo "ECHEC  disque de la machine d'essai plein"; break; }
	sleep 3; kill -0 $Q 2>/dev/null || break
	# the guest asks for the USB key to be plugged in or unplugged
	if [ "$(asked brancher)" -gt $plugged ]; then plugged=$((plugged + 1)); mon "device_add usb-storage,drive=d3,id=u3,serial=USB"; fi
	if [ "$(asked arracher)" -gt $unplugged ]; then unplugged=$((unplugged + 1)); mon "device_del u3"; fi
done
if kill -0 $Q 2>/dev/null; then
	mon "screendump $W/s.ppm"; sleep 1; convert "$W/s.ppm" -resize 300% "$W/s.png"; echo "==== ecran :"; tesseract "$W/s.png" - 2>/dev/null | grep .; mon quit; sleep 3; kill -9 $Q 2>/dev/null
fi
echo "==== fin de Windows, $((SECONDS - begin)) s"
[ -z "${COURT:-}" ] || { echo "==== trace du driver"; tail -c 6000 "$out/trace.log"; echo; }

# --- results left on the Windows disk
windows monter && { cp -r "$W/m/t/out/." "$out/"; cp "$W"/m/Windows/Minidump/*.dmp "$out/" 2>/dev/null; windows demonter; }
fail=0
# what Windows wrote, seen by Linux
for n in ECRIRE USB; do
	[ $n = USB ] && qemu-img convert -O raw "$W/USB.qcow2" "$W/USB-fin.raw" && img=$W/USB-fin.raw || img=$W/$n.raw
	dev=$(losetup -f --show -o 1M "$img")
	mount "$dev" "$W/mnt" || { echo "ECHEC  $n : Linux ne le monte pas"; fail=1; }
	if [ $n = ECRIRE ]; then
		python3 "$top/tests/fsd_tree.py" "$W/mnt" "$n" | LC_ALL=C sort >"$W/$n.lin"
		n1=0 n2=0; for l in "$W"/mnt/longs/*; do
			n1=$((n1 + 1)); t=$(readlink "$l"); [ "${#t}" = "$(basename "$l")" ] && [ -z "$(echo "$t" | sed 's|^\(d/\)*xy\{0,1\}$||')" ] && n2=$((n2 + 1))
		done; [ $n1 -gt 100 ] && [ $n1 = $n2 ] && echo "OK     $n : $n2 liens longs relus par Linux" || { echo "ECHEC  $n : liens longs, $n2 sur $n1"; fail=1; }
		(cd "$W/mnt" && ls -la liens; getfattr -d -m user -R liens 2>/dev/null)
	else
		(cd "$W/mnt" && [ -f garde.sha ] && sha256sum -c garde.sha | sort | uniq -c) || { echo "ECHEC  $n : fichiers enregistres"; fail=1; }
	fi
	umount "$W/mnt"
	xfs_repair -n "$dev" >"$out/repair" 2>&1 && echo "OK     $n : xfs_repair" || { echo "ECHEC  $n : xfs_repair"; grep -v "^ *- \|^Phase" "$out/repair" | head -20; fail=1; }
	losetup -d "$dev"
done
[ "$(sha256sum <"$W/ABIME.raw")" = "$(cat "$W/ABIME.sha")" ] && echo "OK     ABIME : disque abime laisse intact, redemarrage compris" || { echo "ECHEC  ABIME : disque modifie (secteur de 512, octets)"; cmp -l "$W/ABIME.avant" "$W/ABIME.raw" | awk '{n[int(($1-1)/512)]++} END {for (s in n) print s, n[s]}' | sort -n | head -40; fail=1; }
for n in BLESSE JOURNAL; do
	dev=$(losetup -f --show -o 1M "$W/$n.raw")
	xfs_repair -n "$dev" >"$out/repair" 2>&1 && echo "OK     $n : repare a la demande" || { echo "ECHEC  $n : xfs_repair"; tail -20 "$out/repair"; fail=1; }
	[ $n = BLESSE ] || { mount "$dev" "$W/mnt"; grep -rqx garde "$W/mnt" && echo "OK     $n : fichier retrouve" || { echo "ECHEC  $n : fichier perdu"; fail=1; }; umount "$W/mnt"; }
	losetup -d "$dev"
done
for n in ARBRE DEBRANCHE SECTEUR4K USB ECRIRE; do
	f=$out/$n.txt
	[ -z "${COURT:-}" ] || [ $n = ECRIRE ] || continue
	if [ ! -f "$f" ]; then echo "ECHEC  $n : pas de resultat"; fail=1; continue; fi
	LC_ALL=C sort "$f" >"$f.trie"
	# absolute links and junctions do not have the same text on both sides
	[ $n = ECRIRE ] && sed -i '/liens\|longs/d' "$f.trie" "$W/$n.lin"
	if cmp -s "$W/$n.lin" "$f.trie"; then echo "OK     $n : $(wc -l <"$f") noms identiques a Linux"
	else echo "ECHEC  $n"; diff "$W/$n.lin" "$f.trie" | cut -c1-200 | head -20; fail=1; fi
	rm "$f.trie"
	[ $n = ECRIRE ] || [ "$(sha256sum <"$W/$n.raw")" = "$(cat "$W/$n.sha")" ] || { echo "ECHEC  $n : disque modifie"; fail=1; }
done
for f in "$out"/*.dmp; do
	[ -f "$f" ] || continue
	echo "ECHEC  ecran bleu : $f"; fail=1
	python3 "$here/dump.py" "$f" build/xfsfsd-debug.sys
done
grep -q "FIN" "$out/serie.log" || { echo "ECHEC  essais interrompus"; fail=1; }
grep "ECHEC" "$out/serie.log" && fail=1
exit $fail
