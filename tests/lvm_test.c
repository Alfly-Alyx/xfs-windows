// SPDX-License-Identifier: GPL-2.0
/*
 * lvm_test image [group/volume copy]: what luks/lvm.c sees in a physical volume of LVM2, not
 * encrypted. One line for each logical volume.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../luks/lvm.h"

static int
read_file(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	if ((off | len) & 4095 || !len || len > 65536)
		abort();		/* the promise of lvm.h */
	return fseeko(ctx, off, SEEK_SET) || fread(buf, 1, len, ctx) != len;
}

int
main(int argc, char **argv)
{
	static const char		*const names[] = { "OK", "NONE", "DAMAGED", "READ_ERROR", "NO_MEMORY" };
	static struct lvm_volume	list[LVM_MAX_VOLUMES];
	static char			buf[50000];	/* not aligned, on purpose */
	enum lvm_result			r;
	uint32_t			nr, i, j, len;
	uint64_t			size, off, sum;
	FILE				*f, *copy;

	if (argc < 2 || !(f = fopen(argv[1], "rb")))
		return 2;
	fseeko(f, 0, SEEK_END);
	size = ftello(f);
	r = lvm_find(read_file, f, size, list, &nr);
	printf("%s %u\n", names[r], nr);
	for (i = 0; i < nr; i++) {
		printf("%s %s", list[i].name, list[i].nr ? "" : list[i].why);
		for (j = 0, sum = 0; j < list[i].nr; j++) {
			printf("%llu+%llu ", (unsigned long long)list[i].parts[j].from / 512,
			       (unsigned long long)list[i].parts[j].len / 512);
			sum += list[i].parts[j].len;
			if (list[i].parts[j].from > size || list[i].parts[j].len > size - list[i].parts[j].from)
				abort();
		}
		if (list[i].nr && sum != list[i].size)
			abort();
		puts("");
		if (argc < 4 || strcmp(list[i].name, argv[2]) || !(copy = fopen(argv[3], "wb")))
			continue;
		for (off = 0; off < sum; off += len) {
			len = sum - off < sizeof(buf) ? (uint32_t)(sum - off) : sizeof(buf);
			if (lvm_read_volume(read_file, f, size, &list[i], buf, len, off))
				return 3;
			fwrite(buf, 1, len, copy);
		}
		fclose(copy);
	}
	return r == LVM_OK ? 0 : 1;
}
