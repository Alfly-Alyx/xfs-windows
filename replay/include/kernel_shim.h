/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Environnement minimal pour compiler le code de rejeu du journal de Linux 6.6
 * (third_party/linux) avec libxfs en espace utilisateur.
 */
#ifndef __KERNEL_SHIM_H__
#define __KERNEL_SHIM_H__

#define OPENXFS_USERSPACE	1

#include "libxfs.h"

#undef ASSERT
#define ASSERT(expr) \
	((expr) ? (void)0 : replay_assert_failed(#expr, __FILE__, __LINE__))
void replay_assert_failed(const char *expr, const char *file, int line)
	__attribute__((noreturn));

#ifndef STATIC
#define STATIC			static
#endif
#ifndef EFSCORRUPTED
#error "EFSCORRUPTED attendu"
#endif

/* Messages : comme libxfs, sur stderr. */
#define xfs_notice(mp, fmt, ...)	cmn_err(CE_NOTE, _(fmt), ##__VA_ARGS__)
#define xfs_warn(mp, fmt, ...)		cmn_err(CE_WARN, _(fmt), ##__VA_ARGS__)
#define xfs_err(mp, fmt, ...)		cmn_err(CE_ALERT, _(fmt), ##__VA_ARGS__)
#define xfs_alert(mp, fmt, ...)		cmn_err(CE_ALERT, _(fmt), ##__VA_ARGS__)
#define xfs_debug(mp, fmt, ...)		((void)0)
#define xfs_hex_dump(p, len)		((void)0)

#define XFS_ERRLEVEL_LOW		1
#define XFS_CORRUPTION_ERROR(e, lvl, mp, buf, len) \
	cmn_err(CE_ALERT, "%s:%d: metadonnees corrompues (%s)\n", \
		__FILE__, __LINE__, (e))
#define XFS_ERROR_REPORT(e, lvl, mp) \
	XFS_CORRUPTION_ERROR(e, lvl, mp, NULL, 0)
#define XFS_IS_CORRUPT(mp, expr) \
	(unlikely(expr) ? (cmn_err(CE_ALERT, "%s:%d: corruption: %s\n", \
		__FILE__, __LINE__, #expr), true) : false)

/* Memoire et utilitaires du noyau */
#define __GFP_RETRY_MAYFAIL	0
#define kmalloc_array(n, size, gfp)	malloc((size_t)(n) * (size))
#define kvrealloc(p, oldsize, newsize, gfp)	realloc((p), (newsize))
#define kvzalloc(size, gfp)	calloc(1, (size))
#define kvfree(p)		free(p)
#define round_down(x, y)	((x) & ~__round_mask(x, y))
#define DIV_ROUND_UP(n, d)	(((n) + (d) - 1) / (d))
#define min_t(type, a, b)	((type)(a) < (type)(b) ? (type)(a) : (type)(b))
#define roundup_pow_of_two(n)	(1ULL << libxfs_highbit64(2 * (uint64_t)(n) - 1))
#define WARN_ON(cond)		replay_warn_on(!!(cond), #cond)
static inline bool replay_warn_on(bool cond, const char *expr)
{
	if (cond)
		cmn_err(CE_WARN, "condition inattendue : %s\n", expr);
	return cond;
}
#ifndef PTR_FMT
#define PTR_FMT			"%p"
#endif
#define cond_resched()		((void)0)
#define smp_rmb()		((void)0)
#define wake_up(q)		((void)0)
#define be32_add_cpu(p, v)	(*(p) = cpu_to_be32(be32_to_cpu(*(p)) + (v)))

static inline int64_t div_s64_rem(int64_t dividend, int32_t divisor, int32_t *rem)
{
	*rem = dividend % divisor;
	return dividend / divisor;
}

#define list_first_entry_or_null(head, type, member) \
	(list_empty(head) ? NULL : list_first_entry(head, type, member))

static inline void list_splice_tail(struct list_head *list, struct list_head *head)
{
	if (list_empty(list))
		return;
	list->next->prev = head->prev;
	head->prev->next = list->next;
	list->prev->next = head;
	head->prev = list->prev;
}

#define INIT_HLIST_HEAD(h)	((h)->first = NULL)

/* uuid_t est un tableau en espace utilisateur, une structure dans le noyau. */
#undef uuid_copy
#undef uuid_is_null
#define uuid_copy(dst, src)	((void)memcpy((dst), (src), sizeof(uuid_t)))
#define uuid_equal(a, b)	(!memcmp((a), (b), sizeof(uuid_t)))
#define uuid_is_null(a)		replay_uuid_is_null((const unsigned char *)(a))
static inline bool replay_uuid_is_null(const unsigned char *u)
{
	int	i;

	for (i = 0; i < 16; i++)
		if (u[i])
			return false;
	return true;
}

/* hlist_for_each_entry prend trois arguments dans le noyau. */
#undef hlist_for_each_entry
#define hlist_entry_safe(ptr, type, member) \
	({ struct hlist_node *__p = (ptr); \
	   __p ? hlist_entry(__p, type, member) : NULL; })
#define hlist_for_each_entry(pos, head, member) \
	for (pos = hlist_entry_safe((head)->first, typeof(*(pos)), member); \
	     pos; \
	     pos = hlist_entry_safe((pos)->member.next, typeof(*(pos)), member))
#define hlist_for_each_entry_safe(pos, n, head, member) \
	for (pos = hlist_entry_safe((head)->first, typeof(*pos), member); \
	     pos && ({ n = pos->member.next; 1; }); \
	     pos = hlist_entry_safe(n, typeof(*pos), member))
#define hlist_del_init(n) \
	do { if (!(n)->pprev) break; hlist_del(n); (n)->next = NULL; (n)->pprev = NULL; } while (0)

struct blk_plug { int unused; };
#define blk_start_plug(p)	((void)(p))
#define blk_finish_plug(p)	((void)(p))

/* Acces au journal */
enum req_op { REQ_OP_READ, REQ_OP_WRITE };
int replay_rw_log(struct xfs_buftarg *targ, xfs_daddr_t daddr,
		unsigned int count, char *data, enum req_op op);
#define xfs_rw_bdev(bdev, daddr, count, data, op) \
	replay_rw_log(log->l_targ, (daddr), (count), (data), (op))

/* Drapeau pose par l'outil : analyser le journal sans rien ecrire. */
extern bool replay_readonly;
#define xfs_readonly_buftarg(targ)	(replay_readonly)

/* Tampons : le cache de libxfs, sans lecture anticipee. */
#define XBF_READ		0
#define XBF_TRYLOCK		0
#define XBF_UNMAPPED		0
#define _XBF_LOGRECOVERY	0
#define xfs_buf_readahead(targ, blk, len, ops)	((void)0)
/*
 * Le noyau marque ce tampon perime tout en l'ecrivant ; libxfs refuse d'ecrire
 * un tampon perime. Le cache est vide apres le rejeu : rien a marquer.
 */
#define xfs_buf_stale(bp)	((void)0)
#define xfs_buf_ioerror(bp, err)	((bp)->b_error = (err))

/* xfs_bui_log_item.h : un seul extent par BUI. */
#define XFS_BUI_MAX_FAST_EXTENTS	1

#define XFS_STATS_INC(mp, count)	((void)0)
#define XFS_IRECOVERY			0

extern struct kmem_cache *xfs_inode_cache;
struct xfs_inode *replay_inode_alloc(struct xfs_mount *mp, xfs_ino_t ino);
void replay_inode_free(struct xfs_inode *ip);
#define xfs_inode_alloc(mp, ino)	replay_inode_alloc(mp, ino)
#define xfs_inode_free(ip)		replay_inode_free(ip)

struct xfs_buf_log_item;
void xfs_buf_item_init(struct xfs_buf *bp, struct xfs_mount *mp);
bool xfs_buf_log_check_iovec(struct xfs_log_iovec *iovec);
int xfs_inode_item_format_convert(struct xfs_log_iovec *buf,
		struct xfs_inode_log_format *in_f);

/* Etat du journal : les champs de struct xlog dont le rejeu se sert. */
struct xlog_grant_head {
	atomic64_t		grant;
};

struct xlog {
	struct xfs_mount	*l_mp;
	struct xfs_buftarg	*l_targ;
	unsigned long		l_opstate;
	uint			l_quotaoffs_flag;
	struct list_head	*l_buf_cancel_table;
	uint			l_sectBBsize;	/* secteur du journal, en BB */
	xfs_daddr_t		l_logBBstart;
	int			l_logsize;
	int			l_logBBsize;
	int			l_curr_cycle;
	int			l_prev_cycle;
	int			l_curr_block;
	int			l_prev_block;
	atomic64_t		l_last_sync_lsn;
	atomic64_t		l_tail_lsn;
	struct xlog_grant_head	l_reserve_head;
	struct xlog_grant_head	l_write_head;
	xfs_lsn_t		l_recovery_lsn;
	uint32_t		l_iclog_roundoff;
	int			l_iclog_size;	/* m_logbsize par defaut */
	struct list_head	l_intents;	/* struct replay_intent */
};

#define xlog_is_shutdown(log)	(false)
#define XFS_OPSTATE_CLEAN	8	/* libre dans xfs_mount.h de xfsprogs */
#define xlog_calc_iovec_len(len)	roundup((len), sizeof(int32_t))

static inline xfs_lsn_t replay_lsn(uint cycle, uint block)
{
	return ((xfs_lsn_t)cycle << 32) | block;
}
#ifndef xlog_assign_lsn
#define xlog_assign_lsn(cycle, block)	replay_lsn(cycle, block)
#endif

static inline void
xlog_assign_atomic_lsn(atomic64_t *lsn, uint cycle, uint block)
{
	atomic64_set(lsn, replay_lsn(cycle, block));
}

static inline void
xlog_assign_grant_head(atomic64_t *head, int cycle, int space)
{
	atomic64_set(head, ((int64_t)cycle << 32) | (uint32_t)space);
}

__le32 xlog_cksum(struct xlog *log, struct xlog_rec_header *rhead, char *dp,
		int size);

/* Fonctions de rejeu exportees par le code repris de Linux */
int xlog_replay_locate(struct xlog *log, xfs_daddr_t *head_blk,
		xfs_daddr_t *tail_blk);
int xlog_replay_items(struct xlog *log, xfs_daddr_t head_blk,
		xfs_daddr_t tail_blk);

/* Traces du noyau : absentes. */
#define trace_xfs_log_recover(...)			((void)0)
#define trace_xfs_log_recover_record(...)		((void)0)
#define trace_xfs_log_recover_item_reorder_head(...)	((void)0)
#define trace_xfs_log_recover_item_reorder_tail(...)	((void)0)
#define trace_xfs_log_recover_item_recover(...)		((void)0)
#define trace_xfs_log_recover_buf_not_cancel(...)	((void)0)
#define trace_xfs_log_recover_buf_cancel(...)		((void)0)
#define trace_xfs_log_recover_buf_cancel_add(...)	((void)0)
#define trace_xfs_log_recover_buf_cancel_ref_inc(...)	((void)0)
#define trace_xfs_log_recover_buf_recover(...)		((void)0)
#define trace_xfs_log_recover_buf_inode_buf(...)	((void)0)
#define trace_xfs_log_recover_buf_reg_buf(...)		((void)0)
#define trace_xfs_log_recover_buf_dquot_buf(...)	((void)0)
#define trace_xfs_log_recover_buf_skip(...)		((void)0)
#define trace_xfs_log_recover_icreate_cancel(...)	((void)0)
#define trace_xfs_log_recover_icreate_recover(...)	((void)0)
#define trace_xfs_log_recover_inode_recover(...)	((void)0)
#define trace_xfs_log_recover_inode_cancel(...)		((void)0)
#define trace_xfs_log_recover_inode_skip(...)		((void)0)

#endif /* __KERNEL_SHIM_H__ */
