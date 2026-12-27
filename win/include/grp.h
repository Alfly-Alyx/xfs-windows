#pragma once
struct group { gid_t gr_gid; };
static inline struct group *getgrnam(const char *n) { (void)n; return NULL; }
