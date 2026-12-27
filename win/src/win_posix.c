// SPDX-License-Identifier: GPL-2.0
/* Fonctions POSIX utilisees par xfsprogs, hors acces aux fichiers. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern char *progname;

void win_random(void *buf, size_t len)
{
	if (BCryptGenRandom(NULL, buf, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) {
		fprintf(stderr, "%s: generateur aleatoire indisponible\n", progname);
		exit(1);
	}
}

void uuid_generate(unsigned char u[16])
{
	win_random(u, 16);
	u[6] = (u[6] & 0x0f) | 0x40;
	u[8] = (u[8] & 0x3f) | 0x80;
}

void uuid_unparse(const unsigned char u[16], char *out)
{
	int i;

	for (i = 0; i < 16; i++) {
		if (i == 4 || i == 6 || i == 8 || i == 10)
			*out++ = '-';
		sprintf(out, "%02x", u[i]);
		out += 2;
	}
}

int uuid_parse(const char *s, unsigned char u[16])
{
	int i;

	if (strlen(s) != 36)
		return -1;
	for (i = 0; i < 16; i++) {
		unsigned v;

		if (i == 4 || i == 6 || i == 8 || i == 10)
			if (*s++ != '-')
				return -1;
		if (strspn(s, "0123456789abcdefABCDEF") < 2 || sscanf(s, "%2x", &v) != 1)
			return -1;
		u[i] = (unsigned char)v;
		s += 2;
	}
	return 0;
}

int getsubopt(char **optionp, char *const *tokens, char **valuep)
{
	char	*opt = *optionp, *end, *val;
	size_t	len;
	int	i;

	*valuep = NULL;
	if (!*opt)
		return -1;
	end = strchr(opt, ',');
	if (end)
		*end++ = '\0';
	else
		end = opt + strlen(opt);
	val = strchr(opt, '=');
	len = val ? (size_t)(val - opt) : strlen(opt);
	*optionp = end;
	for (i = 0; tokens[i]; i++) {
		if (strlen(tokens[i]) == len && !strncmp(opt, tokens[i], len)) {
			*valuep = val ? val + 1 : NULL;
			return i;
		}
	}
	*valuep = opt;		/* comme glibc : l'option inconnue entiere */
	return -1;
}
