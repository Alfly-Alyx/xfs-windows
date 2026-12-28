// SPDX-License-Identifier: GPL-2.0
/* Argon2i and Argon2id (RFC 9106), with BLAKE2b (RFC 7693). One thread for each lane. */
#include <windows.h>
#include <string.h>
#include "argon2.h"

#define WORDS		128		/* in a block of 1 KiB */
#define SLICES		4
#define VERSION		0x13

/* --- BLAKE2b --- */

struct blake {
	uint64_t	h[8], count;
	uint8_t		buf[128];
	uint32_t	used, out;
};

static const uint64_t blake_iv[8] = {
	0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
	0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179,
};

static const uint8_t blake_order[10][16] = {
	{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
	{ 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
	{ 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 },
	{ 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
	{ 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 },
	{ 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
	{ 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 },
	{ 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
	{ 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 },
	{ 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
};

static inline uint64_t
rotr(uint64_t x, int n)
{
	return x >> n | x << (64 - n);
}

static void
blake_block(struct blake *b, int last)
{
	uint64_t	v[16], m[16];
	int		i;

	memcpy(m, b->buf, 128);
	memcpy(v, b->h, 64);
	memcpy(v + 8, blake_iv, 64);
	v[12] ^= b->count;
	if (last)
		v[14] = ~v[14];
#define MIX(a, b, c, d, x, y)						\
	do {								\
		v[a] += v[b] + (x); v[d] = rotr(v[d] ^ v[a], 32);	\
		v[c] += v[d]; v[b] = rotr(v[b] ^ v[c], 24);		\
		v[a] += v[b] + (y); v[d] = rotr(v[d] ^ v[a], 16);	\
		v[c] += v[d]; v[b] = rotr(v[b] ^ v[c], 63);		\
	} while (0)
	for (i = 0; i < 12; i++) {
		const uint8_t	*o = blake_order[i % 10];

		MIX(0, 4, 8, 12, m[o[0]], m[o[1]]);
		MIX(1, 5, 9, 13, m[o[2]], m[o[3]]);
		MIX(2, 6, 10, 14, m[o[4]], m[o[5]]);
		MIX(3, 7, 11, 15, m[o[6]], m[o[7]]);
		MIX(0, 5, 10, 15, m[o[8]], m[o[9]]);
		MIX(1, 6, 11, 12, m[o[10]], m[o[11]]);
		MIX(2, 7, 8, 13, m[o[12]], m[o[13]]);
		MIX(3, 4, 9, 14, m[o[14]], m[o[15]]);
	}
#undef MIX
	for (i = 0; i < 8; i++)
		b->h[i] ^= v[i] ^ v[i + 8];
	SecureZeroMemory(m, sizeof(m));
	SecureZeroMemory(v, sizeof(v));
}

static void
blake_start(struct blake *b, uint32_t out)
{
	memset(b, 0, sizeof(*b));
	memcpy(b->h, blake_iv, 64);
	b->h[0] ^= 0x01010000 ^ out;
	b->out = out;
}

static void
blake_add(struct blake *b, const void *data, size_t len)
{
	const uint8_t	*p = data;

	for (; len; len--) {
		if (b->used == 128) {
			b->count += 128;
			blake_block(b, 0);
			b->used = 0;
		}
		b->buf[b->used++] = *p++;
	}
}

static void
blake_add32(struct blake *b, uint32_t x)
{
	blake_add(b, &x, 4);
}

static void
blake_end(struct blake *b, uint8_t *out)
{
	b->count += b->used;
	memset(b->buf + b->used, 0, 128 - b->used);
	blake_block(b, 1);
	memcpy(out, b->h, b->out);
	SecureZeroMemory(b, sizeof(*b));
}

/* H' of the RFC: a hash of any length, of in followed by the numbers of head. */
static void
long_hash(uint8_t *out, uint32_t len, const void *in, size_t in_len, const uint32_t *head, int heads)
{
	struct blake	b;
	uint8_t		v[64];
	int		i;

	blake_start(&b, len < 64 ? len : 64);
	blake_add32(&b, len);
	blake_add(&b, in, in_len);
	for (i = 0; i < heads; i++)
		blake_add32(&b, head[i]);
	if (len <= 64) {
		blake_end(&b, out);
		return;
	}
	blake_end(&b, v);
	for (;;) {
		memcpy(out, v, 32);
		out += 32;
		len -= 32;
		blake_start(&b, len > 64 ? 64 : len);
		blake_add(&b, v, 64);
		if (len <= 64)
			break;
		blake_end(&b, v);
	}
	blake_end(&b, out);
	SecureZeroMemory(v, sizeof(v));
}

/* --- Argon2 --- */

typedef uint64_t block[WORDS];

struct work {
	const struct argon2	*a;
	block			*mem;
	uint32_t		lane_len, slice_len, total;
	uint32_t		pass, slice;
};

struct lane {
	struct work	*w;
	uint32_t	lane;
};

static inline uint64_t
mul_add(uint64_t x, uint64_t y)
{
	return x + y + 2 * (uint64_t)(uint32_t)x * (uint32_t)y;
}

static inline __attribute__((always_inline)) void
round16(uint64_t *a, uint64_t *b, uint64_t *c, uint64_t *d)
{
	int	i;

	/* four columns at once: the compiler uses the SSE2 registers */
#define STEP(x, y, z, n)						\
	for (i = 0; i < 4; i++)						\
		x[i] = mul_add(x[i], y[i]);				\
	for (i = 0; i < 4; i++)						\
		z[i] = rotr(z[i] ^ x[i], n)
	STEP(a, b, d, 32);
	STEP(c, d, b, 24);
	STEP(a, b, d, 16);
	STEP(c, d, b, 63);
#undef STEP
}

static inline __attribute__((always_inline)) void
permute(uint64_t *v, const uint8_t *at)
{
	uint64_t	a[4], b[4], c[4], d[4], t;
	int		i;

	for (i = 0; i < 4; i++) {
		a[i] = v[at[i]];
		b[i] = v[at[i + 4]];
		c[i] = v[at[i + 8]];
		d[i] = v[at[i + 12]];
	}
	round16(a, b, c, d);
	t = b[0]; b[0] = b[1]; b[1] = b[2]; b[2] = b[3]; b[3] = t;
	t = c[0]; c[0] = c[2]; c[2] = t; t = c[1]; c[1] = c[3]; c[3] = t;
	t = d[3]; d[3] = d[2]; d[2] = d[1]; d[1] = d[0]; d[0] = t;
	round16(a, b, c, d);
	for (i = 0; i < 4; i++) {
		v[at[i]] = a[i];
		v[at[(i + 1) % 4 + 4]] = b[i];
		v[at[(i + 2) % 4 + 8]] = c[i];
		v[at[(i + 3) % 4 + 12]] = d[i];
	}
}

/* out = G(x, y), or out ^= G(x, y) */
static void
compress(block out, const block x, const block y, int add)
{
	static const uint8_t	row[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
	static const uint8_t	column[16] = { 0, 1, 16, 17, 32, 33, 48, 49, 64, 65, 80, 81, 96, 97, 112, 113 };
	uint64_t		r[WORDS], z[WORDS];
	int			i;

	for (i = 0; i < WORDS; i++)
		z[i] = r[i] = x[i] ^ y[i];
	for (i = 0; i < 8; i++)
		permute(z + 16 * i, row);
	for (i = 0; i < 8; i++)
		permute(z + 2 * i, column);
	if (add)
		for (i = 0; i < WORDS; i++)
			out[i] ^= z[i] ^ r[i];
	else
		for (i = 0; i < WORDS; i++)
			out[i] = z[i] ^ r[i];
}

static void
fill_part(const struct work *w, uint32_t lane)
{
	const struct argon2	*a = w->a;
	int			fixed = !a->id || (!w->pass && w->slice < SLICES / 2);
	uint32_t		first = !w->pass && !w->slice ? 2 : 0, i, at, prev, from, size, start;
	block			input, address, zero;
	uint64_t		random, x;

	if (fixed) {
		memset(zero, 0, sizeof(zero));
		memset(input, 0, sizeof(input));
		input[0] = w->pass;
		input[1] = lane;
		input[2] = w->slice;
		input[3] = w->total;
		input[4] = a->time;
		input[5] = a->id ? 2 : 1;
	}
	for (i = first; i < w->slice_len; i++) {
		at = w->slice * w->slice_len + i;
		prev = at ? at - 1 : w->lane_len - 1;
		if (fixed && (i == first || !(i % WORDS))) {
			input[6]++;
			compress(address, zero, input, 0);
			compress(address, zero, address, 0);
		}
		random = fixed ? address[i % WORDS] : w->mem[lane * w->lane_len + prev][0];
		from = !w->pass && !w->slice ? lane : (uint32_t)(random >> 32) % a->lanes;
		/* the blocks that can be used: see 3.4.1.3 */
		size = w->pass ? w->lane_len - w->slice_len : w->slice * w->slice_len;
		if (from == lane)
			size += i - 1;
		else if (!i)
			size--;
		x = (uint32_t)random;
		x = x * x >> 32;
		x = size - 1 - (size * x >> 32);
		start = w->pass && w->slice != SLICES - 1 ? (w->slice + 1) * w->slice_len : 0;
		compress(w->mem[lane * w->lane_len + at], w->mem[lane * w->lane_len + prev],
			 w->mem[from * w->lane_len + (start + x) % w->lane_len], w->pass > 0);
	}
}

static DWORD WINAPI
run_lane(void *arg)
{
	struct lane	*l = arg;

	fill_part(l->w, l->lane);
	return 0;
}

#define MAX_LANES	64

size_t
argon2_size(const struct argon2 *a)
{
	if (!a->time || !a->lanes || a->lanes > MAX_LANES || a->memory < 8 * a->lanes ||
	    a->memory > 4U << 20)
		return 0;
	return (size_t)(a->memory / (SLICES * a->lanes)) * SLICES * a->lanes * sizeof(block);
}

int
argon2(const struct argon2 *a, void *memory, uint8_t *out, uint32_t out_len)
{
	struct work	w = { .a = a, .mem = memory };
	struct lane	lanes[MAX_LANES];
	HANDLE		threads[MAX_LANES];
	struct blake	b;
	uint8_t		h0[64];
	block		last;
	uint32_t	i, j, head[2];

	if (!argon2_size(a) || out_len < 4)
		return 0;
	w.total = (uint32_t)(argon2_size(a) / sizeof(block));
	w.lane_len = w.total / a->lanes;
	w.slice_len = w.lane_len / SLICES;

	blake_start(&b, 64);
	blake_add32(&b, a->lanes);
	blake_add32(&b, out_len);
	blake_add32(&b, a->memory);
	blake_add32(&b, a->time);
	blake_add32(&b, VERSION);
	blake_add32(&b, a->id ? 2 : 1);
	blake_add32(&b, a->password_len);
	blake_add(&b, a->password, a->password_len);
	blake_add32(&b, a->salt_len);
	blake_add(&b, a->salt, a->salt_len);
	blake_add32(&b, 0);
	blake_add32(&b, 0);
	blake_end(&b, h0);
	for (i = 0; i < a->lanes; i++)
		for (j = 0; j < 2; j++) {
			head[0] = j;
			head[1] = i;
			long_hash((uint8_t *)w.mem[i * w.lane_len + j], sizeof(block), h0, 64, head, 2);
		}

	for (w.pass = 0; w.pass < a->time; w.pass++)
		for (w.slice = 0; w.slice < SLICES; w.slice++) {
			for (i = 0; i < a->lanes; i++) {
				lanes[i] = (struct lane){ &w, i };
				threads[i] = i + 1 < a->lanes ?
					CreateThread(NULL, 0, run_lane, &lanes[i], 0, NULL) : NULL;
				if (!threads[i])	/* the last one, or no more threads */
					fill_part(&w, i);
			}
			for (i = 0; i < a->lanes; i++)
				if (threads[i]) {
					WaitForSingleObject(threads[i], INFINITE);
					CloseHandle(threads[i]);
				}
		}

	memcpy(last, w.mem[w.lane_len - 1], sizeof(last));
	for (i = 1; i < a->lanes; i++)
		for (j = 0; j < WORDS; j++)
			last[j] ^= w.mem[i * w.lane_len + w.lane_len - 1][j];
	long_hash(out, out_len, last, sizeof(last), NULL, 0);
	SecureZeroMemory(last, sizeof(last));
	SecureZeroMemory(h0, sizeof(h0));
	SecureZeroMemory(memory, argon2_size(a));
	return 1;
}
