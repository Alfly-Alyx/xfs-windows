// SPDX-License-Identifier: GPL-2.0
/*
 * BitLocker can only be turned on if the first sector of the disk is the one of a filesystem of
 * Windows, and it reads this sector under us. xfsbitlocker.exe asks for a mask: the start of an
 * NTFS volume that NTFS itself refuses to mount, with the XFS superblock in its free part. It is
 * written in one piece, like any superblock, so a power cut leaves either one or the other. The
 * driver gives the superblock back as soon as BitLocker has started, when xfsbitlocker.exe ends
 * for any reason, or at the next mount if the machine stopped before.
 */
#include "fsd.h"
#include "xfsfsd_ioctl.h"

#define SUPER_AT	92			/* 84 bytes of NTFS fields, then our mark */
#define SUPER_LEN	416			/* the rest of the sector must be zeros */
#define MARK_AT		84

static const UCHAR	mark[8] = { 'X', 'F', 'S', 'w', 'i', 'n', '0', '1' };

/* The superblock comes back in the first 512 bytes of the sector. FALSE: this is not a mask. */
BOOLEAN
mask_remove(PUCHAR sector)
{
	UCHAR	super[SUPER_LEN];

	if (RtlCompareMemory(sector + MARK_AT, mark, sizeof(mark)) != sizeof(mark) ||
	    RtlCompareMemory(sector + SUPER_AT, "XFSB", 4) != 4 ||
	    sector[510] != 0x55 || sector[511] != 0xAA)
		return FALSE;
	RtlCopyMemory(super, sector + SUPER_AT, SUPER_LEN);
	RtlZeroMemory(sector, MASK_SIZE);
	RtlCopyMemory(sector, super, SUPER_LEN);
	return TRUE;
}

/* FALSE: this superblock does not fit. */
static BOOLEAN
mask_put(PUCHAR sector, ULONG sector_size, ULONGLONG size)
{
	UCHAR		super[SUPER_LEN];
	ULONGLONG	sectors = size / sector_size - 1;
	ULONG		i, block;

	for (i = SUPER_LEN; i < MASK_SIZE; i++)
		if (sector[i])
			return FALSE;
	RtlCopyMemory(super, sector, SUPER_LEN);
	if (RtlCompareMemory(super, "XFSB", 4) != 4)
		return FALSE;
	RtlZeroMemory(sector, MASK_SIZE);
	RtlCopyMemory(sector, "\xEB\x52\x90NTFS    ", 11);
	sector[11] = (UCHAR)sector_size;
	sector[12] = (UCHAR)(sector_size >> 8);
	block = (ULONG)super[4] << 24 | super[5] << 16 | super[6] << 8 | super[7];
	sector[13] = (UCHAR)(block / sector_size);
	sector[21] = 0xF8;
	sector[24] = 0x3F;
	sector[26] = 0xFF;
	sector[36] = sector[38] = 0x80;
	RtlCopyMemory(sector + 40, &sectors, 8);
	/* no size of file records nor of indexes: NTFS does not take it for one of its volumes */
	RtlCopyMemory(sector + MARK_AT, mark, sizeof(mark));
	RtlCopyMemory(sector + SUPER_AT, super, SUPER_LEN);
	sector[510] = 0x55;
	sector[511] = 0xAA;
	return TRUE;
}

/* Instead of vol_read() for the start of a volume that has a mask. */
NTSTATUS
mask_read(struct vcb *vcb, PVOID buf, ULONG len, ULONGLONG off)
{
	ULONG		first = min(len, MASK_SIZE - (ULONG)off);
	PUCHAR		tmp;
	NTSTATUS	status;

	status = vol_buf(vcb, IRP_MJ_READ, buf, len, off);
	if (!NT_SUCCESS(status))
		return status;
	tmp = ExAllocatePoolWithTag(NonPagedPoolNx, MASK_SIZE, TAG_FSD);
	if (!tmp)
		return STATUS_INSUFFICIENT_RESOURCES;
	status = vol_buf(vcb, IRP_MJ_READ, tmp, MASK_SIZE, 0);
	if (NT_SUCCESS(status) && mask_remove(tmp))
		RtlCopyMemory(buf, tmp + off, first);
	ExFreePoolWithTag(tmp, TAG_FSD);
	return status;
}

/* Instead of vol_write(): the superblock changes, the mask stays. */
NTSTATUS
mask_write(struct vcb *vcb, PVOID buf, ULONG len, ULONGLONG off)
{
	PUCHAR		tmp;
	NTSTATUS	status = STATUS_INVALID_PARAMETER;

	if (off || len < MASK_SIZE)
		return status;
	tmp = ExAllocatePoolWithTag(NonPagedPoolNx, len, TAG_FSD);
	if (!tmp)
		return STATUS_INSUFFICIENT_RESOURCES;
	RtlCopyMemory(tmp, buf, len);
	if (mask_put(tmp, vcb->sector, vcb->size))
		status = vol_buf(vcb, IRP_MJ_WRITE, tmp, len, 0);
	trace("superblock under the mask", status);
	ExFreePoolWithTag(tmp, TAG_FSD);
	return status;
}

/* In core_run: nothing else writes the superblock meanwhile. */
void
do_mask(void *arg)
{
	struct mask_job	*job = arg;
	struct vcb	*vcb = job->vcb;
	PUCHAR		buf;
	BOOLEAN		was = vcb->masked;

	job->status = STATUS_SUCCESS;
	if (was == job->on)
		return;
	buf = ExAllocatePoolWithTag(NonPagedPoolNx, vcb->sector, TAG_FSD);
	if (!buf) {
		job->status = STATUS_INSUFFICIENT_RESOURCES;
		return;
	}
	job->status = vol_read(vcb, vcb->sector, buf, vcb->sector, 0);
	if (NT_SUCCESS(job->status)) {
		vcb->masked = job->on;
		job->status = vol_write(vcb, buf, vcb->sector, 0);
		if (NT_SUCCESS(job->status))
			job->status = vol_flush(vcb);
		/* unknown content: a read tells, and the next mount puts the superblock back */
		if (!NT_SUCCESS(job->status))
			vcb->masked = TRUE;
	}
	/*
	 * BitLocker replaces the first sectors while it starts, and a filesystem of Windows never
	 * writes there: a write at that moment could make it fail, and the volume was then unreadable
	 * until the restart.
	 */
	if (NT_SUCCESS(job->status) && vcb->vol && xc_hold_start(vcb->vol, job->on))
		job->status = STATUS_IO_DEVICE_ERROR;
	ExFreePoolWithTag(buf, TAG_FSD);
	trace(job->on ? "mask" : "no more mask", job->status);
}

static NTSTATUS
set_mask(struct vcb *vcb, BOOLEAN on)
{
	struct mask_job	job = { vcb, on, STATUS_SUCCESS };
	NTSTATUS	status = core_run(do_mask, &job);

	return NT_SUCCESS(status) ? job.status : status;
}

/* FSCTL_XFSWIN_MASK, on an open volume. vcb->lock is held. */
NTSTATUS
mask_fsctl(struct vcb *vcb, PFILE_OBJECT file, PULONG buf, ULONG in_len, ULONG out_len,
	   PULONG_PTR done)
{
	NTSTATUS	status;
	BOOLEAN		yes;

	if (!buf || in_len < sizeof(ULONG))
		return STATUS_INVALID_PARAMETER;
	if (vcb->flags & VCB_LOST)		/* unplugged: xfsbitlocker.exe gives up */
		return STATUS_DEVICE_REMOVED;
	if (vcb->flags & VCB_DISMOUNTED)
		return STATUS_VOLUME_DISMOUNTED;
	switch (*buf) {
	case XFSWIN_MASK_OFF:
		if (vcb->mask_owner != file)
			return STATUS_SUCCESS;
		vcb->mask_owner = NULL;
		return set_mask(vcb, FALSE);
	case XFSWIN_MASK_ON:
		if (vcb->crypt || vcb->bad || vcb->damaged)
			return STATUS_NOT_SUPPORTED;
		if (!vcb->writable)
			return STATUS_MEDIA_WRITE_PROTECTED;
		if (vcb->mask_owner || (vcb->flags & VCB_LOCKED))
			return STATUS_SHARING_VIOLATION;
		/* now: BitLocker can have left since the mount */
		status = has_bitlocker(vcb, &yes);
		if (!NT_SUCCESS(status) || yes)
			return NT_SUCCESS(status) ? STATUS_OBJECT_NAME_COLLISION : status;
		status = set_mask(vcb, TRUE);
		if (NT_SUCCESS(status))
			vcb->mask_owner = file;
		else
			set_mask(vcb, FALSE);
		return status;
	case XFSWIN_MASK_QUERY:
		if (out_len < sizeof(ULONG))
			return STATUS_BUFFER_TOO_SMALL;
		status = has_bitlocker(vcb, &yes);
		if (!NT_SUCCESS(status))
			return status;
		*buf = yes;
		*done = sizeof(ULONG);
		return STATUS_SUCCESS;
	default:
		return STATUS_INVALID_PARAMETER;
	}
}

/* The program that asked for the mask is gone. vcb->lock is held. */
void
mask_cleanup(struct vcb *vcb, PFILE_OBJECT file)
{
	if (vcb->mask_owner != file)
		return;
	vcb->mask_owner = NULL;
	if (!(vcb->flags & (VCB_DISMOUNTED | VCB_LOST)))
		(void)set_mask(vcb, FALSE);
}
