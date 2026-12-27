#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Rejeu du journal : arrets brutaux provoques sous Linux, puis comparaison du
# rejeu de xfs_replay.exe (wine) avec celui du noyau Linux.
#   WINEPREFIX=/tmp/wine bash tests/journal.sh [cas...]      (root, Linux)
cd "$(dirname "$0")/.." || exit 1
R=$PWD
T=$(mktemp -d "${TMPDIR:-/tmp}/openxfs-journal.XXXXXX")
export WINEPREFIX="${WINEPREFIX:-$HOME/.wine}"
ok=0; bad=0; linuxbad=0

win() {		# lancer un executable Windows dans un environnement minimal
	env -i PATH=/usr/bin:/bin HOME="$HOME" LANG=C.UTF-8 WINEDEBUG=-all \
		XDG_RUNTIME_DIR="$T" WINEPREFIX="$WINEPREFIX" \
		WINELOADER=/usr/lib/wine/wine64 /usr/lib/wine/wine64 "$@"
}
replay() { win "$R/build/xfs_replay.exe" "$@"; }
wpath() { echo "Z:${1//\//\\}"; }
result() {	# result 0|1 texte
	if [ "$1" = 0 ]; then ok=$((ok+1)); echo "ok    $2"
	else bad=$((bad+1)); echo "ECHEC $2"; fi
}

# crash IMAGE GRAINE TAILLE DUREE PROCESSUS OPTION_SHUTDOWN options_mkfs...
crash() {
	local img=$1 seed=$2 size=$3 secs=$4 procs=$5 flag=$6 mnt=$1.mnt i
	shift 6
	mkdir -p "$mnt"; truncate -s "$size" "$img"
	mkfs.xfs -q -i nrext64=1 "$@" "$img" || return 1
	mount -o loop "$img" "$mnt" || return 1
	for ((i = 0; i < procs; i++)); do
		python3 tests/journal_workload.py "$mnt" $((seed * 100 + i)) &
	done
	sleep "$secs"
	xfs_io -x -c "shutdown $flag" "$mnt"
	wait
	umount "$mnt"
}

# Defauts signales par xfs_repair. Un arret pendant l'ecriture d'un attribut
# etendu laisse par exemple une entree INCOMPLETE, meme apres rejeu par Linux.
defects() { grep -vE '^(Phase| +- |No modify|Cannot get host|Repair may fail|the image and)' "$1" |
	sed 's/ detected at 0x[0-9a-f]*/ detected/; s/^Would format log.*//; s/ is ahead of log.*//' | sort -u; }

tree() {	# tree IMAGE SORTIE
	mount -o loop "$1" "$1.mnt" && python3 tests/journal_tree.py "$1.mnt" > "$2" 2>> "$T/count"
	local rc=$?
	umount "$1.mnt"
	return $rc
}

# compare NOM IMAGE : rejouer deux copies, l'une par Linux, l'autre par l'outil
compare() {
	local name=$1 img=$2 out rc lin=0
	cp --sparse=always "$img" "$img.lin"; cp --sparse=always "$img" "$img.win"
	mkdir -p "$img.lin.mnt" "$img.win.mnt"

	replay -n "$(wpath "$img.win")" > "$img.log" 2>&1; rc=$?
	if [ $rc != 2 ] || ! cmp -s "$img" "$img.win"; then
		cat "$img.log"; result 1 "$name : detection du journal (code $rc)"; return
	fi
	if ! mount -o loop "$img.lin" "$img.lin.mnt" 2>/dev/null; then
		# La dechirure simulee peut rendre le volume illisible pour tous.
		cp --sparse=always "$img" "$img.lin"
		replay "$(wpath "$img.win")" > "$img.log" 2>&1; rc=$?
		result $((rc != 1)) "$name : refuse par Linux et par l'outil"
		return
	fi
	umount "$img.lin.mnt"
	xfs_repair -n "$img.lin" > "$img.lin.rep" 2>&1 || lin=1

	out=$(replay "$(wpath "$img.win")" 2>&1); rc=$?
	[ $rc != 0 ] || out=${out##*$'\n'}
	[ $rc = 0 ] || { echo "$out"; result 1 "$name : rejeu (code $rc)"; return; }
	xfs_repair -n "$img.win" > "$img.win.rep" 2>&1
	if [ -n "$(comm -13 <(defects "$img.lin.rep") <(defects "$img.win.rep"))" ]; then
		defects "$img.win.rep" | head -15
		result 1 "$name : defauts absents du rejeu de Linux"; return
	fi
	replay -n "$(wpath "$img.win")" > "$img.log" 2>&1 ||
		{ cat "$img.log"; result 1 "$name : journal encore plein"; return; }

	# Un premier parcours fait rendre par Linux les blocs reserves au-dela de la
	# fin des fichiers ; le second compare.
	tree "$img.lin" /dev/null; tree "$img.lin" "$img.lin.tree"
	tree "$img.win" /dev/null; tree "$img.win" "$img.win.tree" || { result 1 "$name : montage par Linux"; return; }
	if [ $lin = 1 ]; then
		linuxbad=$((linuxbad+1))
		name="$name [defauts : Linux $(defects "$img.lin.rep" | wc -l), outil $(defects "$img.win.rep" | wc -l)]"
		# Linux peut garder des inodes que l'outil a su liberer
		cmp -s <(defects "$img.lin.rep") <(defects "$img.win.rep") ||
			sed -i '/^libre/d' "$img.lin.tree" "$img.win.tree"
	fi
	# Les arbres d'espace libre peuvent differer de quelques blocs selon l'ordre
	# des liberations ; xfs_repair a deja verifie que chaque compte est exact.
	local a b
	a=$(sed -n 's/^libre \([0-9]*\) .*/\1/p' "$img.lin.tree")
	b=$(sed -n 's/^libre \([0-9]*\) .*/\1/p' "$img.win.tree")
	if [ $((a - b)) -ge -8 ] && [ $((a - b)) -le 8 ]; then
		[ "$a" = "$b" ] || name="$name [libre : ecart de $((b - a)) bloc(s)]"
		sed -i 's/^libre [0-9]*/libre/' "$img.lin.tree" "$img.win.tree"
	fi
	if ! cmp -s "$img.lin.tree" "$img.win.tree"; then
		diff "$img.lin.tree" "$img.win.tree" | head -6 | cut -c1-300
		result 1 "$name : contenu different de Linux"; return
	fi
	result 0 "$name : ${out#Journal rejoue. }"
	rm -f "${img:?}".lin "${img:?}".win
}

cases=(
	"defaut|1G|3|2|"
	"defaut-flush|1G|3|2|-f"
	"blocs-1k|600M|3|2||-b size=1024"
	"blocs-1k-rmap|600M|3|2||-b size=1024 -m rmapbt=1"
	"rmap|1G|3|2||-m rmapbt=1"
	"rmap-flush|1G|4|3|-f|-m rmapbt=1"
	"sans-reflink|1G|3|2||-m reflink=0,rmapbt=0,finobt=0,bigtime=0,inobtcount=0"
	"dir-64k|1G|3|2||-n size=65536"
	"secteurs-4k|1G|3|2||-s size=4096"
	"inodes-2k|1G|3|2||-i size=2048"
	"journal-256k|1G|3|2||-l su=256k"
	"journal-tournant|1G|40|4||-l size=64m"
	"disque-plein|320M|8|2||-m rmapbt=1"
	"intents-1|600M|1|8|-f|-m rmapbt=1"
	"intents-2|600M|2|8|-f|-b size=1024 -m rmapbt=1"
	"intents-3|600M|2|8|-f|"
	"16-groupes|8G|3|4||-d agcount=16 -m rmapbt=1"
)
want=" $* "
SEED=${SEED:-1}
for c in "${cases[@]}"; do
	IFS='|' read -r name size secs procs flag opts <<< "$c"
	[ $# = 0 ] || [[ $want == *" $name "* ]] || continue
	img=$T/$name.img
	# shellcheck disable=SC2086
	crash "$img" "$SEED" "$size" "$secs" "$procs" "$flag" $opts ||
		{ result 1 "$name : preparation"; continue; }
	compare "$name" "$img"

	# Derniere ecriture du journal dechiree : la CRC doit l'ecarter.
	range=$(replay -n "$(wpath "$img")"); head=${range##* a }; head=${head%%.*}
	start=$(xfs_db -r -c "sb 0" -c "convert fsblock $(xfs_db -r -c 'sb 0' -c 'p logstart' "$img" | cut -d' ' -f3) daddr" "$img" | sed 's/.*(\(.*\)).*/\1/')
	tail=${range#* blocs }; tail=${tail%% a *}
	[ "$name" != journal-tournant ] || result $((tail < head)) "$name : queue $tail apres la tete $head"
	if [ "$head" -gt 4 ]; then
		dd if=/dev/urandom of="$img" bs=512 seek=$((start + head - 3)) count=1 conv=notrunc status=none
		compare "$name, ecriture dechiree" "$img"
	fi
	rm -f "${img:?}"
done
if [ $# = 0 ]; then		# Journal propre : aucune modification. Autre fichier : refus.
	img=$T/propre.img; truncate -s 300M "$img"; mkfs.xfs -q "$img"
	mkdir "$img.mnt"; mount -o loop "$img" "$img.mnt"; echo x > "$img.mnt/f"; umount "$img.mnt"
	sum=$(sha1sum < "$img"); replay "$(wpath "$img")" > "$img.log" 2>&1
	result $? "journal propre : rien a faire"
	[ "$sum" = "$(sha1sum < "$img")" ]; result $? "journal propre : image inchangee"
	head -c 1M /dev/urandom > "$T/autre"
	replay "$(wpath "$T/autre")" > "$img.log" 2>&1; result $(($? != 1)) "fichier qui n'est pas XFS refuse"
fi
echo "$ok reussis, $bad echoues, $linuxbad cas ou le rejeu de Linux laisse des erreurs"
sort "$T/count" 2> /dev/null | tail -1
[ -n "$KEEP" ] && echo "$T" || rm -rf "${T:?}"
[ $bad = 0 ]
