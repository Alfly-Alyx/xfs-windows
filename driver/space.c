// SPDX-License-Identifier: GPL-2.0
/*
 * Free space: TRIM, and the standard requests of defragmenters. A cluster is an XFS block,
 * counted from the start of the volume.
 */
#include "fsd.h"
#include "xfsfsd_ioctl.h"

#define MOVE_CHUNK	(4U << 20)	/* moved under the locks, in one go */
#define COPY_CHUNK	(1U << 20)
#define TRIM_RANGES	64
#define HOLD_SPARE	512		/* blocks always left to new names, besides the promises */
#define DISK_PIECE	(32ULL << 20)	/* of a virtual disk of Windows, at most */
#define TRIM_MAX	(4ULL << 30)	/* per request to the disk */

/* --- TRIM --- */

BOOLEAN
disk_has_trim(PDEVICE_OBJECT dev)
{
	STORAGE_PROPERTY_QUERY	query = { StorageDeviceTrimProperty, PropertyStandardQuery };
	DEVICE_TRIM_DESCRIPTOR	trim = { 0 };

	return NT_SUCCESS(disk_ioctl(dev, IOCTL_STORAGE_QUERY_PROPERTY, &query,
				     sizeof(query), &trim, sizeof(trim))) &&
	       trim.TrimEnabled;
}

/* FALSE also for a disk that does not say */
BOOLEAN
disk_turns(PDEVICE_OBJECT dev)
{
	STORAGE_PROPERTY_QUERY		query = { StorageDeviceSeekPenaltyProperty, PropertyStandardQuery };
	DEVICE_SEEK_PENALTY_DESCRIPTOR	seek = { 0 };

	return NT_SUCCESS(disk_ioctl(dev, IOCTL_STORAGE_QUERY_PROPERTY, &query,
				     sizeof(query), &seek, sizeof(seek))) &&
	       seek.IncursSeekPenalty;
}

struct trim_batch {
	struct {
		DEVICE_MANAGE_DATA_SET_ATTRIBUTES	head;
		DEVICE_DATA_SET_RANGE			ranges[TRIM_RANGES];
	}		in;
	ULONG		nr;
	ULONGLONG	bytes, total;
	NTSTATUS	status;
};

static void
send_trim(struct vcb *vcb, struct trim_batch *b)
{
	if (!b->nr)
		return;
	RtlZeroMemory(&b->in.head, sizeof(b->in.head));
	b->in.head.Size = sizeof(b->in.head);
	b->in.head.Action = DeviceDsmAction_Trim;
	/* free space, not a part of a file: without this flag, Windows refuses the request */
	b->in.head.Flags = DEVICE_DSM_FLAG_TRIM_NOT_FS_ALLOCATED;
	b->in.head.DataSetRangesOffset = FIELD_OFFSET(struct trim_batch, in.ranges) -
					 FIELD_OFFSET(struct trim_batch, in);
	b->in.head.DataSetRangesLength = b->nr * sizeof(b->in.ranges[0]);
	b->status = !vol_kept(vcb) || (vcb->vpb->RealDevice->Flags & DO_VERIFY_VOLUME) ? STATUS_VERIFY_REQUIRED :
		    vol_ioctl(vcb, IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES, &b->in,
			       b->in.head.DataSetRangesOffset +
			       b->in.head.DataSetRangesLength, NULL, 0);
	if (NT_SUCCESS(b->status))
		b->total += b->bytes;
	b->nr = 0;
	b->bytes = 0;
}

/*
 * The request leaves without the core lock: BitLocker can hold it until its own files, on this same
 * volume, are changed, and that needs the lock. In the meantime the core gives these blocks to
 * nobody, and the volume can't be closed (umount_core).
 */
struct trim_job {
	struct vcb		*vcb;
	uint64_t		off, end, min;	/* what remains to be done */
	BOOLEAN			busy;		/* another one is in progress */
	int			error;
	struct trim_batch	batch;
	ULONG			i, nr;
	struct xc_range		list[XC_MAX_FREED];
};

/*
 * On a volume that is nearly full, these blocks may already be promised to writes that are still in
 * the cache: hold at most half of what nobody waits for. What is held counts as promised, so that
 * nothing more is accepted than what fits without it.
 */
static uint64_t
hold(struct vcb *vcb, uint64_t off, uint64_t len)
{
	ULONG		bs = vcb->info.block_size;
	LONG64		want = len / bs, got, room;
	uint64_t	held = 0;

	room = (LONG64)vcb->info.free_blocks - vcb->reserved - spare_blocks(vcb) - HOLD_SPARE;
	want = min(want, room / 2);
	if (want <= 0)
		return 0;
	/* first counted, then checked: reserve() does not wait for the lock of the core */
	if (room_for(vcb, InterlockedAdd64(&vcb->reserved, want)))
		held = xc_hold(vcb->vol, off, want * bs);
	got = held / bs;
	InterlockedAdd64(&vcb->reserved, got - want);
	InterlockedAdd64(&vcb->held, got);
	return held;
}

/* In core_run: the next request, or an empty one at the end. */
static void
do_trim_begin(void *arg)
{
	struct trim_job		*job = arg;
	struct vcb		*vcb = job->vcb;
	struct trim_batch	*b = &job->batch;
	uint64_t		len, held, again;

	job->busy = vcb->trimming;
	if (job->busy)
		return;
	job->error = -EIO;
	if (!vcb->vol || !vcb->writable)
		return;
	/* what the journal on the disk still believes in use must not be erased */
	job->error = 0;
	if (vcb->shrinking) {		/* these blocks can receive the journal at any time */
		job->off = job->end;
		return;
	}
	job->error = xc_commit(vcb->vol);
	if (!job->error)
		vcb->dirty = FALSE;	/* otherwise, commit() will tell */
	while (!job->error && job->off < job->end && b->nr < TRIM_RANGES && b->bytes < TRIM_MAX) {
		job->error = xc_next_free(vcb->vol, &job->off, &len);
		if (job->error || !len || job->off >= job->end) {
			job->off = job->end;
			break;
		}
		len = min(len, min(job->end - job->off, TRIM_MAX));
		if (len >= job->min) {
			held = hold(vcb, job->off, len);
			if (held) {
				b->in.ranges[b->nr].StartingOffset = job->off;
				b->in.ranges[b->nr++].LengthInBytes = held;
				b->bytes += held;
			}
			/* enough for now in this group; if nothing is held, it is too full */
			if (held < len && b->nr) {
				/* the piece of the disk that is cut here: whole next time */
				again = min(held / 2, DISK_PIECE) & ~(uint64_t)(vcb->info.block_size - 1);
				b->bytes -= again;
				job->off += held - again;
				break;
			}
		}
		job->off += len;
	}
	if (b->nr) {
		vcb->trimming = TRUE;
		KeClearEvent(&vcb->trim_idle);
	}
}

static void
do_trim_end(void *arg)
{
	struct vcb	*vcb = arg;

	xc_release(vcb->vol);
	InterlockedAdd64(&vcb->reserved, -vcb->held);
	InterlockedExchange64(&vcb->held, 0);
	vcb->trimming = FALSE;
	KeSetEvent(&vcb->trim_idle, IO_NO_INCREMENT, FALSE);
}

/* One request. Without any lock that BitLocker could need. */
static NTSTATUS
trim_step(struct trim_job *job)
{
	struct vcb	*vcb = job->vcb;
	NTSTATUS	status;

	for (;;) {
		job->busy = FALSE;
		status = core_run(do_trim_begin, job);
		if (!NT_SUCCESS(status) || !job->busy)
			break;
		KeWaitForSingleObject(&vcb->trim_idle, Executive, KernelMode, FALSE, NULL);
	}
	if (NT_SUCCESS(status) && job->batch.nr) {
		send_trim(vcb, &job->batch);
		/* without the lock being given back, nobody could use these blocks again */
		while (!NT_SUCCESS(core_run(do_trim_end, vcb)))
			;
	}
	if (NT_SUCCESS(status))
		status = job->error ? core_status(job->error) : job->batch.status;
	return status;
}

static void
do_take_freed(void *arg)
{
	struct trim_job	*job = arg;
	struct vcb	*vcb = job->vcb;

	vcb->freed = FALSE;
	if (vcb->vol)
		job->nr = xc_freed(vcb->vol, job->list);
}

static void
do_trim_later(void *arg)
{
	struct trim_job	*job = arg;
	struct vcb	*vcb = job->vcb;

	if (job->i >= job->nr || !vcb->vol)
		return;
	job->list[job->i].off = job->off;
	job->list[job->i].len = job->end - job->off;
	xc_freed_later(vcb->vol, job->list + job->i, job->nr - job->i);
	vcb->freed = TRUE;
}

/*
 * Tell the disk what was just freed and still is. Without locks; the caller keeps vcb. Each request
 * can wait for the programs: after a second the rest is for the next time, like flush_waiting().
 */
void
trim_freed(struct vcb *vcb)
{
	struct trim_job	*job;
	NTSTATUS	status = STATUS_SUCCESS;
	LARGE_INTEGER	begun, now;

	job = fsd_alloc(sizeof(*job));
	if (!job)
		return;
	job->vcb = vcb;
	core_run(do_take_freed, job);
	KeQuerySystemTimePrecise(&begun);
	now = begun;
	/* on a damaged volume, a block in use can be listed as free */
	for (; job->i < job->nr && NT_SUCCESS(status) && vcb->trim_on_delete && !vcb->damaged &&
	       !(vcb->flags & (VCB_LOST | VCB_LOCKED | VCB_DISMOUNTED)); job->i++) {
		job->off = job->list[job->i].off;
		job->end = job->off + job->list[job->i].len;
		while (job->off < job->end && NT_SUCCESS(status) &&
		       (ULONGLONG)(now.QuadPart - begun.QuadPart) < 10000000) {
			status = trim_step(job);
			KeQuerySystemTimePrecise(&now);
		}
		if (NT_SUCCESS(status) && job->off < job->end) {
			core_run(do_trim_later, job);
			break;
		}
	}
	/* a disk that refuses will always refuse */
	if (!NT_SUCCESS(job->batch.status) && job->batch.status != STATUS_VERIFY_REQUIRED)
		vcb->trim_on_delete = FALSE;
	fsd_free(job);
}

static NTSTATUS
trim_free(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	XFSWIN_TRIM	*arg = irp->AssociatedIrp.SystemBuffer;
	struct trim_job	*job;
	NTSTATUS	status;

	if (sp->Parameters.FileSystemControl.InputBufferLength < sizeof(*arg) ||
	    sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(*arg))
		return STATUS_BUFFER_TOO_SMALL;
	if (!vcb->has_trim)
		return STATUS_NOT_SUPPORTED;
	job = fsd_alloc(sizeof(*job));
	if (!job)
		return STATUS_INSUFFICIENT_RESOURCES;
	job->vcb = vcb;
	job->off = arg->Offset;
	job->end = arg->Length > ~0ULL - arg->Offset ? ~0ULL : arg->Offset + arg->Length;
	job->min = arg->Minimum;
	/* a single request, so that the program can stop */
	status = trim_step(job);
	if (NT_SUCCESS(status)) {
		arg->Offset = job->off;
		arg->Length = job->end - job->off;
		arg->Trimmed = job->batch.total;
		irp->IoStatus.Information = sizeof(*arg);
	}
	fsd_free(job);
	return status;
}

/*
 * TRIM from the service of Windows that optimizes the disks. It read the bitmap a while ago, and while a
 * volume is made smaller this bitmap is not the truth: only what is free now is told to the disk, as for
 * xfsdefrag. What changes nothing on the disk goes to it as it is.
 */
NTSTATUS
trim_for_windows(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp, BOOLEAN *mine)
{
	DEVICE_MANAGE_DATA_SET_ATTRIBUTES	*in = irp->AssociatedIrp.SystemBuffer;
	ULONG			len = sp->Parameters.DeviceIoControl.InputBufferLength, i;
	DEVICE_DATA_SET_RANGE	*range;
	struct trim_job		*job;
	NTSTATUS		status;

	*mine = TRUE;
	if (!in || len < sizeof(*in) || in->DataSetRangesOffset > len ||
	    in->DataSetRangesLength > len - in->DataSetRangesOffset)
		return STATUS_INVALID_PARAMETER;
	if (in->Action & DeviceDsmActionFlag_NonDestructive) {
		*mine = FALSE;
		return STATUS_SUCCESS;
	}
	if (in->Action != DeviceDsmAction_Trim || !vcb->has_trim)
		return STATUS_NOT_SUPPORTED;
	status = check_volume(vcb);
	if (!NT_SUCCESS(status))
		return status;
	if (!vcb->writable)
		return STATUS_MEDIA_WRITE_PROTECTED;
	if (vcb->damaged)
		return STATUS_DISK_CORRUPT_ERROR;
	job = fsd_alloc(sizeof(*job));
	if (!job)
		return STATUS_INSUFFICIENT_RESOURCES;
	job->vcb = vcb;
	range = (DEVICE_DATA_SET_RANGE *)((PUCHAR)in + in->DataSetRangesOffset);
	for (i = 0; i < in->DataSetRangesLength / sizeof(*range) && NT_SUCCESS(status); i++) {
		if (range[i].StartingOffset < 0 || (ULONGLONG)range[i].StartingOffset >= vcb->info.size)
			continue;
		job->off = ROUND_UP((ULONGLONG)range[i].StartingOffset, vcb->info.block_size);
		job->end = range[i].StartingOffset +
			   min(range[i].LengthInBytes, vcb->info.size - range[i].StartingOffset);
		while (job->off < job->end && NT_SUCCESS(status) && !irp->Cancel)
			status = trim_step(job);
	}
	fsd_free(job);
	return irp->Cancel && NT_SUCCESS(status) ? STATUS_CANCELLED : status;
}

/*
 * For an SSD, the service fills the free space of NTFS with a file of its own, that it moves around and
 * then sends to the disk. It starts by setting the valid length of this file: all the free space is told
 * to the disk here instead, once.
 */
NTSTATUS
trim_by_windows(struct vcb *vcb, struct ccb *ccb)
{
	struct trim_job	*job;
	NTSTATUS	status = STATUS_SUCCESS;

	if (!vcb->has_trim || vcb->damaged || ccb->trimmed)
		return STATUS_SUCCESS;
	job = fsd_alloc(sizeof(*job));
	if (!job)
		return STATUS_INSUFFICIENT_RESOURCES;
	job->vcb = vcb;
	job->end = vcb->info.size;
	while (job->off < job->end && NT_SUCCESS(status) &&
	       !(vcb->flags & (VCB_LOST | VCB_LOCKED | VCB_DISMOUNTED)))
		status = trim_step(job);
	ccb->trimmed = NT_SUCCESS(status);
	fsd_free(job);
	return status;
}

/* --- Map of the volume and of the files --- */

/* METHOD_NEITHER requests: pointers of the program, in its context. */
static NTSTATUS
read_input(PIRP irp, PIO_STACK_LOCATION sp, PVOID out, ULONG len)
{
	PVOID	in = sp->Parameters.FileSystemControl.Type3InputBuffer;

	if (sp->Parameters.FileSystemControl.InputBufferLength < len || !in)
		return STATUS_INVALID_PARAMETER;
	__try {
		if (irp->RequestorMode != KernelMode)
			ProbeForRead(in, len, 1);
		RtlCopyMemory(out, in, len);
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		return STATUS_INVALID_USER_BUFFER;
	}
	return STATUS_SUCCESS;
}

static NTSTATUS
write_output(PIRP irp, const void *data, ULONG len)
{
	__try {
		if (irp->RequestorMode != KernelMode)
			ProbeForWrite(irp->UserBuffer, len, 1);
		RtlCopyMemory(irp->UserBuffer, data, len);
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		return STATUS_INVALID_USER_BUFFER;
	}
	irp->IoStatus.Information = len;
	return STATUS_SUCCESS;
}

struct bitmap_job {
	struct vcb	*vcb;
	ULONGLONG	first, count;		/* blocks */
	PUCHAR		bits;			/* already 1: in use */
	int		error;
};

static void
do_bitmap(void *arg)
{
	struct bitmap_job	*job = arg;
	ULONG			bs = job->vcb->info.block_size;
	uint64_t		off = job->first * bs, len;
	uint64_t		end = off + job->count * bs;
	struct xc_room		room = { 0 };
	ULONGLONG		b, stop;

	job->error = -EIO;
	if (!job->vcb->vol)
		return;
	for (;; off += len) {
		/* BitLocker asks without end for a place that is shown free and refused */
		job->error = xc_next_movable(job->vcb->vol, &off, &len, &room);
		if (job->error || !len || off >= end)
			return;
		stop = min(off + len, end) / bs - job->first;
		for (b = off / bs - job->first; b < stop;) {
			if (!(b & 7) && stop - b >= 8) {
				job->bits[b / 8] = 0;
				b += 8;
			} else {
				job->bits[b / 8] &= ~(1 << (b & 7));
				b++;
			}
		}
	}
}

static NTSTATUS
get_bitmap(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	ULONG			max = sp->Parameters.FileSystemControl.OutputBufferLength;
	ULONG			head = FIELD_OFFSET(VOLUME_BITMAP_BUFFER, Buffer), size;
	ULONGLONG		total = vcb->info.size / vcb->info.block_size, left, b;
	STARTING_LCN_INPUT_BUFFER in;
	VOLUME_BITMAP_BUFFER	*out;
	struct bitmap_job	job = { .vcb = vcb };
	BOOLEAN			shrink = resizer_of(irp) != RESIZER_NONE;
	ULONGLONG		least = total;
	NTSTATUS		status;

	total = max(total, vcb->grow_to / vcb->info.block_size);	/* BitLocker asks: all free */
	/*
	 * Windows computes how much a volume can shrink from its last block in use, and only moves the
	 * files of NTFS. It gets a volume where everything is already at the start, up to the smallest
	 * size: resize.c does the rest. Not the truth, so nothing is moved or erased for this service.
	 */
	if (shrink) {
		status = smallest_size(vcb, &least);
		if (!NT_SUCCESS(status))
			return status;
		total = vcb->size / vcb->info.block_size;
		least = ROUND_UP(least, vcb->info.block_size) / vcb->info.block_size;
	}
	status = read_input(irp, sp, &in, sizeof(in));
	if (!NT_SUCCESS(status))
		return status;
	if (max <= head)
		return STATUS_BUFFER_TOO_SMALL;
	if (in.StartingLcn.QuadPart < 0 || (ULONGLONG)in.StartingLcn.QuadPart >= total)
		return STATUS_INVALID_PARAMETER;
	job.first = in.StartingLcn.QuadPart & ~7ULL;
	left = total - job.first;
	/* at most 16 MiB at a time: the rest is asked for as if room was missing */
	size = (ULONG)min(min((ULONGLONG)(max - head), 16ULL << 20), (left + 7) / 8);
	job.count = min((ULONGLONG)size * 8, left);
	out = fsd_alloc(head + size);
	if (!out)
		return STATUS_INSUFFICIENT_RESOURCES;
	out->StartingLcn.QuadPart = job.first;
	out->BitmapSize.QuadPart = left;
	RtlFillMemory(out->Buffer, size, 0xff);
	job.bits = out->Buffer;
	status = shrink ? STATUS_SUCCESS : core_run(do_bitmap, &job);
	if (NT_SUCCESS(status))
		status = core_status(job.error);
	if (NT_SUCCESS(status)) {
		for (b = max(least, job.first) - job.first; b < job.count; b++) {
			if (!(b & 7) && job.count - b >= 8) {
				job.bits[b / 8] = 0;
				b += 7;
			} else {
				job.bits[b / 8] &= ~(1 << (b & 7));
			}
		}
		status = write_output(irp, out, head + size);
	}
	fsd_free(out);
	return NT_SUCCESS(status) && job.count < left ? STATUS_BUFFER_OVERFLOW : status;
}

static NTSTATUS
get_pointers(struct fcb *fcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	ULONG				max = sp->Parameters.FileSystemControl.OutputBufferLength;
	ULONG				head = FIELD_OFFSET(RETRIEVAL_POINTERS_BUFFER, Extents);
	ULONG				bs = fcb->vcb->info.block_size, room, i, n = 0;
	STARTING_VCN_INPUT_BUFFER	in;
	RETRIEVAL_POINTERS_BUFFER	*out;
	struct extent			*e;
	ULONGLONG			from;
	BOOLEAN				more = FALSE;
	NTSTATUS			status;

	if (fcb->kind != FCB_FILE && fcb->kind != FCB_VOLUME)
		return STATUS_INVALID_PARAMETER;
	status = read_input(irp, sp, &in, sizeof(in));
	if (!NT_SUCCESS(status))
		return status;
	if (max < sizeof(*out))
		return STATUS_BUFFER_TOO_SMALL;
	if (in.StartingVcn.QuadPart < 0 || in.StartingVcn.QuadPart > MAXLONGLONG / bs)
		return STATUS_INVALID_PARAMETER;
	if (fcb->kind == FCB_VOLUME) {
		/* one piece, the volume itself: BitLocker asks before it encrypts what was added */
		RETRIEVAL_POINTERS_BUFFER	whole = { .ExtentCount = 1 };

		whole.Extents[0].NextVcn.QuadPart = fcb->vcb->size / bs;
		return in.StartingVcn.QuadPart < whole.Extents[0].NextVcn.QuadPart ?
				write_output(irp, &whole, sizeof(whole)) : STATUS_END_OF_FILE;
	}
	status = load_map(fcb);
	if (!NT_SUCCESS(status))
		return status;
	from = in.StartingVcn.QuadPart * bs;
	room = min((max - head) / sizeof(out->Extents[0]), 65536);
	out = fsd_alloc(head + room * sizeof(out->Extents[0]));
	if (!out)
		return STATUS_INSUFFICIENT_RESOURCES;

	ExAcquireResourceSharedLite(&fcb->map_lock, TRUE);
	if (!fcb->mapped) {
		status = STATUS_VOLUME_DISMOUNTED;
	} else {
		for (i = 0; i < fcb->nr_map; i++) {
			e = &fcb->map[i];
			if (e->off + e->len <= from)
				continue;
			if (n == room) {
				more = TRUE;
				break;
			}
			if (!n)
				out->StartingVcn.QuadPart = e->off / bs;
			out->Extents[n].NextVcn.QuadPart = (e->off + e->len) / bs;
			out->Extents[n++].Lcn.QuadPart = e->disk < 0 ? -1 : e->disk / bs;
		}
		/* a hole at the end of a file interests nobody */
		if (!more && n && out->Extents[n - 1].Lcn.QuadPart == -1 && n == 1)
			n = 0;
		if (!n)
			status = STATUS_END_OF_FILE;
	}
	ExReleaseResourceLite(&fcb->map_lock);
	if (NT_SUCCESS(status)) {
		out->ExtentCount = n;
		status = write_output(irp, out, head + n * sizeof(out->Extents[0]));
		if (NT_SUCCESS(status) && more)
			status = STATUS_BUFFER_OVERFLOW;
	}
	fsd_free(out);
	return status;
}

/* --- Move --- */

struct move_job {
	struct fcb	*fcb;
	ULONGLONG	off, disk;
	ULONG		len;
	PUCHAR		copy;			/* COPY_CHUNK bytes */
	NTSTATUS	status;
};

/*
 * Copy, then change the location. A power cut leaves the whole file in one of the two
 * places: the old one is only reused after the journal is written.
 */
static void
do_move(void *arg)
{
	struct move_job	*job = arg;
	struct fcb	*fcb = job->fcb;
	struct vcb	*vcb = fcb->vcb;
	uint64_t	at = job->disk, len;
	struct extent	*e;
	ULONG		done, part;
	int		error;

	job->status = STATUS_VOLUME_DISMOUNTED;
	if (!fcb->ip || !vcb->vol || !vcb->writable)
		return;
	for (done = 0; done < job->len; done += part) {
		e = find_extent(fcb, job->off + done);
		job->status = STATUS_INVALID_PARAMETER;
		if (!e || e->disk < 0)
			return;
		part = (ULONG)min(e->off + e->len - (job->off + done), job->len - done);
	}
	/* the room must be free for the journal on the disk too */
	vcb->dirty = TRUE;
	error = xc_commit(vcb->vol);
	if (!error)
		error = xc_next_free(vcb->vol, &at, &len);
	if (error) {
		job->status = core_status(error);
		return;
	}
	job->status = STATUS_ALREADY_COMMITTED;
	if (at != job->disk || len < job->len)
		return;
	job->status = STATUS_IO_DEVICE_ERROR;
	for (done = 0; done < job->len; done += part) {
		e = find_extent(fcb, job->off + done);
		part = (ULONG)min(min(e->off + e->len - (job->off + done),
				      job->len - done), COPY_CHUNK);
		if (read_for_core(vcb, job->copy, part, e->disk + (job->off + done - e->off)) ||
		    write_for_core(vcb, job->copy, part, job->disk + done))
			return;
	}
	job->status = STATUS_INSUFFICIENT_RESOURCES;
	if (!map_room(fcb, job->len / vcb->info.block_size))
		return;
	error = xc_move(fcb->ip, job->off, job->len, job->disk);
	job->status = core_status(error);
	if (job->status == STATUS_INSUFFICIENT_RESOURCES)	/* not begun */
		return;
	job->status = map_load(fcb, fcb->ip, job->off, job->off + job->len);
	if (!NT_SUCCESS(job->status))
		fcb->mapped = FALSE;
	else if (error)
		job->status = error == -EEXIST ? STATUS_ALREADY_COMMITTED : core_status(error);
	refresh_stat(fcb);
	update_free(vcb);
}

static NTSTATUS
move_blocks(struct fcb *fcb, ULONGLONG off, ULONGLONG disk, ULONGLONG len)
{
	struct move_job	job = { .fcb = fcb };
	NTSTATUS	status = STATUS_SUCCESS;

	job.copy = ExAllocatePoolWithTag(NonPagedPoolNx, COPY_CHUNK, TAG_FSD);
	if (!job.copy)
		return STATUS_INSUFFICIENT_RESOURCES;
	while (len && NT_SUCCESS(status)) {
		job.off = off;
		job.disk = disk;
		job.len = (ULONG)min(len, MOVE_CHUNK);
		ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
		if (!fcb->mapped)
			status = STATUS_VOLUME_DISMOUNTED;
		else if (fcb->st.shared)
			status = STATUS_NOT_SUPPORTED;	/* would lose the sharing */
		else
			status = core_run(do_move, &job);
		ExReleaseResourceLite(&fcb->map_lock);
		if (NT_SUCCESS(status))
			status = job.status;
		off += job.len;
		disk += job.len;
		len -= job.len;
	}
	ExFreePoolWithTag(job.copy, TAG_FSD);
	return status;
}

static NTSTATUS
move_file(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	MOVE_FILE_DATA	*in = irp->AssociatedIrp.SystemBuffer;
	ULONG		bs = vcb->info.block_size;
	PFILE_OBJECT	file;
	struct fcb	*fcb;
	NTSTATUS	status;

	if (sp->Parameters.FileSystemControl.InputBufferLength < sizeof(*in))
		return STATUS_INVALID_PARAMETER;
	if (in->StartingVcn.QuadPart < 0 || in->StartingLcn.QuadPart < 0 || !in->ClusterCount ||
	    (ULONGLONG)in->StartingVcn.QuadPart > MAXLONGLONG / bs - in->ClusterCount ||
	    (ULONGLONG)in->StartingLcn.QuadPart > MAXLONGLONG / bs - in->ClusterCount)
		return STATUS_INVALID_PARAMETER;
	/* get_bitmap() shows this room, but XFS waits for BitLocker; another error, and BitLocker asks again for ever */
	if ((ULONGLONG)in->StartingLcn.QuadPart + in->ClusterCount > vcb->info.size / bs)
		return (ULONGLONG)in->StartingLcn.QuadPart + in->ClusterCount <= vcb->grow_to / bs ?
			STATUS_DISK_FULL : STATUS_INVALID_PARAMETER;
	status = ObReferenceObjectByHandle(in->FileHandle, 0, *__imp_IoFileObjectType,
					   irp->RequestorMode, (PVOID *)&file, NULL);
	if (!NT_SUCCESS(status))
		return status;
	fcb = FCB(file);
	if (file->Vpb != vcb->vpb || !fcb || fcb->vcb != vcb || fcb->kind != FCB_FILE)
		status = STATUS_INVALID_PARAMETER;
	else if (fcb->pinned || (irp->RequestorMode == UserMode && CCB(file) && CCB(file)->name &&
				 is_bitlocker_file(&CCB(file)->name->path)))
		status = STATUS_ACCESS_DENIED;
	else
		status = load_map(fcb);
	if (NT_SUCCESS(status))
		status = move_blocks(fcb, in->StartingVcn.QuadPart * bs,
				     in->StartingLcn.QuadPart * bs,
				     (ULONGLONG)in->ClusterCount * bs);
	ObDereferenceObject(file);
	return status;
}

NTSTATUS
space_fsctl(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	PFILE_OBJECT	file = sp->FileObject;
	struct fcb	*fcb = FCB(file);
	ULONG		code = sp->Parameters.FileSystemControl.FsControlCode;
	NTSTATUS	status = check_volume(vcb);

	if (!NT_SUCCESS(status))
		return status;
	if (code == FSCTL_GET_RETRIEVAL_POINTERS)
		return get_pointers(fcb, irp, sp);
	if (fcb->kind != FCB_VOLUME)
		return STATUS_INVALID_PARAMETER;
	/* Windows only gives this access to the volume to administrators */
	if (!file->ReadAccess && !file->WriteAccess)
		return STATUS_ACCESS_DENIED;
	if (code == FSCTL_MOVE_FILE && resizer_of(irp) != RESIZER_NONE)
		return STATUS_NOT_SUPPORTED;		/* see get_bitmap() */
	if (code != FSCTL_GET_VOLUME_BITMAP && !vcb->writable)
		return STATUS_MEDIA_WRITE_PROTECTED;
	if (code != FSCTL_GET_VOLUME_BITMAP && vcb->damaged)
		return STATUS_DISK_CORRUPT_ERROR;
	if (code == FSCTL_XFSWIN_TRIM)
		return trim_free(vcb, irp, sp);		/* without locks: see trim_step() */
	/* prevents a dismount during the work, nothing else */
	ExAcquireResourceSharedLite(&vcb->lock, TRUE);
	if (vcb->flags & (VCB_LOCKED | VCB_DISMOUNTED | VCB_LOST))
		status = STATUS_VOLUME_DISMOUNTED;
	else if (code == FSCTL_GET_VOLUME_BITMAP)
		status = get_bitmap(vcb, irp, sp);
	else
		status = move_file(vcb, irp, sp);
	ExReleaseResourceLite(&vcb->lock);
	return status;
}
