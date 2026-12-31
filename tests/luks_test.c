// SPDX-License-Identifier: GPL-2.0
/*
 * luks_test.exe image password_file copy [key [group/volume]]: decrypts a LUKS image. key: for
 * tests/fsd, with the parts of this logical volume.
 */
#include <stdio.h>
#include <string.h>
#include "../luks/luks.h"
#include "../luks/lvm.h"
#include <winioctl.h>
#include "../driver/xfsfsd_ioctl.h"

static int
read_file(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	return _fseeki64(ctx, off, SEEK_SET) || fread(buf, 1, len, ctx) != len;
}

static int
read_clear(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	return _fseeki64(ctx, off, SEEK_SET) || fread(buf, 1, len, ctx) != len;
}

/* The parts of this logical volume, found in the decrypted copy. */
static int
add_parts(XFSWIN_UNLOCK *u, const char *path, uint64_t size, const char *name)
{
	static struct lvm_volume	list[LVM_MAX_VOLUMES];
	uint32_t			nr, i, j;
	FILE				*f = fopen(path, "rb");

	if (!f || lvm_find(read_clear, f, size, list, &nr) != LVM_OK)
		return 0;
	fclose(f);
	for (i = 0; i < nr; i++) {
		if (strcmp(list[i].name, name))
			continue;
		for (j = 0; j < list[i].nr; j++) {
			u->Part[j].From = list[i].parts[j].from;
			u->Part[j].Length = list[i].parts[j].len;
		}
		u->Parts = list[i].nr;
	}
	return u->Parts;
}

int
main(int argc, char **argv)
{
	static const char	*const names[] = { "OK", "NONE", "DAMAGED", "UNSUPPORTED", "WRONG_PASSWORD",
						   "NO_MEMORY", "READ_ERROR", "FAILED" };
	static uint8_t		in[65536], out[65536], password[512];
	struct luks_volume	v;
	struct luks_cipher	c;
	struct luks_keys	k;
	enum luks_result	r;
	uint64_t		size, off;
	uint32_t		len;
	FILE			*f, *copy, *secret;

	if (argc < 4 || !(f = fopen(argv[1], "rb")) || !(copy = fopen(argv[3], "wb")) ||
	    !(secret = fopen(argv[2], "rb")))
		return 2;
	_fseeki64(f, 0, SEEK_END);
	size = _ftelli64(f);
	r = luks_open(&v, read_file, f, size);
	if (r == LUKS_OK) {
		printf("LUKS%d uuid %s, donnees a %llu, %llu octets, secteur %lu, %u cles\n", v.version, v.uuid,
		       (unsigned long long)v.offset, (unsigned long long)v.length, v.sector, v.nr);
		len = (uint32_t)fread(password, 1, sizeof(password), secret);
		r = luks_unlock(&v, password, len, &c);
	}
	printf("%s %s\n", names[r], v.why);
	if (r != LUKS_OK)
		return 1;
	if (luks_open_keys(&k, &c) < 0)
		return 3;
	for (off = 0; off < v.length; off += len) {
		len = (uint32_t)min(v.length - off, sizeof(in));
		if (read_file(f, in, len, v.offset + off) || luks_decrypt(&k, in, out, len, off) < 0)
			return 4;
		fwrite(out, 1, len, copy);
	}
	luks_close_keys(&k);
	if (argc > 4) {
		XFSWIN_UNLOCK	u = { sizeof(u), c.mode, c.key_len, c.iv_key_len, c.sector, c.narrow, 0,
				      v.offset, v.length, c.first };

		memcpy(u.Uuid, v.uuid, sizeof(u.Uuid));
		memcpy(u.Key, c.key, sizeof(u.Key));
		memcpy(u.IvKey, c.iv_key, sizeof(u.IvKey));
		fflush(copy);
		if (argc > 5 && !add_parts(&u, argv[3], v.length, argv[5]))
			return 7;
		f = fopen(argv[4], "wb");
		if (!f || fwrite(&u, 1, sizeof(u), f) != sizeof(u) || fclose(f))
			return 6;
	}
	return fclose(copy) ? 5 : 0;
}
