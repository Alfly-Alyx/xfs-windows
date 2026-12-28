/* SPDX-License-Identifier: GPL-2.0 */
/* The hashes of LUKS, computed by Windows. Names as in the headers: "sha256"... */
#ifndef LUKS_HASH_H
#define LUKS_HASH_H
#include <stdint.h>
#include <stddef.h>

uint32_t hash_size(const char *name);		/* 0: not supported */
int	hash_data(const char *name, const void *a, size_t a_len, const void *b, size_t b_len, uint8_t *out);
int	pbkdf2(const char *name, const void *password, uint32_t len, const void *salt, uint32_t salt_len,
	       uint32_t iterations, uint8_t *out, uint32_t out_len);
#endif
