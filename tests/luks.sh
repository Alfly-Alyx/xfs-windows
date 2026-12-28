#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# LUKS headers made by cryptsetup, opened by the code of luks/ (luks_test.exe, under wine).
# The content is encrypted by another program (OpenSSL, through Python), not by dm-crypt.
# Needs: make build/luks_test.exe; cryptsetup, python3-cryptography, wine
cd "$(dirname "$0")/.." || exit 1
B=$PWD/build; W=$(mktemp -d); trap 'rm -rf "${W:?}"' EXIT; cd "$W" || exit 1
good=0 bad=0
ok() { echo "OK     $*"; good=$((good + 1)); }
ko() { echo "ECHEC  $*"; bad=$((bad + 1)); }
run() { printf %s "$2" >secret; env -i HOME="$HOME" PATH="$PATH" WINEDEBUG=-all wine "$B/luks_test.exe" "$1" secret out 2>/dev/null | tr -d '\r'; }
head -c 3M /dev/urandom >content
make_volume()	# cipher bits sector options...
{
	local cipher=$1 bits=$2 sector=$3; shift 3
	rm -f v.img; truncate -s 40M v.img; head -c $((bits / 8)) /dev/urandom >key
	printf %s "$pass" | cryptsetup luksFormat -q --cipher "$cipher" --key-size "$bits" --volume-key-file key "$@" v.img - || return 1
	at=$(cryptsetup luksDump v.img | awk '/Payload offset/ { print $3 * 512 } /offset:/ && !n++ { print $2 }' | head -1)
	python3 "$B/../tests/luks_encrypt.py" v.img content "$at" "$cipher" "$sector" key
}
check()	# what
{
	run v.img "$pass" >log; if grep -q ^OK log && cmp -n 3M -s out content; then ok "$1 : $(head -1 log)"; else ko "$1 : $(cat log)"; fi
}
pass='mot de passe éà€'
fast="--pbkdf pbkdf2 --pbkdf-force-iterations 1000"
for c in "aes-xts-plain64 512" "aes-xts-plain64 256" "aes-cbc-essiv:sha256 256" "aes-cbc-essiv:sha256 128" "aes-cbc-plain64 256" "aes-xts-plain 512"; do
	set -- $c; make_volume "$1" "$2" 512 --type luks1 $fast; check "LUKS1 $c"
	make_volume "$1" "$2" 512 --type luks2 $fast --sector-size 512; check "LUKS2 $c"
done
for h in sha1 sha512; do make_volume aes-xts-plain64 512 512 --type luks1 --hash $h $fast; check "LUKS1 $h"; make_volume aes-xts-plain64 512 512 --type luks2 --sector-size 512 --hash $h $fast; check "LUKS2 $h"; done
for s in 1024 2048 4096; do make_volume aes-xts-plain64 512 $s --type luks2 --sector-size $s $fast; check "LUKS2, secteurs de $s"; done
make_volume aes-cbc-essiv:sha256 256 4096 --type luks2 --sector-size 4096 $fast; check "LUKS2 CBC, secteurs de 4096"
for k in argon2i argon2id; do make_volume aes-xts-plain64 512 512 --type luks2 --sector-size 512 --pbkdf $k --pbkdf-force-iterations 4 --pbkdf-memory 65536 --pbkdf-parallel 4; check "LUKS2 $k"; done
make_volume aes-xts-plain64 512 4096 --type luks2 --sector-size 4096; check "LUKS2, reglages d'origine de cryptsetup"
cp v.img base.img
# several passwords
pass2='second'; printf '%s\n%s\n%s\n' "$pass" "$pass2" "$pass2" >both; cryptsetup luksAddKey -q --pbkdf pbkdf2 --pbkdf-force-iterations 1000 --key-file <(printf %s "$pass") v.img <(printf %s "$pass2")
one=$pass; pass=$pass2; check "second mot de passe"; pass=$one
[ "$(run v.img faux | tail -1 | tr -d ' ')" = WRONG_PASSWORD ] && ok "mot de passe faux" || ko "mot de passe faux"
# headers: one copy damaged, then both
printf 'x' | dd of=v.img bs=1 seek=5000 conv=notrunc status=none; check "premier en-tete abime"
cp base.img v.img; printf 'x' | dd of=v.img bs=1 seek=$((16384 + 5000)) conv=notrunc status=none; check "second en-tete abime"
printf 'x' | dd of=v.img bs=1 seek=5000 conv=notrunc status=none; [ "$(run v.img "$pass" | tr -d ' ')" = DAMAGED ] && ok "deux en-tetes abimes : refuse" || ko "deux en-tetes abimes : $(run v.img "$pass")"
refused() { run v.img "$pass" >log; grep -q "^UNSUPPORTED $1" log && ok "$2 : refuse ($(cat log))" || ko "$2 : $(cat log)"; }
pass=essai; for c in serpent-xts-plain64 twofish-xts-plain64; do truncate -s 0 v.img; truncate -s 40M v.img; printf %s $pass | cryptsetup luksFormat -q --type luks1 --cipher $c $fast v.img - && refused "$c" "$c"; done
truncate -s 0 v.img; truncate -s 40M v.img; printf %s $pass | cryptsetup luksFormat -q --type luks2 --cipher serpent-xts-plain64 $fast v.img - && refused serpent "LUKS2 serpent"
truncate -s 0 h.img v.img; truncate -s 20M v.img h.img; printf %s $pass | cryptsetup luksFormat -q --type luks2 $fast --header h.img v.img - && { truncate -s 40M h.img; cp h.img v.img; refused "detached header" "en-tete separe"; }
truncate -s 0 v.img; truncate -s 40M v.img; [ "$(run v.img x | tr -d ' ')" = NONE ] && ok "pas LUKS" || ko "pas LUKS"
# random damage: must never crash
make_volume aes-xts-plain64 512 512 --type luks2 $fast --sector-size 512; cp v.img base.img
python3 - <<'P'
import random, hashlib
b = bytearray(open('base.img', 'rb').read(32768)); random.seed(5)
for i in range(60):
    c = bytearray(b[:16384])
    for _ in range(random.choice((1, 2, 8))):
        p = random.randrange(4096, 4096 + 900); c[p] = random.choice(b'{}[]",:0123456789azAZ\\\0 ')
    if i % 10 == 0: c = c[:4096] + b'[' * (16384 - 4096)
    c[448:512] = bytes(64); c[448:480] = hashlib.sha256(c).digest()
    open(f'h{i}', 'wb').write(c)
P
crash=0; for i in $(seq 0 59); do cp base.img v.img; dd if=h$i of=v.img conv=notrunc status=none; dd if=/dev/zero of=v.img bs=16384 seek=1 count=1 conv=notrunc status=none; r=$(run v.img essai | tail -1); case $r in OK*|DAMAGED*|UNSUPPORTED*|WRONG*|FAILED*|READ*) ;; *) crash=$((crash + 1)); echo "  $i: $r";; esac; done
[ $crash = 0 ] && ok "60 en-tetes abimes au hasard : aucun arret" || ko "$crash arrets"
echo; echo "$good reussis, $bad echoues"; [ $bad = 0 ]
