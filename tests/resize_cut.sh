#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Study: core/resize.c between other operations, with power cuts (see journal_cut.sh).
#   resize_cut.sh; ESSAIS, SEED, CAS as in journal_cut.sh
set -u
cd "$(dirname "$0")/.."
T=$PWD/tests/journal_cut.py; EXE=$PWD/build/journal_write.exe
ESSAIS=${ESSAIS:-40}; SEED=${SEED:-1}
W=$(mktemp -d /tmp/xfs-windows.XXXXXX); trap '[ -n "${GARDE:-}" ] || rm -rf "$W"' EXIT
export TEST_DIR=1 TEST_DEV=1 QA_CHECK_FS=1
cat >"$W/nous" <<FIN
#!/bin/bash
exec env -i PATH="$PATH" HOME="$W" WINEDEBUG=-all WINEPREFIX=${WINEPREFIX:-/tmp/wine} \
  WINELOADER=/usr/lib/wine/wine64 /usr/lib/wine/wine64 $EXE "\$@" 2>/dev/null
FIN
chmod +x "$W/nous"; export NOUS="[\"$W/nous\"]"
CASES=(
  "0 4096 300m 300m 700m -m rmapbt=1"
  "0 1024 300m 300m 700m -b size=1024"
  "120 4096 300m 500m 1000m -m rmapbt=1"
  "120 1024 300m 420m 900m -b size=1024"
  "120 4096 310m 330m 1024m -s size=4096"
  "120 4096 305m 309m 700m -m rmapbt=1,reflink=1,inobtcount=1,bigtime=1 -i nrext64=1"
)
bad=0
for i in "${!CASES[@]}"; do
  [ "${CAS:-$i}" = "$i" ] || continue
  read -r count bs start mid end opts <<<"${CASES[i]}"
  d=$W/$i; mkdir "$d"; m=1048576
  if [ "$count" = 0 ]; then	# a volume filled to the last blocks, then larger
    head -c 300M /dev/zero >"$d/v.img"; mkfs.xfs -q $opts "$d/v.img"
    echo "resize $((300 * m))" >"$d/ops"
    free=$("$W/nous" "$d/v.img" "$d/ops" "$d/trace" | tr -d '\r' | sed -n 's/.*libre //p')
    { for f in {1..9}; do echo "create f$f"; echo "write f$f 0 $((free / 10 * bs)) $f"; done
      echo "create g"; echo "write g 0 $(((free - free / 10 * 9 - ${MARGE:-40}) * bs)) 77"; echo commit
      echo "resize $((300 * m))"; echo "resize $((${end%m} * m))"; echo commit
      echo "create h"; echo "write h 0 $((free / 2 * bs)) 5"; echo commit; echo "resize 0"; echo commit; } >"$d/ops"
  else { python3 "$T" ops $((SEED + i)) "$count" "$bs" | sed '$d' >"$d/all"
    n=$(($(wc -l <"$d/all") / 4))
    split -l $((n + 1)) -d "$d/all" "$d/p"
    cat "$d/p00"; echo "resize $((${mid%m} * m))"; cat "$d/p01"; echo "resize $((${end%m} * m))"
    cat "$d/p02"; echo "resize 0"; cat "$d/p03"; echo commit; echo "resize 0"; echo commit; } >"$d/ops"; fi
  truncate -s 1G "$d/base.img"
  mkfs.xfs -q -d size=$start $opts "$d/base.img" || { bad=1; continue; }
  cp --sparse=always "$d/base.img" "$d/v.img"
  "$W/nous" "$d/v.img" "$d/ops" "$d/trace"; r=$?
  xfs_repair -n "$d/v.img" >"$d/repair" 2>&1 && [ $r = 0 ] || { echo "ECHEC $opts : sans coupure ($r)"; tail -30 "$d/repair"; bad=1; continue; }
  for mode in "" "--nous $W/nous"; do
    r=$(python3 "$T" cut "$d/base.img" "$d/trace" "$d/ops" "$d" "$SEED" "$ESSAIS" $mode 2>&1) &&
      echo "OK     $opts : $(tail -1 <<<"$r")" || { echo "ECHEC  $opts"; echo "$r"; bad=1; }
  done
  [ -n "${GARDE:-}" ] || rm -rf "$d"
done
exit $bad
