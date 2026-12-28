/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Decryption of the sectors of a LUKS volume, with the AES of Windows (CNG). Used by the driver
 * and by xfsunlock.exe. Only AES in ECB mode is asked to Windows: XTS and CBC are done here, so
 * that they are the same in the kernel and in a program, on every version.
 */
#ifndef LUKS_SECTORS_H
#define LUKS_SECTORS_H

#ifdef _NTDDK_
#include <bcrypt.h>
#else
#include <windows.h>
#include <bcrypt.h>
#endif

#define LUKS_XTS	1
#define LUKS_CBC	2

struct luks_cipher {
	ULONG		mode;		/* LUKS_XTS or LUKS_CBC */
	ULONG		key_len;	/* 16 or 32 */
	ULONG		iv_key_len;	/* 0 (CBC only): the IV is the sector number itself */
	ULONG		sector;		/* 512 to 4096: what is encrypted together */
	ULONGLONG	first;		/* number of the first sector, in units of 512 bytes */
	BOOLEAN		narrow;		/* the sector number only has 32 bits */
	UCHAR		key[32];
	UCHAR		iv_key[32];	/* second half of the key (XTS), or hash of the key (ESSIV) */
};

struct luks_keys {
	BCRYPT_ALG_HANDLE	aes;
	BCRYPT_KEY_HANDLE	data, iv;
	PUCHAR			objects;	/* where Windows keeps the two keys */
	ULONG			size;
	ULONG			mode, sector;
	ULONGLONG		first;
	BOOLEAN			narrow;
};

/* In the kernel: PASSIVE_LEVEL. Memory: zeroed before it is given back. */
NTSTATUS luks_open_keys(struct luks_keys *k, const struct luks_cipher *c);
void	luks_close_keys(struct luks_keys *k);
/*
 * in: len encrypted bytes, whole sectors, at off from the start of the encrypted data; destroyed.
 * out: another memory. One call at a time for the same keys. In the kernel: up to DISPATCH_LEVEL.
 */
NTSTATUS luks_decrypt(struct luks_keys *k, PUCHAR in, PUCHAR out, ULONG len, ULONGLONG off);

#endif
