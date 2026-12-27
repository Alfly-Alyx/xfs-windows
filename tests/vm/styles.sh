#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Lie probe.sys et openxfs.sys de plusieurs facons, dans build/styles : nom-probe.sys, nom-openxfs.sys.
set -u
cd "$(dirname "$0")/../.." || exit 1
rm -rf build/styles; mkdir -p build/styles
LIB=/usr/x86_64-w64-mingw32/lib/libntoskrnl.a
P=build/sys/tests/vm/probe.o
O=$(find build/sys/core build/sys/driver build/sys/replay build/sys/third_party -name '*.o')
mingw="ld.lld -m i386pep --subsystem native -e DriverEntry --image-base 0x140000000 --gc-sections --allow-multiple-definition --nxcompat --strip-all"
gnu="x86_64-w64-mingw32-ld --subsystem native -e DriverEntry --image-base 0x140000000 --gc-sections --allow-multiple-definition --nxcompat --strip-all"
ms="lld-link /lldmingw /driver /subsystem:native /entry:DriverEntry /base:0x140000000 /opt:ref /force:multiple /nxcompat /dynamicbase"
link() {	# nom commande option-de-sortie
	local n=$1 cmd=$2 out=$3
	$cmd ${out}build/styles/$n-probe.sys $P $LIB >build/styles/$n.log 2>&1 &&
	$cmd ${out}build/styles/$n-openxfs.sys $O $LIB >>build/styles/$n.log 2>&1 &&
	${cmd/--strip-all/} ${out}build/styles/$n-debug.sys $O $LIB >>build/styles/$n.log 2>&1 || { echo "$n : echec"; grep -v warning build/styles/$n.log | tail -5; }
}
link actuel "$mingw --dynamicbase" "-o "
link sansts "$mingw --dynamicbase --disable-tsaware" "-o "
link sansheva "$mingw --dynamicbase --disable-tsaware --disable-high-entropy-va" "-o "
link fixe "$mingw --disable-dynamicbase --disable-tsaware --disable-high-entropy-va" "-o "
link ms "$ms" /out:
link ms10 "$ms /subsystem:native,10.0 /osversion:10.0 /tsaware:no /release" /out:
link gnu "$gnu --dynamicbase" "-o "
link gnufixe "$gnu --disable-dynamicbase --disable-tsaware --disable-high-entropy-va" "-o "
ls -l build/styles/*.sys | awk '{print $5, $9}'
