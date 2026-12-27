#pragma once
typedef unsigned long long rlim_t;
struct rlimit { rlim_t rlim_cur, rlim_max; };
#define RLIMIT_FSIZE	1
#define RLIMIT_AS	9
#define RLIM_INFINITY	(~0ULL)
/* Windows n'impose pas de limite equivalente */
static inline int getrlimit(int r, struct rlimit *l) { (void)r; l->rlim_cur = l->rlim_max = RLIM_INFINITY; return 0; }
static inline int setrlimit(int r, const struct rlimit *l) { (void)r; (void)l; return 0; }
