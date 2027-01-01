// SPDX-License-Identifier: GPL-2.0
/*
 * Writing the XFS journal, in the format of Linux 6.6 (xfs_log.c, xfs_log_cil.c and
 * xfs_buf_item.c). The principle is in journal.h.
 */
#include "xfs_log_recover.h"
#include "disk.h"
#include "journal.h"
#include "xfs_ag_resv.h"

/* third_party/xfsprogs/libxfs/libxfs_priv.h */
extern void	(*libxfs_free_hook)(struct xfs_mount *mp, xfs_daddr_t bno,
				    int64_t bblen);
extern void	(*libxfs_binval_hook)(struct xfs_buf *bp);
extern void	(*libxfs_written_hook)(struct xfs_buf *bp);
extern void	(*libxfs_dirtied_hook)(struct xfs_buf *bp);
extern void	(*libxfs_held_hook)(struct xfs_alloc_arg *args, xfs_agblock_t *bno,
				    xfs_extlen_t *len);
extern xfs_extlen_t (*libxfs_held_count_hook)(struct xfs_alloc_arg *args);

#define BUCKETS		1024U
#define HASH_SHIFT	7		/* a buffer has at most 128 sectors */
/*
 * At most this many records between two flushes: after a power cut, Linux only accepts holes
 * in the last XLOG_MAX_ICLOGS (8) ones.
 */
#define MAX_IN_FLIGHT	7

struct logged {
	struct logged	*next;
	xfs_daddr_t	bno;
	uint32_t	len;		/* sectors of 512 bytes */
	uint16_t	type;		/* enum xfs_blft */
	bool		dirty;		/* to be journaled in this batch */
	bool		cancelled;	/* freed blocks */
};

static struct logged **
bucket(
	struct journal		*j,
	xfs_daddr_t		bno)
{
	return &j->table[((uint64_t)bno >> HASH_SHIFT) % BUCKETS];
}

static struct logged *
find(
	struct journal		*j,
	xfs_daddr_t		bno,
	uint32_t		len)
{
	struct logged		*l;

	for (l = *bucket(j, bno); l; l = l->next)
		if (l->bno == bno && l->len == len)
			return l;
	return NULL;
}

static void
note(
	struct journal		*j,
	struct logged		*l,
	bool			cancelled)
{
	if (!l->dirty)
		j->nr_dirty++;
	else if (!l->cancelled)
		j->dirty_bytes -= BBTOB(l->len);
	if (!cancelled)
		j->dirty_bytes += BBTOB(l->len);
	l->dirty = true;
	l->cancelled = cancelled;
}

static void
fail(
	struct journal		*j,
	int			error)
{
	if (!j->error)
		j->error = error;
}

/* The type lets the replay compute the checksum of the block again. */
static uint16_t
type_of(
	const struct xfs_buf_ops *ops)
{
	static const struct {
		const struct xfs_buf_ops	*ops;
		uint16_t			type;
	} types[] = {
		{ &xfs_sb_buf_ops,		XFS_BLFT_SB_BUF },
		{ &xfs_agf_buf_ops,		XFS_BLFT_AGF_BUF },
		{ &xfs_agfl_buf_ops,		XFS_BLFT_AGFL_BUF },
		{ &xfs_agi_buf_ops,		XFS_BLFT_AGI_BUF },
		{ &xfs_bnobt_buf_ops,		XFS_BLFT_BTREE_BUF },
		{ &xfs_cntbt_buf_ops,		XFS_BLFT_BTREE_BUF },
		{ &xfs_rmapbt_buf_ops,		XFS_BLFT_BTREE_BUF },
		{ &xfs_refcountbt_buf_ops,	XFS_BLFT_BTREE_BUF },
		{ &xfs_inobt_buf_ops,		XFS_BLFT_BTREE_BUF },
		{ &xfs_finobt_buf_ops,		XFS_BLFT_BTREE_BUF },
		{ &xfs_bmbt_buf_ops,		XFS_BLFT_BTREE_BUF },
		{ &xfs_inode_buf_ops,		XFS_BLFT_DINO_BUF },
		{ &xfs_inode_buf_ra_ops,	XFS_BLFT_DINO_BUF },
		{ &xfs_symlink_buf_ops,		XFS_BLFT_SYMLINK_BUF },
		{ &xfs_dir3_block_buf_ops,	XFS_BLFT_DIR_BLOCK_BUF },
		{ &xfs_dir3_data_buf_ops,	XFS_BLFT_DIR_DATA_BUF },
		{ &xfs_dir3_free_buf_ops,	XFS_BLFT_DIR_FREE_BUF },
		{ &xfs_dir3_leaf1_buf_ops,	XFS_BLFT_DIR_LEAF1_BUF },
		{ &xfs_dir3_leafn_buf_ops,	XFS_BLFT_DIR_LEAFN_BUF },
		{ &xfs_da3_node_buf_ops,	XFS_BLFT_DA_NODE_BUF },
		{ &xfs_attr3_leaf_buf_ops,	XFS_BLFT_ATTR_LEAF_BUF },
		{ &xfs_attr3_rmt_buf_ops,	XFS_BLFT_ATTR_RMT_BUF },
	};
	unsigned int		i;

	for (i = 0; i < ARRAY_SIZE(types); i++)
		if (types[i].ops == ops)
			return types[i].type;
	return XFS_BLFT_UNKNOWN_BUF;
}

/* --- Called by libxfs --- */

/*
 * Before the checksum is computed. The replay skips a block whose LSN says it is already up
 * to date, even if a power cut only wrote its start. The journal always holds our whole
 * blocks: a zero LSN has them written again.
 */
static void
before_write(
	struct xfs_buf		*bp)
{
	struct journal		*j = journal_of(bp->b_mount);

	if (!j || !j->on)
		return;
	if (bp->b_log_item)
		((struct xfs_buf_log_item *)bp->b_log_item)->bli_item.li_lsn = 0;
	else
		bp->b_log_item = &j->item;
}

static void
add(
	struct journal		*j,
	xfs_daddr_t		bno,
	uint32_t		len,
	uint16_t		type)
{
	struct logged		*l = find(j, bno, len);

	if (!l) {
		l = calloc(1, sizeof(*l));
		if (!l) {
			fail(j, -ENOMEM);
			return;
		}
		l->bno = bno;
		l->len = len;
		l->next = *bucket(j, bno);
		*bucket(j, bno) = l;
	}
	l->type = type;
	note(j, l, false);
}

/* Counted twice if it leaves the cache early: a batch only ends a little sooner. */
static void
on_dirtied(
	struct xfs_buf		*bp)
{
	struct journal		*j = journal_of(bp->b_mount);

	if (j && j->on)
		j->cached_bytes += BBTOB(bp->b_length);
	/* its copy until it reaches its place, and struct logged */
	if (j && j->on)
		xc_commit_needs += DIV_ROUND_UP(BBTOB(bp->b_length), 4096) * 4300ULL;
}

/* libxfs has just written this buffer to memory (disk.c). */
static void
after_write(
	struct xfs_buf		*bp)
{
	struct journal		*j = journal_of(bp->b_mount);
	uint16_t		type;
	int			i;

	if (!j || !j->on)
		return;
	if (bp->b_log_item == &j->item)
		bp->b_log_item = NULL;
	type = type_of(bp->b_ops);
	if (bp->b_error || type == XFS_BLFT_UNKNOWN_BUF) {
		fail(j, bp->b_error ? bp->b_error : -EFSCORRUPTED);
		return;
	}
	if (!(bp->b_flags & LIBXFS_B_DISCONTIG)) {
		add(j, xfs_buf_daddr(bp), bp->b_length, type);
		return;
	}
	for (i = 0; i < bp->b_nmaps; i++)
		add(j, bp->b_maps[i].bm_bn, bp->b_maps[i].bm_len, type);
}

/*
 * Freed blocks: the copies of them in the journal must not be replayed any more, since the
 * block can then receive the content of a file.
 */
static void
cancel(
	struct journal		*j,
	struct logged		*l)
{
	note(j, l, true);
	xc_disk_drop(j->fd, BBTOB((uint64_t)l->bno), BBTOB(l->len));
}

/* TRIM is only advice to the disk: beyond the planned room, forget it. */
void
journal_remember_free(
	struct journal		*j,
	uint64_t		off,
	uint64_t		len)
{
	struct xc_range		*r;
	unsigned int		i;

	for (i = j->nr_ranges; i > 0; i--) {
		r = &j->ranges[i - 1];
		if (r->off + r->len == off) {
			r->len += len;
			return;
		}
		if (off + len == r->off) {
			r->off = off;
			r->len += len;
			return;
		}
	}
	if (j->nr_ranges < XC_MAX_FREED)
		j->ranges[j->nr_ranges++] = (struct xc_range){ off, len };
}

static void
on_free(
	struct xfs_mount	*mp,
	xfs_daddr_t		bno,
	int64_t			len)
{
	struct journal		*j = journal_of(mp);
	struct logged		*l;
	uint64_t		first, last, i;

	if (!j || !j->on)
		return;
	j->freed = true;
	if (journal_is_out(j, xfs_daddr_to_agno(mp, bno), xfs_daddr_to_agbno(mp, bno),
			   XFS_BB_TO_FSBT(mp, len), false)) {
		/* counted again at the next step; until then, too much is better than too little */
		j->out_free += XFS_BB_TO_FSBT(mp, len);
		mp->m_withheld += XFS_BB_TO_FSBT(mp, len);
		for (i = 0; i < XC_MAX_OUT; i++)
			if (j->out[i].end && j->out[i].agno == xfs_daddr_to_agno(mp, bno))
				j->out[i].free += XFS_BB_TO_FSBT(mp, len);
	}
	libxfs_bcache_forget(mp->m_ddev_targp, bno, len,
			     1U << mp->m_blkbb_log);
	journal_remember_free(j, BBTOB(bno), BBTOB(len));
	first = (uint64_t)bno >> HASH_SHIFT;
	last = (uint64_t)(bno + len - 1) >> HASH_SHIFT;
	if (first)
		first--;		/* a buffer that starts before bno */
	if (last - first >= BUCKETS)
		last = first + BUCKETS - 1;
	for (i = first; i <= last; i++)
		for (l = j->table[i % BUCKETS]; l; l = l->next)
			if (l->bno < bno + len && l->bno + l->len > bno)
				cancel(j, l);
}

static void
on_binval(
	struct xfs_buf		*bp)
{
	int			i;

	if (!(bp->b_flags & LIBXFS_B_DISCONTIG))
		on_free(bp->b_mount, xfs_buf_daddr(bp), bp->b_length);
	else
		for (i = 0; i < bp->b_nmaps; i++)
			on_free(bp->b_mount, bp->b_maps[i].bm_bn,
				bp->b_maps[i].bm_len);
}

/* --- Held blocks: see xc_hold() --- */

xfs_extlen_t
journal_held(
	struct xfs_mount	*mp,
	xfs_agnumber_t		agno)
{
	struct journal		*j = journal_of(mp);
	xfs_extlen_t		count = 0;
	unsigned int		i;

	for (i = 0; j && i < j->nr_held; i++)
		if (xfs_daddr_to_agno(mp, BTOBB(j->held[i].off)) == agno)
			count += XFS_B_TO_FSBT(mp, j->held[i].len);
	return count;
}

/* Of a free extent, keep the larger of the two sides of each held part. */
static void
avoid(
	xfs_agblock_t		start,
	xfs_agblock_t		end,
	xfs_agblock_t		*bno,
	xfs_extlen_t		*len)
{
	xfs_agblock_t		last = *bno + *len;

	if (!*len || start >= last || end <= *bno)
		return;
	if (start > *bno && (end >= last || start - *bno >= last - end)) {
		*len = start - *bno;
	} else if (end < last) {
		*bno = end;
		*len = last - end;
	} else {
		*len = 0;
	}
}

bool
journal_is_out(
	const struct journal	*j,
	xfs_agnumber_t		agno,
	xfs_agblock_t		bno,
	xfs_extlen_t		len,
	bool			trees)
{
	const struct xc_out	*o;

	if (j->gone && agno >= j->gone)
		return true;
	for (o = j->out; o < j->out + XC_MAX_OUT; o++)
		if (o->agno == agno && bno < o->end && bno + len > (trees ? o->trees : o->start))
			return true;
	return false;
}

/* For the trees of the group itself: they can't go to another one. */
static bool
for_group(
	const struct xfs_alloc_arg *args)
{
	return args->resv != XFS_AG_RESV_NONE ||
		args->oinfo.oi_owner == XFS_RMAP_OWN_INOBT ||
		args->oinfo.oi_owner == XFS_RMAP_OWN_REFC;
}

/* Few blocks for these trees outside of what is emptied: they come back later. */
static void
avoid_held(
	struct xfs_alloc_arg	*args,
	xfs_agblock_t		*bno,
	xfs_extlen_t		*len)
{
	struct xfs_mount	*mp = args->mp;
	struct journal		*j = journal_of(mp);
	xfs_agnumber_t		agno = args->pag->pag_agno;
	xfs_agblock_t		start;
	xfs_extlen_t		out = 0;
	const struct xc_out	*o;
	unsigned int		i;

	for (i = 0; j && i < j->nr_held; i++) {
		if (xfs_daddr_to_agno(mp, BTOBB(j->held[i].off)) != agno)
			continue;
		start = xfs_daddr_to_agbno(mp, BTOBB(j->held[i].off));
		avoid(start, start + XFS_B_TO_FSBT(mp, j->held[i].len), bno, len);
	}
	if (!j)
		return;
	if (j->gone && agno >= j->gone && !for_group(args))
		*len = 0;
	for (i = 0; i < XC_MAX_OUT; i++)
		if (j->out[i].end && j->out[i].agno == agno)
			out += j->out[i].free;
	if (for_group(args) && args->pag->pagf_freeblks < out + FEW_BLOCKS)
		return;
	/* twice: what is left after the second one can touch the first one */
	for (i = 0; i < 2 * XC_MAX_OUT; i++) {
		o = &j->out[i % XC_MAX_OUT];
		if (o->end && o->agno == agno)
			avoid(for_group(args) ? o->trees : o->start, o->end, bno, len);
	}
}

static xfs_extlen_t
count_held(
	struct xfs_alloc_arg	*args)
{
	struct journal		*j = journal_of(args->mp);
	xfs_agnumber_t		agno = args->pag->pag_agno;
	xfs_extlen_t		count = journal_held(args->mp, agno);
	int			i;

	if (!j || for_group(args))
		return count;
	if (j->gone && agno >= j->gone)
		return args->pag->pagf_freeblks + args->pag->pagf_flcount;
	for (i = 0; i < XC_MAX_OUT; i++)
		if (j->out[i].end && j->out[i].agno == agno)
			count += j->out[i].free;
	return count;
}

/* --- Records --- */

struct writer {
	struct journal	*j;
	uint8_t		*buf;		/* header, then data */
	uint32_t	head;		/* bytes of the header */
	uint32_t	size;		/* bytes of a full record */
	uint32_t	used;		/* data present */
	uint32_t	ops;
	xfs_lsn_t	tail;
	int		in_flight;
	int		error;
};

static int
start_writer(
	struct writer		*w,
	struct journal		*j,
	xfs_lsn_t		tail)
{
	memset(w, 0, sizeof(*w));
	w->j = j;
	w->tail = tail;
	w->size = j->log.l_iclog_size;
	w->head = BBTOB(DIV_ROUND_UP(w->size, XLOG_HEADER_CYCLE_SIZE));
	w->buf = calloc(1, w->size);
	return w->buf ? 0 : -ENOMEM;
}

static int
flush_log(
	struct writer		*w)
{
	int			error = 0;

	if (w->in_flight)
		error = xc_disk_flush(w->j->fd);
	w->in_flight = 0;
	return error;
}

/* Cycle number at the start of each sector (xlog_pack_data). */
static void
stamp(
	struct writer		*w,
	uint32_t		len,
	int			before_wrap)
{
	struct xlog		*log = &w->j->log;
	union xlog_in_core2	*h = (union xlog_in_core2 *)w->buf;
	uint32_t		i, slot, at;
	uint32_t		cycle;
	__be32			*word;

	for (i = 0; i < BTOBB(len); i++) {
		word = (__be32 *)(w->buf + w->head + BBTOB(i));
		slot = i / (XLOG_HEADER_CYCLE_SIZE / BBSIZE);
		at = i % (XLOG_HEADER_CYCLE_SIZE / BBSIZE);
		if (slot)
			h[slot].hic_xheader.xh_cycle_data[at] = *word;
		else
			h[0].hic_header.h_cycle_data[at] = *word;
		cycle = log->l_curr_cycle;
		if ((int)(BTOBB(w->head) + i) >= before_wrap &&
		    ++cycle == XLOG_HEADER_MAGIC_NUM)
			cycle++;
		*word = cpu_to_be32(cycle);
	}
	for (i = 1; i < BTOBB(w->head); i++) {
		cycle = log->l_curr_cycle;
		if ((int)i >= before_wrap && ++cycle == XLOG_HEADER_MAGIC_NUM)
			cycle++;
		h[i].hic_xheader.xh_cycle = cpu_to_be32(cycle);
	}
}

/*
 * Any system that writes to the volume writes its journal first: after our last record, or over it
 * if this is an older copy of the disk.
 */
bool
journal_ours(
	struct journal		*j)
{
	struct xlog		*log = &j->log;
	struct xlog_rec_header	*h;
	uint64_t		base = BBTOB((uint64_t)log->l_logBBstart);
	uint32_t		size;
	__be32			*word;
	uint32_t		cycle;
	bool			ours = false;

	if (!j->on)
		return true;
	if (j->error || j->refused)
		return false;		/* what the disk kept of it is unknown */
	size = max(BBSIZE, (int)j->mp->m_sb.sb_sectsize);
	h = calloc(1, size);
	if (!h)
		return false;
	word = (__be32 *)h;
	if (!xc_disk_look(j->fd, h, size, base + BBTOB((uint64_t)log->l_curr_block))) {
		cycle = be32_to_cpu(word[0] == cpu_to_be32(XLOG_HEADER_MAGIC_NUM) ? word[1] : word[0]);
		ours = cycle != log->l_curr_cycle;
	}
	if (ours && j->written) {
		cycle = log->l_curr_cycle;
		if (log->l_prev_block >= log->l_curr_block && --cycle == XLOG_HEADER_MAGIC_NUM)
			cycle--;
		ours = !xc_disk_look(j->fd, h, size, base + BBTOB((uint64_t)log->l_prev_block)) &&
		       h->h_magicno == cpu_to_be32(XLOG_HEADER_MAGIC_NUM) &&
		       h->h_lsn == cpu_to_be64(xlog_assign_lsn(cycle, log->l_prev_block));
	}
	free(h);
	return ours;
}

static void
write_record(
	struct writer		*w)
{
	struct journal		*j = w->j;
	struct xlog		*log = &j->log;
	struct xlog_rec_header	*h = (struct xlog_rec_header *)w->buf;
	uint64_t		base = BBTOB((uint64_t)log->l_logBBstart);
	uint32_t		total, len, first;
	int			before_wrap;

	if (w->error || !w->ops)
		return;
	total = roundup(w->head + w->used, log->l_iclog_roundoff);
	len = total - w->head;
	before_wrap = log->l_logBBsize - log->l_curr_block;

	h->h_magicno = cpu_to_be32(XLOG_HEADER_MAGIC_NUM);
	h->h_cycle = cpu_to_be32(log->l_curr_cycle);
	h->h_version = cpu_to_be32(XLOG_VERSION_2);
	h->h_len = cpu_to_be32(len);
	h->h_lsn = cpu_to_be64(xlog_assign_lsn(log->l_curr_cycle,
					       log->l_curr_block));
	h->h_tail_lsn = cpu_to_be64(w->tail);
	h->h_prev_block = cpu_to_be32(log->l_prev_block);
	h->h_num_logops = cpu_to_be32(w->ops);
	h->h_fmt = cpu_to_be32(XLOG_FMT_LINUX_LE);
	h->h_size = cpu_to_be32(w->size);
	memcpy(&h->h_fs_uuid, &j->mp->m_sb.sb_uuid, sizeof(uuid_t));
	stamp(w, len, before_wrap);
	h->h_crc = xlog_cksum(log, h, (char *)w->buf + w->head, len);

	first = min_t(uint32_t, total, BBTOB(before_wrap));
	w->error = xc_disk_write(j->fd, w->buf, first,
				 base + BBTOB((uint64_t)log->l_curr_block));
	if (!w->error && first < total)
		w->error = xc_disk_write(j->fd, w->buf + first, total - first, base);

	log->l_prev_block = log->l_curr_block;
	j->written = true;
	log->l_curr_block += BTOBB(total);
	if (log->l_curr_block >= log->l_logBBsize) {
		log->l_curr_block -= log->l_logBBsize;
		if (++log->l_curr_cycle == XLOG_HEADER_MAGIC_NUM)
			log->l_curr_cycle++;
	}
	memset(w->buf, 0, w->size);
	w->used = w->ops = 0;
	if (!w->error && ++w->in_flight == MAX_IN_FLIGHT)
		w->error = flush_log(w);
}

/* One operation, split if it goes beyond the record (xlog_write). */
static void
put_op(
	struct writer		*w,
	uint8_t			client,
	uint8_t			flags,
	const void		*data,
	uint32_t		len)
{
	struct xlog_op_header	*op;
	uint32_t		room, part;
	bool			more = false;

	do {
		room = w->size - w->head - w->used;
		if (room < sizeof(*op) + (len ? 4 : 0)) {
			write_record(w);
			room = w->size - w->head;
		}
		part = min_t(uint32_t, len, (room - sizeof(*op)) & ~3U);
		op = (struct xlog_op_header *)(w->buf + w->head + w->used);
		op->oh_tid = cpu_to_be32(w->j->tid);
		op->oh_len = cpu_to_be32(part);
		op->oh_clientid = client;
		op->oh_flags = flags;
		if (more)
			op->oh_flags |= XLOG_WAS_CONT_TRANS;
		if (part < len)
			op->oh_flags |= XLOG_CONTINUE_TRANS;
		else if (more)
			op->oh_flags |= XLOG_END_TRANS;
		op->oh_res2 = 0;
		memcpy(op + 1, data, part);
		w->used += sizeof(*op) + part;
		w->ops++;
		data = (const uint8_t *)data + part;
		len -= part;
		more = true;
	} while (len && !w->error);
}

static void
put_buffer(
	struct writer		*w,
	const struct logged	*l,
	uint8_t			*data)
{
	struct xfs_buf_log_format f;
	uint32_t		chunks = BBTOB(l->len) >> XFS_BLF_SHIFT, i;

	memset(&f, 0, sizeof(f));
	f.blf_type = XFS_LI_BUF;
	f.blf_len = l->len;
	f.blf_blkno = l->bno;
	f.blf_map_size = DIV_ROUND_UP(chunks, 32);
	if (l->cancelled) {
		f.blf_size = 1;
		f.blf_flags = XFS_BLF_CANCEL;
	} else {
		f.blf_size = 2;
		xfs_blft_to_flags(&f, l->type);
		for (i = 0; i < chunks; i++)
			f.blf_data_map[i / 32] |= 1U << (i % 32);
	}
	put_op(w, XFS_TRANSACTION, 0, &f,
	       offsetof(struct xfs_buf_log_format, blf_data_map) +
	       f.blf_map_size * sizeof(f.blf_data_map[0]));
	if (l->cancelled)
		return;
	if (pread(w->j->fd, data, BBTOB(l->len),
		  BBTOB((uint64_t)l->bno)) != (ssize_t)BBTOB(l->len)) {
		w->error = -EIO;
		return;
	}
	put_op(w, XFS_TRANSACTION, 0, data, BBTOB(l->len));
}

static uint32_t
distance(
	struct xlog		*log,
	xfs_lsn_t		tail)
{
	int			blocks = log->l_curr_block - (int)BLOCK_LSN(tail);

	if (CYCLE_LSN(tail) != log->l_curr_cycle)
		blocks += log->l_logBBsize;
	return blocks;
}

/* Everything the journal held is on the disk: forget it. */
static void
forget(
	struct journal		*j)
{
	struct logged		**p, *l;
	uint32_t		i;

	for (i = 0; i < BUCKETS; i++) {
		for (p = &j->table[i]; (l = *p); ) {
			if (l->dirty) {
				p = &l->next;
				continue;
			}
			*p = l->next;
			free(l);
		}
	}
	j->tail = 0;
}

static int
write_batch(
	struct journal		*j)
{
	struct xfs_trans_header	th = {
		.th_magic	= XFS_TRANS_HEADER_MAGIC,
		.th_type	= XFS_TRANS_CHECKPOINT,
	};
	struct xlog		*log = &j->log;
	struct writer		w;
	struct logged		*l, **p;
	uint8_t			*data;
	uint64_t		need;
	xfs_lsn_t		lsn;
	uint32_t		i;
	int			error;

	/* Careful size: headers of operations and records, margins. */
	need = j->dirty_bytes + (uint64_t)j->nr_dirty * 160 + 4096;
	need += (need / (log->l_iclog_size / 2) + 2) *
		(BBSIZE * 8 + sizeof(struct xlog_op_header)) +
		log->l_iclog_roundoff;
	need = BTOBB(need);
	if (need > log->l_logBBsize / 2 ||
	    (j->old_tail && distance(log, j->old_tail) + need > log->l_logBBsize))
		return -ENOSPC;		/* nothing is written yet */
	lsn = xlog_assign_lsn(log->l_curr_cycle, log->l_curr_block);
	if (j->tail && distance(log, j->tail) + need > log->l_logBBsize * 3ULL / 4) {
		error = xc_disk_flush(j->fd);
		if (error)
			return error;
		forget(j);
	}
	if (!j->tail)
		j->tail = lsn;

	/* As long as this batch is not complete, the old journal is still to be replayed. */
	error = start_writer(&w, j, j->old_tail ? j->old_tail : j->tail);
	if (error)
		return error;
	data = malloc(XFS_MAX_BLOCKSIZE);
	if (!data) {
		free(w.buf);
		return -ENOMEM;
	}
	/* Different from the one of a cut-off batch that is still in the journal. */
	j->tid = (log->l_curr_cycle << 22) + log->l_curr_block + 1;
	th.th_tid = j->tid;
	th.th_num_items = j->nr_dirty;
	put_op(&w, XFS_TRANSACTION, XLOG_START_TRANS, NULL, 0);
	put_op(&w, XFS_TRANSACTION, 0, &th, sizeof(th));
	for (i = 0; i < BUCKETS; i++)
		for (l = j->table[i]; l && !w.error; l = l->next)
			if (l->dirty)
				put_buffer(&w, l, data);
	/* The content of new blocks must be safe before their location. */
	if (j->old_tail || j->fresh) {
		write_record(&w);
		if (!w.error)
			w.error = flush_log(&w);
		w.tail = j->tail;
	}
	put_op(&w, XFS_TRANSACTION, XLOG_COMMIT_TRANS, NULL, 0);
	write_record(&w);
	if (!w.error)
		w.error = flush_log(&w);
	free(data);
	free(w.buf);
	if (w.error)
		return w.error;

	j->old_tail = 0;

	/* The batch is safe. A journaled cancellation has done its job. */
	for (i = 0; i < BUCKETS; i++) {
		for (p = &j->table[i]; (l = *p); ) {
			if (l->dirty && l->cancelled) {
				*p = l->next;
				free(l);
				continue;
			}
			l->dirty = false;
			p = &l->next;
		}
	}
	j->nr_dirty = 0;
	j->dirty_bytes = 0;
	j->freed = false;
	j->fresh = false;
	if (j->new_super) {
		/* one sector: before it, the old journal; after it, this one */
		error = xc_disk_write(j->fd, j->new_super, j->super_size, 0);
		if (!error)
			error = xc_disk_flush(j->fd);
		j->new_super = NULL;
		if (error)
			return error;
	}
	return j->hold_start ? xc_disk_sync_rest(j->fd) : xc_disk_sync(j->fd);
}

/* Not in its place on the disk: each batch must have it, since the older ones are forgotten. */
static void
note_start(
	struct journal		*j)
{
	struct logged		*l;
	uint32_t		i;

	for (i = 0; i < BUCKETS; i++)
		for (l = j->table[i]; l; l = l->next)
			if (l->bno < BTOBB(XC_DISK_START) && !l->dirty && !l->cancelled)
				note(j, l, false);
}

void
journal_gather(
	struct journal		*j)
{
	libxfs_bcache_flush();
	j->cached_bytes = 0;
	xc_commit_needs = 0;		/* the cache is the one of all volumes */
}

int
journal_commit(
	struct journal		*j)
{
	if (!j->on || j->error)
		return j->error;
	journal_gather(j);
	if (!j->error && j->nr_dirty) {
		if (j->hold_start)
			note_start(j);
		fail(j, write_batch(j));
		j->refused = j->error != 0;
	}
	return j->error;
}

int
journal_hold_start(
	struct journal		*j,
	bool			on)
{
	bool			was = j->hold_start;
	int			error;

	j->hold_start = on;
	if (on || !was || !j->on)
		return 0;
	error = journal_commit(j);
	/* nothing in memory is newer than the journal now */
	if (!error)
		fail(j, error = xc_disk_sync(j->fd));
	j->refused = j->error != 0;
	return error;
}

int
journal_empty(
	struct journal		*j)
{
	int			error = journal_commit(j);

	if (!error)
		error = xc_disk_sync(j->fd);
	if (!error)
		error = xc_disk_flush(j->fd);
	if (!error)
		forget(j);
	return error;
}

void
journal_remounted(
	struct journal		*j)
{
	if (j->on)
		j->mp->m_buf_writeback_fn = before_write;
}

int
journal_start(
	struct journal		*j,
	const struct xlog	*log,
	int			fd,
	xfs_lsn_t		old_tail)
{

	memset(j, 0, sizeof(*j));
	j->table = calloc(BUCKETS, sizeof(*j->table));
	if (!j->table)
		return -ENOMEM;
	j->log = *log;
	/* large records, as Linux with logbsize=256k: fewer flushes; not in a small journal */
	j->log.l_iclog_size = log->l_logBBsize >= BTOBB(64 * XLOG_MAX_RECORD_BSIZE) ?
			XLOG_MAX_RECORD_BSIZE :
			max(XLOG_BIG_RECORD_BSIZE, (int)log->l_iclog_roundoff);
	j->mp = log->l_mp;
	j->old_tail = old_tail;
	j->fd = fd;
	j->on = true;
	journal_remounted(j);
	libxfs_written_hook = after_write;
	libxfs_dirtied_hook = on_dirtied;
	libxfs_free_hook = on_free;
	libxfs_binval_hook = on_binval;
	libxfs_held_hook = avoid_held;
	libxfs_held_count_hook = count_held;
	return 0;
}

int
journal_end_old(
	struct journal		*j)
{
	struct xfs_unmount_log_format magic = { .magic = XLOG_UNMOUNT_TYPE };
	struct writer		w;
	int			error;

	error = xc_disk_flush(j->fd);
	if (error)
		return error;
	forget(j);
	error = start_writer(&w, j, xlog_assign_lsn(j->log.l_curr_cycle,
						    j->log.l_curr_block));
	if (error)
		return error;
	put_op(&w, XFS_LOG, XLOG_UNMOUNT_TRANS, &magic, sizeof(magic));
	write_record(&w);
	if (!w.error)
		w.error = flush_log(&w);
	free(w.buf);
	return w.error;
}

int
journal_stop(
	struct journal		*j)
{
	int			error;

	error = journal_commit(j);
	if (error || !j->on)
		return error;
	error = xc_disk_sync(j->fd);
	if (error)
		return error;
	error = journal_end_old(j);
	j->on = false;
	return error;
}

int
journal_begin_new(
	struct journal		*j,
	xfs_daddr_t		start,
	int			cycle,
	int			used,
	const void		*super,
	uint32_t		size)
{
	int			error;

	j->log.l_logBBstart = start;
	j->log.l_curr_cycle = cycle;
	j->log.l_curr_block = used;
	j->log.l_prev_block = 0;
	j->written = false;
	j->new_super = super;
	j->super_size = size;
	/* the content of this batch is only in the cache of libxfs: nothing went to the disk */
	error = journal_commit(j);
	j->new_super = NULL;
	return error;
}

void
journal_free(
	struct journal		*j)
{
	struct logged		*l;
	uint32_t		i;

	if (!j->table)
		return;
	for (i = 0; i < BUCKETS; i++) {
		while ((l = j->table[i])) {
			j->table[i] = l->next;
			free(l);
		}
	}
	free(j->table);
	memset(j, 0, sizeof(*j));
}
