#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Two volumes, one of which loses its disk (tests/two_volumes.c): the other one must stay intact.
# TOURS: seeds.
set -u
cd "$(dirname "$0")/.."
W=$(mktemp -d /tmp/xfs-windows.XXXXXX); trap 'rm -rf "$W"' EXIT
bad=0
for g in $(seq 1 "${TOURS:-10}"); do
	rm -f "$W"/?.img; truncate -s 400M "$W/a.img" "$W/b.img"
	mkfs.xfs -q -b size=$((g % 2 ? 4096 : 1024)) "$W/a.img" && mkfs.xfs -q "$W/b.img" || exit 1
	if o=$(env -i PATH="$PATH" HOME="$W" WINEDEBUG=-all WINEPREFIX="${WINEPREFIX:-/tmp/wine}" \
		WINELOADER=/usr/lib/wine/wine64 /usr/lib/wine/wine64 build/two_volumes.exe "$W/a.img" "$W/b.img" "$g" 2>/dev/null) &&
	   r=$(xfs_repair -n "$W/a.img" 2>&1); then
		echo "OK     $g : ${o//$'\r'/}"
	else
		echo "ECHEC  $g : ${o//$'\r'/} $(tail -3 <<<"${r:-}")"; bad=1
	fi
done
exit $bad
