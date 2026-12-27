#pragma once
#include <string.h>
typedef unsigned char uuid_t[16];
void uuid_generate(uuid_t u);
int  uuid_parse(const char *s, uuid_t u);
void uuid_unparse(const uuid_t u, char *out);
static inline int  uuid_compare(const uuid_t a, const uuid_t b) { return memcmp(a, b, 16); }
static inline int  uuid_is_null(const uuid_t u) { static const uuid_t z; return !memcmp(u, z, 16); }
static inline void uuid_clear(uuid_t u) { memset(u, 0, 16); }
static inline void uuid_copy(uuid_t d, const uuid_t s) { memcpy(d, s, 16); }
