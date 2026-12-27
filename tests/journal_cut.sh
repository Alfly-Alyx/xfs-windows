#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Coupures de courant pendant les ecritures de core/, puis rejeu par Linux seul, ou
# par core/ (coupe a son tour une fois sur deux) avant Linux. En root, avec wine.
# ESSAIS : coupures par format et par mode ; SEED ; CAS=n : un seul format.
set -u
cd "$(dirname "$0")/.."
T=$PWD/tests/journal_cut.py; EXE=$PWD/build/journal_write.exe
ESSAIS=${ESSAIS:-60}; SEED=${SEED:-1}
W=$(mktemp -d /tmp/openxfs.XXXXXX); trap 'rm -rf "$W"' EXIT
# mkfs refuse sinon les petits journaux, ou l'on fait vite le tour
export TEST_DIR=1 TEST_DEV=1 QA_CHECK_FS=1
cat >"$W/nous" <<FIN
#!/bin/bash
exec env -i PATH="$PATH" HOME="$W" WINEDEBUG=-all WINEPREFIX=${WINEPREFIX:-/tmp/wine} \
  WINELOADER=/usr/lib/wine/wine64 /usr/lib/wine/wine64 $EXE "\$@" 2>/dev/null
FIN
chmod +x "$W/nous"
CASES=(
  "400 4096 -m rmapbt=1"
  "400 1024 -b size=1024"
  "400 4096 -n size=64k"
  "400 4096 -s size=4096"
  "400 4096 -d su=64k,sw=2 -l su=64k"
  "400 2048 -b size=2048 -m rmapbt=1,reflink=1,inobtcount=1,bigtime=1 -i nrext64=1"
  "1200 1024 -b size=1024 -l size=6m"
  "1200 4096 -l size=14m"
)
bad=0
for i in "${!CASES[@]}"; do
  [ "${CAS:-$i}" = "$i" ] || continue
  read -r count bs opts <<<"${CASES[i]}"
  d=$W/$i; mkdir "$d"
  python3 "$T" ops $((SEED + i)) "$count" "$bs" >"$d/ops"
  truncate -s 1G "$d/base.img"
  mkfs.xfs -q $opts "$d/base.img" || { bad=1; continue; }
  cp --sparse=always "$d/base.img" "$d/v.img"
  "$W/nous" "$d/v.img" "$d/ops" "$d/trace" | tail -1 && xfs_repair -n "$d/v.img" >/dev/null 2>&1 ||
    { echo "ECHEC $opts : sans coupure"; bad=1; continue; }
  for mode in "" "--nous $W/nous"; do
    r=$(python3 "$T" cut "$d/base.img" "$d/trace" "$d/ops" "$d" "$SEED" "$ESSAIS" $mode 2>&1) &&
      echo "OK     $opts : $(tail -1 <<<"$r")" || { echo "ECHEC  $opts"; echo "$r"; bad=1; }
  done
  rm -rf "$d"
done
exit $bad
