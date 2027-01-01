// SPDX-License-Identifier: GPL-2.0
#include "fsd.h"

#define CORE_STACK	(16 * 1024)

struct call {
	void	(*fn)(void *);
	void	*arg;
};

static VOID NTAPI
on_big_stack(PVOID arg)
{
	struct call	*c = arg;

	c->fn(c->arg);
}

/* fn must not raise an exception: it returns its errors through arg. */
NTSTATUS
core_run(void (*fn)(void *), void *arg)
{
	struct call	c = { fn, arg };
	NTSTATUS	status;

	STAT_BEGIN(asked);
	KeEnterCriticalRegion();
	ExAcquireResourceExclusiveLite(&global.core, TRUE);
	STAT_END(STAT_CORE_WAIT, asked);
	STAT_BEGIN(begun);
	krt_begin();
	/*
	 * libxfs is made for larger stacks than the one of Windows (24 Kio), but uses 9 Kio at most
	 * in the tests. Changing the stack at each call has a cost: only when little is left.
	 */
	if (IoGetRemainingStackSize() >= CORE_STACK) {
		fn(arg);
		status = STATUS_SUCCESS;
	} else {
		status = KeExpandKernelStackAndCallout(on_big_stack, &c, MAXIMUM_EXPANSION_SIZE);
	}
	STAT_END(STAT_CORE, begun);
	ExReleaseResourceLite(&global.core);
	KeLeaveCriticalRegion();
	return status;
}

NTSTATUS
core_status(int error)
{
	switch (xc_error(error)) {
	case XC_OK:		return STATUS_SUCCESS;
	case XC_NOT_XFS:	return STATUS_UNRECOGNIZED_VOLUME;
	case XC_DIRTY:
	case XC_UNSUPPORTED:	return STATUS_NOT_SUPPORTED;
	case XC_CORRUPT:	return STATUS_DISK_CORRUPT_ERROR;
	case XC_NO_MEMORY:	return STATUS_INSUFFICIENT_RESOURCES;
	case XC_NOT_FOUND:	return STATUS_OBJECT_NAME_NOT_FOUND;
	case XC_INVALID:	return STATUS_INVALID_PARAMETER;
	case XC_NO_SPACE:	return STATUS_DISK_FULL;
	case XC_EXISTS:		return STATUS_OBJECT_NAME_COLLISION;
	case XC_NOT_EMPTY:	return STATUS_DIRECTORY_NOT_EMPTY;
	case XC_READ_ONLY:	return STATUS_MEDIA_WRITE_PROTECTED;
	case XC_DENIED:		return STATUS_ACCESS_DENIED;
	case XC_BUSY:		return STATUS_DEVICE_BUSY;
	case XC_TOO_BIG:	return STATUS_FILE_TOO_LARGE;
	default:		return STATUS_IO_DEVICE_ERROR;
	}
}
