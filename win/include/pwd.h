#pragma once
/* Pas de base d'utilisateurs Unix : seuls les identifiants numeriques passent. */
struct passwd { uid_t pw_uid; };
static inline struct passwd *getpwnam(const char *n) { (void)n; return NULL; }
