#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# A LUKS volume when Windows hibernates and sleeps, in a disposable Windows Server 2022: it must be
# locked, and its key must not stay in the memory of the machine. As root, with KVM.
# COUPE=taille: the power goes off, or a USB disk is unplugged, while the size of XFS changes.
# COUPE=verrou: the same while XFS grows under BitLocker, then a normal restart.
# COUPE=1: instead, the power goes off while BitLocker is being turned on for XFS disks.
# COUPE=bruit: BitLocker makes a part of a mounted XFS volume unreadable: Windows must not stop.
# COUPE=melange: programs read and write all the time while the size changes.
case "${COUPE:-}" in bruit | melange) SUITE=$COUPE COUPE=verrou ;; esac
set -ux
here=$(cd "$(dirname "$0")" && pwd); top=$here/../..; cd "$top" || exit 1
rm -rf out; mkdir out; out=$PWD/out
W=${W:-/mnt/w}; mkdir -p "$W/m" "$W/t" "$W/mnt"
export DEBIAN_FRONTEND=noninteractive
apt-get update >/dev/null
apt-get install -y make clang lld llvm gcc-mingw-w64-x86-64-posix osslsigncode openssl fdisk parted qemu-system-x86 qemu-utils \
	ntfs-3g xfsprogs socat imagemagick tesseract-ocr python3 cryptsetup-bin >/dev/null || exit 1
[ -w /dev/kvm ] || { echo "pas de KVM"; exit 1; }
grep -m1 'model name' /proc/cpuinfo	# some hangs of Windows only happen on some processors
case "${COUPE:-}" in taille | verrou) probe=1 ;; *) probe= ;; esac
[ -z "$probe" ] || git apply tests/vm/probe.patch || exit 1
make -j"$(nproc)" TRACE=1 driver files >"$out/build.log" 2>&1 || { tail -30 "$out/build.log"; exit 1; }
cp -r "build/XFS for Windows" "$here"/guest/* "$W/t"; what=veille; [ -z "${COUPE:-}" ] || what=coupe; [ -z "$probe" ] || { what=$COUPE; make build/uxfs_test.exe build/volfmt_test.exe >>"$out/build.log" 2>&1; cp build/uxfs_test.exe build/volfmt_test.exe "$W/t"; }; mv "$W/t/$what.ps1" "$W/t/go.ps1"
[ -z "${SUITE:-}" ] || { sed '/^\$random = /,$d' "$here/guest/verrou.ps1"; cat "$here/guest/$SUITE.ps1"; } >"$W/t/go.ps1"

# --- the disk; its key is known: volume.key
head -c 64 /dev/urandom >"$W/volume.key"; echo -n essai >"$W/t/luks.key"; k=xfs$$
truncate -s 336M "$W/f"
cryptsetup luksFormat -q --type luks2 --cipher aes-xts-plain64 --key-size 512 --volume-key-file "$W/volume.key" --pbkdf argon2id --pbkdf-memory 262144 --pbkdf-force-iterations 4 --pbkdf-parallel 2 "$W/f" "$W/t/luks.key" || exit 1
cryptsetup open --key-file "$W/t/luks.key" "$W/f" $k; mkfs.xfs -q -L SECRET /dev/mapper/$k; mount /dev/mapper/$k "$W/mnt"
head -c 60M /dev/urandom >"$W/mnt/grand"; sha256sum <"$W/mnt/grand" | cut -d' ' -f1 >"$W/t/grand.sum"
umount "$W/mnt"; cryptsetup close $k
truncate -s 338M "$W/luks.raw"; echo '2048,688128,7' | sfdisk -q "$W/luks.raw"; dd if="$W/f" of="$W/luks.raw" bs=1M seek=1 conv=notrunc status=none
sum=$(sha256sum <"$W/luks.raw"); disks=()
[ -z "${CHIFFRE:-}" ] || printf "chiffre%s\r\n" 50 700 50 400 700 50 400 1500 >"$W/t/coupes.txt"
if [ "${COUPE:-}" = verrou ]; then
	for i in {1..11}; do	# Windows formats them, with room after the partition; 8 to 10: USB
		truncate -s 638M "$W/c$i.raw"; echo "2048,688128,7" | sfdisk -q "$W/c$i.raw"
		case $i in 8 | 9 | 10) disks+=(-blockdev "driver=raw,node-name=c$i,file.driver=file,file.filename=$W/c$i.raw") ;;
		*) disks+=(-drive "if=none,id=c$i,format=raw,file=$W/c$i.raw,cache=unsafe" -device "ide-hd,bus=ahci$(((i - 1) / 6)).$(((i - 1) % 6)),drive=c$i,serial=COUPE$i-") ;; esac
	done
elif [ -n "${COUPE:-}" ]; then
	many=8; [ "$COUPE" != taille ] || many=17
	for ((i = 1; i <= many; i++)); do	# XFS disks with the same files, one for each cut
		truncate -s 0 "$W/f"; truncate -s 336M "$W/f"; mkfs.xfs -q -L COUPE$i "$W/f"; mount "$W/f" "$W/mnt"
		if [ $i = 1 ]; then mkdir "$W/src"; for n in {1..200}; do head -c $((RANDOM * (n % 9 + 1))) /dev/urandom >"$W/src/f$n"; done; head -c 60M /dev/urandom >"$W/src/grand"; fi
		cp "$W"/src/* "$W/mnt"; umount "$W/mnt"
		size=336; [ "$COUPE" != taille ] || size=636	# room to grow in the partition
		truncate -s $((size + 2))M "$W/c$i.raw"; echo "2048,$((size * 2048)),7" | sfdisk -q "$W/c$i.raw"; dd if="$W/f" of="$W/c$i.raw" bs=1M seek=1 conv=notrunc status=none
		if [ $i -gt 12 ]; then		# USB: plugged and unplugged by the monitor
			disks+=(-blockdev "driver=raw,node-name=c$i,file.driver=file,file.filename=$W/c$i.raw"); continue
		fi
		disks+=(-drive "if=none,id=c$i,format=raw,file=$W/c$i.raw,cache=unsafe" -device "ide-hd,bus=ahci$(((i - 1) / 6)).$(((i - 1) % 6)),drive=c$i,serial=COUPE$i")
	done
	(cd "$W/src"; sha256sum *) >"$W/t/coupe.sum"; rm -r "$W/src"
fi

VHD=${VHD:-$W/win.vhd}
for i in 1 2 3 4 5; do
	[ -f "$VHD.ok" ] && break
	curl -sL -C - -o "$VHD" 'https://go.microsoft.com/fwlink/p/?linkid=2195166&clcid=0x409&culture=en-us&country=us' && qemu-img info "$VHD" >/dev/null && touch "$VHD.ok"
	sleep 5
done
F=$(qemu-img info "$VHD" | sed -n 's/^file format: //p'); [ "$F" = raw ] && F=vpc
qemu-img create -q -f qcow2 -b "$VHD" -F "$F" "$W/win.qcow2" || exit 1
touch "$W/win.raw"
qemu-storage-daemon --blockdev driver=file,node-name=f,filename="$W/win.qcow2" --blockdev driver=qcow2,node-name=q,file=f \
	--export type=fuse,id=e,node-name=q,mountpoint="$W/win.raw",writable=on --daemonize --pidfile "$W/qsd.pid" || exit 1
L=$(losetup -fP --show "$W/win.raw"); partprobe "$L"; sleep 1
P=$(lsblk -bnro NAME,SIZE "$L"p* | sort -k2 -n | tail -1 | cut -d' ' -f1)
ntfs-3g -o remove_hiberfile "/dev/$P" "$W/m" || exit 1
cp -r "$W/t" "$W/m/t"; mkdir -p "$W/m/Windows/Panther"; cp "$here/guest/unattend.xml" "$W/m/Windows/Panther/unattend.xml"
# to read what each thread waits for, if Windows hangs
[ -z "${COUPE:-}" ] || python3 -I "$here/symbols.py" "$W/m/symboles" "$W/m/Windows/System32/ntoskrnl.exe" "$W/m/Windows/System32/drivers/fvevol.sys"
GPT=$(blkid -p -s PTTYPE -o value "$L")
sync; umount "$W/m"; losetup -d "$L"; sleep 2; kill "$(cat "$W/qsd.pid")"; while [ -e "$W/qsd.pid" ] && kill -0 "$(cat "$W/qsd.pid")" 2>/dev/null; do sleep 1; done
fw=()
if [ "$GPT" = gpt ]; then
	apt-get install -y ovmf >/dev/null; cp /usr/share/OVMF/OVMF_VARS_4M.fd "$W/v.fd"
	fw=(-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd -drive if=pflash,format=raw,file="$W/v.fd")
fi
picture() { mon "screendump $W/s.ppm" >/dev/null; sleep 1; convert "$W/s.ppm" -resize 800 -quality 50 "$W/s.jpg"; base64 -w 4000 "$W/s.jpg" | sed "s/^/IMAGE $1 /"; }
mon() { echo "$*" | socat - "unix-connect:$W/mon"; }
start()		# the same machine each time: Windows goes on from its hibernation file
{
	started=$((started + 1))
	qemu-system-x86_64 -enable-kvm -machine pc -cpu host -smp "$(nproc)" -m 3G "${fw[@]}" \
		-global PIIX4_PM.disable_s3=0 -global PIIX4_PM.disable_s4=0 \
		-drive if=ide,index=0,format=qcow2,file="$W/win.qcow2",cache=unsafe -device ich9-ahci,id=ahci \
		-drive if=none,id=d0,format=raw,file="$W/luks.raw",cache=unsafe -device ide-hd,bus=ahci.0,drive=d0,serial=CHIFFRE \
		-device ich9-ahci,id=ahci0 -device ich9-ahci,id=ahci1 -device qemu-xhci,id=xhci "${disks[@]}" \
		-nic "$nic" -vga std -display none -chardev "file,id=s,path=$out/serie.log,append=on" -serial chardev:s \
		-monitor "unix:$W/mon,server,nowait" -rtc base=utc -debugcon "file:$out/trace$started.log" &
	Q=$!
}
started=0 nic=none; : >"$out/serie.log"; start
tail -n +1 -F "$out/serie.log" 2>/dev/null | sed -u 's/^/| /' & T=$!
set +x
seen=0 slept=0 plugs=0 paused=0 last=$SECONDS begin=$SECONDS size=0 fail=0 hibernated=0
while [ $((SECONDS - begin)) -lt 5400 ]; do
	n=$(stat -c %s "$out/serie.log"); [ "$n" = "$size" ] || { size=$n; last=$SECONDS; }
	if [ $((SECONDS - last)) -ge 420 ]; then
		echo "ECHEC  plus rien depuis 7 minutes"; fail=1
		[ -n "${COUPE:-}" ] && [ -z "${nmi:-}" ] || break
		# Windows copies its memory, starts again, and finds what each thread was waiting for
		nmi=1 last=$SECONDS; picture bloque; mon info registers | grep -a 'RIP\|CPL'; mon nmi >/dev/null; sleep 20; picture nmi
	fi
	sleep 0.2
	if [ "$(grep -c 'HOTE couper' "$out/serie.log")" -gt $slept ]; then
		slept=$((slept + 1)); kill -9 $Q; wait $Q 2>/dev/null
		[ "$COUPE" != taille ] || cp --sparse=always "$W/c$((slept + 2)).raw" "$W/c$((slept + 2)).cut"
		echo "==== coupure $slept ; sur le disque : $(dd if="$W/c$((slept + $([ "$COUPE" = taille ] && echo 2 || echo 0))).raw" bs=1 skip=1048576 count=11 status=none | tr -c '[:print:]' .)"; start; last=$SECONDS; continue
	fi
	if ! kill -0 $Q 2>/dev/null; then
		grep -q " FIN" "$out/serie.log" && break
		[ -z "${nmi:-}" ] && ! grep -q 'HOTE reseau' "$out/serie.log" || nic=user
		hibernated=$((hibernated + 1)); [ $hibernated -le 5 ] || { echo "ECHEC  machine arretee"; fail=1; break; }
		echo "==== machine eteinte ; remise en marche dans 20 s"; sleep 20; start; last=$SECONDS; continue
	fi
	if [ "$(grep -c 'HOTE usb' "$out/serie.log")" -gt $plugs ]; then
		plugs=$((plugs + 1)); set -- $(grep 'HOTE usb' "$out/serie.log" | sed -n "${plugs}p" | tr -d '\r' | sed 's/.*HOTE usb //')
		if [ "$1" = arracher ]; then mon "device_del u$2"; else mon "device_add usb-storage,id=u$2,bus=xhci.0,drive=c$2,serial=COUPE$2-"; fi | tail -n +2 | grep . | sed 's/^/==== qemu : /'
	fi
	n=$(grep -c 'HOTE memoire' "$out/serie.log") what=
	if [ "$n" -gt $seen ]; then
		seen=$n; what=$(grep 'HOTE memoire' "$out/serie.log" | tail -1 | sed 's/.*memoire //;s/\r//')
	elif [ $paused != $started ] && grep -aq 'keys erased' "$out/trace$started.log"; then
		# Windows is going to copy the memory to the disk: what will it find there?
		paused=$started; what=hibernation; mon stop >/dev/null
	fi
	if [ -n "$what" ]; then
		rm -f "$W/ram"; mon "pmemsave 0 0xc0000000 \"$W/ram\"" >/dev/null
		for i in {1..20}; do sleep 1; [ "$(stat -c %s "$W/ram" 2>/dev/null)" != 3221225472 ] || break; done
		python3 -I - "$W/ram" "$W/volume.key" "$what" <<-'P' || fail=1
		import mmap, sys
		key = open(sys.argv[2], "rb").read()
		with open(sys.argv[1], "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
		    found = []
		    for part in (key[:32], key[32:]):
		        at, n = m.find(part), 0
		        while at >= 0:
		            n += 1; at = m.find(part, at + 1)
		        found.append(n)
		want = sys.argv[3] == "deverrouille"
		ok = all(found) if want else not any(found)
		print("OK    " if ok else "ECHEC ", f"cle dans la memoire, {sys.argv[3]} : {found} fois")
		sys.exit(not ok)
		P
		[ "$what" != hibernation ] || mon cont >/dev/null
	fi
	if [ "$(grep -c 'HOTE veille' "$out/serie.log")" -gt $slept ] && mon "info status" | grep -q suspended; then
		slept=$((slept + 1)); echo "==== en veille ; reveil dans 20 s"; sleep 20; mon system_wakeup >/dev/null
	fi
done
if kill -0 $Q 2>/dev/null; then
	picture fin; mon "screendump $W/s.ppm" >/dev/null; sleep 1; convert "$W/s.ppm" -resize 300% "$W/s.png"; echo "==== ecran :"; tesseract "$W/s.png" - 2>/dev/null | grep .; mon quit >/dev/null; sleep 3; kill -9 $Q 2>/dev/null
fi
kill $T
# the lines of the driver in the stacks
grep -ao 'xfsfsd+0x[0-9a-f]*' "$out/serie.log" | sort -u | while read -r a; do
	echo "$a : $(llvm-symbolizer --obj=build/xfsfsd-debug.sys --functions=linkage --basenames $((0x140000000 + ${a#*+} - 1)) | grep . | paste -sd' ')"
done
k=$((0x$(llvm-nm build/xfsfsd-debug.sys | awk '/ xc_kill_vol$/ { print $1 }')))
grep -ahoE '(by|from) [0-9a-f]+' "$out"/trace*.log | sort | uniq -c | while read -r n w a; do v=$((0x$a)); [ $v -lt $((1 << 31)) ] || v=$((v - (1 << 32))); echo "$n x $w $a : $(llvm-symbolizer --obj=build/xfsfsd-debug.sys --functions=linkage --basenames $((k + v - 1)) | grep . | paste -sd' ')"; done
for i in $(seq $started); do echo "==== trace du driver, demarrage $i"; tr -d '\r' <"$out/trace$i.log" | grep -av '^commit\|^LUKS on\|^LUKS volume, no key 0* *$' | sed 's/^LUKS volume, no key 0* *//' | tail -c 60000; echo; done
echo "==== fin, $((SECONDS - begin)) s"
[ "$(sha256sum <"$W/luks.raw")" = "$sum" ] && echo "OK     rien n'est ecrit sur le disque LUKS" || { echo "ECHEC  disque LUKS modifie"; fail=1; }
if [ "${COUPE:-}" = taille ]; then
	# the disk as the power cut left it, given to Linux alone; then what Windows made of it
	for i in {1..17}; do for f in cut raw; do
		[ -f "$W/c$i.$f" ] || continue
		dev=$(losetup -f --show -o 1M "$W/c$i.$f"); before=$(xfs_db -r -c 'sb 0' -c 'p dblocks agcount' "$dev" 2>/dev/null | tr '\n' ' '); log=$(xfs_logprint -t "$dev" 2>&1 | grep -c 'state: <DIRTY>')
		if mount "$dev" "$W/mnt"; then
			bad=$(cd "$W/mnt" && sha256sum -c "$W/t/coupe.sum" 2>/dev/null | grep -vc ': OK$'); after=$(df -m --output=size "$W/mnt" | tail -1); umount "$W/mnt"
			xfs_repair -n "$dev" >"$out/repair" 2>&1; r=$?; late=
			# copies of the superblock not written yet, as with xfs_growfs: the driver writes them when it mounts
			g0=$(xfs_db -r -c 'sb 0' -c 'p dblocks agcount' "$dev" 2>/dev/null); g1=$(xfs_db -r -c 'sb 1' -c 'p dblocks agcount' "$dev" 2>/dev/null)
			[ $r != 0 ] && [ $f = cut ] && [ "$g0" != "$g1" ] && { xfs_repair "$dev" >"$out/repair2" 2>&1; xfs_repair -n "$dev" >/dev/null 2>&1; r=$?; late=", copies en retard puis reparees"; mount "$dev" "$W/mnt" && { bad=$(cd "$W/mnt" && sha256sum -c "$W/t/coupe.sum" 2>/dev/null | grep -vc ': OK$'); umount "$W/mnt"; }; }
			[ "$bad$r" = 00 ] && ok=OK || { ok=ECHEC; fail=1; tail -20 "$out/repair"; }
			echo "$ok  Linux, disque $i.$f : $before, journal a rejouer $log ; monte, $after Mio, fichiers abimes $bad, xfs_repair $r$late"
		else echo "ECHEC  Linux ne monte pas $i.$f ($before)"; fail=1; fi
		losetup -d "$dev"
	done; done
fi
grep -q " FIN" "$out/serie.log" || { echo "ECHEC  essais interrompus"; fail=1; }
grep "ECHEC" "$out/serie.log" && fail=1
exit $fail
