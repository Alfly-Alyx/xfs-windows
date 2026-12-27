# SPDX-License-Identifier: GPL-2.0
# Compile mkfs.xfs, xfs_repair et xfs_replay en executables Windows x64.
#   Linux : make            (paquet gcc-mingw-w64-x86-64-posix)
#   Windows : make CROSS=   (MSYS2, environnement MINGW64)
CROSS	?= x86_64-w64-mingw32-
CC	:= $(CROSS)gcc$(if $(CROSS),-posix)
AR	:= $(CROSS)ar
HOSTCC	?= gcc
B	:= build
X	:= third_party/xfsprogs

# -mno-ms-bitfields : garder la disposition Linux des structures sur disque
CFLAGS	:= -std=gnu11 -O2 -g -Wall -funsigned-char -fno-strict-aliasing \
	-mno-ms-bitfields -Wno-address-of-packed-member \
	-Wpointer-to-int-cast -Wint-to-pointer-cast -Werror=implicit-function-declaration
CPPFLAGS := -D_LGPL_SOURCE -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -DNDEBUG \
	-D__USE_MINGW_ANSI_STDIO=1 -DHAVE_LIBURCU_ATOMIC64 -DVERSION='"6.6.0-openxfs"' \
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

# Bibliotheque de VolFormat : meme code, mais un seul volume accessible et
# aucun exit(). Ses objets sont donc compiles a part.
V	:= third_party/volformat
DLL_SRC := $(MKFS_SRC) $(filter-out $(X)/libxlog/%,$(LIB_SRC))
DLL_WIN_SRC := win/src/win_posix.c win/src/win_platform.c \
	win/volformat/volume_io.c win/volformat/xfsfmt.c

# Rejeu du journal : code de Linux 6.6 et couche qui le relie a libxfs
L	:= third_party/linux/fs/xfs
REPLAY_SRC := $(wildcard replay/*.c) $(filter-out %/xfs_dir2_readdir.c,$(wildcard $(L)/*.c))

# Coeur de lecture du driver, essaye d'abord dans un programme ordinaire
# (tests/core_dump.c). Ses objets sont compiles a part, avec core_compat.h.
CORE_SRC := $(wildcard core/*.c) $(filter-out replay/xfs_replay.c,$(REPLAY_SRC)) \
	$(filter-out %/topology.c,$(addprefix $(X)/libxfs/,$(libxfs_mk))) \
	$(addprefix $(X)/libfrog/,avl64.c bitmap.c crc32.c list_sort.c radix-tree.c util.c)

obj = $(patsubst %.c,$(B)/obj/%.o,$(1))

all: $(B)/mkfs.xfs.exe $(B)/xfs_repair.exe $(B)/xfs_replay.exe $(B)/open_test.exe \
	$(B)/xfsfmt.dll $(B)/xfsfmt_test.dll $(B)/volfmt_test.exe $(B)/core_dump.exe $(B)/journal_write.exe

$(B)/mkfs.xfs.exe: $(call obj,$(MKFS_SRC) $(WIN_SRC)) $(B)/libxfs.a
$(B)/xfs_repair.exe: $(call obj,$(REPAIR_SRC) $(WIN_SRC)) $(B)/libxfs.a
$(B)/xfs_replay.exe: $(call obj,$(REPLAY_SRC) $(WIN_SRC)) $(B)/libxfs.a
$(call obj,$(REPLAY_SRC)): CPPFLAGS := -Ireplay -Ireplay/include -I$(L)/libxfs \
	$(CPPFLAGS) -include replay/include/kernel_shim.h
coreobj = $(patsubst %.c,$(B)/core/%.o,$(1))
$(B)/core_dump.exe $(B)/journal_write.exe: $(B)/%.exe: $(call coreobj,$(CORE_SRC)) $(B)/obj/tests/%.o
$(call coreobj,$(CORE_SRC)): $(B)/core/%.o: %.c | $(B)/gen/crc32table.h
	@mkdir -p $(@D)
	@echo "  CC (coeur) $<"; $(CC) $(CFLAGS) -Icore $(CORE_INC) $(CPPFLAGS) \
		-include core/core_compat.h $(CORE_SHIM) -MMD -c -o $@ $<
SHIMMED := $(filter replay/% $(L)/% core/xfs_core.c core/journal.c core/change.c core/space.c,$(CORE_SRC))
$(call coreobj,$(SHIMMED)) $(patsubst %.c,$(B)/sys/%.o,$(SHIMMED)): CORE_INC := \
	-Ireplay -Ireplay/include -I$(L)/libxfs
$(call coreobj,$(SHIMMED)) $(patsubst %.c,$(B)/sys/%.o,$(SHIMMED)): CORE_SHIM := \
	-include replay/include/kernel_shim.h
$(call coreobj,core/readdir.c) $(B)/sys/core/readdir.o: CORE_INC := -Ireplay -Ireplay/include
# Driver : le coeur et la partie Windows, compiles par clang pour le noyau
KCC	?= clang
KLD	?= ld.lld
MINGW_INC ?= /usr/share/mingw-w64/include
KFLAGS	:= -target x86_64-w64-windows-gnu $(CFLAGS) -fms-extensions -fno-stack-protector \
	-mno-avx -mno-80387 -ffunction-sections -fdata-sections -Wframe-larger-than=2048 \
	-Wno-unused-but-set-variable -Wno-unused-function -Wno-unknown-warning-option
DRV_SRC := $(wildcard driver/*.c)
DRV_OBJ := $(patsubst %.c,$(B)/sys/%.o,$(CORE_SRC) $(DRV_SRC))
driver: $(B)/openxfs.sys $(B)/openxfs-debug.sys
# --disable-tsaware : avec ce drapeau, Windows refuse de charger (0xc0000018)
KLINK	= $(KLD) -m i386pep --subsystem native -e DriverEntry --image-base 0x140000000 \
	--gc-sections --allow-multiple-definition --dynamicbase --nxcompat --disable-tsaware
# Memes adresses dans les deux : openxfs-debug.sys sert a lire une pile
$(B)/openxfs.sys: $(DRV_OBJ) $(B)/ntoskrnl.a
	@echo "  LD $@"; $(KLINK) --strip-all -o $@ $^ $(NTLIB)
$(B)/openxfs-debug.sys: $(DRV_OBJ) $(B)/ntoskrnl.a
	@echo "  LD $@"; $(KLINK) -o $@ $^ $(NTLIB)
$(B)/ntoskrnl.a: driver/ntoskrnl.def
	@mkdir -p $(@D)
	x86_64-w64-mingw32-dlltool -d $< -l $@
# Outils de tests/vm
$(B)/load.exe: tests/vm/load.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -municode $(LDFLAGS) -o $@ $< -lntdll
$(B)/xfsdefrag.exe: win/defrag/xfsdefrag.c driver/openxfs_ioctl.h
	@mkdir -p $(@D)
	$(CC) -std=gnu11 -O2 -Wall -municode -static -s -o $@ $<
# chkdsk : xfs_repair sur un volume, lance par la DLL (win/chkdsk/uxfs.h)
$(B)/xfs_check.exe: $(call obj,$(REPAIR_SRC) $(filter-out %/win_image.c,$(WIN_SRC)) win/chkdsk/volume_file.c) $(B)/libxfs.a
$(call obj,win/chkdsk/volume_file.c): $(B)/obj/%.o: %.c win/chkdsk/volume_name.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Iwin/include -c -o $@ $<
$(B)/uxfs.dll: win/chkdsk/uxfs.c win/chkdsk/uxfs.def win/chkdsk/uxfs.h win/chkdsk/volume_name.h
	$(CC) -std=gnu11 -O2 -Wall -static -s -shared -D_WIN32_WINNT=0x0A00 -o $@ $< win/chkdsk/uxfs.def
$(B)/uxfs_test.exe: tests/uxfs_test.c win/chkdsk/uxfs.h
	$(CC) -std=gnu11 -O2 -Wall -municode -static -s -o $@ $<
NTLIB	?= /usr/x86_64-w64-mingw32/lib/libntoskrnl.a
# Description d'un volume par Windows (tests/vm)
$(B)/win_tree.exe: tests/vm/win_tree.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -municode $(LDFLAGS) -o $@ $< -lbcrypt

# Banc d'essai : charge openxfs.sys dans un programme ordinaire
FSD_TEST := $(B)/sys/tests/fsd/ntos.o $(B)/sys/tests/fsd/test.o $(B)/sys/tests/fsd/write.o $(B)/obj/tests/fsd/host.o
$(B)/fsd_test.exe: $(FSD_TEST)
	@echo "  LD $@"; $(CC) $(LDFLAGS) -Wl,--allow-multiple-definition -o $@ $^ -lbcrypt -lntdll
$(B)/obj/tests/fsd/host.o: tests/fsd/host.c tests/fsd/host.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<
$(filter $(B)/sys/tests/fsd/%.o,$(FSD_TEST)): tests/fsd/ntos.h tests/fsd/host.h tests/fsd/test.h
$(patsubst %.c,$(B)/sys/%.o,$(DRV_SRC) tests/fsd/ntos.c tests/fsd/test.c tests/fsd/write.c): $(B)/sys/%.o: %.c
	@mkdir -p $(@D)
	@echo "  CC (noyau) $<"; $(KCC) $(KFLAGS) -D_AMD64_ -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A000000 \
		-isystem $(MINGW_INC)/ddk -Icore -MMD -c -o $@ $<
$(patsubst %.c,$(B)/sys/%.o,$(CORE_SRC)): $(B)/sys/%.o: %.c | $(B)/gen/crc32table.h
	@mkdir -p $(@D)
	@echo "  CC (noyau) $<"; $(KCC) $(KFLAGS) -Icore $(CORE_INC) $(CPPFLAGS) \
		-include core/core_compat.h $(CORE_SHIM) -MMD -c -o $@ $<

$(B)/obj/tests/core_dump.o $(B)/obj/tests/journal_write.o: $(B)/obj/tests/%.o: tests/%.c core/xfs_core.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Icore -Iwin/include -c -o $@ $<
$(B)/open_test.exe: $(call obj,tests/open_test.c $(WIN_SRC)) $(B)/libxfs.a
%.exe:
	@echo "  LD $@"; $(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

dllobj = $(patsubst %.c,$(B)/dll/%.o,$(1))
$(B)/xfsfmt.dll: $(call dllobj,$(DLL_SRC) $(DLL_WIN_SRC) $(V)/volume.c)
$(B)/xfsfmt_test.dll: $(call dllobj,$(DLL_SRC) $(DLL_WIN_SRC) tests/volume_mock.c)
%.dll: win/volformat/xfsfmt.def
	@echo "  LD $@"; $(CC) $(LDFLAGS) -shared -o $@ $(filter %.o,$^) $< $(LDLIBS) -lntdll
$(B)/volfmt_test.exe: tests/volfmt_test.c
	$(CC) $(CFLAGS) $(LDFLAGS) -municode -I$(V) -o $@ $<

$(B)/libxfs.a: $(call obj,$(LIB_SRC))
	rm -f $@; $(AR) rcs $@ $^

# Les sources Windows n'utilisent pas la couche POSIX qu'elles mettent en oeuvre.
$(B)/obj/win/src/%.o: win/src/%.c
	@mkdir -p $(@D)
	@echo "  CC $<"; $(CC) $(CFLAGS) -Iwin/include -MMD -c -o $@ $<
$(B)/obj/%.o: %.c | $(B)/gen/crc32table.h
	@mkdir -p $(@D)
	@echo "  CC $<"; $(CC) $(CFLAGS) $(CPPFLAGS) -MMD -c -o $@ $<

$(call dllobj,$(DLL_WIN_SRC) $(V)/volume.c tests/volume_mock.c): $(B)/dll/%.o: %.c
	@mkdir -p $(@D)
	@echo "  CC (dll) $<"; $(CC) $(CFLAGS) -Iwin/include -I$(V) -MMD -c -o $@ $<
$(call dllobj,win/src/win_posix.c win/src/win_platform.c): \
	CFLAGS += -include win/volformat/dll_compat.h
$(call dllobj,$(DLL_SRC)): $(B)/dll/%.o: %.c | $(B)/gen/crc32table.h
	@mkdir -p $(@D)
	@echo "  CC (dll) $<"; $(CC) $(CFLAGS) $(CPPFLAGS) -include win/volformat/dll_compat.h \
		-Dmain=mkfs_main -MMD -c -o $@ $<

$(B)/gen/crc32table.h: $(X)/libfrog/gen_crc32table.c
	@mkdir -p $(@D)
	$(HOSTCC) -o $(B)/gen/gen_crc32table $< && $(B)/gen/gen_crc32table > $@

# Programme d'installation (demande NSIS, osslsigncode et openssl)
$(B)/get_volformat.exe: setup/get_volformat.c
	$(CC) $(CFLAGS) $(LDFLAGS) $(GETFLAGS) -o $@ $< -lwinhttp -lbcrypt -ladvapi32
$(B)/signed/openxfs.sys: $(B)/openxfs.sys setup/sign.sh
	@mkdir -p $(@D)
	bash setup/sign.sh $< $@
setup: $(B)/xfsfmt.dll $(B)/get_volformat.exe $(B)/signed/openxfs.sys $(B)/xfsdefrag.exe \
		$(B)/uxfs.dll $(B)/xfs_check.exe
	$(CROSS)strip -o $(B)/signed/xfs_check.exe $(B)/xfs_check.exe
	$(CROSS)strip -o $(B)/xfsfmt.strip $(B)/xfsfmt.dll && mv $(B)/xfsfmt.strip $(B)/xfsfmt.dll
	makensis -V2 setup/openxfs.nsi

clean:
	rm -rf $(B)
.PHONY: driver all setup clean
-include $(shell find $(B)/obj $(B)/dll $(B)/core $(B)/sys -name '*.d' 2>/dev/null)
