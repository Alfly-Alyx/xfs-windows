// SPDX-License-Identifier: GPL-2.0
/* The header of a LUKS1 or LUKS2 volume. The disk is not trusted: everything is checked. */
#include <stdio.h>
#include <string.h>
#include "luks.h"
#include "hash.h"

#define HEADER1		592		/* LUKS1: all of it */
#define BINARY2		4096		/* LUKS2: before the JSON text */
#define MAX_HEADER2	(4U << 20)
#define MAX_AREA	(1U << 20)	/* pieces of a key */

static uint64_t
big(const uint8_t *p, int n)
{
	uint64_t	v = 0;

	while (n--)
		v = v << 8 | *p++;
	return v;
}

static enum luks_result
unsupported(struct luks_volume *v, const char *what, const char *name)
{
	snprintf(v->why, sizeof(v->why), "%s%s%s", what, *what && *name ? " " : "", name);
	return LUKS_UNSUPPORTED;
}

/* "aes-xts-plain64", "aes-cbc-essiv:sha256"... */
static int
read_mode(struct luks_mode *m, const char *text, uint32_t key_size)
{
	memset(m, 0, sizeof(*m));
	m->key_size = key_size;
	if (!strncmp(text, "aes-xts-", 8))
		m->mode = LUKS_XTS;
	else if (!strncmp(text, "aes-cbc-", 8))
		m->mode = LUKS_CBC;
	else
		return 0;
	text += 8;
	if (!strcmp(text, "plain"))
		m->narrow = 1;
	else if (m->mode == LUKS_CBC && !strcmp(text, "essiv:sha256"))
		m->essiv = 1;
	else if (strcmp(text, "plain64"))
		return 0;
	if (m->mode == LUKS_XTS)
		key_size /= 2;
	return (m->mode != LUKS_XTS || !(m->key_size & 1)) &&
	       (key_size == 16 || key_size == 24 || key_size == 32);
}

static int
copy_text(char *to, size_t max, const char *from, size_t len)
{
	if (len >= max)
		return 0;
	memcpy(to, from, len);
	to[len] = 0;
	return 1;
}

/* --- LUKS1 --- */

static enum luks_result
open1(struct luks_volume *v, uint64_t size)
{
	uint8_t			h[HEADER1], *s;
	char			name[33], mode[33], both[72];
	struct luks_slot	*slot;
	uint32_t		i, key;

	if (v->read(v->ctx, h, 512, 0) || v->read(v->ctx, h + 512, HEADER1 - 512, 512))
		return LUKS_READ_ERROR;
	name[32] = mode[32] = 0;
	memcpy(name, h + 8, 32);
	memcpy(mode, h + 40, 32);
	snprintf(both, sizeof(both), "%s-%s", name, mode);
	key = (uint32_t)big(h + 108, 4);
	if (!read_mode(&v->data, both, key))
		return unsupported(v, "", both);
	if (h[72 + 31] || !copy_text(v->digest_hash, sizeof(v->digest_hash), (char *)h + 72,
				     strlen((char *)h + 72)) || !hash_size(v->digest_hash))
		return unsupported(v, "", h[72 + 31] ? "?" : (char *)h + 72);
	memcpy(v->uuid, h + 168, LUKS_UUID);
	v->sector = 512;
	v->offset = big(h + 104, 4) * 512;
	if (!v->offset)
		return unsupported(v, "detached header", "");
	if (v->offset < HEADER1 || v->offset >= size)
		return LUKS_DAMAGED;
	v->length = (size - v->offset) & ~511ULL;
	v->digest_len = 20;
	memcpy(v->digest, h + 112, 20);
	v->digest_salt_len = 32;
	memcpy(v->digest_salt, h + 132, 32);
	v->digest_iterations = (uint32_t)big(h + 164, 4);
	for (i = 0; i < 8; i++) {
		s = h + 208 + 48 * i;
		if (big(s, 4) != 0x00ac71f3)
			continue;
		slot = &v->slots[v->nr++];
		slot->area = v->data;
		slot->iterations = (uint32_t)big(s + 4, 4);
		slot->salt_len = 32;
		memcpy(slot->salt, s + 8, 32);
		slot->offset = big(s + 40, 4) * 512;
		slot->stripes = (uint32_t)big(s + 44, 4);
		strcpy(slot->hash, v->digest_hash);
		strcpy(slot->kdf_hash, v->digest_hash);
		if (!slot->stripes || slot->stripes > MAX_AREA / key || !slot->iterations ||
		    slot->offset + slot->stripes * key > v->offset)
			return LUKS_DAMAGED;
	}
	return v->nr && v->digest_iterations ? LUKS_OK : LUKS_DAMAGED;
}

/* --- JSON of LUKS2: values are found in the text, nothing is copied --- */

struct json {
	const char	*p, *end;	/* one value, without spaces around it */
};

static const char *
spaces(const char *p, const char *end)
{
	while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
		p++;
	return p;
}

static const char *
skip_string(const char *p, const char *end)
{
	for (p++; p < end && *p != '"'; p++)
		if (*p == '\\')
			p++;
	return p < end ? p + 1 : NULL;
}

/* The end of the value at p; NULL: bad text */
static const char *
skip_value(const char *p, const char *end, int depth)
{
	char	close;

	p = spaces(p, end);
	if (p >= end || depth > 16)
		return NULL;
	if (*p == '"')
		return skip_string(p, end);
	if (*p != '{' && *p != '[') {
		while (p < end && strchr("+-.0123456789abcdefghijklmnopqrstuvwxyzE", *p) && *p)
			p++;
		return p;
	}
	close = *p == '{' ? '}' : ']';
	p = spaces(p + 1, end);
	if (p < end && *p == close)
		return p + 1;
	for (;;) {
		if (close == '}') {
			p = spaces(p, end);
			if (p >= end || *p != '"' || !(p = skip_string(p, end)))
				return NULL;
			p = spaces(p, end);
			if (p >= end || *p++ != ':')
				return NULL;
		}
		p = skip_value(p, end, depth + 1);
		if (!p)
			return NULL;
		p = spaces(p, end);
		if (p >= end)
			return NULL;
		if (*p == close)
			return p + 1;
		if (*p++ != ',')
			return NULL;
	}
}

/*
 * The members of an object or of an array, one after the other. at: 0 for the first one. The
 * whole text went through skip_value(): it is well formed.
 */
static int
next_member(struct json o, const char **at, struct json *name, struct json *value)
{
	const char	*p = *at ? *at : o.p;

	if (p >= o.end || (!*at && *p != '{' && *p != '['))
		return 0;
	p = spaces(p + 1, o.end);		/* after the bracket, or the comma */
	if (p >= o.end || *p == '}' || *p == ']')
		return 0;
	if (*o.p == '{') {
		name->p = p + 1;
		p = skip_string(p, o.end);
		name->end = p - 1;
		p = spaces(p, o.end) + 1;
	}
	value->p = spaces(p, o.end);
	value->end = skip_value(p, o.end, 0);
	*at = spaces(value->end, o.end);
	return *value->p != ']' && *value->p != '}';
}

static int
is(struct json s, const char *text)
{
	size_t	len = strlen(text);

	if (s.end > s.p && *s.p == '"')
		s.p++, s.end--;
	return (size_t)(s.end - s.p) == len && !memcmp(s.p, text, len);
}

/* An empty value if there is none */
static struct json
member(struct json o, const char *name)
{
	struct json	n, v, none = { "", "" };
	const char	*at = NULL;

	none.end = none.p;
	while (next_member(o, &at, &n, &v))
		if (*o.p == '{' && is(n, name))
			return v;
	return none;
}

static int
empty(struct json o)
{
	struct json	n, v;
	const char	*at = NULL;

	return !next_member(o, &at, &n, &v);
}

/* LUKS2 writes the 64-bit numbers as texts */
static int
number(struct json o, uint64_t *out)
{
	uint64_t	v = 0;

	if (o.end > o.p && *o.p == '"')
		o.p++, o.end--;
	if (o.p >= o.end || o.end - o.p > 19)
		return 0;
	for (; o.p < o.end; o.p++) {
		if (*o.p < '0' || *o.p > '9')
			return 0;
		v = v * 10 + (*o.p - '0');
	}
	*out = v;
	return 1;
}

static int
number32(struct json o, uint32_t *out)
{
	uint64_t	v;

	if (!number(o, &v) || v > INT32_MAX)
		return 0;
	*out = (uint32_t)v;
	return 1;
}

static int
text(struct json o, char *out, size_t max)
{
	return o.end - o.p >= 2 && *o.p == '"' &&
	       copy_text(out, max, o.p + 1, o.end - o.p - 2);
}

static int
base64(struct json o, uint8_t *out, uint32_t max, uint32_t *len)
{
	static const char	digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	uint32_t		bits = 0, have = 0;
	const char		*d;

	*len = 0;
	if (o.end - o.p < 2 || *o.p != '"')
		return 0;
	for (o.p++, o.end--; o.p < o.end && *o.p != '='; o.p++) {
		if (*o.p == '\\')		/* "\/" */
			continue;
		d = *o.p ? strchr(digits, *o.p) : NULL;
		if (!d)
			return 0;
		bits = bits << 6 | (uint32_t)(d - digits);
		have += 6;
		if (have >= 8) {
			have -= 8;
			if (*len == max)
				return 0;
			out[(*len)++] = (uint8_t)(bits >> have);
		}
	}
	return *len > 0;
}

/* Is this number in the list? ["0", "1"] */
static int
lists(struct json o, struct json name)
{
	struct json	n, v;
	const char	*at = NULL;

	while (next_member(o, &at, &n, &v))
		if (v.end - v.p - 2 == name.end - name.p && !memcmp(v.p + 1, name.p, name.end - name.p))
			return 1;
	return 0;
}

static enum luks_result
read_slot(struct luks_volume *v, struct json o, struct luks_slot *slot)
{
	struct json	area = member(o, "area"), kdf = member(o, "kdf"), af = member(o, "af");
	char		mode[64], hash[32];
	uint32_t	key;
	uint64_t	size;

	if (!is(member(o, "type"), "luks2"))
		return unsupported(v, "keyslot", "");
	if (!text(member(area, "encryption"), mode, sizeof(mode)) ||
	    !number32(member(area, "key_size"), &key) || !number(member(area, "offset"), &slot->offset) ||
	    !number(member(area, "size"), &size) || !number32(member(af, "stripes"), &slot->stripes) ||
	    !text(member(af, "hash"), hash, sizeof(hash)) ||
	    !base64(member(kdf, "salt"), slot->salt, sizeof(slot->salt), &slot->salt_len))
		return LUKS_DAMAGED;
	if (!is(member(area, "type"), "raw") || !read_mode(&slot->area, mode, key))
		return unsupported(v, "", mode);
	if (!hash_size(hash) || !copy_text(slot->hash, sizeof(slot->hash), hash, strlen(hash)))
		return unsupported(v, "", hash);
	if (is(member(kdf, "type"), "pbkdf2")) {
		if (!text(member(kdf, "hash"), hash, sizeof(hash)) ||
		    !number32(member(kdf, "iterations"), &slot->iterations))
			return LUKS_DAMAGED;
		if (!hash_size(hash) || !copy_text(slot->kdf_hash, sizeof(slot->kdf_hash), hash, strlen(hash)))
			return unsupported(v, "", hash);
	} else if (is(member(kdf, "type"), "argon2i") || is(member(kdf, "type"), "argon2id")) {
		slot->kdf = is(member(kdf, "type"), "argon2id") ? 2 : 1;
		if (!number32(member(kdf, "time"), &slot->iterations) ||
		    !number32(member(kdf, "memory"), &slot->memory) ||
		    !number32(member(kdf, "cpus"), &slot->lanes))
			return LUKS_DAMAGED;
	} else {
		return unsupported(v, "keyslot", "");
	}
	if (!slot->iterations || !slot->stripes || slot->stripes > MAX_AREA / v->data.key_size ||
	    (uint64_t)slot->stripes * v->data.key_size > size || slot->offset < 2 * BINARY2)
		return LUKS_DAMAGED;
	return LUKS_OK;
}

static enum luks_result
read_json(struct luks_volume *v, struct json root, uint64_t size)
{
	struct json		n, o, segment = { 0 }, name = { 0 }, digest = { 0 }, list;
	const char		*at = NULL;
	char			mode[64];
	enum luks_result	result = LUKS_OK, last = LUKS_DAMAGED;
	uint64_t		priority;
	uint32_t		key;

	/* for example a change of key that was not finished */
	list = member(member(member(root, "config"), "requirements"), "mandatory");
	if (!empty(list)) {
		next_member(list, &at, &n, &o);
		return unsupported(v, "", text(o, mode, sizeof(mode)) ? mode : "requirement");
	}
	for (at = NULL; next_member(member(root, "segments"), &at, &n, &o); ) {
		if (segment.p)
			return unsupported(v, "segments", "");
		segment = o;
		name = n;
	}
	if (!segment.p)
		return LUKS_DAMAGED;
	if (!is(member(segment, "type"), "crypt"))
		return unsupported(v, "segment", text(member(segment, "type"), mode, sizeof(mode)) ? mode : "");
	if (!empty(member(segment, "integrity")))
		return unsupported(v, "integrity", "");
	if (!text(member(segment, "encryption"), mode, sizeof(mode)) ||
	    !number(member(segment, "offset"), &v->offset) ||
	    !number(member(segment, "iv_tweak"), &v->first) ||
	    !number32(member(segment, "sector_size"), &key))
		return LUKS_DAMAGED;
	v->sector = key;
	if (!v->offset)
		return unsupported(v, "detached header", "");
	if ((v->sector != 512 && v->sector != 1024 && v->sector != 2048 && v->sector != 4096) ||
	    v->offset < 2 * BINARY2 || (v->offset & 511) || v->offset >= size)
		return LUKS_DAMAGED;
	v->length = size - v->offset;
	if (!is(member(segment, "size"), "dynamic") &&
	    (!number(member(segment, "size"), &v->length) || v->length > size - v->offset))
		return LUKS_DAMAGED;
	v->length &= ~(uint64_t)(v->sector - 1);

	for (at = NULL; next_member(member(root, "digests"), &at, &n, &o); )
		if (lists(member(o, "segments"), name))
			digest = o;
	if (!digest.p || !is(member(digest, "type"), "pbkdf2") ||
	    !text(member(digest, "hash"), v->digest_hash, sizeof(v->digest_hash)) ||
	    !hash_size(v->digest_hash) ||
	    !number32(member(digest, "iterations"), &v->digest_iterations) || !v->digest_iterations ||
	    !base64(member(digest, "salt"), v->digest_salt, sizeof(v->digest_salt), &v->digest_salt_len) ||
	    !base64(member(digest, "digest"), v->digest, sizeof(v->digest), &v->digest_len) ||
	    v->digest_len < 16)
		return LUKS_DAMAGED;

	/* the size of the key of the data is written in its slots */
	for (at = NULL; next_member(member(root, "keyslots"), &at, &n, &o); ) {
		if (!lists(member(digest, "keyslots"), n))
			continue;
		if (number(member(o, "priority"), &priority) && !priority)
			continue;		/* "only if it is asked by its number" */
		if (!number32(member(o, "key_size"), &key))
			return LUKS_DAMAGED;
		if (!read_mode(&v->data, mode, key))
			return unsupported(v, "", mode);
		if (v->nr == LUKS_MAX_SLOTS)
			break;
		memset(&v->slots[v->nr], 0, sizeof(v->slots[0]));
		result = read_slot(v, o, &v->slots[v->nr]);
		if (result == LUKS_OK)
			v->nr++;
		else
			last = result;		/* another slot can be good */
	}
	return v->nr ? LUKS_OK : last;
}

/* One of the two copies of the header; NULL if it is damaged */
static uint8_t *
read_copy(struct luks_volume *v, uint64_t at, uint64_t size)
{
	uint8_t		first[BINARY2], sum[64], stored[64], *h;
	uint64_t	len, off;
	int		good;

	if (v->read(v->ctx, first, BINARY2, at) ||
	    memcmp(first, at ? "SKUL\xba\xbe" : "LUKS\xba\xbe", 6) || big(first + 6, 2) != 2)
		return NULL;
	len = big(first + 8, 8);
	if (len < 4 * BINARY2 || len > MAX_HEADER2 || (len & (BINARY2 - 1)) || at + len > size ||
	    big(first + 256, 8) != at || strcmp((char *)first + 72, "sha256"))
		return NULL;
	h = HeapAlloc(GetProcessHeap(), 0, len + 1);
	if (!h)
		return NULL;
	good = 1;
	for (off = 0; good && off < len; off += 65536)
		good = !v->read(v->ctx, h + off, (uint32_t)min(len - off, 65536), at + off);
	memcpy(stored, h + 448, 64);
	memset(h + 448, 0, 64);
	if (!good || !hash_data("sha256", h, len, NULL, 0, sum) || memcmp(sum, stored, 32)) {
		HeapFree(GetProcessHeap(), 0, h);
		return NULL;
	}
	h[len] = 0;
	return h;
}

static enum luks_result
open2(struct luks_volume *v, uint64_t size)
{
	uint8_t			*h = read_copy(v, 0, size), *other = NULL;
	struct json		root;
	enum luks_result	result;
	uint64_t		at;

	/* the second copy: right after the first one, whose size is not known if it is damaged */
	if (h)
		other = read_copy(v, big(h + 8, 8), size);
	else
		for (at = 16384; !other && at <= MAX_HEADER2; at *= 2)
			other = read_copy(v, at, size);
	if (!h || (other && big(other + 16, 8) > big(h + 16, 8))) {
		if (h)
			HeapFree(GetProcessHeap(), 0, h);
		h = other;
		other = NULL;
	}
	if (other)
		HeapFree(GetProcessHeap(), 0, other);
	if (!h)
		return LUKS_DAMAGED;
	memcpy(v->uuid, h + 168, LUKS_UUID);
	root.p = spaces((char *)h + BINARY2, (char *)h + big(h + 8, 8));
	root.end = skip_value(root.p, (char *)h + big(h + 8, 8), 0);
	result = root.end && *root.p == '{' ? read_json(v, root, size) : LUKS_DAMAGED;
	HeapFree(GetProcessHeap(), 0, h);
	return result;
}

enum luks_result
luks_open(struct luks_volume *v, luks_read read, void *ctx, uint64_t size)
{
	uint8_t	h[4096];

	memset(v, 0, sizeof(*v));
	v->read = read;
	v->ctx = ctx;
	if (size < sizeof(h))
		return LUKS_NONE;
	if (read(ctx, h, sizeof(h), 0))
		return LUKS_READ_ERROR;
	if (memcmp(h, "LUKS\xba\xbe", 6))
		return LUKS_NONE;
	v->version = (int)big(h + 6, 2);
	if (v->version == 1)
		return open1(v, size);
	if (v->version == 2)
		return open2(v, size);
	snprintf(v->why, sizeof(v->why), "LUKS%d", v->version);
	return LUKS_UNSUPPORTED;
}
