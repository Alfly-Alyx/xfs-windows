// SPDX-License-Identifier: GPL-2.0
/*
 * Ecriture du contenu des fichiers.
 *
 * Les blocs d'une partie nouvelle ne sont choisis que lorsque son contenu sort du
 * cache : emplacement et contenu entrent ainsi dans le meme lot du journal. Une
 * coupure laisse donc un fichier plus court ou un trou, jamais d'anciennes donnees
 * d'un autre fichier. La place est comptee des l'ecriture dans le cache.
 */
#include "fsd.h"

#define CHUNK		(1U << 20)

/* --- Ce que le coeur demande au disque --- */

int
read_for_core(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	struct vcb	*vcb = ctx;

	return !NT_SUCCESS(disk_read(vcb->target, vcb->sector, buf, len, off));
}

int
write_for_core(void *ctx, const void *buf, uint32_t len, uint64_t off)
{
	struct vcb	*vcb = ctx;
	NTSTATUS	status;

	if (vcb->flags & VCB_LOST)
		return 1;
	status = disk_write(vcb->target, (PVOID)buf, len, off);
	if (status == STATUS_VERIFY_REQUIRED && same_disk(vcb))
		status = disk_write(vcb->target, (PVOID)buf, len, off);
	if (NT_SUCCESS(status) && !off)
		RtlCopyMemory(vcb->super, buf, min(len, vcb->sector));
	return !NT_SUCCESS(status);
}

int
flush_for_core(void *ctx)
{
	struct vcb	*vcb = ctx;

	return (vcb->flags & VCB_LOST) || !NT_SUCCESS(disk_flush(vcb->target));
}

/* --- Tenue a jour des FCB --- */

void
set_sizes(struct fcb *fcb, ULONGLONG size)
{
	fcb->st.size = size;
	fcb->header.AllocationSize.QuadPart = ROUND_UP(size, fcb->vcb->info.block_size);
	fcb->header.FileSize.QuadPart = size;
	fcb->header.ValidDataLength.QuadPart = size;
}

/* Relire ce que le coeur sait, sans perdre ce qui est encore dans le cache. */
void
refresh_stat(struct fcb *fcb)
{
	struct xc_stat	st;

	if (!fcb->ip)
		return;
	xc_getattr(fcb->ip, &st);
	fcb->disk_size = st.size;
	if (fcb->kind == FCB_FILE)
		st.size = fcb->header.FileSize.QuadPart;
	if (fcb->new_times) {
		st.atime = fcb->st.atime;
		st.mtime = fcb->st.mtime;
		st.ctime = fcb->st.ctime;
	}
	fcb->st = st;
}

void
update_free(struct vcb *vcb)
{
	struct xc_info	info;

	if (!vcb->vol)
		return;
	xc_get_info(vcb->vol, &info);
	vcb->info.free_blocks = info.free_blocks;
}

static void
touch(struct fcb *fcb, struct ccb *ccb)
{
	struct xc_time	now;

	time_now(&now);
	fcb->st.ctime = now;
	if (!ccb || !ccb->keep_mtime)
		fcb->st.mtime = now;
	fcb->new_times = TRUE;
	if (ccb)
		ccb->wrote = TRUE;
}

static void
do_save_times(void *arg)
{
	struct fcb	*fcb = arg;

	if (!fcb->ip || !fcb->vcb->writable)
		return;
	if (!xc_setattr(fcb->ip, &fcb->st, XC_SET_ATIME | XC_SET_MTIME | XC_SET_CTIME))
		fcb->new_times = FALSE;
	fcb->vcb->dirty = TRUE;
}

void
save_times(struct fcb *fcb)
{
	if (fcb->new_times)
		core_run(do_save_times, fcb);
}

/* --- Contenu vers le disque --- */

static NTSTATUS
read_old(struct fcb *fcb, PUCHAR to, ULONGLONG off, ULONG len)
{
	struct vcb	*vcb = fcb->vcb;
	struct extent	*e;
	NTSTATUS	status;
	ULONG		run;

	RtlZeroMemory(to, len);
	/* apres la fin, le disque peut contenir n'importe quoi */
	if (off >= fcb->disk_size)
		return STATUS_SUCCESS;
	len = (ULONG)min(len, fcb->disk_size - off);
	while (len) {
		e = find_extent(fcb, off);
		if (!e)
			break;
		run = (ULONG)min(e->off + e->len - off, len);
		if (e->disk >= 0) {
			status = disk_read(vcb->target, vcb->sector, to, run,
					   e->disk + (off - e->off));
			if (!NT_SUCCESS(status))
				return status;
		}
		to += run;
		off += run;
		len -= run;
	}
	return STATUS_SUCCESS;
}

static LONG64
count_blocks(struct fcb *fcb, ULONGLONG off, ULONGLONG end, LONGLONG kind)
{
	ULONGLONG	bytes = 0, stop;
	struct extent	*e;

	while (off < end) {
		e = find_extent(fcb, off);
		if (!e) {			/* apres la derniere partie */
			if (kind == XC_HOLE)
				bytes += end - off;
			break;
		}
		stop = min(e->off + e->len, end);
		if (e->disk == kind)
			bytes += stop - off;
		off = stop;
	}
	return bytes / fcb->vcb->info.block_size;
}

struct store_job {
	struct fcb	*fcb;
	PUCHAR		data;		/* len octets */
	ULONGLONG	off;
	ULONG		len;
	ULONGLONG	valid;		/* fin de ce qui appartient au fichier */
	PUCHAR		blocks;		/* place pour tous les blocs touches */
	NTSTATUS	status;
};

/* Donner des blocs a une partie du fichier, et les remplir. */
static void
do_store(void *arg)
{
	struct store_job	*job = arg;
	struct fcb		*fcb = job->fcb;
	struct vcb		*vcb = fcb->vcb;
	ULONG			bs = vcb->info.block_size;
	ULONGLONG		first = job->off & ~((ULONGLONG)bs - 1), pos, stop;
	ULONGLONG		end = ROUND_UP(job->off + job->len, bs);
	ULONG			before = (ULONG)(job->off - first);
	ULONG			after = (ULONG)(end - (job->off + job->len));
	struct extent		*e;
	LONG64			promised;
	NTSTATUS		status;
	int			error;

	job->status = STATUS_VOLUME_DISMOUNTED;
	if (!fcb->ip || !vcb->vol)
		return;
	/* les blocs entiers sont ecrits : garder ce que l'appelant ne change pas */
	job->status = read_old(fcb, job->blocks, first, before);
	if (NT_SUCCESS(job->status) && after)
		job->status = read_old(fcb, job->blocks + (end - after - first),
				       end - after, after);
	if (!NT_SUCCESS(job->status))
		return;
	RtlCopyMemory(job->blocks + before, job->data, job->len);

	promised = count_blocks(fcb, first, end, DELAYED);
	vcb->dirty = TRUE;
	error = xc_allocate(fcb->ip, job->off, job->valid - job->off);
	job->status = core_status(error);
	if (error && !xc_writable(vcb->vol))
		return;
	/* meme apres un echec, une partie peut avoir recu des blocs : les remplir */
	status = map_load(fcb, fcb->ip, first, ROUND_UP(job->valid, bs));
	if (!NT_SUCCESS(status)) {
		fcb->mapped = FALSE;		/* mieux vaut une erreur que du faux */
		job->status = status;
	}
	InterlockedAdd64(&vcb->reserved, count_blocks(fcb, first, end, DELAYED) - promised);
	for (pos = first; pos < end && fcb->mapped; pos = stop) {
		e = find_extent(fcb, pos);
		if (!e)
			break;
		stop = min(e->off + e->len, end);
		if (e->disk >= 0 &&
		    write_for_core(vcb, job->blocks + (pos - first), (ULONG)(stop - pos),
				   e->disk + (pos - e->off)))
			job->status = STATUS_IO_DEVICE_ERROR;
	}
	refresh_stat(fcb);
	update_free(vcb);
}

/* Par morceaux : le tampon doit rester raisonnable. */
static NTSTATUS
store(struct fcb *fcb, PMDL mdl, ULONGLONG off, ULONG len, ULONGLONG valid)
{
	ULONG			bs = fcb->vcb->info.block_size;
	ULONG			chunk = max(CHUNK, bs), at, run;
	struct store_job	job = { .fcb = fcb };
	PUCHAR			data;
	NTSTATUS		status = STATUS_SUCCESS;

	data = MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
	if (!data)
		return STATUS_INSUFFICIENT_RESOURCES;
	len = (ULONG)min(len, ROUND_UP(valid, fcb->vcb->sector) - off);
	chunk = (ULONG)min(chunk, ROUND_UP(len, bs) + bs);
	/* peu de memoire libre : une ecriture de page doit reussir quand meme */
	while (!(job.blocks = ExAllocatePoolWithTag(NonPagedPoolNx, chunk + bs, TAG_FSD))) {
		if (chunk <= bs)
			return STATUS_INSUFFICIENT_RESOURCES;
		chunk /= 2;
	}
	for (at = 0; at < len && NT_SUCCESS(status); at += run) {
		run = (ULONG)min(len - at, chunk - ((off + at) & (bs - 1)));
		job.data = data + at;
		job.off = off + at;
		job.len = run;
		job.valid = min(off + at + run, valid);
		status = core_run(do_store, &job);
		if (NT_SUCCESS(status))
			status = job.status;
	}
	ExFreePoolWithTag(job.blocks, TAG_FSD);
	return status;
}

/* Tout est-il deja a sa place, sur des blocs a nous seuls ? */
static BOOLEAN
in_place(struct fcb *fcb, ULONGLONG off, ULONGLONG end)
{
	struct extent	*e;

	if (fcb->st.shared || end > fcb->disk_size)
		return FALSE;
	while (off < end) {
		e = find_extent(fcb, off);
		if (!e || e->disk < 0)
			return FALSE;
		off = e->off + e->len;
	}
	return TRUE;
}

struct same_job {
	struct vcb	*vcb;
	BOOLEAN		same;
};

static void
do_same_disk(void *arg)
{
	struct same_job	*job = arg;

	job->same = same_disk(job->vcb);
}

static NTSTATUS
overwrite(struct fcb *fcb, PMDL mdl, ULONGLONG off, ULONG len)
{
	struct vcb	*vcb = fcb->vcb;
	struct same_job	job = { vcb, FALSE };
	struct extent	*e;
	ULONG		at, run;
	NTSTATUS	status = STATUS_SUCCESS;

	for (at = 0; at < len && NT_SUCCESS(status); at += run) {
		if (vcb->flags & VCB_LOST)
			return STATUS_NO_SUCH_DEVICE;
		e = find_extent(fcb, off + at);
		run = (ULONG)min(e->off + e->len - (off + at), min(len - at, CHUNK));
		status = disk_mdl(vcb->target, IRP_MJ_WRITE, mdl, at, run,
				  e->disk + (off + at - e->off), NULL);
		if (status == STATUS_VERIFY_REQUIRED &&
		    NT_SUCCESS(core_run(do_same_disk, &job)) && job.same)
			status = disk_mdl(vcb->target, IRP_MJ_WRITE, mdl, at, run,
					  e->disk + (off + at - e->off), NULL);
	}
	return status;
}

/* off et len : multiples du secteur. Ce qui suit la fin du fichier est ignore. */
NTSTATUS
write_direct(struct fcb *fcb, PMDL mdl, ULONGLONG off, ULONG len)
{
	ULONGLONG	valid;
	NTSTATUS	status = STATUS_SUCCESS;
	BOOLEAN		again = FALSE;

	ExAcquireResourceSharedLite(&fcb->map_lock, TRUE);
	valid = min(off + len, (ULONGLONG)fcb->header.FileSize.QuadPart);
	if (off < valid) {
		if (!fcb->mapped)
			status = STATUS_VOLUME_DISMOUNTED;
		else if (in_place(fcb, off, valid))
			status = overwrite(fcb, mdl, off,
				(ULONG)(ROUND_UP(valid, fcb->vcb->sector) - off));
		else
			again = TRUE;
	}
	ExReleaseResourceLite(&fcb->map_lock);
	if (!again)
		return status;

	ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
	valid = min(off + len, (ULONGLONG)fcb->header.FileSize.QuadPart);
	if (off < valid)
		status = fcb->mapped ? store(fcb, mdl, off, len, valid) :
				STATUS_VOLUME_DISMOUNTED;
	ExReleaseResourceLite(&fcb->map_lock);
	return status;
}

/* --- Place --- */

/* Compter la place des blocs qui manquent, avant de remplir le cache. */
static NTSTATUS
reserve(struct fcb *fcb, ULONGLONG off, ULONG len)
{
	struct vcb	*vcb = fcb->vcb;
	ULONG		bs = vcb->info.block_size;
	ULONGLONG	pos = off & ~((ULONGLONG)bs - 1), end = ROUND_UP(off + len, bs);
	ULONGLONG	stop, keep;
	struct extent	*e;
	LONG64		need;
	NTSTATUS	status = STATUS_SUCCESS;

	ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
	need = count_blocks(fcb, pos, end, XC_HOLE);
	if (!need)
		goto out;
	/* de quoi agrandir les arbres du volume */
	keep = min(vcb->info.total_blocks / 100, 2048);
	if (!fcb->mapped)
		status = STATUS_VOLUME_DISMOUNTED;
	else if ((ULONGLONG)(InterlockedAdd64(&vcb->reserved, need)) + keep >
		 vcb->info.free_blocks)
		status = STATUS_DISK_FULL;
	else
		need = 0;
	if (need) {
		if (status == STATUS_DISK_FULL)
			InterlockedAdd64(&vcb->reserved, -need);
		goto out;
	}
	while (pos < end && NT_SUCCESS(status)) {
		e = find_extent(fcb, pos);
		stop = e ? min(e->off + e->len, end) : end;
		if (!e || e->disk == XC_HOLE) {
			status = map_set(fcb, pos, stop - pos, DELAYED);
			if (!NT_SUCCESS(status))	/* le reste ne sera pas marque */
				InterlockedAdd64(&vcb->reserved,
					-count_blocks(fcb, pos, end, XC_HOLE));
		}
		pos = stop;
	}
out:
	ExReleaseResourceLite(&fcb->map_lock);
	return status;
}

/* --- Taille --- */

struct size_job {
	struct fcb	*fcb;
	ULONGLONG	size;
	int		error;
};

/* Linux peut avoir laisse des blocs, au contenu quelconque, apres la fin. */
static void
do_trim(void *arg)
{
	struct size_job	*job = arg;
	struct fcb	*fcb = job->fcb;
	uint64_t	from = ROUND_UP(fcb->disk_size, fcb->vcb->info.block_size);
	uint64_t	want = 1ULL << 50, len = want;
	int64_t		disk;

	job->error = -EIO;
	if (!fcb->ip)
		return;
	job->error = xc_map(fcb->ip, from, &len, &disk);
	if (!job->error && (disk != XC_HOLE || len < want)) {
		fcb->vcb->dirty = TRUE;
		job->error = xc_truncate(fcb->ip, fcb->disk_size);
		fcb->new_times = TRUE;		/* ce n'est pas une modification */
		update_free(fcb->vcb);
	}
}

static void
do_resize(void *arg)
{
	struct size_job	*job = arg;

	job->error = -EIO;
	if (!job->fcb->ip)
		return;
	job->fcb->vcb->dirty = TRUE;
	job->error = xc_truncate(job->fcb->ip, job->size);
	refresh_stat(job->fcb);
	update_free(job->fcb->vcb);
}

static NTSTATUS
run_size_job(void (*fn)(void *), struct fcb *fcb, ULONGLONG size)
{
	struct size_job	job = { fcb, size, 0 };
	NTSTATUS	status = core_run(fn, &job);

	return NT_SUCCESS(status) ? core_status(job.error) : status;
}

static LONG
expected(NTSTATUS code)
{
	return FsRtlIsNtstatusExpected(code) ? EXCEPTION_EXECUTE_HANDLER :
			EXCEPTION_CONTINUE_SEARCH;
}

/* La fin du fichier recule sur le meme contenu : retour en arriere d'extend(). */
static void
shrink_back(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG size)
{
	set_sizes(fcb, size);
	__try {
		if (CcIsFileCached(file))
			CcSetFileSizes(file, (PCC_FILE_SIZES)&fcb->header.AllocationSize);
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		;	/* le cache garde des pages en trop, sans effet */
	}
}

/*
 * Agrandir, dans le cache seulement. La nouvelle partie doit se lire comme des
 * zeros : seule la fin du dernier bloc peut contenir autre chose.
 */
static NTSTATUS
extend(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG size)
{
	ULONGLONG	old = fcb->header.FileSize.QuadPart;
	LARGE_INTEGER	from, to;
	struct extent	*e = NULL;
	NTSTATUS	status;

	if (!fcb->trimmed) {
		status = run_size_job(do_trim, fcb, 0);
		if (!NT_SUCCESS(status))
			return status;
		fcb->trimmed = TRUE;
	}
	from.QuadPart = old;
	to.QuadPart = min(size, ROUND_UP(old, max(fcb->vcb->info.block_size, PAGE_SIZE)));
	if (from.QuadPart < to.QuadPart) {
		ExAcquireResourceSharedLite(&fcb->map_lock, TRUE);
		e = find_extent(fcb, old);
		if (e && e->disk == XC_HOLE)
			e = NULL;
		ExReleaseResourceLite(&fcb->map_lock);
	}
	set_sizes(fcb, size);
	status = STATUS_SUCCESS;
	__try {
		if (e && !file->PrivateCacheMap)
			CcInitializeCacheMap(file,
				(PCC_FILE_SIZES)&fcb->header.AllocationSize,
				FALSE, &global.cache, fcb);
		if (CcIsFileCached(file))
			CcSetFileSizes(file, (PCC_FILE_SIZES)&fcb->header.AllocationSize);
		if (e)
			CcZeroData(file, &from, &to, TRUE);
	} __except (expected(GetExceptionCode())) {
		status = GetExceptionCode();
	}
	if (!NT_SUCCESS(status))
		shrink_back(fcb, file, old);
	return status;
}

NTSTATUS
set_file_size(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG size)
{
	ULONGLONG	old = fcb->header.FileSize.QuadPart;
	LARGE_INTEGER	now = { .QuadPart = size };
	NTSTATUS	status;

	if (size == old)
		return STATUS_SUCCESS;
	if (size > MAXLONGLONG - (1LL << 32))
		return STATUS_INVALID_PARAMETER;
	if (size > old) {
		status = extend(fcb, file, size);
		if (!NT_SUCCESS(status))
			return status;
		ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
		status = run_size_job(do_resize, fcb, size);
		ExReleaseResourceLite(&fcb->map_lock);
		if (!NT_SUCCESS(status))
			shrink_back(fcb, file, old);
		return status;
	}

	if (!MmCanFileBeTruncated(&fcb->section, &now))
		return STATUS_USER_MAPPED_FILE;
	/* attendre les ecritures de pages en cours avant de rendre leurs blocs */
	ExAcquireResourceExclusiveLite(&fcb->paging, TRUE);
	ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
	set_sizes(fcb, size);
	map_cut(fcb, ROUND_UP(size, fcb->vcb->info.block_size));
	status = STATUS_SUCCESS;
	if (size < fcb->disk_size || !fcb->trimmed)
		status = run_size_job(do_resize, fcb, min(size, fcb->disk_size));
	if (NT_SUCCESS(status))
		fcb->trimmed = TRUE;
	ExReleaseResourceLite(&fcb->map_lock);
	ExReleaseResourceLite(&fcb->paging);
	if (CcIsFileCached(file))
		CcSetFileSizes(file, (PCC_FILE_SIZES)&fcb->header.AllocationSize);
	else if (fcb->section.DataSectionObject)
		CcPurgeCacheSection(&fcb->section, &now, 0, FALSE);
	return status;
}

/* --- IRP_MJ_WRITE --- */

static NTSTATUS
write_cached(struct fcb *fcb, PIRP irp, PFILE_OBJECT file, LARGE_INTEGER off, ULONG len,
	     UCHAR minor)
{
	PVOID	from;

	if (!file->PrivateCacheMap)
		CcInitializeCacheMap(file, (PCC_FILE_SIZES)&fcb->header.AllocationSize,
				     FALSE, &global.cache, fcb);
	if (minor & IRP_MN_MDL) {
		CcPrepareMdlWrite(file, &off, len, &irp->MdlAddress, &irp->IoStatus);
		return irp->IoStatus.Status;
	}
	from = irp->MdlAddress ? MmGetSystemAddressForMdlSafe(irp->MdlAddress,
				NormalPagePriority | MdlMappingNoExecute) :
			irp->UserBuffer;
	if (!from)
		return STATUS_INSUFFICIENT_RESOURCES;
	if (!CcCopyWrite(file, &off, len, TRUE, from))
		return STATUS_UNEXPECTED_IO_ERROR;
	irp->IoStatus.Information = len;
	return STATUS_SUCCESS;
}

/* Le cache ne doit garder ni donnees plus recentes, ni donnees perimees. */
static NTSTATUS
drop_cache(struct fcb *fcb, LARGE_INTEGER off, ULONG len)
{
	IO_STATUS_BLOCK	ios;

	if (!fcb->section.DataSectionObject)
		return STATUS_SUCCESS;
	CcFlushCache(&fcb->section, &off, len, &ios);
	if (!NT_SUCCESS(ios.Status))
		return ios.Status;
	ExAcquireResourceExclusiveLite(&fcb->paging, TRUE);
	ExReleaseResourceLite(&fcb->paging);
	CcPurgeCacheSection(&fcb->section, &off, len, FALSE);
	return STATUS_SUCCESS;
}

static NTSTATUS
write_locked(struct fcb *fcb, PIRP irp, PFILE_OBJECT file, LARGE_INTEGER off, ULONG len,
	     BOOLEAN cached, UCHAR minor)
{
	ULONGLONG	old = fcb->header.FileSize.QuadPart, end = off.QuadPart + len;
	NTSTATUS	status;
	BOOLEAN		done = FALSE;

	status = reserve(fcb, off.QuadPart, len);
	if (NT_SUCCESS(status) && end > old)
		status = extend(fcb, file, end);
	if (!NT_SUCCESS(status))
		return status;
	__try {
		if (cached) {
			status = write_cached(fcb, irp, file, off, len, minor);
		} else {
			status = drop_cache(fcb, off, len);
			if (NT_SUCCESS(status))
				status = write_direct(fcb, irp->MdlAddress,
						      off.QuadPart, len);
			if (NT_SUCCESS(status))
				irp->IoStatus.Information = len;
		}
		done = NT_SUCCESS(status);
	} __finally {
		if (!done && end > old)
			shrink_back(fcb, file, old);
	}
	return status;
}

static NTSTATUS
write_file(struct vcb *vcb, struct fcb *fcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	PFILE_OBJECT	file = sp->FileObject;
	LARGE_INTEGER	off = sp->Parameters.Write.ByteOffset;
	ULONG		len = sp->Parameters.Write.Length;
	BOOLEAN		cached = !(irp->Flags & IRP_NOCACHE);
	BOOLEAN		through = (file->Flags & FO_WRITE_THROUGH) ||
				  (sp->Flags & SL_WRITE_THROUGH);
	IO_STATUS_BLOCK	ios;
	NTSTATUS	status;

	if (irp->Flags & IRP_PAGING_IO) {
		status = write_direct(fcb, irp->MdlAddress, off.QuadPart, len);
		if (NT_SUCCESS(status))
			irp->IoStatus.Information = len;
		return status;
	}
	if (sp->MinorFunction & IRP_MN_COMPLETE) {
		CcMdlWriteComplete(file, &off, irp->MdlAddress);
		irp->MdlAddress = NULL;
		return STATUS_SUCCESS;
	}
	status = check_volume(vcb);
	if (!NT_SUCCESS(status))
		return status;
	if (!vcb->writable)
		return STATUS_MEDIA_WRITE_PROTECTED;
	if (!len)
		return STATUS_SUCCESS;
	if (!cached) {
		if (len & (vcb->sector - 1))
			return STATUS_INVALID_PARAMETER;
		status = lock_user_buffer(irp, len, IoReadAccess);
		if (!NT_SUCCESS(status))
			return status;
	} else {
		/* attendre que le cache ait ecrit une partie de ce qu'il garde */
		CcCanIWrite(file, len, TRUE, FALSE);
	}

	ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
	__try {
		if (off.HighPart == -1 && off.LowPart == FILE_WRITE_TO_END_OF_FILE)
			off = fcb->header.FileSize;
		if (off.QuadPart < 0 || off.QuadPart > MAXLONGLONG - (1LL << 32) ||
		    (!cached && (off.QuadPart & (vcb->sector - 1))))
			status = STATUS_INVALID_PARAMETER;
		else if (!FsRtlCheckLockForWriteAccess(fcb->lock, irp))
			status = STATUS_FILE_LOCK_CONFLICT;
		else
			status = write_locked(fcb, irp, file, off, len, cached,
					      sp->MinorFunction);
		if (NT_SUCCESS(status)) {
			touch(fcb, CCB(file));
			if (through && cached) {
				CcFlushCache(&fcb->section, &off, len, &ios);
				status = ios.Status;
			}
		}
	} __finally {
		ExReleaseResourceLite(&fcb->resource);
	}
	if (NT_SUCCESS(status) && through) {
		save_times(fcb);
		status = commit(vcb, TRUE);
	}
	if (NT_SUCCESS(status) && (file->Flags & FO_SYNCHRONOUS_IO))
		file->CurrentByteOffset.QuadPart = off.QuadPart +
				irp->IoStatus.Information;
	return status;
}

/*
 * Un outil de formatage ecrit sur le volume lui-meme, verrouille ou demonte. Ce
 * que le coeur a lu devient alors perime.
 */
static NTSTATUS
write_volume(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	PFILE_OBJECT	file = sp->FileObject;
	ULONGLONG	off = sp->Parameters.Write.ByteOffset.QuadPart;
	ULONG		len = sp->Parameters.Write.Length;
	NTSTATUS	status = STATUS_SUCCESS;

	if ((LONGLONG)off < 0)
		return STATUS_INVALID_PARAMETER;
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	if (!(vcb->flags & VCB_DISMOUNTED) && vcb->locker != file)
		status = STATUS_ACCESS_DENIED;
	else
		vcb->flags |= VCB_REWRITTEN;
	ExReleaseResourceLite(&vcb->lock);
	if (!NT_SUCCESS(status))
		return status;

	if ((off | len) & (vcb->sector - 1))
		return STATUS_INVALID_PARAMETER;
	if (off >= vcb->size)
		return STATUS_DISK_FULL;
	len = (ULONG)min(len, vcb->size - off);
	if (!len)
		return STATUS_SUCCESS;
	status = lock_user_buffer(irp, len, IoReadAccess);
	if (NT_SUCCESS(status))
		status = disk_mdl(vcb->target, IRP_MJ_WRITE, irp->MdlAddress, 0, len, off,
				  &irp->IoStatus.Information);
	if (NT_SUCCESS(status) && (file->Flags & FO_SYNCHRONOUS_IO))
		file->CurrentByteOffset.QuadPart = off + irp->IoStatus.Information;
	return status;
}

NTSTATUS
fsd_write(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	struct fcb		*fcb;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device || !sp->FileObject || !(fcb = FCB(sp->FileObject)))
		return STATUS_INVALID_DEVICE_REQUEST;
	switch (fcb->kind) {
	case FCB_VOLUME:	return write_volume(fcb->vcb, irp, sp);
	case FCB_FILE:		return write_file(fcb->vcb, fcb, irp, sp);
	default:		return STATUS_INVALID_DEVICE_REQUEST;
	}
}

/* --- Tout mettre sur le disque --- */

/* fcb->resource exclusif */
NTSTATUS
flush_file(struct fcb *fcb)
{
	IO_STATUS_BLOCK	ios = { .Status = STATUS_SUCCESS };

	if (fcb->section.DataSectionObject)
		CcFlushCache(&fcb->section, NULL, 0, &ios);
	save_times(fcb);
	return ios.Status;
}

NTSTATUS
flush_volume(struct vcb *vcb)
{
	NTSTATUS	status = STATUS_SUCCESS, one;
	PLIST_ENTRY	e, next;
	struct fcb	*fcb;

	if (!vcb->writable || (vcb->flags & VCB_LOST))
		return STATUS_SUCCESS;
	for (e = vcb->fcbs.Flink; e != &vcb->fcbs; e = next) {
		fcb = CONTAINING_RECORD(e, struct fcb, link);
		fcb->opens++;
		if (fcb->kind == FCB_FILE) {
			ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
			one = flush_file(fcb);
			ExReleaseResourceLite(&fcb->resource);
			if (!NT_SUCCESS(one))
				status = one;
		}
		next = e->Flink;
		put_fcb(fcb);
	}
	return status;
}

struct commit_job {
	struct vcb	*vcb;
	int		error;
};

static void
do_commit(void *arg)
{
	struct commit_job	*job = arg;

	job->error = 0;
	if (!job->vcb->vol || !job->vcb->writable)
		return;
	job->vcb->dirty = FALSE;
	job->error = xc_commit(job->vcb->vol);
	if (!job->error)
		trim_freed(job->vcb);
}

/* Journaliser ce que le coeur a modifie ; to_disk : et que le disque l'ait garde. */
NTSTATUS
commit(struct vcb *vcb, BOOLEAN to_disk)
{
	struct commit_job	job = { vcb, 0 };
	NTSTATUS		status = core_run(do_commit, &job);

	if (NT_SUCCESS(status))
		status = core_status(job.error);
	if (NT_SUCCESS(status) && to_disk && !(vcb->flags & VCB_LOST))
		status = disk_flush(vcb->target);
	return status;
}

NTSTATUS
fsd_flush(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	struct vcb		*vcb = dev->DeviceExtension;
	NTSTATUS		status, last;
	struct fcb		*fcb;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device || !(fcb = FCB(sp->FileObject)))
		return STATUS_SUCCESS;
	if (fcb->kind == FCB_VOLUME && (vcb->flags & (VCB_LOCKED | VCB_DISMOUNTED)))
		return disk_flush(vcb->target);		/* apres un formatage */
	if (!vcb->writable)
		return STATUS_SUCCESS;
	status = check_volume(vcb);
	if (!NT_SUCCESS(status))
		return status;
	if (fcb->kind == FCB_VOLUME) {
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		status = flush_volume(vcb);
		ExReleaseResourceLite(&vcb->lock);
	} else if (fcb->kind == FCB_FILE) {
		ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
		status = flush_file(fcb);
		ExReleaseResourceLite(&fcb->resource);
	}
	last = commit(vcb, TRUE);
	return NT_SUCCESS(status) ? last : status;
}

/* Windows s'arrete : derniere occasion. */
NTSTATUS
fsd_shutdown(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PLIST_ENTRY	e;
	struct vcb	*vcb;

	UNREFERENCED_PARAMETER(dev);
	UNREFERENCED_PARAMETER(irp);
	UNREFERENCED_PARAMETER(sent);
	ExAcquireResourceSharedLite(&global.lock, TRUE);
	for (e = global.vcbs.Flink; e != &global.vcbs; e = e->Flink) {
		vcb = CONTAINING_RECORD(e, struct vcb, link);
		if (!vcb->writable)
			continue;
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		flush_volume(vcb);
		commit(vcb, TRUE);
		ExReleaseResourceLite(&vcb->lock);
	}
	ExReleaseResourceLite(&global.lock);
	return STATUS_SUCCESS;
}

/* --- Tache de fond : fermetures remises a plus tard, journal chaque seconde --- */

static struct ccb *
next_close(void)
{
	struct ccb	*ccb = NULL;

	ExAcquireFastMutex(&global.closes_lock);
	if (!IsListEmpty(&global.closes))
		ccb = CONTAINING_RECORD(RemoveHeadList(&global.closes), struct ccb,
					closing);
	ExReleaseFastMutex(&global.closes_lock);
	return ccb;
}

static void
finish_closes(void)
{
	struct ccb	*ccb;
	struct vcb	*vcb;
	BOOLEAN		last;

	while ((ccb = next_close())) {
		vcb = ccb->fcb->vcb;
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		finish_close(ccb);
		last = !vcb->opens && (vcb->flags & VCB_DISMOUNTED);
		ExReleaseResourceLite(&vcb->lock);
		if (last)
			try_delete_vcb(vcb, 0);
	}
}

static void
commit_all(void)
{
	PLIST_ENTRY	e;
	struct vcb	*vcb;

	ExAcquireResourceSharedLite(&global.lock, TRUE);
	for (e = global.vcbs.Flink; e != &global.vcbs; e = e->Flink) {
		vcb = CONTAINING_RECORD(e, struct vcb, link);
		if (vcb->dirty)
			commit(vcb, !!(vcb->flags & VCB_HOTPLUG));
	}
	ExReleaseResourceLite(&global.lock);
}

static VOID NTAPI
background(PVOID arg)
{
	LARGE_INTEGER	second = { .QuadPart = -10000000LL };

	UNREFERENCED_PARAMETER(arg);
	for (;;) {
		KeWaitForSingleObject(&global.wake, Executive, KernelMode, FALSE, &second);
		FsRtlEnterFileSystem();
		finish_closes();
		commit_all();
		FsRtlExitFileSystem();
	}
}

NTSTATUS
background_start(void)
{
	NTSTATUS	status;
	HANDLE		thread;

	status = PsCreateSystemThread(&thread, THREAD_ALL_ACCESS, NULL, NULL, NULL,
				      background, NULL);
	if (NT_SUCCESS(status))
		ZwClose(thread);
	return status;
}
