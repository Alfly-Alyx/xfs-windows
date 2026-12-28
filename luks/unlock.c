// SPDX-License-Identifier: GPL-2.0
/* From the password to the master key: hashes, pieces of the key, verification. */
#include <string.h>
#include "luks.h"
#include "hash.h"
#include "argon2.h"

static const struct {
	const char	*name;
	LPCWSTR		id;
	uint32_t	size;
} hashes[] = {
	{ "sha1",	BCRYPT_SHA1_ALGORITHM,		20 },
	{ "sha256",	BCRYPT_SHA256_ALGORITHM,	32 },
	{ "sha384",	BCRYPT_SHA384_ALGORITHM,	48 },
	{ "sha512",	BCRYPT_SHA512_ALGORITHM,	64 },
};

static int
find_hash(const char *name)
{
	int	i;

	for (i = 0; i < 4; i++)
		if (!strcmp(hashes[i].name, name))
			return i;
	return -1;
}

uint32_t
hash_size(const char *name)
{
	int	i = find_hash(name);

	return i < 0 ? 0 : hashes[i].size;
}

int
hash_data(const char *name, const void *a, size_t a_len, const void *b, size_t b_len, uint8_t *out)
{
	BCRYPT_ALG_HANDLE	alg;
	BCRYPT_HASH_HANDLE	h = NULL;
	int			i = find_hash(name), good;

	if (i < 0 || BCryptOpenAlgorithmProvider(&alg, hashes[i].id, NULL, 0) < 0)
		return 0;
	good = BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) >= 0 &&
	       BCryptHashData(h, (PUCHAR)a, (ULONG)a_len, 0) >= 0 &&
	       (!b_len || BCryptHashData(h, (PUCHAR)b, (ULONG)b_len, 0) >= 0) &&
	       BCryptFinishHash(h, out, hashes[i].size, 0) >= 0;
	if (h)
		BCryptDestroyHash(h);
	BCryptCloseAlgorithmProvider(alg, 0);
	return good;
}

int
pbkdf2(const char *name, const void *password, uint32_t len, const void *salt, uint32_t salt_len,
       uint32_t iterations, uint8_t *out, uint32_t out_len)
{
	BCRYPT_ALG_HANDLE	alg;
	int			i = find_hash(name), good;

	if (i < 0 || BCryptOpenAlgorithmProvider(&alg, hashes[i].id, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0)
		return 0;
	good = BCryptDeriveKeyPBKDF2(alg, (PUCHAR)password, len, (PUCHAR)salt, salt_len, iterations,
				     out, out_len, 0) >= 0;
	BCryptCloseAlgorithmProvider(alg, 0);
	return good;
}

static int
make_cipher(struct luks_cipher *c, const struct luks_mode *m, const uint8_t *key, ULONG sector,
	    uint64_t first)
{
	memset(c, 0, sizeof(*c));
	c->mode = m->mode;
	c->sector = sector;
	c->first = first;
	c->narrow = (BOOLEAN)m->narrow;
	c->key_len = m->mode == LUKS_XTS ? m->key_size / 2 : m->key_size;
	memcpy(c->key, key, c->key_len);
	if (m->mode == LUKS_XTS) {
		c->iv_key_len = c->key_len;
		memcpy(c->iv_key, key + c->key_len, c->key_len);
	} else if (m->essiv) {
		c->iv_key_len = 32;
		return hash_data("sha256", key, m->key_size, NULL, 0, c->iv_key);
	}
	return 1;
}

/* "AF": the key is the end of a chain of pieces, so that erasing one of them destroys it. */
static int
merge(const char *hash, const uint8_t *pieces, uint32_t stripes, uint32_t size, uint8_t *key)
{
	uint8_t		sum[64], number[4];
	uint32_t	i, j, at, step = hash_size(hash), n;

	memset(key, 0, size);
	for (i = 0; i < stripes; i++) {
		for (j = 0; j < size; j++)
			key[j] ^= pieces[(size_t)i * size + j];
		if (i == stripes - 1)
			break;
		for (at = 0, n = 0; at < size; at += step, n++) {
			number[0] = (uint8_t)(n >> 24);
			number[1] = (uint8_t)(n >> 16);
			number[2] = (uint8_t)(n >> 8);
			number[3] = (uint8_t)n;
			if (!hash_data(hash, number, 4, key + at, min(step, size - at), sum))
				return 0;
			memcpy(key + at, sum, min(step, size - at));
		}
	}
	SecureZeroMemory(sum, sizeof(sum));
	return 1;
}

static enum luks_result
derive(const struct luks_slot *s, const uint8_t *password, uint32_t len, uint8_t *out)
{
	struct argon2	a = { s->kdf == 2, s->iterations, s->memory, s->lanes, password, s->salt,
			      len, s->salt_len };
	size_t		size;
	void		*memory;
	int		good;

	if (!s->kdf)
		return pbkdf2(s->kdf_hash, password, len, s->salt, s->salt_len, s->iterations, out,
			      s->area.key_size) ? LUKS_OK : LUKS_FAILED;
	size = argon2_size(&a);
	if (!size)
		return LUKS_DAMAGED;
	memory = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	if (!memory)
		return LUKS_NO_MEMORY;
	/* not in the paging file; refused if there is little memory: then it can go there */
	if (SetProcessWorkingSetSize(GetCurrentProcess(), size + (32 << 20), size + (64 << 20)))
		VirtualLock(memory, size);
	good = argon2(&a, memory, out, s->area.key_size);	/* and zeroes the memory */
	VirtualFree(memory, 0, MEM_RELEASE);
	return good ? LUKS_OK : LUKS_FAILED;
}

struct secrets {
	uint8_t			slot_key[LUKS_MAX_KEY], key[LUKS_MAX_KEY], check[64];
	struct luks_cipher	cipher;
	struct luks_keys	keys;
};

static enum luks_result
try_slot(struct luks_volume *v, const struct luks_slot *s, const uint8_t *password, uint32_t len,
	 struct secrets *x)
{
	uint32_t		size = (s->stripes * v->data.key_size + 511) & ~511U, off;
	uint8_t			*in, *out;
	enum luks_result	result = derive(s, password, len, x->slot_key);

	if (result != LUKS_OK)
		return result;
	if (!make_cipher(&x->cipher, &s->area, x->slot_key, 512, 0) ||
	    luks_open_keys(&x->keys, &x->cipher) < 0)
		return LUKS_FAILED;
	in = VirtualAlloc(NULL, 2 * (size_t)size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	if (!in) {
		luks_close_keys(&x->keys);
		return LUKS_NO_MEMORY;
	}
	VirtualLock(in, 2 * (size_t)size);
	out = in + size;
	for (off = 0; result == LUKS_OK && off < size; off += 65536)
		if (v->read(v->ctx, in + off, min(size - off, 65536), s->offset + off))
			result = LUKS_READ_ERROR;
	if (result == LUKS_OK && (luks_decrypt(&x->keys, in, out, size, 0) < 0 ||
				  !merge(s->hash, out, s->stripes, v->data.key_size, x->key) ||
				  !pbkdf2(v->digest_hash, x->key, v->data.key_size, v->digest_salt,
					  v->digest_salt_len, v->digest_iterations, x->check, v->digest_len)))
		result = LUKS_FAILED;
	if (result == LUKS_OK && memcmp(x->check, v->digest, v->digest_len))
		result = LUKS_WRONG_PASSWORD;
	SecureZeroMemory(in, 2 * (size_t)size);
	VirtualFree(in, 0, MEM_RELEASE);
	luks_close_keys(&x->keys);
	return result;
}

enum luks_result
luks_unlock(struct luks_volume *v, const uint8_t *password, uint32_t len, struct luks_cipher *cipher)
{
	enum luks_result	result = LUKS_WRONG_PASSWORD, one = LUKS_WRONG_PASSWORD;
	struct secrets		*x;
	uint32_t		i;

	x = VirtualAlloc(NULL, sizeof(*x), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	if (!x)
		return LUKS_NO_MEMORY;
	VirtualLock(x, sizeof(*x));
	for (i = 0; i < v->nr && one != LUKS_OK; i++) {
		one = try_slot(v, &v->slots[i], password, len, x);
		if (one != LUKS_WRONG_PASSWORD)
			result = one;		/* something else than a wrong password: say it */
	}
	if (one == LUKS_OK)
		result = make_cipher(cipher, &v->data, x->key, v->sector, v->first) ? LUKS_OK : LUKS_FAILED;
	SecureZeroMemory(x, sizeof(*x));
	VirtualFree(x, 0, MEM_RELEASE);
	return result;
}
