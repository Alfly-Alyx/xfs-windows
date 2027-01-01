# SPDX-License-Identifier: GPL-2.0
# Builds mkfs.xfs, xfs_repair and xfs_replay as Windows x64 executables.
#   Linux:   make            (gcc-mingw-w64-x86-64-posix package)
#   Windows: make CROSS=     (MSYS2, MINGW64 environment)
CROSS	?= x86_64-w64-mingw32-
CC	:= $(CROSS)gcc$(if $(CROSS),-posix)
AR	:= $(CROSS)ar
HOSTCC	?= gcc
B	:= build
X	:= third_party/xfsprogs

# -mno-ms-bitfields: keep the Linux layout of the on-disk structures
CFLAGS	:= -std=gnu11 -O2 -g -Wall -funsigned-char -fno-strict-aliasing \
	-mno-ms-bitfields -Wno-address-of-packed-member \
	-Wpointer-to-int-cast -Wint-to-pointer-cast -Werror=implicit-function-declaration
CPPFLAGS := -D_LGPL_SOURCE -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -DNDEBUG \
	-D__USE_MINGW_ANSI_STDIO=1 -DHAVE_LIBURCU_ATOMIC64 -DVERSION='"6.6.0-windows"' \
	-DLOCALEDIR='"."' -DPACKAGE='"xfsprogs"' -DROOT_SYSCONFDIR='"."' \
	-include win/include/win_compat.h -Iwin/include -I$(B)/gen \
	-I$(X)/include -I$(X)/libxfs -I$(X) -Ithird_party/inih
LDFLAGS	:= -static
LDLIBS	:= -lbcrypt

libxfs_mk := $(shell sed -n '/^CFILES/,/[^\\]$$/p' $(X)/libxfs/Makefile | grep -oE '[a-z0-9_]+\.c')
repair_mk := $(shell sed -n '/^CFILES/,/[^\\]$$/p' $(X)/repair/Makefile | grep -oE '[a-z0-9_]+\.c')
FROG	:= avl64 bitmap convert crc32 fsgeom list_sort logging ptvar radix-tree randbytes util workqueue

LIB_SRC := $(addprefix $(X)/libxfs/,$(libxfs_mk)) $(addprefix $(X)/libfrog/,$(addsuffix .c,$(FROG))) \
	$(wildcard $(X)/libxlog/*.c) third_party/inih/ini.c tests/ondisk_check.c
MKFS_SRC := $(X)/mkfs/proto.c $(X)/mkfs/xfs_mkfs.c
REPAIR_SRC := $(addprefix $(X)/repair/,$(repair_mk))
WIN_SRC := win/src/win_posix.c win/src/win_platform.c win/src/win_image.c

# VolFormat library: same code, but only one volume can be accessed and there is
# no exit(). Its objects are therefore compiled separately.
V	:= third_party/volformat
DLL_SRC := win/volformat/reserve.c $(MKFS_SRC) $(filter-out $(X)/libxlog/%,$(LIB_SRC))
DLL_WIN_SRC := win/src/win_posix.c win/src/win_platform.c \
	win/volformat/volume_io.c win/volformat/xfsfmt.c

# Journal replay: Linux 6.6 code and the layer that connects it to libxfs
L	:= third_party/linux/fs/xfs
REPLAY_SRC := $(wildcard replay/*.c) $(filter-out %/xfs_dir2_readdir.c,$(wildcard $(L)/*.c))

# Core of the driver, first tried in an ordinary program (tests/core_dump.c).
# Its objects are compiled separately, with core_compat.h.
CORE_SRC := $(wildcard core/*.c) $(filter-out replay/xfs_replay.c,$(REPLAY_SRC)) \
	$(filter-out %/topology.c,$(addprefix $(X)/libxfs/,$(libxfs_mk))) \
	$(addprefix $(X)/libfrog/,avl64.c bitmap.c crc32.c list_sort.c radix-tree.c util.c)

obj = $(patsubst %.c,$(B)/obj/%.o,$(1))

all: $(B)/mkfs.xfs.exe $(B)/xfs_repair.exe $(B)/xfs_replay.exe $(B)/open_test.exe \
	$(B)/xfsfmt.dll $(B)/xfsfmt_test.dll $(B)/volfmt_test.exe $(B)/core_dump.exe $(B)/journal_write.exe $(B)/two_volumes.exe

$(B)/mkfs.xfs.exe: $(call obj,$(MKFS_SRC) $(WIN_SRC)) $(B)/libxfs.a
$(B)/xfs_repair.exe: $(call obj,$(REPAIR_SRC) $(WIN_SRC)) $(B)/libxfs.a
$(B)/xfs_replay.exe: $(call obj,$(REPLAY_SRC) $(WIN_SRC)) $(B)/libxfs.a
$(call obj,$(REPLAY_SRC)): CPPFLAGS := -Ireplay -Ireplay/include -I$(L)/libxfs \
	$(CPPFLAGS) -include replay/include/kernel_shim.h
coreobj = $(patsubst %.c,$(B)/core/%.o,$(1))
$(B)/core_dump.exe $(B)/journal_write.exe: $(B)/%.exe: $(call coreobj,$(CORE_SRC)) $(B)/obj/tests/%.o
$(B)/two_volumes.exe: $(call coreobj,$(CORE_SRC)) $(B)/obj/tests/two_volumes.o
$(B)/two_volumes.exe: LDFLAGS += -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free
$(call coreobj,$(CORE_SRC)): $(B)/core/%.o: %.c | $(B)/gen/crc32table.h
	@mkdir -p $(@D)
	@echo "  CC (coeur) $<"; $(CC) $(CFLAGS) -Icore $(CORE_INC) $(CPPFLAGS) \
		-include core/core_compat.h $(CORE_SHIM) -MMD -c -o $@ $<
SHIMMED := $(filter replay/% $(L)/% core/xfs_core.c core/journal.c core/change.c core/space.c core/resize.c core/shrink.c,$(CORE_SRC))
$(call coreobj,$(SHIMMED)) $(patsubst %.c,$(B)/sys/%.o,$(SHIMMED)): CORE_INC := \
	-Ireplay -Ireplay/include -I$(L)/libxfs
$(call coreobj,$(SHIMMED)) $(patsubst %.c,$(B)/sys/%.o,$(SHIMMED)): CORE_SHIM := \
	-include replay/include/kernel_shim.h
$(call coreobj,core/readdir.c) $(B)/sys/core/readdir.o: CORE_INC := -Ireplay -Ireplay/include
# Driver: the core and the Windows part, compiled by clang for the kernel
KCC	?= clang
KLD	?= ld.lld
MINGW_INC ?= /usr/share/mingw-w64/include
KFLAGS	:= -target x86_64-w64-windows-gnu $(CFLAGS) -fms-extensions -fno-stack-protector \
	-mno-avx -mno-80387 -ffunction-sections -fdata-sections -Wframe-larger-than=2048 \
	-Wno-unused-but-set-variable -Wno-unused-function -Wno-unknown-warning-option
DRV_SRC := $(wildcard driver/*.c) luks/sectors.c
DRV_OBJ := $(patsubst %.c,$(B)/sys/%.o,$(CORE_SRC) $(DRV_SRC))
driver: $(B)/xfsfsd.sys $(B)/xfsfsd-debug.sys
# --disable-tsaware: with this flag, Windows refuses to load it (0xc0000018)
KLINK	= $(KLD) -m i386pep --subsystem native -e DriverEntry --image-base 0x140000000 \
	--gc-sections --allow-multiple-definition --dynamicbase --nxcompat --disable-tsaware
# Same addresses in both: xfsfsd-debug.sys is used to read a stack
$(B)/xfsfsd.sys: $(DRV_OBJ) $(B)/ntoskrnl.a $(B)/cng.a
	@echo "  LD $@"; $(KLINK) --strip-all -o $@ $^ $(NTLIB)
	@python3 tests/seh_ranges.py $@ || { echo 'put asm volatile("nop") before the __try found by -v on $(B)/xfsfsd-debug.sys'; rm $@; exit 1; }
$(B)/xfsfsd-debug.sys: $(DRV_OBJ) $(B)/ntoskrnl.a $(B)/cng.a
	@echo "  LD $@"; $(KLINK) -o $@ $^ $(NTLIB)
$(B)/ntoskrnl.a $(B)/cng.a: $(B)/%.a: driver/%.def
	@mkdir -p $(@D)
	x86_64-w64-mingw32-dlltool -d $< -l $@
# Tools of tests/vm
$(B)/load.exe: tests/vm/load.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -municode $(LDFLAGS) -o $@ $< -lntdll
$(B)/xfsdefrag.exe: win/defrag/xfsdefrag.c driver/xfsfsd_ioctl.h
	@mkdir -p $(@D)
	$(CC) -std=gnu11 -O2 -Wall -municode -static -s -o $@ $<
# chkdsk: xfs_repair on a volume, started by the DLL (win/chkdsk/uxfs.h)
$(B)/xfs_check.exe: $(call obj,$(REPAIR_SRC) $(filter-out %/win_image.c,$(WIN_SRC)) win/chkdsk/volume_file.c) $(B)/libxfs.a
$(call obj,win/chkdsk/volume_file.c): $(B)/obj/%.o: %.c win/chkdsk/volume_name.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Iwin/include -c -o $@ $<
$(B)/uxfs.dll: win/chkdsk/uxfs.c win/chkdsk/uxfs.def win/chkdsk/uxfs.h third_party/volformat/volchk.h win/chkdsk/volume_name.h core/other_system.h driver/xfsfsd_ioctl.h
	$(CC) -std=gnu11 -O2 -Wall -static -s -shared -D_WIN32_WINNT=0x0A00 -o $@ $< win/chkdsk/uxfs.def
$(B)/uxfs_test.exe: tests/uxfs_test.c win/chkdsk/uxfs.h
	$(CC) -std=gnu11 -O2 -Wall -municode -static -s -o $@ $<
# LUKS: from the password to the key, in a program (the driver only gets the key)
LUKS_SRC := luks/header.c luks/unlock.c luks/argon2.c luks/sectors.c luks/lvm.c
LUKS_CC := $(CC) -std=gnu11 -O3 -Wall -static -s -D_WIN32_WINNT=0x0A00
$(B)/luks_test.exe: tests/luks_test.c $(LUKS_SRC) $(wildcard luks/*.h)
	@mkdir -p $(@D)
	$(LUKS_CC) -o $@ $(filter %.c,$^) -lbcrypt
$(B)/xfsunlock.exe: win/luks/xfsunlock.c $(LUKS_SRC) win/luks/xfsunlock.rc $(wildcard luks/*.h win/luks/*.h) \
		win/luks/xfsunlock.manifest core/other_system.h driver/xfsfsd_ioctl.h
	@mkdir -p $(@D)
	$(CROSS)windres win/luks/xfsunlock.rc -o $(B)/xfsunlock.res.o
	$(LUKS_CC) -municode -mwindows -o $@ $(filter %.c,$^) $(B)/xfsunlock.res.o \
		-lbcrypt -lcredui -lcomctl32 -lshell32 -lole32 -ladvapi32 -lcfgmgr32
$(B)/xfsbitlocker.exe: win/bitlocker/xfsbitlocker.c win/bitlocker/xfsbitlocker.rc win/bitlocker/xfsbitlocker.manifest \
		driver/xfsfsd_ioctl.h
	@mkdir -p $(@D)
	$(CROSS)windres win/bitlocker/xfsbitlocker.rc -o $(B)/xfsbitlocker.res.o
	$(LUKS_CC) -municode -mwindows -o $@ $< $(B)/xfsbitlocker.res.o -lshell32
$(B)/xfsmenu.dll: win/menu/xfsmenu.c win/menu/xfsmenu.rc win/menu/xfsmenu.def driver/xfsfsd_ioctl.h
	@mkdir -p $(@D)
	$(CROSS)windres win/menu/xfsmenu.rc -o $(B)/xfsmenu.res.o
	$(LUKS_CC) -shared -o $@ $< $(B)/xfsmenu.res.o win/menu/xfsmenu.def -lole32 -luuid
$(B)/xfsalert.exe: win/alert/xfsalert.c driver/xfsfsd_ioctl.h
	@mkdir -p $(@D)
	$(LUKS_CC) -municode -mwindows -o $@ $<
NTLIB	?= /usr/x86_64-w64-mingw32/lib/libntoskrnl.a
# Description of a volume by Windows (tests/vm)
$(B)/win_tree.exe: tests/vm/win_tree.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -municode $(LDFLAGS) -o $@ $< -lbcrypt

# Test bench: loads xfsfsd.sys in an ordinary program
FSD_TEST := $(B)/sys/tests/fsd/ntos.o $(B)/sys/tests/fsd/test.o $(B)/sys/tests/fsd/write.o $(B)/obj/tests/fsd/host.o
$(B)/fsd_test.exe: $(FSD_TEST)
	@echo "  LD $@"; $(CC) $(LDFLAGS) -Wl,--allow-multiple-definition -o $@ $^ -lbcrypt -lntdll
$(B)/obj/tests/fsd/host.o: tests/fsd/host.c tests/fsd/host.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<
$(filter $(B)/sys/tests/fsd/%.o,$(FSD_TEST)): tests/fsd/ntos.h tests/fsd/host.h tests/fsd/test.h
$(patsubst %.c,$(B)/sys/%.o,$(DRV_SRC) tests/fsd/ntos.c tests/fsd/test.c tests/fsd/write.c): $(B)/sys/%.o: %.c
	@mkdir -p $(@D)
	@echo "  CC (noyau) $<"; $(KCC) $(KFLAGS) $(if $(TRACE),-DXFSWIN_TRACE) $(if $(STATS),-DXFSWIN_STATS) -D_AMD64_ -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A000000 \
		-isystem $(MINGW_INC)/ddk -Icore -Iluks -DLUKS_KERNEL -MMD -c -o $@ $<
$(patsubst %.c,$(B)/sys/%.o,$(CORE_SRC)): $(B)/sys/%.o: %.c | $(B)/gen/crc32table.h
	@mkdir -p $(@D)
	@echo "  CC (noyau) $<"; $(KCC) $(KFLAGS) -Icore $(CORE_INC) $(CPPFLAGS) \
		-include core/core_compat.h $(CORE_SHIM) -MMD -c -o $@ $<

$(B)/obj/tests/core_dump.o $(B)/obj/tests/journal_write.o $(B)/obj/tests/two_volumes.o: $(B)/obj/tests/%.o: tests/%.c core/xfs_core.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Icore -Iwin/include -c -o $@ $<
$(B)/open_test.exe: $(call obj,tests/open_test.c $(WIN_SRC)) $(B)/libxfs.a
%.exe:
	@echo "  LD $@"; $(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

dllobj = $(patsubst %.c,$(B)/dll/%.o,$(1))
$(B)/xfsfmt.dll: $(call dllobj,$(DLL_SRC) $(DLL_WIN_SRC) win/volformat/bitlocker.c $(V)/volume.c)
$(B)/xfsfmt_test.dll: $(call dllobj,$(DLL_SRC) $(DLL_WIN_SRC) tests/volume_mock.c)
%.dll: win/volformat/xfsfmt.def
	@echo "  LD $@"; $(CC) $(LDFLAGS) -shared -Wl,--wrap=parse_proto -o $@ $(filter %.o,$^) $< $(LDLIBS) -lntdll
$(B)/volfmt_test.exe: tests/volfmt_test.c
	$(CC) $(CFLAGS) $(LDFLAGS) -municode -I$(V) -o $@ $<

$(B)/libxfs.a: $(call obj,$(LIB_SRC))
	rm -f $@; $(AR) rcs $@ $^

# The Windows sources do not use the POSIX layer they implement.
$(B)/obj/win/src/%.o: win/src/%.c
	@mkdir -p $(@D)
	@echo "  CC $<"; $(CC) $(CFLAGS) -Iwin/include -MMD -c -o $@ $<
$(B)/obj/%.o: %.c | $(B)/gen/crc32table.h
	@mkdir -p $(@D)
	@echo "  CC $<"; $(CC) $(CFLAGS) $(CPPFLAGS) -MMD -c -o $@ $<

$(call dllobj,$(DLL_WIN_SRC) win/volformat/bitlocker.c $(V)/volume.c tests/volume_mock.c): $(B)/dll/%.o: %.c
	@mkdir -p $(@D)
	@echo "  CC (dll) $<"; $(CC) $(CFLAGS) -Iwin/include -I$(V) -MMD -c -o $@ $<
$(call dllobj,win/src/win_posix.c win/src/win_platform.c): \
	CFLAGS += -include win/volformat/dll_compat.h
$(call dllobj,$(DLL_SRC)): $(B)/dll/%.o: %.c | $(B)/gen/crc32table.h
	@mkdir -p $(@D)
	@echo "  CC (dll) $<"; $(CC) $(CFLAGS) $(CPPFLAGS) -Iwin/volformat -include win/volformat/dll_compat.h \
		-Dmain=mkfs_main -MMD -c -o $@ $<

$(B)/gen/crc32table.h: $(X)/libfrog/gen_crc32table.c
	@mkdir -p $(@D)
	$(HOSTCC) -o $(B)/gen/gen_crc32table $< && $(B)/gen/gen_crc32table > $@

# The files to copy to Windows, as the README says (needs osslsigncode and openssl)
$(B)/signed/xfsfsd.sys: $(B)/xfsfsd.sys win/sign.sh
	@mkdir -p $(@D)
	bash win/sign.sh $< $@
FILES := $(addprefix $(B)/,signed/xfsfsd.sys xfsfmt.dll uxfs.dll xfsmenu.dll xfs_check.exe xfsdefrag.exe \
	xfsunlock.exe xfsbitlocker.exe xfsalert.exe)
files: $(FILES)
	rm -rf "$(B)/XFS for Windows"; mkdir "$(B)/XFS for Windows"
	cp $(FILES) $(wildcard win/registry/*.reg win/tasks/*.xml) README.md README.fr.md "$(B)/XFS for Windows"
	$(CROSS)strip "$(B)/XFS for Windows/xfs_check.exe" "$(B)/XFS for Windows/xfsfmt.dll"
	cp third_party/xfsprogs/LICENSES/GPL-2.0 "$(B)/XFS for Windows/COPYING.txt"
	cp third_party/volformat/LICENSE "$(B)/XFS for Windows/LICENSE-VolFormat.txt"
	cp third_party/inih/LICENSE.txt "$(B)/XFS for Windows/LICENSE-inih.txt"

clean:
	rm -rf $(B)
.PHONY: driver all files clean
-include $(shell find $(B)/obj $(B)/dll $(B)/core $(B)/sys -name '*.d' 2>/dev/null)
