// SPDX-License-Identifier: GPL-2.0
/* Information about files and about the volume. */
#include "fsd.h"

LARGE_INTEGER
nt_time(const struct xc_time *t)
{
	LARGE_INTEGER	r;
	LONGLONG	sec = t->sec + 11644473600LL;	/* since 1601 */

	/* 0 and negative values have another meaning for Windows */
	if (sec < 0)
		r.QuadPart = 1;
	else if (sec > MAXLONGLONG / 10000000 - 1)
		r.QuadPart = MAXLONGLONG;
	else
		r.QuadPart = sec * 10000000 + t->nsec / 100;
	return r;
}

void
from_nt_time(LONGLONG nt, struct xc_time *t)
{
	t->sec = nt / 10000000 - 11644473600LL;
	t->nsec = (uint32_t)(nt % 10000000) * 100;
}

void
time_now(struct xc_time *t)
{
	LARGE_INTEGER	now;

	KeQuerySystemTimePrecise(&now);
	from_nt_time(now.QuadPart, t);
}

ULONGLONG
file_size(const struct xc_stat *st)
{
	return (st->mode & XC_IFMT) == XC_IFREG ? st->size : 0;
}

ULONGLONG
file_allocated(const struct xc_stat *st)
{
	return (st->mode & XC_IFMT) == XC_IFREG ? st->allocated : 0;
}

void
fill_basic(const struct xc_stat *st, ULONG attributes, FILE_BASIC_INFORMATION *b)
{
	RtlZeroMemory(b, sizeof(*b));
	/* the v4 format does not keep the creation date */
	b->CreationTime = nt_time(st->crtime.sec || st->crtime.nsec ? &st->crtime :
				  &st->mtime);
	b->LastAccessTime = nt_time(&st->atime);
	b->LastWriteTime = nt_time(&st->mtime);
	b->ChangeTime = nt_time(&st->ctime);
	b->FileAttributes = attributes;
}

static BOOLEAN
is_directory(const struct fcb *fcb)
{
	return !!(fcb->attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static void
fill_standard(const struct fcb *fcb, const struct ccb *ccb, FILE_STANDARD_INFORMATION *s)
{
	RtlZeroMemory(s, sizeof(*s));
	s->AllocationSize.QuadPart = file_allocated(&fcb->st);
	s->EndOfFile.QuadPart = file_size(&fcb->st);
	/* a directory: "." and ".." are not links for Windows, NTFS says 1 */
	s->NumberOfLinks = fcb->deleted ? 0 : fcb->kind == FCB_DIR ? 1 : fcb->st.nlink;
	s->DeletePending = fcb->deleted || (ccb && ccb->name && ccb->name->deleting);
	s->Directory = is_directory(fcb);
}

static void
fill_network(const struct fcb *fcb, FILE_NETWORK_OPEN_INFORMATION *n)
{
	FILE_BASIC_INFORMATION	b;

	fill_basic(&fcb->st, fcb->attributes, &b);
	RtlZeroMemory(n, sizeof(*n));
	n->CreationTime = b.CreationTime;
	n->LastAccessTime = b.LastAccessTime;
	n->LastWriteTime = b.LastWriteTime;
	n->ChangeTime = b.ChangeTime;
	n->AllocationSize.QuadPart = file_allocated(&fcb->st);
	n->EndOfFile.QuadPart = file_size(&fcb->st);
	n->FileAttributes = fcb->attributes;
}

/* Full name: the whole length, then what fits. */
static NTSTATUS
put_path(const UNICODE_STRING *path, FILE_NAME_INFORMATION *n, ULONG max, ULONG_PTR *used)
{
	ULONG	head = FIELD_OFFSET(FILE_NAME_INFORMATION, FileName);
	ULONG	fits;

	if (max < head)
		return STATUS_BUFFER_OVERFLOW;
	n->FileNameLength = path->Length;
	fits = min(path->Length, (max - head) & ~1U);
	RtlCopyMemory(n->FileName, path->Buffer, fits);
	*used += head + fits;
	return fits < path->Length ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
}

/* A rename changes the path under vcb->lock. */
static NTSTATUS
put_name_of(PFILE_OBJECT file, FILE_NAME_INFORMATION *n, ULONG max, ULONG_PTR *used)
{
	struct vcb	*vcb = FCB(file)->vcb;
	NTSTATUS	status;

	ExAcquireResourceSharedLite(&vcb->lock, TRUE);
	status = put_path(&CCB(file)->name->path, n, max, used);
	ExReleaseResourceLite(&vcb->lock);
	return status;
}

static NTSTATUS
put_stream(const struct fcb *fcb, FILE_STREAM_INFORMATION *s, ULONG max, ULONG_PTR *used)
{
	static const WCHAR	name[] = L"::$DATA";
	ULONG			len = sizeof(name) - sizeof(WCHAR);

	if (fcb->kind == FCB_DIR)
		return STATUS_SUCCESS;		/* no streams */
	if (max < FIELD_OFFSET(FILE_STREAM_INFORMATION, StreamName) + len)
		return STATUS_BUFFER_OVERFLOW;
	s->NextEntryOffset = 0;
	s->StreamNameLength = len;
	s->StreamSize.QuadPart = file_size(&fcb->st);
	s->StreamAllocationSize.QuadPart = file_allocated(&fcb->st);
	RtlCopyMemory(s->StreamName, name, len);
	*used = FIELD_OFFSET(FILE_STREAM_INFORMATION, StreamName) + len;
	return STATUS_SUCCESS;
}

NTSTATUS
fsd_query_info(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	PFILE_OBJECT		file = sp->FileObject;
	PVOID			buf = irp->AssociatedIrp.SystemBuffer;
	ULONG			max = sp->Parameters.QueryFile.Length;
	ULONG_PTR		*used = &irp->IoStatus.Information;
	FILE_INFORMATION_CLASS	class = sp->Parameters.QueryFile.FileInformationClass;
	FILE_ALL_INFORMATION	*all = buf;
	struct fcb		*fcb;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device || !(fcb = FCB(file)) || !CCB(file) || !buf)
		return STATUS_INVALID_PARAMETER;
	if (fcb->kind == FCB_VOLUME && class != FilePositionInformation)
		return fcb->vcb->vol ? STATUS_INVALID_PARAMETER : fcb->vcb->bad;

#define NEED(type) \
	do { \
		if (max < sizeof(type)) \
			return STATUS_INFO_LENGTH_MISMATCH; \
		RtlZeroMemory(buf, sizeof(type)); \
		*used = sizeof(type); \
	} while (0)

	switch ((int)class) {
	case FileBasicInformation:
		NEED(FILE_BASIC_INFORMATION);
		fill_basic(&fcb->st, fcb->attributes, buf);
		return STATUS_SUCCESS;
	case FileStandardInformation:
		NEED(FILE_STANDARD_INFORMATION);
		fill_standard(fcb, CCB(file), buf);
		return STATUS_SUCCESS;
	case FileInternalInformation:
		NEED(FILE_INTERNAL_INFORMATION);
		((PFILE_INTERNAL_INFORMATION)buf)->IndexNumber.QuadPart = fcb->st.ino;
		return STATUS_SUCCESS;
	case FileEaInformation:
		NEED(FILE_EA_INFORMATION);
		return STATUS_SUCCESS;
	case FilePositionInformation:
		NEED(FILE_POSITION_INFORMATION);
		((PFILE_POSITION_INFORMATION)buf)->CurrentByteOffset =
			file->CurrentByteOffset;
		return STATUS_SUCCESS;
	case FileNetworkOpenInformation:
		NEED(FILE_NETWORK_OPEN_INFORMATION);
		fill_network(fcb, buf);
		return STATUS_SUCCESS;
	case FileAttributeTagInformation:
		NEED(FILE_ATTRIBUTE_TAG_INFORMATION);
		((PFILE_ATTRIBUTE_TAG_INFORMATION)buf)->FileAttributes = fcb->attributes;
		if (fcb->kind == FCB_LINK)
			((PFILE_ATTRIBUTE_TAG_INFORMATION)buf)->ReparseTag =
				fcb->tag;
		return STATUS_SUCCESS;
	case FileNameInformation:
	case 48:				/* FileNormalizedNameInformation */
		return put_name_of(file, buf, max, used);
	case FileStreamInformation:
		return put_stream(fcb, buf, max, used);
	case FileAllInformation:
		/* Windows fills in the access, the mode and the alignment */
		if (max < sizeof(FILE_ALL_INFORMATION))
			return STATUS_INFO_LENGTH_MISMATCH;
		fill_basic(&fcb->st, fcb->attributes, &all->BasicInformation);
		fill_standard(fcb, CCB(file), &all->StandardInformation);
		all->InternalInformation.IndexNumber.QuadPart = fcb->st.ino;
		all->EaInformation.EaSize = 0;
		all->PositionInformation.CurrentByteOffset = file->CurrentByteOffset;
		*used = FIELD_OFFSET(FILE_ALL_INFORMATION, NameInformation);
		return put_name_of(file, &all->NameInformation,
				   max - (ULONG)*used, used);
	default:
		return STATUS_INVALID_PARAMETER;
	}
}

/*
 * "mklink /J" and "mklink /H" of cmd.exe refuse any volume that is not called NTFS, before
 * they even ask. This program only gets that name; all others see XFS.
 */
static BOOLEAN
is_program(PIRP irp, PCWSTR program)
{
	UNICODE_STRING	cmd, end, *name;
	BOOLEAN		yes = FALSE;

	RtlInitUnicodeString(&cmd, program);
	if (irp->RequestorMode == KernelMode ||
	    !NT_SUCCESS(SeLocateProcessImageName(PsGetCurrentProcess(), &name)))
		return FALSE;
	if (name->Length >= cmd.Length) {
		end.Length = end.MaximumLength = cmd.Length;
		end.Buffer = name->Buffer + (name->Length - cmd.Length) / sizeof(WCHAR);
		yes = RtlEqualUnicodeString(&end, &cmd, TRUE);
	}
	ExFreePool(name);
	return yes;
}

extern ULONG probe_mode;

NTSTATUS
fsd_query_volume(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PCWSTR	fs_name;
	PIO_STACK_LOCATION	sp = SP(irp);
	struct vcb		*vcb = dev->DeviceExtension;
	PVOID			buf = irp->AssociatedIrp.SystemBuffer;
	ULONG			max = sp->Parameters.QueryVolume.Length, head, fits, len, per;
	ULONG_PTR		*used = &irp->IoStatus.Information;
	ULONGLONG		unit, free;
	NTSTATUS		status = STATUS_SUCCESS;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device || !buf)
		return STATUS_INVALID_PARAMETER;
	/* blocks smaller than the sectors of the disk: count in sectors */
	free = vcb->info.free_blocks;
	free -= min(free, (ULONGLONG)vcb->reserved);
	unit = max(vcb->info.block_size, vcb->sector);
	per = (ULONG)(unit / vcb->sector);
#define UNITS(blocks)	((LONGLONG)((blocks) * vcb->info.block_size / unit))

	switch ((int)sp->Parameters.QueryVolume.FsInformationClass) {
	case FileFsVolumeInformation: {
		PFILE_FS_VOLUME_INFORMATION	v = buf;
		PVPB				vpb = vcb->vpb;

		head = FIELD_OFFSET(FILE_FS_VOLUME_INFORMATION, VolumeLabel);
		if (max < head)
			return STATUS_INFO_LENGTH_MISMATCH;
		RtlZeroMemory(v, head);
		v->VolumeSerialNumber = vpb->SerialNumber;
		v->VolumeLabelLength = vpb->VolumeLabelLength;
		fits = min(vpb->VolumeLabelLength, (max - head) & ~1U);
		RtlCopyMemory(v->VolumeLabel, vpb->VolumeLabel, fits);
		*used = head + fits;
		return fits < vpb->VolumeLabelLength ? STATUS_BUFFER_OVERFLOW : status;
	}
	case FileFsAttributeInformation: {
		PFILE_FS_ATTRIBUTE_INFORMATION	a = buf;

		head = FIELD_OFFSET(FILE_FS_ATTRIBUTE_INFORMATION, FileSystemName);
		if (max < head)
			return STATUS_INFO_LENGTH_MISMATCH;
		/* 64: the other name is only for the service of Disk Management */
		fs_name = is_program(irp, L"\\cmd.exe") ? L"NTFS" :
			  (probe_mode & 64) && !is_program(irp, L"\\vds.exe") &&
			  !((probe_mode & 128) && is_program(irp, L"\\svchost.exe")) ? L"XFS" :
			  probe_mode & 2 ? L"NTFS" : probe_mode & 8 ? L"ReFS" : L"XFS";
		len = (ULONG)(wcslen(fs_name) * sizeof(WCHAR));
		a->FileSystemAttributes = FILE_CASE_SENSITIVE_SEARCH |
			FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK |
			(vcb->writable ? 0 : FILE_READ_ONLY_VOLUME) |
			FILE_SUPPORTS_REPARSE_POINTS |
			FILE_SUPPORTS_SPARSE_FILES | FILE_SUPPORTS_HARD_LINKS;
		a->MaximumComponentNameLength = XC_NAME_MAX;
		a->FileSystemNameLength = len;
		fits = min(len, (max - head) & ~1U);
		RtlCopyMemory(a->FileSystemName, fs_name, fits);
		*used = head + fits;
		return fits < len ? STATUS_BUFFER_OVERFLOW : status;
	}
	case FileFsSizeInformation: {
		PFILE_FS_SIZE_INFORMATION	s = buf;

		NEED(FILE_FS_SIZE_INFORMATION);
		s->TotalAllocationUnits.QuadPart = UNITS(vcb->info.total_blocks);
		s->AvailableAllocationUnits.QuadPart = UNITS(free);
		s->SectorsPerAllocationUnit = per;
		s->BytesPerSector = vcb->sector;
		return status;
	}
	case FileFsFullSizeInformation: {
		PFILE_FS_FULL_SIZE_INFORMATION	s = buf;

		NEED(FILE_FS_FULL_SIZE_INFORMATION);
		s->TotalAllocationUnits.QuadPart = UNITS(vcb->info.total_blocks);
		s->CallerAvailableAllocationUnits.QuadPart =
			s->ActualAvailableAllocationUnits.QuadPart =
				UNITS(free);
		s->SectorsPerAllocationUnit = per;
		s->BytesPerSector = vcb->sector;
		return status;
	}
	case FileFsDeviceInformation: {
		PFILE_FS_DEVICE_INFORMATION	d = buf;

		NEED(FILE_FS_DEVICE_INFORMATION);
		d->DeviceType = FILE_DEVICE_DISK;
		d->Characteristics = vcb->target->Characteristics |
			(vcb->writable ? 0 : FILE_READ_ONLY_DEVICE);
		return status;
	}
	default:
		return STATUS_INVALID_PARAMETER;
	}
}

/* --- FastIo: these values do not change --- */

static struct fcb *
fast_fcb(PFILE_OBJECT file)
{
	struct fcb	*fcb = FCB(file);

	return fcb && fcb->kind != FCB_VOLUME && !(fcb->vcb->flags & VCB_DISMOUNTED) ?
			fcb : NULL;
}

BOOLEAN NTAPI
fast_basic(PFILE_OBJECT file, BOOLEAN wait, PFILE_BASIC_INFORMATION buf,
	   PIO_STATUS_BLOCK ios, PDEVICE_OBJECT dev)
{
	struct fcb	*fcb = fast_fcb(file);

	UNREFERENCED_PARAMETER(wait);
	UNREFERENCED_PARAMETER(dev);
	if (!fcb)
		return FALSE;
	fill_basic(&fcb->st, fcb->attributes, buf);
	ios->Status = STATUS_SUCCESS;
	ios->Information = sizeof(*buf);
	return TRUE;
}

BOOLEAN NTAPI
fast_standard(PFILE_OBJECT file, BOOLEAN wait, PFILE_STANDARD_INFORMATION buf,
	      PIO_STATUS_BLOCK ios, PDEVICE_OBJECT dev)
{
	struct fcb	*fcb = fast_fcb(file);

	UNREFERENCED_PARAMETER(wait);
	UNREFERENCED_PARAMETER(dev);
	if (!fcb)
		return FALSE;
	fill_standard(fcb, CCB(file), buf);
	ios->Status = STATUS_SUCCESS;
	ios->Information = sizeof(*buf);
	return TRUE;
}

BOOLEAN NTAPI
fast_network(PFILE_OBJECT file, BOOLEAN wait, PFILE_NETWORK_OPEN_INFORMATION buf,
	     PIO_STATUS_BLOCK ios, PDEVICE_OBJECT dev)
{
	struct fcb	*fcb = fast_fcb(file);

	UNREFERENCED_PARAMETER(wait);
	UNREFERENCED_PARAMETER(dev);
	if (!fcb)
		return FALSE;
	fill_network(fcb, buf);
	ios->Status = STATUS_SUCCESS;
	ios->Information = sizeof(*buf);
	return TRUE;
}
