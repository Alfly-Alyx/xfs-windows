// SPDX-License-Identifier: GPL-2.0
/*
 * Size of a mounted volume: FSCTL_EXTEND_VOLUME after Windows has made the partition larger, and
 * FSCTL_SHRINK_VOLUME before it makes it smaller. The core moves what is in the way, one step at a
 * time; the programs keep working between two steps, and their open files follow.
 *
 * Disk Management, diskpart and PowerShell only ask a filesystem that they know. Their services, and
 * nobody else, get the name NTFS, and the few numbers of NTFS that they compute with.
 */
#include "fsd.h"

/* --- Who asks --- */

/* S-1-5-80-...: NT SERVICE\defragsvc, which computes how much a volume can shrink */
static const ULONG defragsvc[6] = { 80, 654447679UL, 1163530548UL, 981569129UL,
	3608673666UL, 3128964045UL };

static BOOLEAN
is_defrag_service(void)
{
	PACCESS_TOKEN	token = PsReferencePrimaryToken(PsGetCurrentProcess());
	PTOKEN_GROUPS	groups = NULL;
	SID		*sid;
	ULONG		i;
	BOOLEAN		yes = FALSE;

	if (NT_SUCCESS(SeQueryInformationToken(token, TokenGroups, (PVOID *)&groups)))
		for (i = 0; !yes && i < groups->GroupCount; i++) {
			sid = groups->Groups[i].Sid;
			yes = sid->IdentifierAuthority.Value[5] == 5 && sid->SubAuthorityCount == 6 &&
				RtlCompareMemory(sid->SubAuthority, defragsvc, sizeof(defragsvc)) ==
				sizeof(defragsvc);
		}
	if (groups)
		ExFreePool(groups);
	PsDereferencePrimaryToken(token);
	return yes;
}

enum resizer
program_of(PIRP irp)
{
	static const struct {
		PCWSTR		program;
		enum resizer	who;
	} known[] = {
		{ L"\\System32\\vds.exe", RESIZER_DISKS },
		{ L"\\System32\\svchost.exe", RESIZER_DEFRAG },
		{ L"\\VeraCryptExpander.exe", RESIZER_VERACRYPT },
	};
	UNICODE_STRING	end, part, *name;
	enum resizer	who = RESIZER_NONE;
	ULONG		i;

	if (irp->RequestorMode == KernelMode ||
	    !NT_SUCCESS(SeLocateProcessImageName(PsGetCurrentProcess(), &name)))
		return RESIZER_NONE;
	for (i = 0; i < RTL_NUMBER_OF(known); i++) {
		RtlInitUnicodeString(&part, known[i].program);
		if (name->Length < part.Length)
			continue;
		end.Length = end.MaximumLength = part.Length;
		end.Buffer = name->Buffer + (name->Length - part.Length) / sizeof(WCHAR);
		if (RtlEqualUnicodeString(&end, &part, TRUE))
			who = known[i].who;
	}
	ExFreePool(name);
	return who == RESIZER_DEFRAG && !is_defrag_service() ? RESIZER_NONE : who;
}

#define RESIZER_TIME	(120 * 10000000ULL)

/*
 * irp: for a mounted volume. The service of defragsvc also optimizes the disks, see name_for(): here it
 * only counts while Disk Management or diskpart are at work, that is, soon after a
 * request of vds.exe about any XFS volume: vds.exe remembers what it asked about the others.
 */
enum resizer
resizer_of(PIRP irp)
{
	struct vcb	*vcb = SP(irp)->DeviceObject->DeviceExtension;
	enum resizer	who = program_of(irp);
	ULONGLONG	now;

	if (who == RESIZER_NONE)
		return who;
	now = KeQueryInterruptTime();
	if (who == RESIZER_DEFRAG && !vcb->shrinking &&
	    (!global.resizer_seen || now - global.resizer_seen > RESIZER_TIME))
		return RESIZER_NONE;
	global.resizer_seen = now;
	return who;
}

/*
 * The window "Optimize Drives", its weekly task and defrag.exe refuse a filesystem that they do not know.
 * Under the name FAT32, they defragment with the standard requests only, which space.c answers, and that
 * suits a hard disk; under the name NTFS, they send the free space to an SSD: see trim_for_windows().
 */
static BOOLEAN
optimizes(PIRP irp)
{
	static const PCWSTR	known[] = { L"\\System32\\dfrgui.exe", L"\\System32\\Defrag.exe" };
	UNICODE_STRING		end, part, *name;
	BOOLEAN			yes = FALSE;
	ULONG			i;

	if (program_of(irp) == RESIZER_DEFRAG)
		return TRUE;
	if (irp->RequestorMode == KernelMode ||
	    !NT_SUCCESS(SeLocateProcessImageName(PsGetCurrentProcess(), &name)))
		return FALSE;
	for (i = 0; i < RTL_NUMBER_OF(known); i++) {
		RtlInitUnicodeString(&part, known[i]);
		if (name->Length < part.Length)
			continue;
		end.Length = end.MaximumLength = part.Length;
		end.Buffer = name->Buffer + (name->Length - part.Length) / sizeof(WCHAR);
		yes |= RtlEqualUnicodeString(&end, &part, TRUE);
	}
	ExFreePool(name);
	return yes;
}

PCWSTR
name_for(PIRP irp)
{
	struct vcb	*vcb = SP(irp)->DeviceObject->DeviceExtension;

	if (resizer_of(irp) != RESIZER_NONE)
		return L"NTFS";
	if (!vcb->writable || vcb->damaged || !optimizes(irp))
		return L"XFS";
	return vcb->turns ? L"FAT32" : L"NTFS";
}

/* --- Steps, in core_run --- */

struct resize_job {
	struct vcb	*vcb;
	ULONGLONG	bytes, disk;
	uint64_t	least, ino;
	struct fcb	*fcb;
	BOOLEAN		busy;
	int		error;			/* 1: there is more to do */
};

static void
do_least(void *arg)
{
	struct resize_job	*job = arg;

	job->error = -EIO;
	if (job->vcb->vol)
		job->error = xc_smallest(job->vcb->vol, &job->least);
}

/* The core changed this inode through a copy of its own. */
static void
on_changed(void *ctx, uint64_t ino, uint64_t new_ino)
{
	struct fcb	*fcb = find_fcb(ctx, ino);

	UNREFERENCED_PARAMETER(new_ino);
	if (fcb && fcb->ip && xc_refresh(fcb->ip))
		fcb->mapped = FALSE;
	else if (fcb)
		refresh_stat(fcb);
}

static void
do_begin(void *arg)
{
	struct resize_job	*job = arg;
	struct vcb		*vcb = job->vcb;

	/* a TRIM on its way would erase what is put in its blocks, or what follows the new end */
	job->busy = vcb->trimming;
	if (job->busy)
		return;
	job->error = -EIO;
	if (!vcb->vol)
		return;
	xc_shrink_end(vcb->vol);
	vcb->dirty = TRUE;
	job->error = xc_shrink_begin(vcb->vol, job->bytes, on_changed, vcb);
	vcb->shrinking = !job->error;
	update_free(vcb);
}

static void
do_end(void *arg)
{
	struct vcb	*vcb = arg;

	vcb->shrinking = FALSE;
	vcb->shrink_to = 0;
	if (vcb->vol)
		xc_shrink_end(vcb->vol);
	update_free(vcb);
}

static void
do_find(void *arg)
{
	struct resize_job	*job = arg;

	job->ino = 0;
	job->error = -EIO;
	if (!job->vcb->vol)
		return;
	job->vcb->dirty = TRUE;
	job->error = xc_shrink_find(job->vcb->vol, &job->ino);
	update_free(job->vcb);
}

/* The new place of a part of the file. What is only in the cache has none yet. */
static NTSTATUS
follow(struct fcb *fcb, ULONGLONG off, ULONGLONG end)
{
	NTSTATUS	status = STATUS_SUCCESS;
	uint64_t	len;
	int64_t		disk;

	for (; off < end && NT_SUCCESS(status); off += len) {
		len = end - off;
		if (xc_map(fcb->ip, off, &len, &disk))
			return STATUS_IO_DEVICE_ERROR;
		if (disk >= 0)
			status = map_set(fcb, off, len, disk);
	}
	return status;
}

static void
renumber(struct vcb *vcb, struct fcb *fcb, uint64_t ino, uint64_t new_ino)
{
	PLIST_ENTRY	e, n;
	struct name	*name;
	struct fcb	*other;

	/* the names of the files kept by the indexes of the directories */
	free_indexes(vcb);
	for (e = vcb->fcbs.Flink; e != &vcb->fcbs; e = e->Flink) {
		other = CONTAINING_RECORD(e, struct fcb, link);
		for (n = other->names.Flink; n != &other->names; n = n->Flink) {
			name = CONTAINING_RECORD(n, struct name, link);
			if (name->parent == ino)
				name->parent = new_ino;
		}
	}
	if (!fcb)
		return;
	unlist_fcb(fcb);
	fcb->st.ino = new_ino;
	list_fcb(fcb);
}

/* job->fcb, if the file is open: its map_lock is held. */
static void
do_step(void *arg)
{
	struct resize_job	*job = arg;
	struct fcb		*fcb = job->fcb;
	struct vcb		*vcb = job->vcb;
	struct xc_moved		moved = { 0 };

	job->error = -EIO;
	if (!vcb->vol)
		return;
	/* each piece that moves can split a part of the map in three */
	job->error = -ENOMEM;
	if (fcb && fcb->mapped && !map_room(fcb, 2 * XC_SHRINK_PIECES))
		return;
	job->error = xc_shrink_move(vcb->vol, &moved);
	/* a part of the file can have moved before the error */
	if (moved.new_ino && moved.new_ino != moved.ino)
		renumber(vcb, fcb, moved.ino, moved.new_ino);
	if (fcb && fcb->ip && moved.new_ino) {
		if (moved.new_ino != moved.ino ? xc_renumber(fcb->ip, moved.new_ino) :
						 xc_refresh(fcb->ip))
			fcb->mapped = FALSE;		/* an error is better than wrong data */
		else if (fcb->mapped && moved.len &&
			 !NT_SUCCESS(follow(fcb, moved.off, moved.off + moved.len)))
			fcb->mapped = FALSE;
		refresh_stat(fcb);
	}
	update_free(vcb);
}

static void
do_grow(void *arg)
{
	struct resize_job	*job = arg;
	struct vcb		*vcb = job->vcb;

	job->error = -EIO;
	if (!vcb->vol)
		return;
	vcb->dirty = TRUE;
	job->error = xc_grow(vcb->vol, job->bytes, job->disk);
	xc_get_info(vcb->vol, &vcb->info);
	/* the margin follows the size */
	xc_set_promises(vcb->vol, &vcb->reserved, spare_blocks(vcb));
}

static void
do_shrink(void *arg)
{
	struct resize_job	*job = arg;
	struct vcb		*vcb = job->vcb;

	job->error = -EIO;
	if (!vcb->vol)
		return;
	vcb->dirty = TRUE;
	job->error = xc_shrink_commit(vcb->vol, job->disk);
	vcb->shrinking = FALSE;
	vcb->shrink_to = 0;
	xc_get_info(vcb->vol, &vcb->info);
	/* the margin follows the size */
	xc_set_promises(vcb->vol, &vcb->reserved, spare_blocks(vcb));
}

/* --- Requests --- */

/* vcb->lock is held */
static NTSTATUS
can_resize(struct vcb *vcb)
{
	if (vcb->closing || (vcb->flags & (VCB_DISMOUNTED | VCB_LOST)))
		return STATUS_VOLUME_DISMOUNTED;
	if ((vcb->flags & VCB_LOCKED) || vcb->masked)
		return STATUS_ACCESS_DENIED;
	if (vcb->crypt || !vcb->writable)
		return STATUS_MEDIA_WRITE_PROTECTED;
	return vcb->damaged ? STATUS_DISK_CORRUPT_ERROR : STATUS_SUCCESS;
}

static NTSTATUS
run(void (*fn)(void *), struct resize_job *job)
{
	NTSTATUS	status = core_run(fn, job);

	return !NT_SUCCESS(status) ? status : job->error > 0 ? STATUS_SUCCESS :
			core_status(job->error);
}

/* vcb->lock exclusive */
static void
new_size(struct vcb *vcb, ULONGLONG size)
{
	vcb->size = size;
	vcb->volume.header.AllocationSize.QuadPart = vcb->volume.header.FileSize.QuadPart =
		vcb->volume.header.ValidDataLength.QuadPart = size;
}

/*
 * The places that BitLocker keeps for itself, copies of its keys included: never moved, so never cut.
 * vcb->lock exclusive.
 */
static NTSTATUS
bitlocker_allows(struct vcb *vcb, ULONGLONG size)
{
	struct xc_range	areas[RTL_NUMBER_OF(vcb->areas)];
	ULONG		i, nr = vcb->nr_areas;
	BOOLEAN		yes, known;
	NTSTATUS	status = has_bitlocker(vcb, &yes);

	if (!NT_SUCCESS(status) || !yes)
		return status;
	/* they can have changed since the mount */
	RtlCopyMemory(areas, vcb->areas, sizeof(areas));
	vcb->no_memory = FALSE;
	known = find_areas(vcb);
	if (vcb->no_memory) {
		RtlCopyMemory(vcb->areas, areas, sizeof(areas));
		vcb->nr_areas = nr;
		vcb->no_memory = FALSE;
		return STATUS_INSUFFICIENT_RESOURCES;
	}
	if (!known || !vcb->nr_areas)
		return STATUS_NOT_SUPPORTED;
	for (i = 0; i < vcb->nr_areas; i++)
		if (vcb->areas[i].off + vcb->areas[i].len > size)
			return STATUS_NOT_SUPPORTED;
	return STATUS_SUCCESS;
}

/*
 * BitLocker only encrypts what was added to the partition some time after FSCTL_EXTEND_VOLUME: it
 * asks for the pointers and the bitmap of the volume, then this room changes at once from what the
 * disk holds to its decryption, noise. The new groups of XFS, written before that, would be lost, and
 * the volume with them. So a known text is put at both ends of the new room, and XFS only grows once
 * neither can be read any more, or once the disk under BitLocker holds something else: what it writes
 * there is encrypted already. Without that, the volume keeps its size: nothing is lost.
 */
#define PROOF_SIZE	4096
#define PROOF_TIME	(120 * 10000000ULL)

/* Anywhere in the page: a part of it can change before the others. */
static BOOLEAN
shows(const UCHAR *buf, const char *text)
{
	ULONG	i;

	for (i = 0; i < PROOF_SIZE; i += 16)
		if (RtlCompareMemory(buf + i, text, 16) == 16)
			return TRUE;
	return FALSE;
}

/* To read, no lock is held: BitLocker could wait for it, as in trim_step(). */
static NTSTATUS
proof(struct vcb *vcb, ULONGLONG from, ULONGLONG to, BOOLEAN write, BOOLEAN *changed)
{
	static const char	text[16] = "XFS waits here.";
	ULONGLONG		at[2] = { ROUND_UP(from, PROOF_SIZE), to / PROOF_SIZE * PROOF_SIZE - PROOF_SIZE };
	NTSTATUS		status = STATUS_SUCCESS;
	PUCHAR			buf;
	ULONG			i, j;

	if (to < from + 3 * PROOF_SIZE)
		return STATUS_NOT_SUPPORTED;
	buf = ExAllocatePoolWithTag(NonPagedPoolNx, PROOF_SIZE, TAG_FSD);
	if (!buf)
		return STATUS_INSUFFICIENT_RESOURCES;
	*changed = TRUE;
	for (i = 0; i < 2 && NT_SUCCESS(status); i++) {
		if (write) {
			for (j = 0; j < PROOF_SIZE; j += sizeof(text))
				RtlCopyMemory(buf + j, text, sizeof(text));
			status = vol_write(vcb, buf, PROOF_SIZE, at[i]);
			continue;
		}
		status = vol_read(vcb, vcb->sector, buf, PROOF_SIZE, at[i]);
		if (!NT_SUCCESS(status) || !shows(buf, text))
			continue;
		status = read_under_bitlocker(vcb, buf, PROOF_SIZE, at[i]);
		if (NT_SUCCESS(status) && shows(buf, text))
			*changed = FALSE;
	}
	ExFreePoolWithTag(buf, TAG_FSD);
	return status;
}

/* In the background, every second. The caller keeps vcb, without locks. */
void
grow_later(struct vcb *vcb)
{
	ULONGLONG		to = vcb->grow_to;
	struct resize_job	job = { .vcb = vcb, .bytes = to, .disk = to };
	BOOLEAN			changed = FALSE, late;
	LARGE_INTEGER		now;
	NTSTATUS		status;

	if (!to)
		return;
	KeQuerySystemTimePrecise(&now);
	late = (ULONGLONG)(now.QuadPart - vcb->grow_since.QuadPart) > PROOF_TIME;
	status = proof(vcb, vcb->proven, to, FALSE, &changed);
	if (NT_SUCCESS(status) && changed)
		status = commit(vcb, TRUE);
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	if (vcb->grow_to == to && NT_SUCCESS(status) && changed && !(vcb->flags & VCB_LOCKED)) {
		status = can_resize(vcb);
		if (NT_SUCCESS(status))
			status = run(do_grow, &job);
		/* without memory, nothing was begun: again in a second */
		if (status != STATUS_INSUFFICIENT_RESOURCES || late) {
			vcb->proven = to;
			vcb->grow_to = 0;
		}
		trace("larger under BitLocker", status);
	} else if (vcb->grow_to == to && (late ||
			(!NT_SUCCESS(status) && status != STATUS_INSUFFICIENT_RESOURCES))) {
		vcb->grow_to = 0;
		trace("not larger under BitLocker", status);
	}
	ExReleaseResourceLite(&vcb->lock);
}

static NTSTATUS
grow(struct vcb *vcb, ULONGLONG bytes)
{
	GET_LENGTH_INFORMATION	length;
	BOOLEAN			later = FALSE, changed;
	struct resize_job	job = { .vcb = vcb, .bytes = bytes };
	NTSTATUS		status;

	grow_later(vcb);
	status = commit(vcb, TRUE);
	if (!NT_SUCCESS(status))
		return status;
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	status = can_resize(vcb);
	if (NT_SUCCESS(status))
		status = bitlocker_allows(vcb, bytes);
	if (NT_SUCCESS(status))
		status = disk_ioctl(vcb->target, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &length,
				    sizeof(length));
	if (NT_SUCCESS(status)) {
		job.disk = length.Length.QuadPart;
		if (bytes > job.disk || bytes < vcb->info.size)
			status = STATUS_INVALID_PARAMETER;
	}
	if (NT_SUCCESS(status) && !vcb->grow_to && vcb->nr_areas) {
		/*
		 * What was added before a power cut can still be waiting for BitLocker. Its copies can
		 * also be late: never below the end of XFS.
		 */
		vcb->proven = max(min(vcb->size, vcb->coded), vcb->info.size);
		trace("encrypted, MiB", (ULONG)(vcb->coded >> 20));
	}
	if (NT_SUCCESS(status) && job.disk > vcb->proven)
		status = has_bitlocker(vcb, &later);
	if (NT_SUCCESS(status) && vcb->shrinking)
		core_run(do_end, vcb);
	if (later) {
		vcb->grow_to = 0;
		status = proof(vcb, vcb->proven, job.disk, TRUE, &changed);
		if (NT_SUCCESS(status)) {
			KeQuerySystemTimePrecise(&vcb->grow_since);
			vcb->grow_to = job.disk;
		}
	} else if (NT_SUCCESS(status)) {
		status = run(do_grow, &job);
		if (NT_SUCCESS(status))
			vcb->proven = job.disk;
	}
	if (NT_SUCCESS(status))
		new_size(vcb, job.disk);
	ExReleaseResourceLite(&vcb->lock);
	return status;
}

/* One step: *more, until nothing is left in the part to be cut. */
static NTSTATUS
step(struct vcb *vcb, BOOLEAN *more)
{
	struct resize_job	job = { .vcb = vcb };
	NTSTATUS		status;

	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	status = can_resize(vcb);
	if (NT_SUCCESS(status) && !vcb->shrinking)
		status = STATUS_CANCELLED;		/* by another request */
	if (NT_SUCCESS(status))
		status = run(do_find, &job);
	*more = job.error == 1;
	if (NT_SUCCESS(status) && *more && job.ino) {
		job.fcb = find_fcb(vcb, job.ino);
		if (job.fcb && job.fcb->pinned) {
			status = STATUS_NOT_SUPPORTED;
		} else {
			if (job.fcb)
				ExAcquireResourceExclusiveLite(&job.fcb->map_lock, TRUE);
			status = run(do_step, &job);
			if (job.fcb)
				ExReleaseResourceLite(&job.fcb->map_lock);
		}
	}
	/* what the programs have written, and that waits in the cache, needs its room */
	if (NT_SUCCESS(status) && vcb->reserved && !room_for(vcb, vcb->reserved))
		status = STATUS_DISK_FULL;
	ExReleaseResourceLite(&vcb->lock);
	return status;
}

static NTSTATUS
prepare(struct vcb *vcb, PIRP irp, ULONGLONG bytes)
{
	struct resize_job	job = { .vcb = vcb, .bytes = bytes };
	BOOLEAN			more = TRUE;
	NTSTATUS		status;

	do {
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		job.busy = FALSE;
		status = can_resize(vcb);
		if (NT_SUCCESS(status) && vcb->grow_to)
			status = STATUS_DEVICE_BUSY;
		if (NT_SUCCESS(status) && bytes >= vcb->size)
			status = STATUS_INVALID_PARAMETER;
		if (NT_SUCCESS(status))
			status = bitlocker_allows(vcb, bytes);
		if (NT_SUCCESS(status))
			status = flush_volume(vcb, FALSE, FALSE);
		if (NT_SUCCESS(status))
			status = run(do_begin, &job);
		ExReleaseResourceLite(&vcb->lock);
		if (job.busy)
			KeWaitForSingleObject(&vcb->trim_idle, Executive, KernelMode, FALSE, NULL);
	} while (job.busy);
	if (!NT_SUCCESS(status))
		return status;
	while (more && NT_SUCCESS(status))
		status = irp->Cancel ? STATUS_CANCELLED : step(vcb, &more);
	/* the moves are kept, whatever comes next */
	if (NT_SUCCESS(status))
		status = commit(vcb, TRUE);
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	if (NT_SUCCESS(status))
		vcb->shrink_to = bytes;
	else if (vcb->shrinking)
		core_run(do_end, vcb);
	ExReleaseResourceLite(&vcb->lock);
	return status;
}

static NTSTATUS
cut(struct vcb *vcb)
{
	struct resize_job	job = { .vcb = vcb };
	NTSTATUS		status;

	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	status = can_resize(vcb);
	job.bytes = vcb->shrink_to;
	job.disk = vcb->size;
	if (NT_SUCCESS(status) && (!vcb->shrinking || !job.bytes))
		status = STATUS_INVALID_PARAMETER;
	if (NT_SUCCESS(status))
		status = bitlocker_allows(vcb, job.bytes);
	if (NT_SUCCESS(status)) {
		status = run(do_shrink, &job);
		if (NT_SUCCESS(status))
			status = commit(vcb, TRUE);
		if (NT_SUCCESS(status)) {
			vcb->proven = job.bytes;
			new_size(vcb, job.bytes);
		}
	}
	ExReleaseResourceLite(&vcb->lock);
	return status;
}

NTSTATUS
smallest_size(struct vcb *vcb, ULONGLONG *bytes)
{
	struct resize_job	job = { .vcb = vcb };
	NTSTATUS		status = run(do_least, &job);
	ULONG			i;

	*bytes = max(job.least, (vcb->info.total_blocks / 100) * vcb->info.block_size);
	for (i = 0; i < vcb->nr_areas; i++)
		*bytes = max(*bytes, vcb->areas[i].off + vcb->areas[i].len);
	return status;
}

/* What NTFS would say, for the programs of resizer_of(). */
static NTSTATUS
ntfs_numbers(struct vcb *vcb, PIRP irp, ULONG max)
{
	NTFS_VOLUME_DATA_BUFFER	*d = irp->AssociatedIrp.SystemBuffer;

	if (!d || max < sizeof(*d))
		return STATUS_BUFFER_TOO_SMALL;
	RtlZeroMemory(d, sizeof(*d));
	d->VolumeSerialNumber.QuadPart = vcb->vpb->SerialNumber;
	d->NumberSectors.QuadPart = vcb->size / vcb->sector;
	d->TotalClusters.QuadPart = vcb->size / vcb->info.block_size;
	d->FreeClusters.QuadPart = vcb->info.free_blocks;
	d->BytesPerSector = vcb->sector;
	d->BytesPerCluster = vcb->info.block_size;
	d->BytesPerFileRecordSegment = 1024;
	irp->IoStatus.Information = sizeof(*d);
	return STATUS_SUCCESS;
}

NTSTATUS
resize_fsctl(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	PFILE_OBJECT			file = sp->FileObject;
	ULONG				code = sp->Parameters.FileSystemControl.FsControlCode;
	ULONG				len = sp->Parameters.FileSystemControl.InputBufferLength;
	PVOID				in = irp->AssociatedIrp.SystemBuffer;
	SHRINK_VOLUME_INFORMATION	*s = in;
	ULONGLONG			sectors;
	NTSTATUS			status;

	if (code == FSCTL_GET_COMPRESSION) {
		/* without this answer, Disk Management warns that the content will be erased */
		if (resizer_of(irp) == RESIZER_NONE)
			return STATUS_INVALID_DEVICE_REQUEST;
		if (!in || sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(USHORT))
			return STATUS_INVALID_PARAMETER;
		*(PUSHORT)in = COMPRESSION_FORMAT_NONE;
		irp->IoStatus.Information = sizeof(USHORT);
		return STATUS_SUCCESS;
	}
	if (code == FSCTL_GET_NTFS_VOLUME_DATA)
		return resizer_of(irp) == RESIZER_NONE && (vcb->turns || !optimizes(irp)) ? STATUS_INVALID_DEVICE_REQUEST :
			ntfs_numbers(vcb, irp, sp->Parameters.FileSystemControl.OutputBufferLength);
	if (FCB(file)->kind != FCB_VOLUME || !in ||
	    len < (code == FSCTL_EXTEND_VOLUME ? sizeof(LONGLONG) : sizeof(*s)))
		return STATUS_INVALID_PARAMETER;
	/* Windows only gives this access to the volume to administrators */
	if (!file->ReadAccess && !file->WriteAccess)
		return STATUS_ACCESS_DENIED;
	status = check_volume(vcb);
	if (!NT_SUCCESS(status))
		return status;
	sectors = code == FSCTL_EXTEND_VOLUME ? *(PULONGLONG)in : (ULONGLONG)s->NewNumberOfSectors;
	if (sectors > MAXLONGLONG / vcb->sector)
		return STATUS_INVALID_PARAMETER;
	if (code == FSCTL_EXTEND_VOLUME)
		return grow(vcb, sectors * vcb->sector);
	switch (s->ShrinkRequestType) {
	case ShrinkPrepare:
		return prepare(vcb, irp, sectors * vcb->sector);
	case ShrinkCommit:
		return cut(vcb);
	case ShrinkAbort:
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		if (vcb->shrinking)
			core_run(do_end, vcb);
		ExReleaseResourceLite(&vcb->lock);
		return STATUS_SUCCESS;
	default:
		return STATUS_INVALID_PARAMETER;
	}
}
