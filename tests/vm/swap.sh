#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Another disk appears in the same reader while programs write, in a disposable Windows Server 2022:
# nothing of the first disk may reach the second one. As root, with KVM. Method of the ExtFS project.
# ROUNDS, one letter for each: i: at once, which only an emulated reader can do; g: one second without
# a disk; n and m: the same with NTFS, as a reference. At once, Windows itself, below the file system,
# sends again to the new disk the write that the reader refused, with NTFS too: shown, not counted.
set -u
here=$(cd "$(dirname "$0")" && pwd); top=$here/../..; cd "$top" || exit 1
rm -rf out; mkdir out; out=$PWD/out
W=${W:-/mnt/w}; mkdir -p "$W/m" "$W/t" "$W/mnt"; ROUNDS=${ROUNDS:-gmgnigmgniigin}
export DEBIAN_FRONTEND=noninteractive
if [ -z "${DISKS_ONLY:-}" ]; then
	apt-get update >/dev/null
	apt-get install -y make clang lld llvm gcc-mingw-w64-x86-64-posix osslsigncode openssl fdisk parted qemu-system-x86 qemu-utils \
		ntfs-3g xfsprogs socat imagemagick tesseract-ocr python3 >/dev/null || exit 1
	[ -w /dev/kvm ] || { echo "pas de KVM"; exit 1; }
	grep -m1 'model name' /proc/cpuinfo	# some hangs of Windows only happen on some processors
	make -j"$(nproc)" driver files >"$out/build.log" 2>&1 || { tail -30 "$out/build.log"; exit 1; }
	cp -r "build/XFS for Windows" "$here"/guest/* "$W/t"; mv "$W/t/echange.ps1" "$W/t/go.ps1"
fi
printf %s "$ROUNDS" >"$W/t/tours.txt"

# --- the disks: A1 is replaced by B1, and so on
mkdir -p "$W/src"; for n in {1..150}; do head -c $((RANDOM * (n % 9 + 1))) /dev/urandom >"$W/src/f$n"; done
(cd "$W/src" && sha256sum -- *) >"$W/sums"
for ((i = 1; i <= ${#ROUNDS}; i++)); do
	for n in A B; do
		f=$W/$n$i.raw; rm -f "$f" "$W/f"; truncate -s 320M "$W/f"
		case ${ROUNDS:i-1:1} in
		[nm])	kind=7; mkfs.ntfs -q -F -Q -L $n$i "$W/f" >/dev/null 2>&1; [ $n = A ] || { ntfs-3g "$W/f" "$W/mnt" && cp "$W"/src/* "$W/mnt"; umount "$W/mnt"; };;
		*)	mkfs.xfs -q -L $n$i "$W/f"; [ $n = A ] || { mount -o loop "$W/f" "$W/mnt" && cp "$W"/src/* "$W/mnt"; umount "$W/mnt"; };;
		esac
		truncate -s 322M "$f"; echo '2048,655360,7' | sfdisk -q "$f"; dd if="$W/f" of="$f" bs=1M seek=1 conv=notrunc,sparse status=none
		[ $n = A ] || cp --sparse=always "$f" "$f.avant"
	done
done

if [ -z "${DISKS_ONLY:-}" ]; then
VHD=${VHD:-$W/win.vhd}
for i in 1 2 3 4 5; do
	[ -f "$VHD.ok" ] && break
	curl -sL -C - -o "$VHD" 'https://go.microsoft.com/fwlink/p/?linkid=2195166&clcid=0x409&culture=en-us&country=us' && qemu-img info "$VHD" >/dev/null && touch "$VHD.ok"
	sleep 5
done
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
		while [ -e "$W/qsd.pid" ] && kill -0 "$(cat "$W/qsd.pid")" 2>/dev/null; do sleep 1; done
	fi
}
windows monter || exit 1
cp -r "$W/t" "$W/m/t"; mkdir -p "$W/m/Windows/Panther"; cp "$here/guest/unattend.xml" "$W/m/Windows/Panther/unattend.xml"
GPT=$(blkid -p -s PTTYPE -o value "$L"); windows demonter
fw=()
if [ "$GPT" = gpt ]; then
	apt-get install -y ovmf >/dev/null; cp /usr/share/OVMF/OVMF_VARS_4M.fd "$W/v.fd"
	fw=(-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd -drive if=pflash,format=raw,file="$W/v.fd")
fi
mon() { echo "$*" | socat - "unix-connect:$W/mon" | tr -d '\r' | grep -v '^QEMU\|^(qemu)' ; }
qemu-system-x86_64 -enable-kvm -machine pc -cpu host -smp "$(nproc)" -m 4G "${fw[@]}" \
	-drive if=ide,index=0,format=qcow2,file="$W/win.qcow2",cache=unsafe -device qemu-xhci \
	-drive if=none,id=cle,format=raw,file="$W/A1.raw" -device usb-storage,drive=cle,id=u,removable=on,serial=CLE \
	-nic none -vga std -display none -serial "file:$out/serie.log" -monitor "unix:$W/mon,server,nowait" -rtc base=utc &
Q=$!
: >>"$out/serie.log"; tail --pid=$Q -n +1 -F "$out/serie.log" 2>/dev/null | sed -u 's/^/| /' &
done=0 size=0 last=$SECONDS begin=$SECONDS
while [ $((SECONDS - begin)) -lt 2700 ] && kill -0 $Q 2>/dev/null; do
	n=$(stat -c %s "$out/serie.log"); [ "$n" = "$size" ] || { size=$n; last=$SECONDS; }
	[ $((SECONDS - last)) -lt 420 ] || { echo "ECHEC  plus rien depuis 7 minutes"; break; }
	sleep 0.2
	asked=$(tr -d '\r' <"$out/serie.log" | grep -a ' HOTE ' | sed -n "$((done + 1))s/.* HOTE //p"); [ -n "$asked" ] || continue
	done=$((done + 1)); i=${asked#* }
	case $asked in
	"mettre 1") ;;	# since the start
	mettre*)  mon "change cle $W/A$i.raw raw";;
	changer*) sleep 0.$((RANDOM % 9))$((RANDOM % 9)); [[ ${ROUNDS:i-1:1} = [gm] ]] && { mon "eject -f cle"; sleep 1; }
		mon "change cle $W/B$i.raw raw";;
	retirer*) mon "eject -f cle";;
	esac
done
if kill -0 $Q 2>/dev/null; then
	mon "screendump $W/s.ppm"; sleep 1; convert "$W/s.ppm" -resize 300% "$W/s.png"; echo "==== ecran :"; tesseract "$W/s.png" - 2>/dev/null | grep .; mon quit; sleep 3; kill -9 $Q 2>/dev/null
fi
echo "==== fin de Windows, $((SECONDS - begin)) s"
windows monter && { cp "$W"/m/Windows/Minidump/*.dmp "$out/" 2>/dev/null; windows demonter; }
for f in "$out"/*.dmp; do [ -f "$f" ] && { echo "ecran bleu : $f"; python3 "$here/dump.py" "$f" build/xfsfsd-debug.sys; }; done
fi

# --- what Linux finds
fail=0
say() { if [ "$1" = 0 ]; then echo "OK     $2"; elif [[ $w = [nm] ]]; then echo "REPERE, echec avec NTFS : $2"; elif [ $w = i ]; then echo "LIMITE, echange immediat : $2"; else echo "ECHEC  $2"; fail=1; fi; }
part() { dd if="$1" of="$W/f" bs=1M skip=1 count=320 conv=sparse status=none; }
for ((i = 1; i <= ${#ROUNDS}; i++)); do
	w=${ROUNDS:i-1:1}; what="tour $i ($w)"
	# sectors of the second disk that come from the first one: the data of the programs, or a block
	# that bears the identity of the first volume
	python3 -I - "$W/A$i.raw" "$W/B$i.raw" "$W/B$i.raw.avant" <<-'P'; say $? "$what : rien du premier disque sur le second"
	import sys
	a, new, old = (open(x, "rb") for x in sys.argv[1:])
	a.seek(1 << 20); sb = a.read(512); xfs = sb[:4] == b"XFSB"
	marks = [b"CHARGE-DU-PREMIER"] + ([sb[32:48]] if xfs else [])
	block = int.from_bytes(sb[4:8], "big"); start = int.from_bytes(sb[48:56], "big"); group = int.from_bytes(sb[84:88], "big")
	first = ((start >> sb[124]) * group + (start & (1 << sb[124]) - 1)) * block // 512 + 2048 if xfs else 0
	last = first + int.from_bytes(sb[96:100], "big") * block // 512 if xfs else 0
	changed, bad, at = [], [], 0
	while x := new.read(1 << 20):
	    y = old.read(1 << 20)
	    if x != y:
	        for k in range(0, len(x), 512):
	            if x[k:k + 512] != y[k:k + 512]:
	                changed.append(at + k // 512)
	                if any(m in x[k:k + 512] for m in marks): bad.append(at + k // 512)
	    at += len(x) // 512
	out = [s for s in changed if not first <= s < last]
	print(f"       {len(changed)} secteurs changes, {len(out)} hors du journal {out[:12]} ; venus du premier disque : {len(bad)} {bad[:12]}")
	sys.exit(bool(bad))
	P
	part "$W/B$i.raw"
	if [[ $w = [nm] ]]; then ntfs-3g "$W/f" "$W/mnt"; else mount -o loop "$W/f" "$W/mnt"; fi
	say $? "$what : second disque monte par Linux"
	(cd "$W/mnt" && sha256sum --quiet -c "$W/sums" 2>&1 | head -5 | sed 's/^/       /'; exit "${PIPESTATUS[0]}"); say $? "$what : fichiers du second disque"
	umount "$W/mnt"; [[ $w = [nm] ]] && continue
	xfs_repair -n "$W/f" >"$out/repair" 2>&1; r=$?; [ $r = 0 ] || tail -15 "$out/repair"; say $r "$what : second disque verifie"
	part "$W/A$i.raw"; mount -o loop "$W/f" "$W/mnt" && umount "$W/mnt"; xfs_repair -n "$W/f" >"$out/repair" 2>&1; r=$?; [ $r = 0 ] || tail -15 "$out/repair"; say $r "$what : premier disque verifie"
done
[ -n "${DISKS_ONLY:-}" ] || { grep -aq " FIN" "$out/serie.log" || { echo "ECHEC  essais interrompus"; fail=1; }; grep -a "ECHEC" "$out/serie.log" | while read -r line; do
	n=$(sed -n 's/.*tour \([0-9]*\) .*/\1/p' <<<"$line"); echo "$line"; [ "${n:+${ROUNDS:n-1:1}}" = i ] || touch "$out/bad"; done; [ ! -e "$out/bad" ] || fail=1; }
exit $fail
