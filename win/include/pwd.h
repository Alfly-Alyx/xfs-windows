#pragma once
/* No Unix user database: only numeric identifiers are accepted. */
struct passwd { uid_t pw_uid; };
static inline struct passwd *getpwnam(const char *n) { (void)n; return NULL; }
