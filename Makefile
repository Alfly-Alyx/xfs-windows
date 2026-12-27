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
WIN_SRC := win/src/win_posix.c win/src/win_platform.c

# Rejeu du journal : code de Linux 6.6 et couche qui le relie a libxfs
L	:= third_party/linux/fs/xfs
REPLAY_SRC := $(wildcard replay/*.c) $(wildcard $(L)/*.c)

obj = $(patsubst %.c,$(B)/obj/%.o,$(1))

all: $(B)/mkfs.xfs.exe $(B)/xfs_repair.exe $(B)/xfs_replay.exe $(B)/open_test.exe

$(B)/mkfs.xfs.exe: $(call obj,$(MKFS_SRC) $(WIN_SRC)) $(B)/libxfs.a
$(B)/xfs_repair.exe: $(call obj,$(REPAIR_SRC) $(WIN_SRC)) $(B)/libxfs.a
$(B)/xfs_replay.exe: $(call obj,$(REPLAY_SRC) $(WIN_SRC)) $(B)/libxfs.a
$(call obj,$(REPLAY_SRC)): CPPFLAGS := -Ireplay -Ireplay/include -I$(L)/libxfs \
	$(CPPFLAGS) -include replay/include/kernel_shim.h
$(B)/open_test.exe: $(call obj,tests/open_test.c $(WIN_SRC)) $(B)/libxfs.a
%.exe:
	@echo "  LD $@"; $(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(B)/libxfs.a: $(call obj,$(LIB_SRC))
	rm -f $@; $(AR) rcs $@ $^

# Les sources Windows n'utilisent pas la couche POSIX qu'elles mettent en oeuvre.
$(B)/obj/win/src/%.o: win/src/%.c
	@mkdir -p $(@D)
	@echo "  CC $<"; $(CC) $(CFLAGS) -Iwin/include -MMD -c -o $@ $<
$(B)/obj/%.o: %.c | $(B)/gen/crc32table.h
	@mkdir -p $(@D)
	@echo "  CC $<"; $(CC) $(CFLAGS) $(CPPFLAGS) -MMD -c -o $@ $<

$(B)/gen/crc32table.h: $(X)/libfrog/gen_crc32table.c
	@mkdir -p $(@D)
	$(HOSTCC) -o $(B)/gen/gen_crc32table $< && $(B)/gen/gen_crc32table > $@

clean:
	rm -rf $(B)
.PHONY: all clean
-include $(shell find $(B)/obj -name '*.d' 2>/dev/null)
