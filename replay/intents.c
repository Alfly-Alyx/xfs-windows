// SPDX-License-Identifier: GPL-2.0
/*
 * Operations differees (« intents ») du journal XFS.
 *
 * Linux garde les intents recuperes dans son AIL, puis termine ceux dont la fin
 * (« done ») n'est pas dans le journal. Ici, une simple liste les remplace. Les
 * fonctions *_recover reprennent celles de Linux 6.6 : xfs_extfree_item.c,
 * xfs_rmap_item.c, xfs_refcount_item.c, xfs_bmap_item.c et xfs_log_recover.c.
 * Copyright (c) 2000-2005 Silicon Graphics, Inc.
 * Copyright (C) 2016 Oracle.
 */
#include "xfs_log_recover.h"
#include "replay.h"

struct replay_intent {
	struct list_head	list;
	uint16_t		type;		/* XFS_LI_* */
	uint64_t		id;
	unsigned int		nextents;
	union {
		struct xfs_extent	*efi;
		struct xfs_map_extent	*map;	/* RUI et BUI */
		struct xfs_phys_extent	*phys;	/* CUI */
		void			*extents;
	};
};

static int
replay_corrupt(
	const char		*what)
{
	xfs_alert(NULL, "journal : element %s invalide\n", what);
	return -EFSCORRUPTED;
}

/* Les intents arrivent dans l'ordre du journal : la liste reste triee. */
static struct replay_intent *
replay_intent_add(
	struct xlog		*log,
	uint16_t		type,
	uint64_t		id,
	unsigned int		nextents,
	size_t			extent_size)
{
	struct replay_intent	*ri = calloc(1, sizeof(*ri));

	if (!ri)
		return NULL;
	ri->type = type;
	ri->id = id;
	ri->nextents = nextents;
	ri->extents = calloc(nextents + 1, extent_size);
	if (!ri->extents) {
		free(ri);
		return NULL;
	}
	list_add_tail(&ri->list, &log->l_intents);
	return ri;
}

static void
replay_intent_free(
	struct replay_intent	*ri)
{
	list_del(&ri->list);
	free(ri->extents);
	free(ri);
}

/* Un element « done » annule l'intent de meme type et de meme numero. */
static void
replay_intent_done(
	struct xlog		*log,
	uint16_t		type,
	uint64_t		id)
{
	struct replay_intent	*ri, *n;

	list_for_each_entry_safe(ri, n, &log->l_intents, list) {
		if (ri->type == type && ri->id == id) {
			replay_intent_free(ri);
			return;
		}
	}
}

/* Liberation d'extents (EFI, EFD) */

static int
replay_efi_pass2(
	struct xlog			*log,
	struct list_head		*buffer_list,
	struct xlog_recover_item	*item,
	xfs_lsn_t			lsn)
{
	struct xfs_efi_log_format	*f = item->ri_buf[0].i_addr;
	struct xfs_efi_log_format_32	*f32 = item->ri_buf[0].i_addr;
	struct xfs_efi_log_format_64	*f64 = item->ri_buf[0].i_addr;
	unsigned int			len = item->ri_buf[0].i_len;
	struct replay_intent		*ri;
	unsigned int			i, nr;

	if (len < xfs_efi_log_format_sizeof(0))
		return replay_corrupt("EFI");
	nr = f->efi_nextents;
	if (len != xfs_efi_log_format_sizeof(nr) &&
	    len != xfs_efi_log_format32_sizeof(nr) &&
	    len != xfs_efi_log_format64_sizeof(nr))
		return replay_corrupt("EFI");

	ri = replay_intent_add(log, XFS_LI_EFI, f->efi_id, nr,
			sizeof(struct xfs_extent));
	if (!ri)
		return -ENOMEM;
	for (i = 0; i < nr; i++) {
		if (len == xfs_efi_log_format_sizeof(nr)) {
			ri->efi[i] = f->efi_extents[i];
		} else if (len == xfs_efi_log_format32_sizeof(nr)) {
			ri->efi[i].ext_start = f32->efi_extents[i].ext_start;
			ri->efi[i].ext_len = f32->efi_extents[i].ext_len;
		} else {
			ri->efi[i].ext_start = f64->efi_extents[i].ext_start;
			ri->efi[i].ext_len = f64->efi_extents[i].ext_len;
		}
	}
	return 0;
}

static int
replay_efd_pass2(
	struct xlog			*log,
	struct list_head		*buffer_list,
	struct xlog_recover_item	*item,
	xfs_lsn_t			lsn)
{
	struct xfs_efd_log_format	*f = item->ri_buf[0].i_addr;
	unsigned int			len = item->ri_buf[0].i_len;

	if (len < sizeof(struct xfs_efd_log_format) ||
	    (len != xfs_efd_log_format32_sizeof(f->efd_nextents) &&
	     len != xfs_efd_log_format64_sizeof(f->efd_nextents)))
		return replay_corrupt("EFD");
	replay_intent_done(log, XFS_LI_EFI, f->efd_efi_id);
	return 0;
}

static int
replay_efi_recover(
	struct xfs_mount	*mp,
	struct replay_intent	*ri,
	struct list_head	*capture_list)
{
	struct xfs_trans_res	resv;
	struct xfs_trans	*tp;
	bool			requeue_only = false;
	unsigned int		i;
	int			error;

	for (i = 0; i < ri->nextents; i++)
		if (!libxfs_verify_fsbext(mp, ri->efi[i].ext_start,
				ri->efi[i].ext_len))
			return replay_corrupt("EFI");

	resv = xlog_recover_resv(&M_RES(mp)->tr_itruncate);
	error = libxfs_trans_alloc(mp, &resv, 0, 0, 0, &tp);
	if (error)
		return error;

	for (i = 0; i < ri->nextents; i++) {
		struct xfs_extent	*extp = &ri->efi[i];
		struct xfs_owner_info	oinfo = {
			.oi_owner	= XFS_RMAP_OWN_UNKNOWN,
		};

		error = 0;
		if (!requeue_only) {
			struct xfs_perag	*pag;

			pag = libxfs_perag_get(mp,
					XFS_FSB_TO_AGNO(mp, extp->ext_start));
			error = libxfs_free_extent(tp, pag,
					XFS_FSB_TO_AGBNO(mp, extp->ext_start),
					extp->ext_len, &oinfo,
					XFS_AG_RESV_NONE);
			libxfs_perag_put(pag);
		}
		if (error == -EAGAIN || requeue_only) {
			error = xfs_free_extent_later(tp, extp->ext_start,
					extp->ext_len,
					&XFS_RMAP_OINFO_ANY_OWNER,
					XFS_AG_RESV_NONE);
			requeue_only = true;
		}
		if (error)
			goto abort_error;
	}
	return xfs_defer_ops_capture_and_commit(tp, capture_list);

abort_error:
	libxfs_trans_cancel(tp);
	return error;
}

/* Correspondance inverse (RUI, RUD) */

static int
replay_rui_pass2(
	struct xlog			*log,
	struct list_head		*buffer_list,
	struct xlog_recover_item	*item,
	xfs_lsn_t			lsn)
{
	struct xfs_rui_log_format	*f = item->ri_buf[0].i_addr;
	unsigned int			len = item->ri_buf[0].i_len;
	struct replay_intent		*ri;

	if (len < xfs_rui_log_format_sizeof(0) ||
	    len != xfs_rui_log_format_sizeof(f->rui_nextents))
		return replay_corrupt("RUI");
	ri = replay_intent_add(log, XFS_LI_RUI, f->rui_id, f->rui_nextents,
			sizeof(struct xfs_map_extent));
	if (!ri)
		return -ENOMEM;
	memcpy(ri->map, f->rui_extents,
			f->rui_nextents * sizeof(struct xfs_map_extent));
	return 0;
}

static int
replay_rud_pass2(
	struct xlog			*log,
	struct list_head		*buffer_list,
	struct xlog_recover_item	*item,
	xfs_lsn_t			lsn)
{
	struct xfs_rud_log_format	*f = item->ri_buf[0].i_addr;

	if (item->ri_buf[0].i_len != sizeof(struct xfs_rud_log_format))
		return replay_corrupt("RUD");
	replay_intent_done(log, XFS_LI_RUI, f->rud_rui_id);
	return 0;
}

static bool
replay_rui_type(
	struct xfs_map_extent	*map,
	enum xfs_rmap_intent_type *type)
{
	switch (map->me_flags & XFS_RMAP_EXTENT_TYPE_MASK) {
	case XFS_RMAP_EXTENT_MAP:
		*type = XFS_RMAP_MAP;
		return true;
	case XFS_RMAP_EXTENT_MAP_SHARED:
		*type = XFS_RMAP_MAP_SHARED;
		return true;
	case XFS_RMAP_EXTENT_UNMAP:
		*type = XFS_RMAP_UNMAP;
		return true;
	case XFS_RMAP_EXTENT_UNMAP_SHARED:
		*type = XFS_RMAP_UNMAP_SHARED;
		return true;
	case XFS_RMAP_EXTENT_CONVERT:
		*type = XFS_RMAP_CONVERT;
		return true;
	case XFS_RMAP_EXTENT_CONVERT_SHARED:
		*type = XFS_RMAP_CONVERT_SHARED;
		return true;
	case XFS_RMAP_EXTENT_ALLOC:
		*type = XFS_RMAP_ALLOC;
		return true;
	case XFS_RMAP_EXTENT_FREE:
		*type = XFS_RMAP_FREE;
		return true;
	default:
		return false;
	}
}

static bool
replay_rui_validate(
	struct xfs_mount	*mp,
	struct xfs_map_extent	*map)
{
	enum xfs_rmap_intent_type type;

	if (!xfs_has_rmapbt(mp))
		return false;
	if (map->me_flags & ~XFS_RMAP_EXTENT_FLAGS)
		return false;
	if (!replay_rui_type(map, &type))
		return false;
	if (!XFS_RMAP_NON_INODE_OWNER(map->me_owner) &&
	    !libxfs_verify_ino(mp, map->me_owner))
		return false;
	if (!xfs_verify_fileext(mp, map->me_startoff, map->me_len))
		return false;
	return libxfs_verify_fsbext(mp, map->me_startblock, map->me_len);
}

static int
replay_rui_recover(
	struct xfs_mount	*mp,
	struct replay_intent	*ri,
	struct list_head	*capture_list)
{
	struct xfs_trans_res	resv;
	struct xfs_trans	*tp;
	struct xfs_btree_cur	*rcur = NULL;
	unsigned int		i;
	int			error;

	for (i = 0; i < ri->nextents; i++)
		if (!replay_rui_validate(mp, &ri->map[i]))
			return replay_corrupt("RUI");

	resv = xlog_recover_resv(&M_RES(mp)->tr_itruncate);
	error = libxfs_trans_alloc(mp, &resv, mp->m_rmap_maxlevels, 0,
			XFS_TRANS_RESERVE, &tp);
	if (error)
		return error;

	for (i = 0; i < ri->nextents; i++) {
		struct xfs_map_extent	*map = &ri->map[i];
		struct xfs_rmap_intent	fake = { };

		replay_rui_type(map, &fake.ri_type);
		fake.ri_owner = map->me_owner;
		fake.ri_whichfork = (map->me_flags & XFS_RMAP_EXTENT_ATTR_FORK) ?
				XFS_ATTR_FORK : XFS_DATA_FORK;
		fake.ri_bmap.br_startblock = map->me_startblock;
		fake.ri_bmap.br_startoff = map->me_startoff;
		fake.ri_bmap.br_blockcount = map->me_len;
		fake.ri_bmap.br_state = (map->me_flags & XFS_RMAP_EXTENT_UNWRITTEN) ?
				XFS_EXT_UNWRITTEN : XFS_EXT_NORM;

		fake.ri_pag = libxfs_perag_get(mp,
				XFS_FSB_TO_AGNO(mp, map->me_startblock));
		error = xfs_rmap_finish_one(tp, &fake, &rcur);
		libxfs_perag_put(fake.ri_pag);
		if (error)
			goto abort_error;
	}
	xfs_rmap_finish_one_cleanup(tp, rcur, error);
	return xfs_defer_ops_capture_and_commit(tp, capture_list);

abort_error:
	xfs_rmap_finish_one_cleanup(tp, rcur, error);
	libxfs_trans_cancel(tp);
	return error;
}

/* Compteurs de references (CUI, CUD) */

static int
replay_cui_pass2(
	struct xlog			*log,
	struct list_head		*buffer_list,
	struct xlog_recover_item	*item,
	xfs_lsn_t			lsn)
{
	struct xfs_cui_log_format	*f = item->ri_buf[0].i_addr;
	unsigned int			len = item->ri_buf[0].i_len;
	struct replay_intent		*ri;

	if (len < xfs_cui_log_format_sizeof(0) ||
	    len != xfs_cui_log_format_sizeof(f->cui_nextents))
		return replay_corrupt("CUI");
	ri = replay_intent_add(log, XFS_LI_CUI, f->cui_id, f->cui_nextents,
			sizeof(struct xfs_phys_extent));
	if (!ri)
		return -ENOMEM;
	memcpy(ri->phys, f->cui_extents,
			f->cui_nextents * sizeof(struct xfs_phys_extent));
	return 0;
}

static int
replay_cud_pass2(
	struct xlog			*log,
	struct list_head		*buffer_list,
	struct xlog_recover_item	*item,
	xfs_lsn_t			lsn)
{
	struct xfs_cud_log_format	*f = item->ri_buf[0].i_addr;

	if (item->ri_buf[0].i_len != sizeof(struct xfs_cud_log_format))
		return replay_corrupt("CUD");
	replay_intent_done(log, XFS_LI_CUI, f->cud_cui_id);
	return 0;
}

static bool
replay_cui_validate(
	struct xfs_mount	*mp,
	struct xfs_phys_extent	*pmap)
{
	if (!xfs_has_reflink(mp))
		return false;
	if (pmap->pe_flags & ~XFS_REFCOUNT_EXTENT_FLAGS)
		return false;
	switch (pmap->pe_flags & XFS_REFCOUNT_EXTENT_TYPE_MASK) {
	case XFS_REFCOUNT_INCREASE:
	case XFS_REFCOUNT_DECREASE:
	case XFS_REFCOUNT_ALLOC_COW:
	case XFS_REFCOUNT_FREE_COW:
		break;
	default:
		return false;
	}
	return libxfs_verify_fsbext(mp, pmap->pe_startblock, pmap->pe_len);
}

static int
replay_cui_recover(
	struct xfs_mount	*mp,
	struct replay_intent	*ri,
	struct list_head	*capture_list)
{
	struct xfs_trans_res	resv;
	struct xfs_trans	*tp;
	struct xfs_btree_cur	*rcur = NULL;
	bool			requeue_only = false;
	unsigned int		i;
	int			error;

	for (i = 0; i < ri->nextents; i++)
		if (!replay_cui_validate(mp, &ri->phys[i]))
			return replay_corrupt("CUI");

	resv = xlog_recover_resv(&M_RES(mp)->tr_itruncate);
	error = libxfs_trans_alloc(mp, &resv, mp->m_refc_maxlevels * 2, 0,
			XFS_TRANS_RESERVE, &tp);
	if (error)
		return error;

	for (i = 0; i < ri->nextents; i++) {
		struct xfs_phys_extent		*pmap = &ri->phys[i];
		struct xfs_refcount_intent	fake = { };
		struct xfs_bmbt_irec		irec = { };

		fake.ri_type = pmap->pe_flags & XFS_REFCOUNT_EXTENT_TYPE_MASK;
		fake.ri_startblock = pmap->pe_startblock;
		fake.ri_blockcount = pmap->pe_len;

		if (!requeue_only) {
			fake.ri_pag = libxfs_perag_get(mp,
				XFS_FSB_TO_AGNO(mp, pmap->pe_startblock));
			error = xfs_refcount_finish_one(tp, &fake, &rcur);
			libxfs_perag_put(fake.ri_pag);
		}
		if (error)
			goto abort_error;

		/* Remettre en file ce qui n'est pas termine. */
		if (!fake.ri_blockcount)
			continue;
		irec.br_startblock = fake.ri_startblock;
		irec.br_blockcount = fake.ri_blockcount;
		switch (fake.ri_type) {
		case XFS_REFCOUNT_INCREASE:
			xfs_refcount_increase_extent(tp, &irec);
			break;
		case XFS_REFCOUNT_DECREASE:
			xfs_refcount_decrease_extent(tp, &irec);
			break;
		case XFS_REFCOUNT_ALLOC_COW:
			xfs_refcount_alloc_cow_extent(tp, irec.br_startblock,
					irec.br_blockcount);
			break;
		case XFS_REFCOUNT_FREE_COW:
			xfs_refcount_free_cow_extent(tp, irec.br_startblock,
					irec.br_blockcount);
			break;
		}
		requeue_only = true;
	}
	xfs_refcount_finish_one_cleanup(tp, rcur, error);
	return xfs_defer_ops_capture_and_commit(tp, capture_list);

abort_error:
	xfs_refcount_finish_one_cleanup(tp, rcur, error);
	libxfs_trans_cancel(tp);
	return error;
}

/* Correspondance des fichiers (BUI, BUD) */

static int
replay_bui_pass2(
	struct xlog			*log,
	struct list_head		*buffer_list,
	struct xlog_recover_item	*item,
	xfs_lsn_t			lsn)
{
	struct xfs_bui_log_format	*f = item->ri_buf[0].i_addr;
	unsigned int			len = item->ri_buf[0].i_len;
	struct replay_intent		*ri;

	if (len < xfs_bui_log_format_sizeof(0) ||
	    f->bui_nextents != XFS_BUI_MAX_FAST_EXTENTS ||
	    len != xfs_bui_log_format_sizeof(f->bui_nextents))
		return replay_corrupt("BUI");
	ri = replay_intent_add(log, XFS_LI_BUI, f->bui_id, f->bui_nextents,
			sizeof(struct xfs_map_extent));
	if (!ri)
		return -ENOMEM;
	memcpy(ri->map, f->bui_extents,
			f->bui_nextents * sizeof(struct xfs_map_extent));
	return 0;
}

static int
replay_bud_pass2(
	struct xlog			*log,
	struct list_head		*buffer_list,
	struct xlog_recover_item	*item,
	xfs_lsn_t			lsn)
{
	struct xfs_bud_log_format	*f = item->ri_buf[0].i_addr;

	if (item->ri_buf[0].i_len != sizeof(struct xfs_bud_log_format))
		return replay_corrupt("BUD");
	replay_intent_done(log, XFS_LI_BUI, f->bud_bui_id);
	return 0;
}

static bool
replay_bui_validate(
	struct xfs_mount	*mp,
	struct xfs_map_extent	*map)
{
	if (map->me_flags & ~XFS_BMAP_EXTENT_FLAGS)
		return false;
	switch (map->me_flags & XFS_BMAP_EXTENT_TYPE_MASK) {
	case XFS_BMAP_MAP:
	case XFS_BMAP_UNMAP:
		break;
	default:
		return false;
	}
	if (!libxfs_verify_ino(mp, map->me_owner))
		return false;
	if (!xfs_verify_fileext(mp, map->me_startoff, map->me_len))
		return false;
	return libxfs_verify_fsbext(mp, map->me_startblock, map->me_len);
}

static int
replay_bui_recover(
	struct xfs_mount	*mp,
	struct replay_intent	*ri,
	struct list_head	*capture_list)
{
	struct xfs_map_extent	*map = &ri->map[0];
	struct xfs_bmap_intent	fake = { };
	struct xfs_trans_res	resv;
	struct xfs_trans	*tp;
	struct xfs_inode	*ip;
	int			iext_delta;
	int			error;

	if (!replay_bui_validate(mp, map))
		return replay_corrupt("BUI");

	fake.bi_whichfork = (map->me_flags & XFS_BMAP_EXTENT_ATTR_FORK) ?
			XFS_ATTR_FORK : XFS_DATA_FORK;
	fake.bi_type = map->me_flags & XFS_BMAP_EXTENT_TYPE_MASK;

	error = libxfs_iget(mp, NULL, map->me_owner, 0, &ip);
	if (error)
		return error;

	resv = xlog_recover_resv(&M_RES(mp)->tr_itruncate);
	error = libxfs_trans_alloc(mp, &resv,
			XFS_EXTENTADD_SPACE_RES(mp, XFS_DATA_FORK), 0, 0, &tp);
	if (error)
		goto err_rele;
	libxfs_trans_ijoin(tp, ip, 0);

	if (fake.bi_type == XFS_BMAP_MAP)
		iext_delta = XFS_IEXT_ADD_NOSPLIT_CNT;
	else
		iext_delta = XFS_IEXT_PUNCH_HOLE_CNT;
	error = xfs_iext_count_may_overflow(ip, fake.bi_whichfork, iext_delta);
	if (error == -EFBIG)
		error = xfs_iext_count_upgrade(tp, ip, iext_delta);
	if (error)
		goto err_cancel;

	fake.bi_owner = ip;
	fake.bi_bmap.br_startblock = map->me_startblock;
	fake.bi_bmap.br_startoff = map->me_startoff;
	fake.bi_bmap.br_blockcount = map->me_len;
	fake.bi_bmap.br_state = (map->me_flags & XFS_BMAP_EXTENT_UNWRITTEN) ?
			XFS_EXT_UNWRITTEN : XFS_EXT_NORM;
	fake.bi_pag = libxfs_perag_get(mp,
			XFS_FSB_TO_AGNO(mp, map->me_startblock));
	error = xfs_bmap_finish_one(tp, &fake);
	libxfs_perag_put(fake.bi_pag);
	if (error)
		goto err_cancel;
	if (fake.bi_bmap.br_blockcount > 0)
		xfs_bmap_unmap_extent(tp, ip, &fake.bi_bmap);

	error = xfs_defer_ops_capture_and_commit(tp, capture_list);
	goto err_rele;

err_cancel:
	libxfs_trans_cancel(tp);
err_rele:
	libxfs_irele(ip);
	return error;
}

/* Terminer les operations differees capturees, dans l'ordre. */
static int
replay_finish_defer_ops(
	struct xfs_mount	*mp,
	struct list_head	*capture_list)
{
	struct xfs_defer_capture *dfc, *next;
	struct xfs_trans	*tp;
	int			error;

	list_for_each_entry_safe(dfc, next, capture_list, dfc_list) {
		struct xfs_trans_res	resv = {
			.tr_logres	= dfc->dfc_logres,
			.tr_logcount	= 1,
			.tr_logflags	= XFS_TRANS_PERM_LOG_RES,
		};
		struct xfs_defer_resources dres;

		error = libxfs_trans_alloc(mp, &resv, dfc->dfc_blkres,
				dfc->dfc_rtxres, XFS_TRANS_RESERVE, &tp);
		if (error)
			return error;
		list_del_init(&dfc->dfc_list);
		xfs_defer_ops_continue(dfc, tp, &dres);
		error = libxfs_trans_commit(tp);
		xfs_defer_resources_rele(&dres);
		if (error)
			return error;
	}
	return 0;
}

int
replay_process_intents(
	struct xfs_mount	*mp,
	struct list_head	*intents,
	struct replay_count	*count)
{
	LIST_HEAD(capture_list);
	struct replay_intent	*ri, *n;
	int			error = 0;

	memset(count, 0, sizeof(*count));
	list_for_each_entry_safe(ri, n, intents, list) {
		switch (ri->type) {
		case XFS_LI_EFI:
			error = replay_efi_recover(mp, ri, &capture_list);
			count->free++;
			break;
		case XFS_LI_RUI:
			error = replay_rui_recover(mp, ri, &capture_list);
			count->rmap++;
			break;
		case XFS_LI_CUI:
			error = replay_cui_recover(mp, ri, &capture_list);
			count->refcount++;
			break;
		case XFS_LI_BUI:
			error = replay_bui_recover(mp, ri, &capture_list);
			count->bmap++;
			break;
		default:
			error = -EFSCORRUPTED;
			break;
		}
		if (error)
			return error;
		replay_intent_free(ri);
	}
	return replay_finish_defer_ops(mp, &capture_list);
}

/*
 * Elements non pris en charge : refuses des la premiere passe, avant toute
 * ecriture sur le systeme de fichiers.
 */
static int
replay_unsupported_pass1(
	struct xlog			*log,
	struct xlog_recover_item	*item)
{
	xfs_alert(log->l_mp,
		"journal : element de type 0x%x non pris en charge\n",
		ITEM_TYPE(item));
	return -EOPNOTSUPP;
}

const struct xlog_recover_item_ops xlog_efi_item_ops = {
	.item_type	= XFS_LI_EFI,
	.commit_pass2	= replay_efi_pass2,
};
const struct xlog_recover_item_ops xlog_efd_item_ops = {
	.item_type	= XFS_LI_EFD,
	.commit_pass2	= replay_efd_pass2,
};
const struct xlog_recover_item_ops xlog_rui_item_ops = {
	.item_type	= XFS_LI_RUI,
	.commit_pass2	= replay_rui_pass2,
};
const struct xlog_recover_item_ops xlog_rud_item_ops = {
	.item_type	= XFS_LI_RUD,
	.commit_pass2	= replay_rud_pass2,
};
const struct xlog_recover_item_ops xlog_cui_item_ops = {
	.item_type	= XFS_LI_CUI,
	.commit_pass2	= replay_cui_pass2,
};
const struct xlog_recover_item_ops xlog_cud_item_ops = {
	.item_type	= XFS_LI_CUD,
	.commit_pass2	= replay_cud_pass2,
};
const struct xlog_recover_item_ops xlog_bui_item_ops = {
	.item_type	= XFS_LI_BUI,
	.commit_pass2	= replay_bui_pass2,
};
const struct xlog_recover_item_ops xlog_bud_item_ops = {
	.item_type	= XFS_LI_BUD,
	.commit_pass2	= replay_bud_pass2,
};
const struct xlog_recover_item_ops xlog_attri_item_ops = {
	.item_type	= XFS_LI_ATTRI,
	.commit_pass1	= replay_unsupported_pass1,
};
const struct xlog_recover_item_ops xlog_attrd_item_ops = {
	.item_type	= XFS_LI_ATTRD,
	.commit_pass1	= replay_unsupported_pass1,
};
const struct xlog_recover_item_ops xlog_dquot_item_ops = {
	.item_type	= XFS_LI_DQUOT,
	.commit_pass1	= replay_unsupported_pass1,
};
const struct xlog_recover_item_ops xlog_quotaoff_item_ops = {
	.item_type	= XFS_LI_QUOTAOFF,
	.commit_pass1	= replay_unsupported_pass1,
};
