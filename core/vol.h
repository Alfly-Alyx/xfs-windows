/* SPDX-License-Identifier: GPL-2.0 */
/* Interne au coeur : un volume, et le retour apres une erreur fatale. */
#ifndef OPENXFS_CORE_VOL_H
#define OPENXFS_CORE_VOL_H

#include "journal.h"

struct xc_vol {
	struct xfs_mount	mp;
	struct libxfs_init	xi;
	struct journal		journal;
	bool			writable;
	bool			direct;	/* voir replay_in_memory() */
	bool			dead;	/* apres xc_panic() */
};

/* Un seul type : le coeur ne manipule jamais la structure de l'appelant. */
#define XI(ip)		((struct xfs_inode *)(ip))

int xc_setjmp(void *buf) __attribute__((returns_twice));
extern char xc_panic_buf[];
int xc_kill_vol(struct xc_vol *vol);

#define NOINLINE	__attribute__((noinline))
#define VOL(xip)	container_of(XI(xip)->i_mount, struct xc_vol, mp)

#define GUARD(vol, call) \
	((vol)->dead ? -EIO : \
	 xc_setjmp(xc_panic_buf) ? xc_kill_vol(vol) : (call))

/* change.c : compteurs exacts dans le superbloc, avant une fin propre */
int xc_log_counters(struct xc_vol *vol);

/* Fonctions publiques qui modifient le volume. */
#define CHANGE(vol, call) \
	(!(vol)->journal.on ? ((vol)->dead ? -EIO : -EROFS) : GUARD(vol, call))

/* Fin d'une operation (change.c). dirty : une erreur condamne le volume. */
int xc_op_done(struct xc_vol *vol, bool dirty, int error);
int xc_op_cancel(struct xc_vol *vol, struct xfs_trans *tp, int error);
/* Peut journaliser le lot, s'il est gros. */
int xc_op_finish(struct xc_vol *vol);

#endif
