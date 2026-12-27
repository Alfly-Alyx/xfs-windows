/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Inclus de force, apres win_compat.h, dans tout le code de libxfs et de
 * Linux lie au coeur du driver. Une seule fonction s'y execute a la fois :
 * les verrous ne servent plus. exit() doit rendre la main a l'appelant.
 */
#ifndef OPENXFS_CORE_COMPAT_H
#define OPENXFS_CORE_COMPAT_H

#include <pthread.h>
#include <stdlib.h>

void	xc_panic(void) __attribute__((noreturn));

#define exit(c)				xc_panic()
#define abort()				xc_panic()
#define getenv(n)			((char *)NULL)

static inline int xc_nop(const void *lock) { (void)lock; return 0; }
#define pthread_mutex_init(m, a)	xc_nop(m)
#define pthread_mutex_destroy(m)	xc_nop(m)
#define pthread_mutex_lock(m)		xc_nop(m)
#define pthread_mutex_trylock(m)	xc_nop(m)
#define pthread_mutex_unlock(m)		xc_nop(m)
#undef pthread_self
#undef pthread_equal
#define pthread_self()			((pthread_t)1)
#define pthread_equal(a, b)		((a) == (b))

#endif
