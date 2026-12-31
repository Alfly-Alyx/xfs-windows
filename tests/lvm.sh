#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Disks made by the real LVM tools, read by luks/lvm.c. Where each logical volume is comes from
# "lvs", never from our code. Nothing is activated: no device-mapper. Needs root (loop devices),
# lvm2, gcc.
here=$(cd "$(dirname "$0")" && pwd); cd "$here/.." || exit 1
W=$(mktemp -d); trap 'losetup -D 2>/dev/null; rm -rf "${W:?}"' EXIT
gcc -std=gnu11 -Wall -Wextra -g -fsanitize=address,undefined -o "$W/t" tests/lvm_test.c luks/lvm.c || exit 1
cd "$W" || exit 1
good=0 bad=0
ok() { echo "OK     $*"; good=$((good + 1)); }
ko() { echo "ECHEC  $*"; bad=$((bad + 1)); }
L=()
new()	# megabytes of each disk...
{
	local m; for m in "${L[@]}"; do losetup -d "$m"; done; L=(); rm -f d?.img; n=0
	for m in "$@"; do truncate -s "${m}M" d$n.img; L+=("$(losetup -f --show d$n.img)"); n=$((n + 1)); done
	only=; for m in "${L[@]}"; do only="$only\"a|^$m\$|\","; done
}
lvm_() { local c=$1; shift; "$c" --driverloaded n --config "devices{use_devicesfile=0 filter=[$only\"r|.*|\"]} backup{backup=0 archive=0}" "$@" >>lvm.log 2>&1 || { echo "  $c $* : $(tail -1 lvm.log)"; return 1; }; }
lv() { lvm_ lvcreate -y -an -Zn -Wn "$@"; }
truth() { "$here/lvm_places.sh" "${L[0]}" "$1"; }	# group/volume
# Data put in the volume at the places given by LVM, then found again
content()	# group/volume, what
{
	local places p at=0 size=0 mine; places=$(truth "$1"); for p in $places; do size=$((size + ${p#*+})); done
	rm -f copy; head -c $((size * 512)) /dev/urandom >c.img
	for p in $places; do dd if=c.img of="${L[0]}" bs=1M iflag=skip_bytes,count_bytes oflag=seek_bytes skip=$((at * 512)) count=$((${p#*+} * 512)) seek=$((${p%+*} * 512)) conv=notrunc status=none; at=$((at + ${p#*+})); done; sync
	mine=$(./t d0.img "$1" copy | grep "^$1 "); [ "$mine" = "$1 $places" ] && cmp -s c.img copy && ok "$2 : $(echo "$places" | wc -w) morceaux, $((size / 2048)) Mio" || ko "$2 : LVM $places ; ici $mine"
}
seen() { ./t d0.img 2>&1 | grep -q "^$1 $2" && ok "$3 : refuse, $2" || ko "$3 : $(./t d0.img 2>&1 | head -5 | tr '\n' ';')"; }

new 400; lvm_ pvcreate "${L[0]}"; lvm_ vgcreate fedora "${L[0]}"; lv -L 200M -n root fedora; lv -L 40M -n swap fedora; content fedora/root "un volume entier"; content fedora/swap "un second volume"
[ "$(./t d0.img | wc -l)" = 3 ] && ok "deux volumes dans la liste" || ko "liste : $(./t d0.img)"
new 700; lvm_ pvcreate --metadatasize 64k "${L[0]}"; lvm_ vgcreate -s 1M ubuntu-vg "${L[0]}"; lv -L 30M -n ubuntu-lv ubuntu-vg
for i in $(seq 1 40); do lv -L 2M -n t$i ubuntu-vg; lvm_ lvextend -An -L +3M ubuntu-vg/ubuntu-lv; done
content ubuntu-vg/ubuntu-lv "volume agrandi 40 fois"
for i in $(seq 1 60); do lvm_ lvchange --addtag etiquette-numero-$i ubuntu-vg/t$((i % 40 + 1)); [ $((i % 6)) = 0 ] && { ./t d0.img | grep -q "^ubuntu-vg/ubuntu-lv $(truth ubuntu-vg/ubuntu-lv)\$" || ko "texte ecrit $i fois"; }; done; content ubuntu-vg/ubuntu-lv "texte ecrit 200 fois, il fait le tour de sa zone"
for i in $(seq 1 100); do lv -L 1M -n u$i ubuntu-vg; lvm_ lvextend -An -L +1M ubuntu-vg/ubuntu-lv; done; seen ubuntu-vg/ubuntu-lv 'too many parts' "volume en plus de 128 morceaux"
new 300; lvm_ pvcreate --metadatacopies 2 "${L[0]}"; lvm_ vgcreate -s 128k deux "${L[0]}"; lv -l 700 -n a.b+c_d deux; content deux/a.b+c_d "deux copies de la description, morceaux de 128 Kio"
dd if=/dev/urandom of="${L[0]}" bs=512 seek=8 count=1 conv=notrunc status=none; sync; [ "$(./t d0.img | sed -n 2p)" = "deux/a.b+c_d $(truth deux/a.b+c_d)" ] && ok "premiere copie abimee : la seconde sert" || ko "premiere copie abimee : $(./t d0.img)"
new 300; lvm_ pvcreate --dataalignment 7M --labelsector 3 "${L[0]}"; lvm_ vgcreate x "${L[0]}"; lv -l 100%FREE -n tout x; content x/tout "tout le disque, donnees a partir de 7 Mio"
new 300 300 300; lvm_ pvcreate "${L[@]}"; lvm_ vgcreate multi "${L[@]}"; lv -L 40M -n seul multi "${L[0]}"; lv -L 20M -n ailleurs multi "${L[1]}"; lv -L 400M -n long multi; lv -i 2 -L 40M -n bandes multi; content multi/seul "groupe de trois disques, volume sur le premier"
seen multi/long 'several disks' "volume sur deux disques"; seen multi/ailleurs 'several disks' "volume sur un autre disque"; seen multi/bandes striped "volume en bandes"
# LVM only creates these kinds with device-mapper: their description is written here, LVM checks it
# and puts it on the disk
describe()	# volumes...
{
	new 600; lvm_ pvcreate "${L[0]}"; id=$(pvs --driverloaded n --config "devices{use_devicesfile=0 filter=[$only\"r|.*|\"]}" --noheadings -o pv_uuid "${L[0]}" 2>/dev/null | tr -d ' ')
	python3 - "$id" "${L[0]}" "$@" >desc <<'P'
import sys, random, string
random.seed(1); u = lambda: '-'.join(''.join(random.choice(string.ascii_letters + string.digits) for _ in range(n)) for n in (6, 4, 4, 4, 4, 4, 6))
out = 'contents = "Text Format Volume Group"\nversion = 1\ndescription = ""\ncreation_host = "x"\ncreation_time = 1\nt {\nid = "%s"\nseqno = 1\nformat = "lvm2"\nstatus = ["RESIZEABLE", "READ", "WRITE"]\nflags = []\nextent_size = 8192\nmax_lv = 0\nmax_pv = 0\nmetadata_copies = 0\nphysical_volumes {\npv0 {\nid = "%s"\ndevice = "%s"\nstatus = ["ALLOCATABLE"]\nflags = []\ndev_size = 1228800\npe_start = 2048\npe_count = 149\n}\n}\nlogical_volumes {\n' % (u(), sys.argv[1], sys.argv[2])
line = lambda name, at, n, shown: (name, shown, n, 'type = "striped"\nstripe_count = 1\nstripes = [ "pv0", %d ]' % at)
kinds = {
 'raid1': [('v', 1, 10, 'type = "raid1"\ndevice_count = 2\nregion_size = 1024\nraids = [ "v_rmeta_0", "v_rimage_0", "v_rmeta_1", "v_rimage_1" ]')] + [line('v_rmeta_%d' % i, i * 11, 1, 0) for i in (0, 1)] + [line('v_rimage_%d' % i, i * 11 + 1, 10, 0) for i in (0, 1)],
 'thin': [('reserve', 1, 10, 'type = "thin-pool"\nmetadata = "reserve_tmeta"\npool = "reserve_tdata"\ntransaction_id = 1\nchunk_size = 128\ndiscards = "passdown"\nzero_new_blocks = 1'), ('v', 1, 20, 'type = "thin"\nthin_pool = "reserve"\ntransaction_id = 0\ndevice_id = 1'), line('reserve_tmeta', 0, 1, 0), line('reserve_tdata', 1, 10, 0)],
 'snapshot': [line('v', 0, 20, 1), line('photo', 20, 5, 1), ('snapshot0', 0, 20, 'type = "snapshot"\nchunk_size = 8\norigin = "v"\ncow_store = "photo"')],
 'merging': [line('v', 0, 20, 1), line('photo', 20, 5, 0), ('snapshot0', 0, 20, 'type = "snapshot"\nchunk_size = 8\norigin = "v"\nmerging_store = "photo"')],
 'cache': [('rapide', 0, 5, 'type = "cache-pool"\ndata = "rapide_cdata"\nmetadata = "rapide_cmeta"\nchunk_size = 128\nmetadata_format = 2\ncache_mode = "writethrough"\npolicy = "smq"'), ('v', 1, 20, 'type = "cache"\ncache_pool = "rapide"\norigin = "v_corig"'), line('v_corig', 0, 20, 0), line('rapide_cdata', 20, 5, 0), line('rapide_cmeta', 25, 2, 0)],
}
for name, shown, n, seg in kinds[sys.argv[3]]:
    out += '%s {\nid = "%s"\nstatus = [ "READ", "WRITE"%s ]\nflags = []\nsegment_count = 1\nsegment1 {\nstart_extent = 0\nextent_count = %d\n%s\n}\n}\n' % (name, u(), ', "VISIBLE"' if shown else '', n, seg)
print(out + '}\n}')
P
	lvm_ vgcfgrestore --force -f desc t; sync
}
describe raid1; seen t/v raid1 "miroir"; [ "$(./t d0.img | wc -l)" = 2 ] && ok "miroir : ses morceaux ne sont pas dans la liste" || ko "miroir : $(./t d0.img)"
describe thin; seen t/v 'thin$' "volume mince"; seen t/reserve thin-pool "reserve de volumes minces"
describe snapshot; [ "$(./t d0.img | wc -l)" = 2 ] && ok "copie instantanee : pas dans la liste" || ko "copie instantanee : $(./t d0.img)"; content t/v "volume qui a une copie instantanee"
describe merging; seen t/v snapshot "volume pendant le retour d'une copie instantanee"
describe cache; seen t/v 'cache$' "volume avec cache"
new 50; [ "$(./t d0.img)" = "NONE 0" ] && ok "pas LVM" || ko "pas LVM"; lvm_ pvcreate "${L[0]}"; [ "$(./t d0.img)" = "DAMAGED 0" ] && ok "disque LVM sans groupe" || ko "sans groupe : $(./t d0.img)"

# damage at random, with right checksums so that it goes further: never a crash
new 100; lvm_ pvcreate "${L[0]}"; lvm_ vgcreate f "${L[0]}"; lv -L 20M -n a f; lv -L 8M -n b f; lvm_ lvextend -L +12M f/a; sync
cat >fuzz.py <<'P'
import random, subprocess, struct
def crc(b):
    c = 0xf597a6cf
    for x in b:
        c ^= x
        for _ in range(8): c = c >> 1 ^ (0xedb88320 if c & 1 else 0)
    return c
base = open('d0.img', 'rb').read(2 << 20); random.seed(3); seen = {}; crash = 0
at, size = struct.unpack_from('<QQ', base, 4096 + 40)
for i in range(600):
    b = bytearray(base); kind = i % 3
    if kind == 0:
        p = 4096 + at
        for _ in range(random.choice((1, 1, 2, 6))):
            q = p + random.randrange(size); b[q] = random.choice(b'{}[]",=#0123456789azAZ\\\0 \n')
        if i % 30 == 0: b[p:p + size] = (random.choice((b'{', b'[', b'a{', b'"', b'a=[', b'\\')) * size)[:size]
        if i % 30 == 3: b[p + random.randrange(size):p + size] = b''; b = (b + bytes(1 << 20))[:2 << 20]
        struct.pack_into('<I', b, 4096 + 56, crc(b[p:p + size]))
    elif kind == 1:
        for _ in range(random.choice((1, 2))): struct.pack_into('<Q', b, 4096 + random.choice((24, 32, 40, 48, 56)), random.choice((0, 1, 511, 512, 513, 4096, 1 << 20, (1 << 32) - 1, 1 << 40, 1 << 63, (1 << 64) - 1, (1 << 64) - 512)))
    else:
        struct.pack_into('<I' if i % 2 else '<Q', b, 512 + random.randrange(20, 160), random.choice((0, 1, 31, 32, 511, 512, 4096, 0xffffffff, 1 << 20)))
    struct.pack_into('<I', b, 4096, crc(b[4100:4608])); struct.pack_into('<I', b, 512 + 16, crc(b[512 + 20:1024]))
    open('f.img', 'wb').write(b + bytes(98 << 20) if i % 50 == 0 else b)
    with open('f.img', 'r+b') as f: f.truncate(random.choice((100 << 20, 100 << 20, 100 << 20, 1 << 20, 5000)))
    r = subprocess.run(['./t', 'f.img', 'f/a', 'copy'], capture_output=True, text=True); k = r.stdout.split(' ')[0]; seen[k] = seen.get(k, 0) + 1
    if r.returncode not in (0, 1) or r.stderr: crash += 1; print(i, r.returncode, r.stderr[:300])
print(seen); raise SystemExit(crash != 0)
P
python3 fuzz.py && ok "600 descriptions abimees : aucun arret, aucun morceau hors du disque" || ko "descriptions abimees"
echo; echo "$good reussis, $bad echoues"; [ $bad = 0 ]
