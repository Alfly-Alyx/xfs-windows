/* SPDX-License-Identifier: GPL-2.0 */
#ifndef LUKS_ARGON2_H
#define LUKS_ARGON2_H
#include <stddef.h>
#include <stdint.h>

struct argon2 {
	int		id;		/* 1: Argon2id, 0: Argon2i */
	uint32_t	time, memory, lanes;	/* memory: KiB */
	const uint8_t	*password, *salt;
	uint32_t	password_len, salt_len;
};

/* memory that this computation needs, in bytes; 0: impossible parameters */
size_t	argon2_size(const struct argon2 *a);
/* RFC 9106, version 0x13. memory: argon2_size() bytes, aligned on 64; zeroed at the end. */
int	argon2(const struct argon2 *a, void *memory, uint8_t *out, uint32_t out_len);
#endif
