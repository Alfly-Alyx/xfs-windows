/* SPDX-License-Identifier: GPL-2.0 */
/* Internal to the core: a volume, and the return after a fatal error. */
#ifndef XFSWIN_CORE_VOL_H
#define XFSWIN_CORE_VOL_H

#include "journal.h"

struct xc_vol {
	struct xfs_mount	mp;
	struct libxfs_init	xi;
	struct journal		journal;
	bool			writable;
	bool			direct;	/* see replay_in_memory() */
	bool			dead;	/* after xc_panic() */
};

/* A single type: the core never handles the structure of the caller. */
#define XI(ip)		((struct xfs_inode *)(ip))

int xc_setjmp(void *buf) __attribute__((returns_twice));
extern char xc_panic_buf[];
int xc_kill_vol(struct xc_vol *vol);

#define NOINLINE	__attribute__((noinline))
#define VOL(xip)	container_of(XI(xip)->i_mount, struct xc_vol, mp)

/* Reports a damaged volume, and returns the error. */
int xc_checked(struct xc_vol *vol, int error);

#define GUARD(vol, call) \
	((vol)->dead ? -EIO : \
	 xc_setjmp(xc_panic_buf) ? xc_kill_vol(vol) : \
	 (libxfs_owner = (vol), xc_checked(vol, call)))

#define HAS_MEMORY(need)	(!xc_can_begin || xc_can_begin(need))

/* Public functions that only read: refused before they begin if memory is missing. */
#define READ(vol, call) \
	((vol)->dead ? -EIO : !HAS_MEMORY(XC_TO_READ) ? -ENOMEM : GUARD(vol, call))

/* change.c: exact counters in the superblock, before a clean end */
int xc_log_counters(struct xc_vol *vol);

/* Public functions that change the volume. */
#define CHANGE(vol, call)	CHANGE_FOR(XC_TO_CHANGE, vol, call)
#define CHANGE_FOR(need, vol, call) \
	(!(vol)->journal.on ? ((vol)->dead ? -EIO : -EROFS) : \
	 (vol)->journal.refused ? -EIO : \
	 !HAS_MEMORY(need) ? -ENOMEM : GUARD(vol, call))

/* End of an operation (change.c). dirty: an error condemns the volume. */
int xc_op_done(struct xc_vol *vol, bool dirty, int error);
int xc_op_cancel(struct xc_vol *vol, struct xfs_trans *tp, int error);
/* Can journal the batch, if it is large. */
int xc_op_finish(struct xc_vol *vol);

#endif
