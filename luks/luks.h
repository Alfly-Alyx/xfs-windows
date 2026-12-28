/* SPDX-License-Identifier: GPL-2.0 */
/*
 * LUKS1 and LUKS2 volumes: header, and master key from a password. Written from the two format
 * specifications of the cryptsetup project (LUKS1 1.2.3, LUKS2 1.1.1). Nothing is ever written.
 */
#ifndef LUKS_LUKS_H
#define LUKS_LUKS_H

#include <stdint.h>
#include "sectors.h"

#define LUKS_MAX_SLOTS	32
#define LUKS_MAX_KEY	64
#define LUKS_UUID	40

enum luks_result {
	LUKS_OK,
	LUKS_NONE,			/* not a LUKS volume */
	LUKS_DAMAGED,			/* unreadable header */
	LUKS_UNSUPPORTED,		/* see luks_volume.why */
	LUKS_WRONG_PASSWORD,
	LUKS_NO_MEMORY,			/* Argon2 needs more memory than Windows can give */
	LUKS_READ_ERROR,
	LUKS_FAILED,			/* the cryptography of Windows refused something */
};

/* buf: len bytes at off; 0 if it worked */
typedef int (*luks_read)(void *ctx, void *buf, uint32_t len, uint64_t off);

struct luks_mode {
	ULONG		mode;		/* LUKS_XTS or LUKS_CBC */
	int		essiv, narrow;
	uint32_t	key_size;
};

struct luks_slot {
	struct luks_mode area;		/* how the pieces of the key are encrypted */
	uint64_t	offset;
	uint32_t	stripes;
	int		kdf;		/* 0: PBKDF2, 1: Argon2i, 2: Argon2id */
	uint32_t	iterations;	/* or passes */
	uint32_t	memory, lanes;
	uint8_t		salt[64];
	uint32_t	salt_len;
	char		hash[16], kdf_hash[16];
};

struct luks_volume {
	luks_read	read;
	void		*ctx;
	int		version;
	char		uuid[LUKS_UUID + 1];
	char		why[64];	/* what is not supported, as the header names it */
	struct luks_mode data;
	ULONG		sector;
	uint64_t	offset, length, first;	/* encrypted data; first: see luks_cipher */
	struct luks_slot slots[LUKS_MAX_SLOTS];
	uint32_t	nr;
	char		digest_hash[16];
	uint32_t	digest_iterations, digest_len, digest_salt_len;
	uint8_t		digest[64], digest_salt[64];
};

/* size: of the volume, in bytes */
enum luks_result luks_open(struct luks_volume *v, luks_read read, void *ctx, uint64_t size);
/* cipher: everything that luks_open_keys() needs; to be zeroed by the caller */
enum luks_result luks_unlock(struct luks_volume *v, const uint8_t *password, uint32_t len,
			     struct luks_cipher *cipher);
#endif
