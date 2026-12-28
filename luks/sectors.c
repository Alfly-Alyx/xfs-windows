// SPDX-License-Identifier: GPL-2.0
/* Decryption of the sectors of a LUKS volume: XTS (IEEE 1619) and CBC, on the AES of Windows. */
#ifdef LUKS_KERNEL
#include <ntddk.h>
#define alloc(size)	ExAllocatePoolWithTag(NonPagedPoolNx, size, 'kuLX')
#define release(p)	ExFreePoolWithTag(p, 'kuLX')
#define PROVIDER_FLAGS	BCRYPT_PROV_DISPATCH
#else
#include <windows.h>
#define alloc(size)	HeapAlloc(GetProcessHeap(), 0, size)
#define release(p)	HeapFree(GetProcessHeap(), 0, p)
#define PROVIDER_FLAGS	0
#endif
#include "sectors.h"

#define BLOCK	16
#define MAX_IV	32			/* sectors prepared together */

#ifndef NT_SUCCESS
#define NT_SUCCESS(s)	((NTSTATUS)(s) >= 0)
#endif
#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS	((NTSTATUS)0)
#endif
#ifndef STATUS_INSUFFICIENT_RESOURCES
#define STATUS_INSUFFICIENT_RESOURCES	((NTSTATUS)0xC000009A)
#endif

struct block {
	ULONGLONG	lo, hi;
};

/* A plain RtlZeroMemory can be removed by the compiler. */
static void
wipe(PVOID p, SIZE_T size)
{
	volatile UCHAR	*c = p;

	while (size--)
		*c++ = 0;
}

NTSTATUS
luks_open_keys(struct luks_keys *k, const struct luks_cipher *c)
{
	NTSTATUS	status;
	ULONG		one = 0, got;

	RtlZeroMemory(k, sizeof(*k));
	k->mode = c->mode;
	k->sector = c->sector;
	k->first = c->first;
	k->narrow = c->narrow;
	status = BCryptOpenAlgorithmProvider(&k->aes, BCRYPT_AES_ALGORITHM, NULL, PROVIDER_FLAGS);
	if (!NT_SUCCESS(status)) {
		k->aes = NULL;
		return status;
	}
	status = BCryptSetProperty(k->aes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB,
				   sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
	if (NT_SUCCESS(status))
		status = BCryptGetProperty(k->aes, BCRYPT_OBJECT_LENGTH, (PUCHAR)&one, sizeof(one),
					   &got, 0);
	if (NT_SUCCESS(status)) {
		one = (one + 63) & ~63U;
		k->size = 2 * one;
		k->objects = alloc(k->size);
		if (!k->objects)
			status = STATUS_INSUFFICIENT_RESOURCES;
	}
	if (NT_SUCCESS(status))
		status = BCryptGenerateSymmetricKey(k->aes, &k->data, k->objects, one,
						    (PUCHAR)c->key, c->key_len, 0);
	if (NT_SUCCESS(status) && c->iv_key_len)
		status = BCryptGenerateSymmetricKey(k->aes, &k->iv, k->objects + one, one,
						    (PUCHAR)c->iv_key, c->iv_key_len, 0);
	if (!NT_SUCCESS(status))
		luks_close_keys(k);
	return status;
}

void
luks_close_keys(struct luks_keys *k)
{
	if (k->data)
		BCryptDestroyKey(k->data);
	if (k->iv)
		BCryptDestroyKey(k->iv);
	if (k->objects) {
		wipe(k->objects, k->size);
		release(k->objects);
	}
	if (k->aes)
		BCryptCloseAlgorithmProvider(k->aes, 0);
	wipe(k, sizeof(*k));
}

/* The next block of a sector: multiplied by x in GF(2^128) */
static inline void
next_tweak(struct block *t)
{
	ULONGLONG	carry = t->hi >> 63;

	t->hi = t->hi << 1 | t->lo >> 63;
	t->lo = t->lo << 1 ^ (carry ? 0x87 : 0);
}

NTSTATUS
luks_decrypt(struct luks_keys *k, PUCHAR in, PUCHAR out, ULONG len, ULONGLONG off)
{
	struct block	iv[MAX_IV], t, *from, *to;
	ULONG		count, part, i, j, got, per = k->sector / BLOCK;
	NTSTATUS	status = STATUS_SUCCESS;

	for (; len && NT_SUCCESS(status); len -= part, in += part, out += part, off += part) {
		count = min(len / k->sector, MAX_IV);
		part = count * k->sector;
		for (i = 0; i < count; i++) {
			/* always counted in sectors of 512 bytes, as dm-crypt does */
			iv[i].lo = k->first + (off + (ULONGLONG)i * k->sector) / 512;
			if (k->narrow)
				iv[i].lo = (ULONG)iv[i].lo;
			iv[i].hi = 0;
		}
		if (k->iv)
			status = BCryptEncrypt(k->iv, (PUCHAR)iv, count * BLOCK, NULL, NULL, 0,
					       (PUCHAR)iv, count * BLOCK, &got, 0);
		if (!NT_SUCCESS(status))
			break;
		from = (struct block *)in;
		to = (struct block *)out;
		if (k->mode == LUKS_XTS)
			for (i = 0; i < count; i++)
				for (t = iv[i], j = i * per; j < (i + 1) * per; j++, next_tweak(&t)) {
					from[j].lo ^= t.lo;
					from[j].hi ^= t.hi;
				}
		status = BCryptDecrypt(k->data, in, part, NULL, NULL, 0, out, part, &got, 0);
		if (!NT_SUCCESS(status))
			break;
		for (i = 0; i < count; i++)
			for (t = iv[i], j = i * per; j < (i + 1) * per; j++) {
				to[j].lo ^= t.lo;
				to[j].hi ^= t.hi;
				if (k->mode == LUKS_XTS)
					next_tweak(&t);
				else
					t = from[j];
			}
	}
	wipe(iv, sizeof(iv));
	wipe(&t, sizeof(t));
	return status;
}
