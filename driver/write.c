// SPDX-License-Identifier: GPL-2.0
/*
 * Writing the content of files.
 *
 * The blocks of a new part are only chosen when its content leaves the cache: location and
 * content thus go into the same journal batch. A power cut therefore leaves a shorter file
 * or a hole, never old data of another file. The space is counted as soon as the cache is
 * written.
 */
#include "fsd.h"

#define CHUNK		(1U << 20)

/* --- What the core asks from the disk --- */

int
read_for_core(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	struct vcb	*vcb = ctx;
	LARGE_INTEGER	pause = { .QuadPart = -500000 };	/* 50 ms */
	NTSTATUS	status;
	ULONG		i;

	/* in the middle of a change, a single refusal would leave the volume read-only: insist a little */
	for (i = 0; ; i++) {
		status = vol_read(vcb, vcb->sector, buf, len, off);
		if (NT_SUCCESS(status) || i == 2 || status == STATUS_NO_SUCH_DEVICE ||
		    status == STATUS_INSUFFICIENT_RESOURCES || (vcb->flags & VCB_LOST))
			return !NT_SUCCESS(status);
		KeDelayExecutionThread(KernelMode, FALSE, &pause);
	}
}

int
write_for_core(void *ctx, const void *buf, uint32_t len, uint64_t off)
{
	struct vcb	*vcb = ctx;
	NTSTATUS	status;

	/* locked: a repair tool is at work, and the core is closed */
	if (vcb->suspect || (vcb->flags & (VCB_LOST | VCB_LOCKED)))
		return 1;
	status = vol_write(vcb, (PVOID)buf, len, off);
	if (status == STATUS_VERIFY_REQUIRED && same_disk(vcb))
		status = vol_write(vcb, (PVOID)buf, len, off);
	if (NT_SUCCESS(status) && !off)
		RtlCopyMemory(vcb->super, buf, min(len, vcb->sector));
	return !NT_SUCCESS(status);
}

int
flush_for_core(void *ctx)
{
	struct vcb	*vcb = ctx;

	return (vcb->flags & VCB_LOST) || !NT_SUCCESS(vol_flush(vcb));
}

/* --- Keeping the FCBs up to date --- */

void
set_sizes(struct fcb *fcb, ULONGLONG size)
{
	fcb->st.size = size;
	fcb->header.AllocationSize.QuadPart = ROUND_UP(size, fcb->vcb->info.block_size);
	fcb->header.FileSize.QuadPart = size;
	fcb->header.ValidDataLength.QuadPart = size;
}

/* Read again what the core knows, without losing what is still in the cache. */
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
	fcb->told_lost = FALSE;
	if (ccb)
		ccb->wrote = TRUE;
}

struct times_job {
	struct fcb	*fcb;
	BOOLEAN		no_memory;
};

static void
do_save_times(void *arg)
{
	struct times_job	*job = arg;
	struct fcb		*fcb = job->fcb;
	int			error;

	job->no_memory = FALSE;
	if (!fcb->ip || !fcb->vcb->writable)
		return;
	error = xc_setattr(fcb->ip, &fcb->st, XC_SET_ATIME | XC_SET_MTIME | XC_SET_CTIME);
	if (!error)
		fcb->new_times = FALSE;
	job->no_memory = xc_error(error) == XC_NO_MEMORY;
	fcb->vcb->dirty = TRUE;
}

/* FALSE: no memory is left, the dates stay to be written. */
BOOLEAN
save_times(struct fcb *fcb)
{
	struct times_job	job = { fcb, TRUE };	/* the core may not even be called */

	if (!fcb->new_times)
		return TRUE;
	core_run(do_save_times, &job);
	if (job.no_memory)
		fcb->waiting = fcb->vcb->waiting = TRUE;
	return !job.no_memory;
}

/* --- Content to the disk --- */

static NTSTATUS
read_old(struct fcb *fcb, PUCHAR to, ULONGLONG off, ULONG len)
{
	struct vcb	*vcb = fcb->vcb;
	struct extent	*e;
	NTSTATUS	status;
	ULONG		run;

	RtlZeroMemory(to, len);
	/* after the end, the disk can contain anything */
	if (off >= fcb->disk_size)
		return STATUS_SUCCESS;
	len = (ULONG)min(len, fcb->disk_size - off);
	while (len) {
		e = find_extent(fcb, off);
		if (!e)
			break;
		run = (ULONG)min(e->off + e->len - off, len);
		if (e->disk >= 0) {
			status = vol_read(vcb, vcb->sector, to, run,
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

/*
 * What always stays free, as Linux does: enough to grow the trees of the volume, and to delete a name
 * or cut a file on a full volume, which can take a block before it gives others back.
 */
LONG64
spare_blocks(struct vcb *vcb)
{
	return min(vcb->info.total_blocks / 100, 2048);
}

ULONGLONG
free_for_users(struct vcb *vcb)
{
	LONG64	kept = max(vcb->reserved - vcb->held, 0) + spare_blocks(vcb);

	return vcb->info.free_blocks - min(vcb->info.free_blocks, (ULONGLONG)kept);
}

/*
 * With that many blocks promised, is there room? The worst case, a piece per block, makes the tree
 * of the file grow: 32 bytes for each, as its blocks can be half empty. The core counts the same.
 */
BOOLEAN
room_for(struct vcb *vcb, LONG64 promised)
{
	return promised + promised * 32 / vcb->info.block_size + spare_blocks(vcb) <=
		(LONG64)vcb->info.free_blocks;
}

static LONG64
count_blocks(struct fcb *fcb, ULONGLONG off, ULONGLONG end, LONGLONG kind)
{
	ULONGLONG	bytes = 0, stop;
	struct extent	*e;

	while (off < end) {
		e = find_extent(fcb, off);
		if (!e) {			/* after the last part */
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
	PUCHAR		data;		/* len bytes */
	ULONGLONG	off;
	ULONG		len;
	ULONGLONG	valid;		/* end of what belongs to the file */
	PUCHAR		blocks;		/* room for all the blocks involved */
	NTSTATUS	status;
};

/* On the disk, or negative */
static LONGLONG
place(struct fcb *fcb, ULONGLONG off)
{
	struct extent	*e = find_extent(fcb, off);

	return !e ? XC_HOLE : e->disk < 0 ? e->disk : e->disk + (LONGLONG)(off - e->off);
}

/*
 * How much from off (first byte of a block) is of the same kind: a hole, promised blocks, or a
 * single piece on the disk. After a failure, do_store() can then undo it as a whole.
 */
static ULONG
same_kind(struct fcb *fcb, ULONGLONG off, ULONG len)
{
	struct extent	*e = find_extent(fcb, off);
	ULONGLONG	at = off;
	LONGLONG	kind;

	if (e && e->disk >= 0)
		return (ULONG)min(e->off + e->len - off, len);
	kind = e ? e->disk : XC_HOLE;
	while (at < off + len && (e = find_extent(fcb, at)) && e->disk == kind)
		at = e->off + e->len;
	return e || kind != XC_HOLE ? (ULONG)min(at - off, len) : len;
}

static BOOLEAN
all_zero(const UCHAR *p, ULONG len)
{
	return !*p && RtlCompareMemory(p, p + 1, len - 1) == len - 1;
}

/* Give blocks to a part of the file of a single kind, and fill them. */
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
	ULONGLONG		size = fcb->disk_size;
	LONGLONG		was = place(fcb, first);
	BOOLEAN			own;
	int			error;

	job->status = STATUS_VOLUME_DISMOUNTED;
	if (!fcb->ip || !vcb->vol)
		return;
	/* whole blocks are written: keep what the caller does not change */
	job->status = read_old(fcb, job->blocks, first, before);
	if (NT_SUCCESS(job->status) && after)
		job->status = read_old(fcb, job->blocks + (end - after - first),
				       end - after, after);
	if (!NT_SUCCESS(job->status))
		return;
	RtlCopyMemory(job->blocks + before, job->data, job->len);

	promised = count_blocks(fcb, first, end, DELAYED);
	vcb->dirty = TRUE;
	/*
	 * The cache writes whole pages: blocks of a hole come with their neighbours. Nobody reserved
	 * them and they remain a hole, which costs nothing and can't fail on a full volume.
	 */
	if (was == XC_HOLE && !promised && all_zero(job->blocks, (ULONG)(end - first))) {
		if (job->valid > size) {
			job->status = core_status(xc_truncate(fcb->ip, job->valid));
			refresh_stat(fcb);
			update_free(vcb);
		}
		return;
	}
	/* what has its own place takes no block: it must not fail because the others are promised */
	/* and its location must be known afterwards: no error is possible any more */
	job->status = STATUS_INSUFFICIENT_RESOURCES;
	if (!map_room(fcb, (ULONG)((end - first) / bs)))
		return;
	own = was >= 0 && !(fcb->st.shared && xc_is_shared(fcb->ip, first, end - first));
	error = xc_allocate(fcb->ip, job->off, job->valid - job->off,
			    own ? XC_ALL_PROMISED : promised + fcb->copies);
	job->status = core_status(error);
	if (job->status == STATUS_INSUFFICIENT_RESOURCES ||	/* not begun */
	    (error && !xc_writable(vcb->vol)))
		return;
	/* even after a failure, a part may have received blocks: fill them */
	status = map_load(fcb, fcb->ip, first, ROUND_UP(job->valid, bs));
	if (!NT_SUCCESS(status)) {
		fcb->mapped = FALSE;		/* an error is better than wrong data */
		job->status = status;
	}
	for (pos = first; pos < end && fcb->mapped; pos = stop) {
		e = find_extent(fcb, pos);
		if (!e)
			break;
		stop = min(e->off + e->len, end);
		if (error && fcb->st.shared && was >= 0) {
			/* no room for a copy: the blocks that did not move can be those of the other file */
			stop = min(stop, pos + bs);
			if (e->disk + (LONGLONG)(pos - e->off) == was + (LONGLONG)(pos - first))
				continue;
		}
		if (e->disk >= 0 &&
		    write_for_core(vcb, job->blocks + (pos - first), (ULONG)(stop - pos),
				   e->disk + (pos - e->off)))
			job->status = STATUS_IO_DEVICE_ERROR;
	}
	if (job->status == STATUS_IO_DEVICE_ERROR && fcb->mapped) {
		/* the new blocks still have the content of a deleted file: give them back */
		if (xc_take_back(fcb->ip, first, place(fcb, first) == was ? 0 : end - first, size) ||
		    !NT_SUCCESS(map_load(fcb, fcb->ip, first, ROUND_UP(job->valid, bs))))
			fcb->mapped = FALSE;
	}
	InterlockedAdd64(&vcb->reserved, count_blocks(fcb, first, end, DELAYED) - promised);
	refresh_stat(fcb);
	update_free(vcb);
}

/* In pieces: the buffer must stay reasonable. */
static NTSTATUS
store(struct fcb *fcb, PMDL mdl, ULONGLONG off, ULONG len, ULONGLONG valid)
{
	ULONG			bs = fcb->vcb->info.block_size;
	ULONG			chunk = max(CHUNK, bs), at, run, skip;
	struct store_job	job = { .fcb = fcb };
	PUCHAR			data;
	NTSTATUS		status = STATUS_SUCCESS;

	data = MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
	if (!data)
		return STATUS_INSUFFICIENT_RESOURCES;
	len = (ULONG)min(len, ROUND_UP(valid, fcb->vcb->sector) - off);
	chunk = (ULONG)min(chunk, ROUND_UP(len, bs) + bs);
	/* little free memory: a paging write must succeed all the same */
	while (!(job.blocks = ExAllocatePoolWithTag(NonPagedPoolNx, chunk + bs, TAG_FSD))) {
		if (chunk <= bs)
			return STATUS_INSUFFICIENT_RESOURCES;
		chunk /= 2;
	}
	for (at = 0; at < len && NT_SUCCESS(status); at += run) {
		skip = (ULONG)((off + at) & (bs - 1));
		run = min(len - at, chunk - skip);
		run = same_kind(fcb, off + at - skip, skip + run) - skip;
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

/* Is everything already in its place, on blocks that are ours alone? */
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

NTSTATUS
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
		if (vcb->flags & VCB_LOCKED)
			return STATUS_ACCESS_DENIED;
		e = find_extent(fcb, off + at);
		run = (ULONG)min(e->off + e->len - (off + at), min(len - at, CHUNK));
		status = vol_mdl(vcb, IRP_MJ_WRITE, mdl, at, run,
				  e->disk + (off + at - e->off), NULL);
		if (status == STATUS_VERIFY_REQUIRED &&
		    NT_SUCCESS(core_run(do_same_disk, &job)) && job.same)
			status = vol_mdl(vcb, IRP_MJ_WRITE, mdl, at, run,
					  e->disk + (off + at - e->off), NULL);
	}
	return status;
}

/* off and len: multiples of the sector. What follows the end of the file is ignored. */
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

/* --- Space --- */

/* Count the space of the missing blocks, before filling the cache. */
static NTSTATUS
reserve(struct fcb *fcb, ULONGLONG off, ULONG len)
{
	struct vcb	*vcb = fcb->vcb;
	ULONG		bs = vcb->info.block_size;
	ULONGLONG	pos = off & ~((ULONGLONG)bs - 1), end = ROUND_UP(off + len, bs);
	ULONGLONG	stop;
	struct extent	*e;
	LONG64		need;
	NTSTATUS	status = STATUS_SUCCESS;

	ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
	need = count_blocks(fcb, pos, end, XC_HOLE);
	if (!need)
		goto out;
	if (!fcb->mapped)
		status = STATUS_VOLUME_DISMOUNTED;
	else if (!room_for(vcb, InterlockedAdd64(&vcb->reserved, need)))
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
			if (!NT_SUCCESS(status))	/* the rest will not be marked */
				InterlockedAdd64(&vcb->reserved,
					-count_blocks(fcb, pos, end, XC_HOLE));
		}
		pos = stop;
	}
out:
	ExReleaseResourceLite(&fcb->map_lock);
	return status;
}

struct shared_job {
	struct fcb	*fcb;
	ULONGLONG	off, end;
	int		shared;
};

static void
do_is_shared(void *arg)
{
	struct shared_job	*job = arg;

	job->shared = -EIO;
	if (job->fcb->ip && job->fcb->vcb->vol)
		job->shared = xc_is_shared(job->fcb->ip, job->off, job->end - job->off);
}

/*
 * Linux can have copied the file without copying its blocks (cp --reflink). A write then needs new
 * ones, although the file already has its place: count them in fcb->copies until the content is on
 * the disk. Afterwards they are no longer shared.
 */
static NTSTATUS
reserve_copies(struct fcb *fcb, ULONGLONG off, ULONGLONG end)
{
	struct vcb		*vcb = fcb->vcb;
	ULONG			bs = vcb->info.block_size;
	struct shared_job	job = { fcb, off & ~((ULONGLONG)bs - 1), ROUND_UP(end, bs), 0 };
	LONG64			need;
	NTSTATUS		status;

	if (!fcb->st.shared)
		return STATUS_SUCCESS;
	job.end = min(job.end, ROUND_UP(fcb->disk_size, bs));
	if (job.off >= job.end)
		return STATUS_SUCCESS;
	status = core_run(do_is_shared, &job);
	if (!NT_SUCCESS(status) || !job.shared)
		return status;
	if (job.shared < 0)
		return core_status(job.shared);
	need = (job.end - job.off) / bs;
	if (!room_for(vcb, InterlockedAdd64(&vcb->reserved, need))) {
		InterlockedAdd64(&vcb->reserved, -need);
		return STATUS_DISK_FULL;
	}
	fcb->copies = need;
	return STATUS_SUCCESS;
}

static void
release_copies(struct fcb *fcb)
{
	InterlockedAdd64(&fcb->vcb->reserved, -fcb->copies);
	fcb->copies = 0;
}

/*
 * A TRIM in progress holds free blocks for a moment: a write that only fits with them waits for
 * it, without any lock. Not forever, because BitLocker can be the one that keeps the TRIM waiting.
 */
static void
wait_for_held(struct vcb *vcb, ULONG len)
{
	LARGE_INTEGER	most = { .QuadPart = -10 * 10000000LL };

	if (vcb->held && !room_for(vcb, vcb->reserved + len / vcb->info.block_size + 2))
		KeWaitForSingleObject(&vcb->trim_idle, Executive, KernelMode, FALSE, &most);
}

/* --- Size --- */

struct size_job {
	struct fcb	*fcb;
	ULONGLONG	size;
	int		error;
};

/* Linux may have left blocks, with any content, after the end. */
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
		fcb->new_times = TRUE;		/* this is not a change */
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

static void
do_forget_growth(void *arg)
{
	struct size_job	*job = arg;

	job->error = 0;
	if (!job->fcb->ip || !job->fcb->vcb->vol)
		return;
	xc_forget_growth(job->fcb->ip, job->size);
	refresh_stat(job->fcb);
}

/* The end of the file moves back over the same content: undo extend(). */
static void
shrink_back(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG size)
{
	set_sizes(fcb, size);
	__try {
		if (CcIsFileCached(file))
			CcSetFileSizes(file, (PCC_FILE_SIZES)&fcb->header.AllocationSize);
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		;	/* the cache keeps extra pages, without effect */
	}
}

/* A write that made the file longer has failed. fcb->resource exclusive */
static void
undo_growth(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG old)
{
	shrink_back(fcb, file, old);
	/* what was already added on the disk */
	ExAcquireResourceExclusiveLite(&fcb->paging, TRUE);
	ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
	map_cut(fcb, ROUND_UP(old, fcb->vcb->info.block_size));
	if (fcb->disk_size > old && !NT_SUCCESS(run_size_job(do_resize, fcb, old)))
		run_size_job(do_forget_growth, fcb, old);
	ExReleaseResourceLite(&fcb->map_lock);
	ExReleaseResourceLite(&fcb->paging);
}

/*
 * Zeros in the cache, from the end of the content to the end of its block and of its page: nothing
 * else can contain something. Also on the disk, if there is something there.
 * Not CcZeroData(): it is made for what was never written, and Windows Server 2022 and 2025 sometimes
 * leave the old content in the page.
 */
static NTSTATUS
clean_end(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG from, ULONGLONG end, BOOLEAN on_disk)
{
	static const UCHAR	zeros[PAGE_SIZE];
	LARGE_INTEGER	at = { .QuadPart = from };
	IO_STATUS_BLOCK	ios;
	ULONG		run;

	for (; at.QuadPart < (LONGLONG)end; at.QuadPart += run) {
		run = (ULONG)min(end - at.QuadPart, PAGE_SIZE - (at.QuadPart & (PAGE_SIZE - 1)));
		CcCopyWrite(file, &at, run, TRUE, (PVOID)zeros);
	}
	if (!on_disk)
		return STATUS_SUCCESS;
	at.QuadPart = from;
	CcFlushCache(&fcb->section, &at, (ULONG)(end - from), &ios);
	return ios.Status;
}

/* Can something else than zeros follow byte `at`, up to the end of its page? */
static BOOLEAN
may_follow(struct fcb *fcb, ULONGLONG at, BOOLEAN *on_disk)
{
	struct extent	*e;
	BOOLEAN		some;

	ExAcquireResourceSharedLite(&fcb->map_lock, TRUE);
	e = find_extent(fcb, at);
	*on_disk = e && e->disk >= 0;
	some = (e && e->disk != XC_HOLE) || fcb->section.DataSectionObject;
	ExReleaseResourceLite(&fcb->map_lock);
	return some;
}

#define END_OF_PAGE(fcb, at)	ROUND_UP(at, max((fcb)->vcb->info.block_size, PAGE_SIZE))

/*
 * Grow, in the cache only. What lies between the old end and `start`, where new data begins, must
 * read as zeros.
 * mapping: Windows is creating the section of the file (CreateFileMapping). To open the cache would
 * wait for that same section, for ever: only tell the new size. cut_end() has already cleaned the file.
 */
static NTSTATUS
extend(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG start, ULONGLONG size, BOOLEAN mapping)
{
	ULONGLONG	old = fcb->header.FileSize.QuadPart, end = min(start, END_OF_PAGE(fcb, old));
	BOOLEAN		clean = FALSE, on_disk = FALSE;
	NTSTATUS	status;

	if (!fcb->trimmed) {
		status = run_size_job(do_trim, fcb, 0);
		if (!NT_SUCCESS(status))
			return status;
		fcb->trimmed = TRUE;
	}
	if (old < end && !mapping)
		clean = may_follow(fcb, old, &on_disk);
	set_sizes(fcb, size);
	status = STATUS_SUCCESS;
	__try {
		if (clean && !file->PrivateCacheMap)
			start_cache(fcb, file);
		if (CcIsFileCached(file))
			CcSetFileSizes(file, (PCC_FILE_SIZES)&fcb->header.AllocationSize);
		/* before the journal says that the file is longer: the power can fail in between */
		if (clean)
			status = clean_end(fcb, file, old, end, on_disk);
	} __except (expected(GetExceptionCode())) {
		status = GetExceptionCode();
	}
	if (!NT_SUCCESS(status))
		shrink_back(fcb, file, old);
	return status;
}

/*
 * The file is going to end at `size`, inside a page: what follows becomes zeros while it still belongs
 * to the file, because nobody writes it afterwards. Without memory, nothing is changed. Another failure
 * does not matter: a full or damaged disk must not keep a file from getting shorter, and extend() does
 * it too.
 */
static NTSTATUS
cut_end(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG size)
{
	ULONGLONG	end = min((ULONGLONG)fcb->header.FileSize.QuadPart, END_OF_PAGE(fcb, size));
	BOOLEAN		on_disk;
	NTSTATUS	status = STATUS_SUCCESS;

	if (size >= end || !may_follow(fcb, size, &on_disk) ||
	    !NT_SUCCESS(reserve_copies(fcb, size, end)))
		return STATUS_SUCCESS;
	__try {
		if (!file->PrivateCacheMap)
			start_cache(fcb, file);
		clean_end(fcb, file, size, end, on_disk);
	} __except (expected(GetExceptionCode())) {
		status = GetExceptionCode();
	}
	release_copies(fcb);
	return status == STATUS_INSUFFICIENT_RESOURCES ? status : STATUS_SUCCESS;
}

NTSTATUS
set_file_size(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG size, BOOLEAN mapping)
{
	ULONGLONG	old = fcb->header.FileSize.QuadPart;
	LARGE_INTEGER	now = { .QuadPart = size };
	NTSTATUS	status;

	if (size == old)
		return STATUS_SUCCESS;
	if (size > MAXLONGLONG - (1LL << 32))
		return STATUS_INVALID_PARAMETER;
	if (size > old) {
		status = reserve_copies(fcb, old, min(size, END_OF_PAGE(fcb, old)));
		if (!NT_SUCCESS(status))
			return status;
		status = extend(fcb, file, size, size, mapping);
		release_copies(fcb);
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
	status = cut_end(fcb, file, size);
	if (!NT_SUCCESS(status))
		return status;
	/* wait for the current paging writes before giving their blocks back */
	ExAcquireResourceExclusiveLite(&fcb->paging, TRUE);
	ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
	status = STATUS_SUCCESS;
	/* also when it grows on the disk: no write may be left to bring it to this size */
	if (size != fcb->disk_size || !fcb->trimmed)
		status = run_size_job(do_resize, fcb, size);
	if (status == STATUS_INSUFFICIENT_RESOURCES) {		/* nothing is changed */
		ExReleaseResourceLite(&fcb->map_lock);
		ExReleaseResourceLite(&fcb->paging);
		return status;
	}
	set_sizes(fcb, size);
	map_cut(fcb, ROUND_UP(size, fcb->vcb->info.block_size));
	if (NT_SUCCESS(status))
		fcb->trimmed = TRUE;
	ExReleaseResourceLite(&fcb->map_lock);
	ExReleaseResourceLite(&fcb->paging);
	if (CcIsFileCached(file))
		CcSetFileSizes(file, (PCC_FILE_SIZES)&fcb->header.AllocationSize);
	else
		purge_file(fcb, size, old, soon());
	return status;
}

/* --- IRP_MJ_WRITE --- */

static NTSTATUS
write_cached(struct fcb *fcb, PIRP irp, PFILE_OBJECT file, LARGE_INTEGER off, ULONG len,
	     UCHAR minor)
{
	PVOID	from;

	if (!file->PrivateCacheMap)
		start_cache(fcb, file);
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

/*
 * Put a part of the file on the disk. Windows may have tried first, and forgotten what the disk refused:
 * CcFlushCache() then has nothing to write, and succeeds. refusals: fcb->refusals before the data
 * was given to the cache.
 */
NTSTATUS
flush_range(struct fcb *fcb, ULONGLONG off, ULONG len, ULONG refusals)
{
	LARGE_INTEGER	at = { .QuadPart = off };
	IO_STATUS_BLOCK	ios = { .Status = STATUS_SUCCESS };

	CcFlushCache(&fcb->section, &at, len, &ios);
	if (!NT_SUCCESS(ios.Status) || !fcb->lost || fcb->refusals == refusals)
		return ios.Status;
	ExAcquireFastMutex(&fcb->lost_lock);
	if (fcb->lost && off < fcb->lost_to && off + len > fcb->lost_from)
		ios.Status = fcb->lost;
	ExReleaseFastMutex(&fcb->lost_lock);
	return ios.Status;
}

/* The cache must keep neither newer data nor stale data. */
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
	ULONG		refusals = fcb->refusals;

	status = reserve_copies(fcb, min((ULONGLONG)off.QuadPart, old), end);
	if (!NT_SUCCESS(status))
		return status;
	status = reserve(fcb, off.QuadPart, len);
	if (NT_SUCCESS(status) && end > old)
		status = extend(fcb, file, off.QuadPart, end, FALSE);
	if (!NT_SUCCESS(status)) {
		release_copies(fcb);
		return status;
	}
	__try {
		if (cached) {
			status = write_cached(fcb, irp, file, off, len, minor);
			if (NT_SUCCESS(status) && fcb->copies && !(minor & IRP_MN_MDL))
				status = flush_range(fcb, off.QuadPart, len, refusals);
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
		release_copies(fcb);
		if (!done && end > old) {
			undo_growth(fcb, file, old);
		}
	}
	return status;
}

/*
 * Without the cache, on blocks that already have their place: several writes at the same time, as
 * NTFS allows, and nothing to journal but the dates. STATUS_RETRY: to be done the ordinary way.
 */
static NTSTATUS
write_in_place(struct fcb *fcb, PIRP irp, PFILE_OBJECT file, LARGE_INTEGER off, ULONG len,
	       BOOLEAN through, BOOLEAN *sent)
{
	struct vcb	*vcb = fcb->vcb;
	ULONGLONG	end = off.QuadPart + len;
	NTSTATUS	status = STATUS_RETRY;

	if (off.QuadPart < 0 || (off.QuadPart & (vcb->sector - 1)) ||
	    end > (ULONGLONG)fcb->header.FileSize.QuadPart)
		return status;
	ExAcquireResourceSharedLite(&fcb->resource, TRUE);
	if (fcb->section.DataSectionObject) {
		ExReleaseResourceLite(&fcb->resource);
		ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
		status = drop_cache(fcb, off, len);
		ExConvertExclusiveToSharedLite(&fcb->resource);
		if (!NT_SUCCESS(status))
			goto out;
		status = STATUS_RETRY;
	}
	if (end > (ULONGLONG)fcb->header.FileSize.QuadPart)
		goto out;
	if (!FsRtlCheckLockForWriteAccess(fcb->lock, irp)) {
		status = STATUS_FILE_LOCK_CONFLICT;
		goto out;
	}
	ExAcquireResourceSharedLite(&fcb->map_lock, TRUE);
	if (fcb->mapped && !vcb->closing && !(vcb->flags & (VCB_LOST | VCB_LOCKED)) &&
	    in_place(fcb, off.QuadPart, end)) {
		touch(fcb, CCB(file));
		if (!through && !IoIsOperationSynchronous(irp) &&
		    start_transfer(fcb, irp, off.QuadPart, len, TRUE)) {
			*sent = TRUE;
			return STATUS_PENDING;
		}
		status = overwrite(fcb, irp->MdlAddress, off.QuadPart, len);
	}
	ExReleaseResourceLite(&fcb->map_lock);
out:
	ExReleaseResourceLite(&fcb->resource);
	if (!NT_SUCCESS(status) || status == STATUS_RETRY)
		return status;
	irp->IoStatus.Information = len;
	/* the place itself may not be in the journal yet */
	if (through)
		status = vcb->dirty ? commit(vcb, TRUE) : vol_flush(vcb);
	if (NT_SUCCESS(status) && (file->Flags & FO_SYNCHRONOUS_IO))
		file->CurrentByteOffset.QuadPart = end;
	return status;
}

/*
 * What the cache writes by itself has no program to receive an error, and Windows does not always
 * write it again: remember it, until it is written or until somebody is told.
 */
static void
note_write(struct fcb *fcb, ULONGLONG off, ULONG len, NTSTATUS status)
{
	ULONGLONG	end = off + len;
	BOOLEAN		failed = !NT_SUCCESS(status);

	if (!failed && !fcb->lost)
		return;
	ExAcquireFastMutex(&fcb->lost_lock);
	if (failed) {
		fcb->refusals++;
		fcb->lost_said = FALSE;
		fcb->lost_from = fcb->lost ? min(fcb->lost_from, off) : off;
		fcb->lost_to = fcb->lost ? max(fcb->lost_to, end) : end;
		/* told like any other error: trying again would find nothing left to write */
		fcb->lost = status == STATUS_INSUFFICIENT_RESOURCES ? STATUS_IO_DEVICE_ERROR : status;
	} else if (fcb->lost) {
		if (off <= fcb->lost_from && end > fcb->lost_from)
			fcb->lost_from = end;
		if (end >= fcb->lost_to && off < fcb->lost_to)
			fcb->lost_to = off;
		if (fcb->lost_from >= fcb->lost_to)
			fcb->lost = STATUS_SUCCESS;
	}
	ExReleaseFastMutex(&fcb->lost_lock);
	if (failed && !fcb->told_lost)
		fcb->waiting = fcb->vcb->waiting = TRUE;	/* one more try, then told */
}

/*
 * The cache forgets that a page is to be written once its write has failed, for lack of memory too:
 * wait here for memory. Up to 5 s, then not again before a write has succeeded.
 */
static NTSTATUS
write_paging(struct fcb *fcb, PMDL mdl, ULONGLONG off, ULONG len)
{
	struct vcb	*vcb = fcb->vcb;
	LARGE_INTEGER	pause = { .QuadPart = -10 * 10000LL };
	NTSTATUS	status;
	ULONG		i;

	for (i = 0; ; i++) {
		status = write_direct(fcb, mdl, off, len);
		if (status != STATUS_INSUFFICIENT_RESOURCES || i >= (vcb->starved ? 20U : 500U))
			break;
		KeDelayExecutionThread(KernelMode, FALSE, &pause);
	}
	if (status == STATUS_INSUFFICIENT_RESOURCES)
		vcb->starved = TRUE;
	else if (NT_SUCCESS(status))
		vcb->starved = FALSE;
	note_write(fcb, off, len, status);
	return status;
}

static NTSTATUS
write_file(struct vcb *vcb, struct fcb *fcb, PIRP irp, PIO_STACK_LOCATION sp, BOOLEAN *sent)
{
	PFILE_OBJECT	file = sp->FileObject;
	LARGE_INTEGER	off = sp->Parameters.Write.ByteOffset;
	ULONG		len = sp->Parameters.Write.Length;
	BOOLEAN		cached = !(irp->Flags & IRP_NOCACHE);
	BOOLEAN		through = (file->Flags & FO_WRITE_THROUGH) ||
				  (sp->Flags & SL_WRITE_THROUGH);
	BOOLEAN		quick = (vcb->flags & VCB_HOTPLUG) &&
				  !(sp->MinorFunction & IRP_MN_MDL);
	LARGE_INTEGER	pause = { .QuadPart = -1000000 };	/* 100 ms */
	NTSTATUS	status;
	ULONG		i, refusals;
	ULONGLONG	old = 0, end = 0;

	if (irp->Flags & IRP_PAGING_IO) {
		status = write_paging(fcb, irp->MdlAddress, off.QuadPart, len);
		if (NT_SUCCESS(status))
			irp->IoStatus.Information = len;
		return status;
	}
	if (sp->MinorFunction & IRP_MN_COMPLETE) {
		status = STATUS_SUCCESS;
		refusals = fcb->refusals;
		__try {
			CcMdlWriteComplete(file, &off, irp->MdlAddress);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			/* write-through, and the disk refuses: the pages are still locked */
			status = GetExceptionCode();
			CcMdlWriteAbort(file, irp->MdlAddress);
		}
		irp->MdlAddress = NULL;
		if (!NT_SUCCESS(status))
			return status;
		/* dismounted since the first step: its last flush may not have seen this data */
		ExAcquireResourceSharedLite(&fcb->resource, TRUE);
		status = vcb->closing ? STATUS_VOLUME_DISMOUNTED : STATUS_SUCCESS;
		ExReleaseResourceLite(&fcb->resource);
		if (!NT_SUCCESS(status))
			return status;
		if (fcb->st.shared || through) {	/* see reserve_copies() */
			status = flush_range(fcb, off.QuadPart, len, refusals);
			if (!NT_SUCCESS(status))
				return status;
		}
		if (through)
			return commit(vcb, TRUE);
		if (vcb->flags & VCB_HOTPLUG)
			fcb->waiting = vcb->waiting = TRUE;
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
		status = write_in_place(fcb, irp, file, off, len, through, sent);
		if (status != STATUS_RETRY)
			return status;
	} else {
		/* wait until the cache has written a part of what it holds */
		CcCanIWrite(file, len, TRUE, FALSE);
	}
	wait_for_held(vcb, len);

	ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
	refusals = fcb->refusals;
	__try {
		if (off.HighPart == -1 && off.LowPart == FILE_WRITE_TO_END_OF_FILE)
			off = fcb->header.FileSize;
		old = fcb->header.FileSize.QuadPart;
		end = off.QuadPart + len;
		if (vcb->closing)
			status = STATUS_VOLUME_DISMOUNTED;
		else if (off.QuadPart < 0 || off.QuadPart > MAXLONGLONG - (1LL << 32) ||
		    (!cached && (off.QuadPart & (vcb->sector - 1))))
			status = STATUS_INVALID_PARAMETER;
		else if (!FsRtlCheckLockForWriteAccess(fcb->lock, irp))
			status = STATUS_FILE_LOCK_CONFLICT;
		else
			status = write_locked(fcb, irp, file, off, len, cached,
					      sp->MinorFunction);
		if (NT_SUCCESS(status)) {
			touch(fcb, CCB(file));
			/*
			 * A disk that can be unplugged: as FAT does, large writes go to it at
			 * once and small ones within a second, even if the file stays open. The
			 * journal follows, in background().
			 */
			if (cached && (through || (quick && len >= PAGE_SIZE &&
						   !(off.QuadPart & (PAGE_SIZE - 1))))) {
				/*
				 * The cache has it: an error would have the program append it
				 * twice. Without memory, it goes to the disk as soon as possible.
				 */
				for (i = 0; i < 20; i++) {
					status = flush_range(fcb, off.QuadPart, len, refusals);
					if (status != STATUS_INSUFFICIENT_RESOURCES || !through)
						break;
					KeDelayExecutionThread(KernelMode, FALSE, &pause);
				}
				if (status == STATUS_INSUFFICIENT_RESOURCES && !through) {
					fcb->waiting = vcb->waiting = TRUE;
					status = STATUS_SUCCESS;
				}
			} else if (cached && quick) {
				fcb->waiting = vcb->waiting = TRUE;
			}
		}
	} __finally {
		ExReleaseResourceLite(&fcb->resource);
	}
	if (NT_SUCCESS(status) && through) {
		save_times(fcb);
		status = commit(vcb, TRUE);
		/* an append that is refused must leave the size as it was: the program will do it again */
		if (!NT_SUCCESS(status) && end > old) {
			ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
			if ((ULONGLONG)fcb->header.FileSize.QuadPart == end)
				undo_growth(fcb, file, old);
			ExReleaseResourceLite(&fcb->resource);
		}
	}
	if (NT_SUCCESS(status) && (file->Flags & FO_SYNCHRONOUS_IO))
		file->CurrentByteOffset.QuadPart = off.QuadPart +
				irp->IoStatus.Information;
	return status;
}

static BOOLEAN
mounted_again(struct vcb *vcb)
{
	BOOLEAN	yes;
	KIRQL	irql;

	IoAcquireVpbSpinLock(&irql);
	yes = vcb->vpb->RealDevice->Vpb != vcb->vpb &&
	      (vcb->vpb->RealDevice->Vpb->Flags & VPB_MOUNTED);
	IoReleaseVpbSpinLock(irql);
	return yes;
}

/*
 * A format tool writes to the volume itself, locked or dismounted. What the core has read is
 * then stale.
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
	if (vcb->crypt)
		return STATUS_MEDIA_WRITE_PROTECTED;
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	/* dismounted by somebody else: not under the files of the new mount */
	if (vcb->locker != file && (!(vcb->flags & VCB_DISMOUNTED) || mounted_again(vcb)))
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
		status = vol_mdl(vcb, IRP_MJ_WRITE, irp->MdlAddress, 0, len, off,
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

	if (dev == global.device || !sp->FileObject || !(fcb = FCB(sp->FileObject)))
		return STATUS_INVALID_DEVICE_REQUEST;
	switch (fcb->kind) {
	case FCB_VOLUME:	return write_volume(fcb->vcb, irp, sp);
	case FCB_FILE:		return write_file(fcb->vcb, fcb, irp, sp, sent);
	default:		return STATUS_INVALID_DEVICE_REQUEST;
	}
}

/* --- Put everything on the disk --- */

/*
 * asked: by a program, which must know of any loss since it last asked, even if the user was already
 * told. fcb->resource exclusive.
 */
NTSTATUS
flush_file(struct fcb *fcb, BOOLEAN asked)
{
	IO_STATUS_BLOCK	ios = { .Status = STATUS_SUCCESS };

	if (fcb->section.DataSectionObject)
		CcFlushCache(&fcb->section, NULL, 0, &ios);
	if (!save_times(fcb) && NT_SUCCESS(ios.Status))
		ios.Status = STATUS_INSUFFICIENT_RESOURCES;
	if (fcb->lost && ios.Status != STATUS_INSUFFICIENT_RESOURCES) {
		ExAcquireFastMutex(&fcb->lost_lock);
		if (NT_SUCCESS(ios.Status) && (asked || !fcb->lost_said) &&
		    fcb->lost_from < (ULONGLONG)fcb->header.FileSize.QuadPart)
			ios.Status = fcb->lost;
		fcb->lost_said = TRUE;
		if (asked)
			fcb->lost = STATUS_SUCCESS;
		ExReleaseFastMutex(&fcb->lost_lock);
	}
	return ios.Status;
}

/* Once, until a program writes to it again. path: NULL, any name of the file. */
void
tell_lost_file(struct fcb *fcb, PUNICODE_STRING path)
{
	if (fcb->told_lost || fcb->deleted)
		return;
	fcb->told_lost = TRUE;
	if (!path && !IsListEmpty(&fcb->names))
		path = &CONTAINING_RECORD(fcb->names.Flink, struct name, link)->path;
	tell_lost(fcb->vcb, path);
}

/* last: what fails is lost. asked: see flush_file(). */
NTSTATUS
flush_volume(struct vcb *vcb, BOOLEAN last, BOOLEAN asked)
{
	NTSTATUS	status = STATUS_SUCCESS, one;
	PLIST_ENTRY	e, next;
	struct fcb	*fcb;

	if (!vcb->writable || (vcb->flags & (VCB_LOST | VCB_DISMOUNTED)))
		return STATUS_SUCCESS;
	for (e = vcb->fcbs.Flink; e != &vcb->fcbs; e = next) {
		fcb = CONTAINING_RECORD(e, struct fcb, link);
		fcb->opens++;
		if (fcb->kind == FCB_FILE) {
			ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
			one = flush_file(fcb, asked);
			ExReleaseResourceLite(&fcb->resource);
			if (!NT_SUCCESS(one)) {
				status = one;
				if (last || one != STATUS_INSUFFICIENT_RESOURCES)
					tell_lost_file(fcb, NULL);
			}
		}
		next = e->Flink;
		put_fcb(fcb);
	}
	return status;
}

struct commit_job {
	struct vcb	*vcb;
	int		error;
	BOOLEAN		dirty;
};

static void
do_commit(void *arg)
{
	struct commit_job	*job = arg;

	/* the disk has just left: what the caller wants to keep may have been forgotten with it */
	job->error = !job->vcb->vol && (job->vcb->flags & VCB_LOST) ? -EIO : 0;
	if (!job->vcb->vol || !job->vcb->writable)
		return;
	job->dirty = job->vcb->dirty;
	job->vcb->dirty = FALSE;
	job->error = xc_commit(job->vcb->vol);
	/* the background task tells the disk: here, the caller can hold locks */
	if (!job->error && xc_has_freed(job->vcb->vol))
		job->vcb->freed = TRUE;
}

/* Journal what the core changed; to_disk: and that the disk has kept it. */
NTSTATUS
commit(struct vcb *vcb, BOOLEAN to_disk)
{
	struct commit_job	job = { vcb, 0 };
	NTSTATUS		status;

	STAT_BEGIN(begun);
	trace("commit", (ULONG)(ULONG_PTR)vcb);
	status = core_run(do_commit, &job);

	if (NT_SUCCESS(status))
		status = core_status(job.error);
	if (NT_SUCCESS(status) && to_disk && !(vcb->flags & (VCB_LOST | VCB_DISMOUNTED)))
		status = vol_flush(vcb);
	if (!NT_SUCCESS(status) && job.dirty && !(vcb->flags & VCB_DISMOUNTED) &&
	    !InterlockedExchange(&vcb->told_lost, 1))
		tell_lost(vcb, NULL);
	trace("commit, end", status);
	STAT_END(STAT_COMMIT, begun);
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
	if (fcb->kind == FCB_VOLUME && (vcb->flags & (VCB_LOCKED | VCB_DISMOUNTED))) {
		/* something was not written before the end: say it once */
		if ((vcb->flags & VCB_LOST) || vcb->unsaved) {
			vcb->unsaved = FALSE;
			return STATUS_VOLUME_DISMOUNTED;
		}
		return vol_flush(vcb);		/* after a format */
	}
	if (!vcb->writable)
		return STATUS_SUCCESS;
	status = check_volume(vcb);
	if (!NT_SUCCESS(status))
		return status;
	if (fcb->kind == FCB_VOLUME) {
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		status = flush_volume(vcb, FALSE, TRUE);
		ExReleaseResourceLite(&vcb->lock);
	} else if (fcb->kind == FCB_FILE) {
		ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
		status = flush_file(fcb, TRUE);
		ExReleaseResourceLite(&fcb->resource);
	}
	last = commit(vcb, TRUE);
	return NT_SUCCESS(status) ? last : status;
}

/* Windows is shutting down: last chance. */
NTSTATUS
fsd_shutdown(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PLIST_ENTRY	e;
	struct vcb	*vcb;

	UNREFERENCED_PARAMETER(dev);
	UNREFERENCED_PARAMETER(irp);
	UNREFERENCED_PARAMETER(sent);
	trace("shutdown", 0);
	ExAcquireResourceSharedLite(&global.lock, TRUE);
	for (e = global.vcbs.Flink; e != &global.vcbs; e = e->Flink) {
		vcb = CONTAINING_RECORD(e, struct vcb, link);
		trace("shutdown, volume", vcb->flags);
		/* dismounted: its disk may already be gone */
		if (!vcb->writable || (vcb->flags & VCB_DISMOUNTED))
			continue;
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		flush_volume(vcb, FALSE, FALSE);
		trace("shutdown, files written", 0);
		commit(vcb, TRUE);
		ExReleaseResourceLite(&vcb->lock);
	}
	ExReleaseResourceLite(&global.lock);
	trace("shutdown, end", 0);
	return STATUS_SUCCESS;
}

/* --- Background task: closes put off for later, journal every second --- */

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
	LARGE_INTEGER	begun, now;

	KeQuerySystemTimePrecise(&begun);
	now = begun;
	while ((ULONGLONG)(now.QuadPart - begun.QuadPart) < 10000000 && (ccb = next_close())) {
		vcb = ccb->fcb->vcb;
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		finish_close(ccb);
		last = !vcb->opens && (vcb->flags & VCB_DISMOUNTED);
		ExReleaseResourceLite(&vcb->lock);
		if (last)
			try_delete_vcb(vcb, 0);
		KeQuerySystemTimePrecise(&now);
	}
	/* programs can close without end: the rest right after the other tasks */
	if (!IsListEmpty(&global.closes))
		KeSetEvent(&global.wake, IO_NO_INCREMENT, FALSE);
}

/*
 * What write_file() left for later. The volume is not locked during the transfers. Programs can write
 * without end: after a second the rest waits for the next time, because the commit comes after this
 * and because no volume can be mounted or dismounted meanwhile.
 */
static void
flush_waiting(struct vcb *vcb)
{
	struct fcb	*some[32], *fcb;	/* the list can be long: several at a time */
	PLIST_ENTRY	e;
	NTSTATUS	status;
	ULONG		i, n;
	BOOLEAN		later = FALSE;		/* no memory: in a second */
	LARGE_INTEGER	begun, now;

	KeQuerySystemTimePrecise(&begun);
	vcb->waiting = FALSE;
	do {
		n = 0;
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		if (!(vcb->flags & (VCB_LOST | VCB_DISMOUNTED))) {
			for (e = vcb->fcbs.Flink; e != &vcb->fcbs && n < RTL_NUMBER_OF(some); e = e->Flink) {
				fcb = CONTAINING_RECORD(e, struct fcb, link);
				if (fcb->waiting) {
					fcb->opens++;
					some[n++] = fcb;
				}
			}
		}
		ExReleaseResourceLite(&vcb->lock);
		for (i = 0; i < n; i++) {
			fcb = some[i];
			ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
			fcb->waiting = FALSE;
			status = fcb->deleted ? STATUS_SUCCESS : flush_file(fcb, FALSE);
			ExReleaseResourceLite(&fcb->resource);
			ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
			if (status == STATUS_INSUFFICIENT_RESOURCES && !fcb->deleted)
				later = fcb->waiting = vcb->waiting = TRUE;
			else if (!NT_SUCCESS(status))
				tell_lost_file(fcb, NULL);
			later |= fcb->waiting;		/* once per file, or this could last */
			put_fcb(fcb);
			ExReleaseResourceLite(&vcb->lock);
		}
		KeQuerySystemTimePrecise(&now);
		/* fewer than that: all were seen */
	} while (n == RTL_NUMBER_OF(some) && !later &&
		 (ULONGLONG)(now.QuadPart - begun.QuadPart) < 10000000);
	if (n == RTL_NUMBER_OF(some))
		vcb->waiting = TRUE;
}

static void
commit_all(void)
{
	PLIST_ENTRY	e;
	struct vcb	*vcb;

	ExAcquireResourceSharedLite(&global.lock, TRUE);
	for (e = global.vcbs.Flink; e != &global.vcbs; e = e->Flink) {
		vcb = CONTAINING_RECORD(e, struct vcb, link);
		if (vcb->waiting)
			flush_waiting(vcb);
		if (vcb->dirty)
			commit(vcb, !!(vcb->flags & VCB_HOTPLUG));
	}
	ExReleaseResourceLite(&global.lock);
}

/* Nothing is locked during the request to the disk: see trim_step(). */
static void
trim_all(void)
{
	static ULONG	turn;
	PLIST_ENTRY	e;
	struct vcb	*vcb, *found;

	/* once per volume: programs can free blocks without end, and the rest of the task waits */
	turn++;
	do {
		found = NULL;
		ExAcquireResourceSharedLite(&global.lock, TRUE);
		for (e = global.vcbs.Flink; e != &global.vcbs && !found; e = e->Flink) {
			vcb = CONTAINING_RECORD(e, struct vcb, link);
			if (!vcb->freed || vcb->trim_turn == turn)
				continue;
			vcb->trim_turn = turn;
			vcb->freed = FALSE;
			ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
			if (vcb->trim_on_delete && !(vcb->flags & (VCB_LOST | VCB_LOCKED | VCB_DISMOUNTED))) {
				vcb->opens++;
				found = vcb;
			}
			ExReleaseResourceLite(&vcb->lock);
		}
		ExReleaseResourceLite(&global.lock);
		if (found) {
			trim_freed(found);
			release_vcb(found);
		}
	} while (found);
}

static void
grow_all(void)
{
	static ULONG	turn;
	PLIST_ENTRY	e;
	struct vcb	*vcb, *found;

	turn++;
	do {
		found = NULL;
		ExAcquireResourceSharedLite(&global.lock, TRUE);
		for (e = global.vcbs.Flink; e != &global.vcbs && !found; e = e->Flink) {
			vcb = CONTAINING_RECORD(e, struct vcb, link);
			if (!vcb->grow_to || vcb->grow_turn == turn)
				continue;
			ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
			vcb->grow_turn = turn;
			vcb->opens++;
			found = vcb;
			ExReleaseResourceLite(&vcb->lock);
		}
		ExReleaseResourceLite(&global.lock);
		if (found) {
			grow_later(found);
			release_vcb(found);
		}
	} while (found);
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
		trim_all();
		grow_all();
		delete_unused_vcbs();
		FsRtlExitFileSystem();
		trace(NULL, 0);
		stat_save();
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
