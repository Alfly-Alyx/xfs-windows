// SPDX-License-Identifier: GPL-2.0
/*
 * Noms : octets (UTF-8 en general) sur XFS, UTF-16 pour Windows.
 *
 * Un octet que Windows refuse dans un nom ( " * : < > ? | \ et 1 a 31, point ou
 * espace final) ou qui n'est pas de l'UTF-8 valide devient U+F000 + octet, comme
 * le font WSL et Cygwin. Ces caracteres U+F0xx redeviennent des octets.
 */
#include "fsd.h"

static BOOLEAN
forbidden(UCHAR c)
{
	return c < 32 || c == '"' || c == '*' || c == ':' || c == '<' || c == '>' ||
	       c == '?' || c == '|' || c == '\\';
}

/* Un caractere UTF-8 valide : sa longueur, sinon 0. */
static ULONG
decode(const UCHAR *s, ULONG left, ULONG *cp)
{
	ULONG	n, i, c = s[0];

	if (c < 0x80) {
		*cp = c;
		return 1;
	}
	if (c >= 0xc2 && c <= 0xdf)
		n = 2, c &= 0x1f;
	else if ((c & 0xf0) == 0xe0)
		n = 3, c &= 0x0f;
	else if (c >= 0xf0 && c <= 0xf4)
		n = 4, c &= 0x07;
	else
		return 0;
	if (left < n)
		return 0;
	for (i = 1; i < n; i++) {
		if ((s[i] & 0xc0) != 0x80)
			return 0;
		c = c << 6 | (s[i] & 0x3f);
	}
	if ((n == 3 && c < 0x800) || (n == 4 && (c < 0x10000 || c > 0x10ffff)) ||
	    (c >= 0xd800 && c <= 0xdfff))
		return 0;
	*cp = c;
	return n;
}

/* out : len caracteres au plus ; rend le nombre de caracteres. */
ULONG
name_to_utf16(const char *name, ULONG len, WCHAR *out)
{
	const UCHAR	*s = (const UCHAR *)name;
	BOOLEAN		dots = (len == 1 && s[0] == '.') ||
			       (len == 2 && s[0] == '.' && s[1] == '.');
	ULONG		i = 0, n, cp, o = 0;

	while (i < len) {
		n = decode(s + i, len - i, &cp);
		/* un vrai U+F0xx serait pris pour un octet : le proteger aussi */
		if (!n || (cp >= 0xf000 && cp <= 0xf0ff)) {
			out[o++] = 0xf000 + s[i++];
			continue;
		}
		if (n == 1 && (forbidden((UCHAR)cp) ||
			       (i == len - 1 && (cp == '.' || cp == ' ') && !dots)))
			cp += 0xf000;
		if (cp >= 0x10000) {
			cp -= 0x10000;
			out[o++] = (WCHAR)(0xd800 + (cp >> 10));
			out[o++] = (WCHAR)(0xdc00 + (cp & 0x3ff));
		} else {
			out[o++] = (WCHAR)cp;
		}
		i += n;
	}
	return o;
}

/* out : XC_LINK_MAX octets au plus sont ecrits si chars <= XC_LINK_MAX / 3. */
LONG
name_to_utf8(const WCHAR *name, ULONG chars, char *out)
{
	UCHAR	*o = (UCHAR *)out;
	ULONG	i, c;

	for (i = 0; i < chars; i++) {
		c = name[i];
		if (c >= 0xf001 && c <= 0xf0ff && c != 0xf02f) {
			*o++ = (UCHAR)c;
			continue;
		}
		if (c >= 0xd800 && c <= 0xdbff && i + 1 < chars &&
		    name[i + 1] >= 0xdc00 && name[i + 1] <= 0xdfff) {
			c = 0x10000 + ((c - 0xd800) << 10) + (name[++i] - 0xdc00);
			*o++ = (UCHAR)(0xf0 | c >> 18);
			*o++ = (UCHAR)(0x80 | (c >> 12 & 0x3f));
			*o++ = (UCHAR)(0x80 | (c >> 6 & 0x3f));
			*o++ = (UCHAR)(0x80 | (c & 0x3f));
		} else if (c >= 0xd800 && c <= 0xdfff) {
			return -1;
		} else if (c < 0x80) {
			if (!c || c == '/')
				return -1;
			*o++ = (UCHAR)c;
		} else if (c < 0x800) {
			*o++ = (UCHAR)(0xc0 | c >> 6);
			*o++ = (UCHAR)(0x80 | (c & 0x3f));
		} else {
			*o++ = (UCHAR)(0xe0 | c >> 12);
			*o++ = (UCHAR)(0x80 | (c >> 6 & 0x3f));
			*o++ = (UCHAR)(0x80 | (c & 0x3f));
		}
	}
	return (LONG)(o - (UCHAR *)out);
}

/*
 * Recherche sans distinguer les majuscules. XFS ne sait chercher qu'un nom
 * exact : le dossier est lu une fois et ses noms gardes en memoire. Cette copie
 * suit les creations et les suppressions.
 */
struct index_entry {
	uint64_t	ino;
	ULONG		hash;
	ULONG		next;		/* indice + 1, meme case */
	ULONG		name;		/* dans names : longueur, puis octets */
};

struct dirindex {
	struct dirindex		*next;
	uint64_t		ino;
	ULONG			nr, max_nr;
	ULONG			used, max_used;
	ULONG			nr_buckets;
	struct index_entry	*entries;
	UCHAR			*names;
	ULONG			*buckets;
	BOOLEAN			failed;
};

#define MAX_INDEXES	16
#define MAX_INDEX_NAMES	(256U << 20)

static ULONG
hash_name(const WCHAR *name, ULONG chars)
{
	ULONG	h = 2166136261U, i;

	for (i = 0; i < chars; i++)
		h = (h ^ RtlUpcaseUnicodeChar(name[i])) * 16777619U;
	return h;
}

BOOLEAN
same_name(const WCHAR *a, const WCHAR *b, ULONG chars)
{
	ULONG	i;

	for (i = 0; i < chars; i++)
		if (RtlUpcaseUnicodeChar(a[i]) != RtlUpcaseUnicodeChar(b[i]))
			return FALSE;
	return TRUE;
}

static void
free_index(struct dirindex *x)
{
	fsd_free(x->entries);
	fsd_free(x->names);
	fsd_free(x->buckets);
	fsd_free(x);
}

static BOOLEAN
grow(PVOID *p, ULONG *max, ULONG need, ULONG unit)
{
	ULONG	n = *max ? *max : 1024;
	PVOID	q;

	if (need <= *max)
		return TRUE;
	while (n < need)
		n *= 2;
	if (n > MAX_INDEX_NAMES / unit)
		return FALSE;
	q = fsd_alloc((SIZE_T)n * unit);
	if (!q)
		return FALSE;
	RtlCopyMemory(q, *p, (SIZE_T)*max * unit);
	fsd_free(*p);
	*p = q;
	*max = n;
	return TRUE;
}

static int
add_name(void *ctx, const char *name, unsigned int len, uint64_t ino, uint64_t pos)
{
	struct dirindex		*x = ctx;
	struct index_entry	*e;
	WCHAR			wide[NAME_CHARS];
	ULONG			chars;

	UNREFERENCED_PARAMETER(pos);
	if (!grow((PVOID *)&x->entries, &x->max_nr, x->nr + 1, sizeof(*x->entries)) ||
	    !grow((PVOID *)&x->names, &x->max_used, x->used + len + 1, 1)) {
		x->failed = TRUE;
		return 0;
	}
	chars = name_to_utf16(name, len, wide);
	e = &x->entries[x->nr++];
	e->ino = ino;
	e->hash = hash_name(wide, chars);
	e->name = x->used;
	x->names[x->used++] = (UCHAR)len;
	RtlCopyMemory(x->names + x->used, name, len);
	x->used += len;
	return 1;
}

static int
build_index(struct lookup *l, struct dirindex **out)
{
	struct dirindex	*x = fsd_alloc(sizeof(*x));
	uint64_t	pos = 0;
	int		error = 0, eof = 0;
	ULONG		i, b;

	if (!x)
		return -ENOMEM;
	x->ino = l->dir_ino;
	while (!error && !eof && !x->failed)
		error = xc_readdir(l->dir, &pos, &eof, add_name, x);
	for (x->nr_buckets = 16; x->nr_buckets < x->nr; x->nr_buckets *= 2)
		;
	if (!error && !x->failed)
		x->buckets = fsd_alloc((SIZE_T)x->nr_buckets * sizeof(ULONG));
	if (error || !x->buckets) {
		free_index(x);
		return error ? error : -ENOMEM;
	}
	/* a l'envers : la premiere entree du dossier est trouvee d'abord */
	for (i = x->nr; i-- > 0; ) {
		b = x->entries[i].hash & (x->nr_buckets - 1);
		x->entries[i].next = x->buckets[b];
		x->buckets[b] = i + 1;
	}
	*out = x;
	return 0;
}

static int
get_index(struct lookup *l, struct dirindex **out)
{
	struct dirindex	**p, *x;
	ULONG		n = 0;
	int		error;

	for (p = &l->vcb->indexes; (x = *p); p = &x->next, n++) {
		if (x->ino != l->dir_ino)
			continue;
		*p = x->next;			/* le dernier utilise en tete */
		goto front;
	}
	if (n >= MAX_INDEXES) {
		for (p = &l->vcb->indexes; (*p)->next; p = &(*p)->next)
			;
		free_index(*p);
		*p = NULL;
	}
	error = build_index(l, &x);
	if (error)
		return error;
front:
	x->next = l->vcb->indexes;
	l->vcb->indexes = x;
	*out = x;
	return 0;
}

static struct dirindex *
known_index(struct vcb *vcb, uint64_t dir)
{
	struct dirindex	*x;

	for (x = vcb->indexes; x && x->ino != dir; x = x->next)
		;
	return x;
}

/* Dans le doute : le dossier sera relu. */
static void
drop_index(struct vcb *vcb, struct dirindex *bad)
{
	struct dirindex	**p;

	for (p = &vcb->indexes; *p != bad; p = &(*p)->next)
		;
	*p = bad->next;
	free_index(bad);
}

void
index_add(struct vcb *vcb, uint64_t dir, const char *name, ULONG len, uint64_t ino)
{
	struct dirindex		*x = known_index(vcb, dir);
	struct index_entry	*e;
	ULONG			b;

	if (!x)
		return;
	/* trop de noms par case, ou plus de memoire */
	if (x->nr >= x->nr_buckets * 4 || !add_name(x, name, len, ino, 0)) {
		drop_index(vcb, x);
		return;
	}
	e = &x->entries[x->nr - 1];
	b = e->hash & (x->nr_buckets - 1);
	e->next = x->buckets[b];
	x->buckets[b] = x->nr;
}

void
index_remove(struct vcb *vcb, uint64_t dir, const char *name, ULONG len)
{
	struct dirindex		*x = known_index(vcb, dir);
	WCHAR			wide[NAME_CHARS];
	struct index_entry	*e;
	ULONG			*p, hash;

	if (!x)
		return;
	hash = hash_name(wide, name_to_utf16(name, len, wide));
	for (p = &x->buckets[hash & (x->nr_buckets - 1)]; *p; p = &e->next) {
		e = &x->entries[*p - 1];
		if (e->hash == hash && x->names[e->name] == len &&
		    RtlCompareMemory(x->names + e->name + 1, name, len) == len) {
			*p = e->next;
			return;
		}
	}
	drop_index(vcb, x);
}

void
free_indexes(struct vcb *vcb)
{
	struct dirindex	*x;

	while ((x = vcb->indexes)) {
		vcb->indexes = x->next;
		free_index(x);
	}
}

int
lookup_name(struct lookup *l)
{
	char			utf8[NAME_CHARS * 3];
	struct index_entry	*e;
	struct dirindex		*x;
	ULONG			i, hash;
	LONG			len;
	int			error;

	if (!l->chars || l->chars > NAME_CHARS)
		return -ENOENT;
	len = name_to_utf8(l->name, l->chars, utf8);
	if (len < 0)
		return -ENOENT;
	if (len <= XC_NAME_MAX) {
		error = xc_lookup(l->dir, utf8, len, &l->ino);
		if (!error) {
			RtlCopyMemory(l->found, l->name, l->chars * sizeof(WCHAR));
			l->found_chars = l->chars;
			return 0;
		}
		if (xc_error(error) != XC_NOT_FOUND)
			return error;
	}
	if (l->exact)
		return -ENOENT;

	error = get_index(l, &x);
	if (error)
		return error;
	hash = hash_name(l->name, l->chars);
	for (i = x->buckets[hash & (x->nr_buckets - 1)]; i; i = e->next) {
		e = &x->entries[i - 1];
		if (e->hash != hash)
			continue;
		l->found_chars = name_to_utf16((char *)x->names + e->name + 1,
					       x->names[e->name], l->found);
		if (l->found_chars == l->chars &&
		    same_name(l->found, l->name, l->chars)) {
			l->ino = e->ino;
			return 0;
		}
	}
	return -ENOENT;
}
