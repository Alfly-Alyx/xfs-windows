#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Volumes filled by Linux, made smaller by core/, read back and checked by Linux. As root, with wine.
#   CAS=n: a single one. GARDE=1: keep the images.
set -u
cd "$(dirname "$0")/.."
W=$(mktemp -d /tmp/xfs-windows.XXXXXX); mkdir "$W/m"
trap 'umount "$W/m" 2>/dev/null; [ -n "${GARDE:-}" ] && echo "$W" || rm -rf "$W"' EXIT
export TEST_DIR=1 TEST_DEV=1 QA_CHECK_FS=1
# volume, megabytes of files, sizes asked (0: the smallest one proposed), options of mkfs
CASES=(
  "1000m 150 700,500,0,900,0 -m rmapbt=1,reflink=1"
  "1000m 150 510,0 -m rmapbt=0,reflink=0,finobt=0"
  "1000m 200 600,0 -b size=1024 -m rmapbt=1,reflink=1"
  "1000m 200 0,1000,0 -d agcount=16 -m rmapbt=1,reflink=1,inobtcount=1,bigtime=1 -i nrext64=1"
  "1000m 380 0 -d agcount=8 -l su=64k"
  "1000m 150 501,502 -n size=16k -s size=4096 -m rmapbt=1"
  "2000m 1100 0 -m rmapbt=1 -l size=100m"
  "320m 90 250,0 -m rmapbt=1"
  "1000m 700 900,0 -m rmapbt=1,reflink=1"
  "3000m 300 800,0 -d agcount=30 -s size=4096"
)
bad=0
nous() { env -i PATH="$PATH" HOME="$W" WINEDEBUG=-all WINEPREFIX="${WINEPREFIX:-/tmp/wine}" \
  WINELOADER=/usr/lib/wine/wine64 /usr/lib/wine/wine64 "$PWD/build/journal_write.exe" "$@"; }
for i in "${!CASES[@]}"; do
  [ "${CAS:-$i}" = "$i" ] || continue
  read -r size mb sizes opts <<<"${CASES[i]}"
  v=$W/$i.img; truncate -s "$size" "$v"
  mkfs.xfs -q $opts "$v" && mount -o loop "$v" "$W/m" || { bad=1; continue; }
  python3 tests/shrink_fill.py fill "$W/m" "$mb" $((i + ${GRAINE:-1})); python3 tests/shrink_fill.py list "$W/m" >"$W/before"
  umount "$W/m"; ok=1
  [ -n "${GARDE:-}" ] && cp --sparse=always "$v" "$v.avant"
  for s in ${sizes//,/ }; do
    echo "resize $((s * 1048576))" >"$W/ops"; echo commit >>"$W/ops"
    t0=$(date +%s.%N); nous "$v" "$W/ops" "$W/trace" >"$W/out" 2>"$W/err" || { ok=0; tail -5 "$W/err"; }
    echo "  $s Mo : $(tr -d '\r' <"$W/out" | tr '\n' ' ') $(echo "$(date +%s.%N) - $t0" | bc | cut -c1-5) s"
    grep -q "erreur 0" "$W/out" || ok=0
    xfs_repair -n "$v" >"$W/repair" 2>&1 || { ok=0; grep -v "Phase\|^ *- " "$W/repair" | head -${LIGNES:-12}; }
    if mount -o loop "$v" "$W/m"; then
      python3 tests/shrink_fill.py list "$W/m" >"$W/after"
      cmp -s "$W/before" "$W/after" || { ok=0; diff "$W/before" "$W/after" | cut -c1-200 | head -6; }
      df -BM --output=size,used "$W/m" | tail -1; dd if=/dev/zero of="$W/m/nouveau" bs=1M count=5 status=none; rm "$W/m/nouveau"; python3 tests/shrink_fill.py list "$W/m" >"$W/before"
      umount "$W/m"
    else ok=0; fi
    [ $ok = 1 ] || break
  done
  [ $ok = 1 ] && echo "OK     $opts" || { echo "ECHEC  $opts"; bad=1; }
  [ -n "${GARDE:-}" ] || rm -f "$v"
done
exit $bad
