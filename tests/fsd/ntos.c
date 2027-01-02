// SPDX-License-Identifier: GPL-2.0
/* Kernel functions used by xfsfsd.sys, on a single thread. */
#include "ntos.h"
#include <stdarg.h>
int __cdecl _vsnprintf(char *, size_t, const char *, va_list);

struct disk	disk;
PDEVICE_OBJECT	fs_device;
PDRIVER_OBJECT	fsd;
LONG		held, critical, pools, pools_core, devices, fail_in, letters, points, registry;
BOOLEAN		fail_core;
LONG		starve = -1;		/* after this many allocations, all are refused */
ULONG		refused;		/* requests */
static BOOLEAN	hit;			/* an allocation was, since the last request */
BOOLEAN		rich;			/* those of this program */
int		errors;

void check(BOOLEAN ok, const char *what)
{
	if (!ok) {
		host_printf("ERREUR %s\n", what);
		if (++errors > 5000)
			host_exit(1);
	}
}

void fatal(const char *what)
{
	host_printf("ERREUR GRAVE %s\n", what);
	host_exit(3);
}

/* --- Memory: marks before and after each block, arbitrary initial content --- */

struct pool {
	ULONG64	magic;
	SIZE_T	size;
	ULONG	tag;
	ULONG	pad;
	PVOID	from;		/* who allocated it */
	struct pool *next, *prev;
};
static struct pool	*alive;
LONGLONG	pool_bytes;
#define BUFFER_HEAD	264		/* struct xfs_buf, and what the driver puts before a block */
#define ALIVE	0x4556494c41ULL
#define END	0xE5

PVOID NTAPI my_ExAllocatePoolWithTag(POOL_TYPE type, SIZE_T size, ULONG tag)
{
	struct pool	*p;

	(void)type;
	if (fail_in && (tag != 'cSFX' || fail_core) && !--fail_in)
		return NULL;
	if (starve >= 0 && !rich && !starve--) {
		starve = 0;
		hit = TRUE;
		return NULL;
	}
	if (!size)
		fatal("allocation vide");
	p = host_alloc(sizeof(*p) + size + 16);
	if (!p)
		return NULL;
	p->magic = ALIVE;
	p->size = size;
	p->tag = tag;
	p->from = __builtin_return_address(0);
	p->next = alive;
	p->prev = NULL;
	if (alive)
		alive->prev = p;
	alive = p;
	pool_bytes += size;
	memset(p + 1, 0xCD, min(size, 65536));
	memset((PUCHAR)(p + 1) + size, END, 16);
	if (tag == 'cSFX')
		pools_core++;
	else
		pools++;
	return p + 1;
}

VOID NTAPI my_ExFreePoolWithTag(PVOID v, ULONG tag)
{
	struct pool	*p = (struct pool *)v - 1;
	int		i;

	if (p->magic != ALIVE)
		fatal("bloc libere deux fois ou inconnu");
	if (tag && p->tag != tag)
		fatal("etiquette de bloc differente");
	for (i = 0; i < 16; i++)
		if (((PUCHAR)v)[p->size + i] != END)
{ {int k; for (k = -8; k < 64; k++) host_printf("%02x ", ((PUCHAR)v)[p->size + k]); host_printf("\n");} host_printf("# bloc de %u octets, alloue par %p, libere par %p, marque %d\n", (ULONG)p->size, (void*)(p->from), __builtin_return_address(0), i);
			fatal("ecriture apres la fin d'un bloc");}
	p->magic = 0;
	if (p->prev)
		p->prev->next = p->next;
	else
		alive = p->next;
	if (p->next)
		p->next->prev = p->prev;
	pool_bytes -= p->size;
	if (p->tag == 'cSFX')
		pools_core--;
	else
		pools--;
	memset(v, 0xDD, p->size);
	host_free(p);
}

/* the last blocks that are still there */
void show_pools(int n)
{
	struct pool	*p;

	for (p = alive; p && n--; p = p->next)
		host_printf("# bloc de %u octets, %.4s, alloue par %p\n", (ULONG)p->size, (char *)&p->tag, p->from);
}

/* Blocks of libxfs, except the buffers that it keeps to read them again: 2048 at most. */
LONG pools_beside_buffers(void)
{
	struct pool	*p;
	LONG		n = 0, heads = 0;

	for (p = alive; p; p = p->next) {
		if (p->tag != 'cSFX' || p->size >= 4096)
			continue;
		if (p->size == BUFFER_HEAD)
			heads++;
		else
			n++;
	}
	check(heads <= 2048, "tampons de libxfs");
	return n;
}

VOID NTAPI my_ExFreePool(PVOID v) { my_ExFreePoolWithTag(v, 0); }

/* --- Locks --- */

NTSTATUS NTAPI my_ExInitializeResourceLite(PERESOURCE r) { memset(r, 0, sizeof(*r)); r->ActiveCount = 0; r->NumberOfSharedWaiters = 0x5152; return 0; }
NTSTATUS NTAPI my_ExDeleteResourceLite(PERESOURCE r)
{
	if (r->NumberOfSharedWaiters != 0x5152)
		fatal("verrou non initialise ou deja detruit");
	if (r->ActiveCount)
		fatal("verrou detruit alors qu'il est pris");
	r->NumberOfSharedWaiters = 0;
	return 0;
}
/* NumberOfExclusiveWaiters: exclusive acquisitions. */
static BOOLEAN acquire(PERESOURCE r, BOOLEAN exclusive)
{
	if (r->NumberOfSharedWaiters != 0x5152)
		fatal("verrou invalide");
	if (!critical)
		fatal("verrou pris hors d'une region critique");
	if (exclusive && r->ActiveCount && !r->NumberOfExclusiveWaiters)
		fatal("verrou exclusif demande par qui le partage deja");
	if (exclusive || r->NumberOfExclusiveWaiters)
		r->NumberOfExclusiveWaiters++;
	r->ActiveCount++;
	held++;
	return TRUE;
}
BOOLEAN NTAPI my_ExAcquireResourceExclusiveLite(PERESOURCE r, BOOLEAN w) { if (!w && busy_close) return FALSE; return acquire(r, TRUE); }
BOOLEAN NTAPI my_ExAcquireResourceSharedLite(PERESOURCE r, BOOLEAN w) { (void)w; return acquire(r, FALSE); }
VOID FASTCALL my_ExReleaseResourceLite(PERESOURCE r)
{
	if (r->NumberOfSharedWaiters != 0x5152 || r->ActiveCount <= 0)
		fatal("verrou rendu sans avoir ete pris");
	r->ActiveCount--;
	if (r->NumberOfExclusiveWaiters)
		r->NumberOfExclusiveWaiters--;
	held--;
}
/* The lock goes from the thread to a request, which gives it back. */
static struct { PERESOURCE r; ULONG_PTR owner; } given[8];
VOID NTAPI my_ExSetResourceOwnerPointer(PERESOURCE r, PVOID owner)
{
	int	i;

	if (((ULONG_PTR)owner & 3) != 3 || r->ActiveCount <= 0)
		fatal("ExSetResourceOwnerPointer");
	for (i = 0; given[i].r; i++)
		if (i == 7)
			fatal("trop de verrous donnes");
	given[i].r = r;
	given[i].owner = (ULONG_PTR)owner;
}
VOID NTAPI my_ExReleaseResourceForThreadLite(PERESOURCE r, ERESOURCE_THREAD owner)
{
	int	i;

	for (i = 0; given[i].r != r || given[i].owner != owner; i++)
		if (i == 7)
			fatal("verrou rendu par une autre demande");
	given[i].r = NULL;
	my_ExReleaseResourceLite(r);
}
VOID NTAPI my_ExConvertExclusiveToSharedLite(PERESOURCE r)
{
	if (r->ActiveCount != 1 || r->NumberOfExclusiveWaiters != 1)
		fatal("ExConvertExclusiveToSharedLite");
	r->NumberOfExclusiveWaiters = 0;
}
ULONG	asynchronous;
static BOOLEAN verify_next;		/* the disk may have changed */
BOOLEAN NTAPI my_IoIsOperationSynchronous(PIRP irp)
{
	if ((irp->Flags & IRP_PAGING_IO) || !(irp->Flags & IRP_NOCACHE) || rnd(3))
		return TRUE;
	asynchronous++;
	verify_next = !rnd(4);
	return FALSE;
}
VOID NTAPI my_KeEnterCriticalRegion(VOID) { critical++; }
VOID NTAPI my_KeLeaveCriticalRegion(VOID) { critical--; }
VOID NTAPI my_KeInitializeEvent(PRKEVENT e, EVENT_TYPE t, BOOLEAN s) { e->Header.Type = t; e->Header.SignalState = s; }
static PRKEVENT	waited;			/* as in Windows: who waits goes on, even if the event is cleared at once */
LONG NTAPI my_KeSetEvent(PRKEVENT e, KPRIORITY i, BOOLEAN w) { (void)i; (void)w; e->Header.SignalState = 1; if (e == waited) waited = NULL; return 0; }
NTSTATUS NTAPI my_KeDelayExecutionThread(KPROCESSOR_MODE m, BOOLEAN a, PLARGE_INTEGER t)
{
	(void)m; (void)a;
	if (t->QuadPart < 0)
		disk.later -= t->QuadPart;
	starve = -1;		/* memory comes back */
	return 0;
}
VOID NTAPI my_KeClearEvent(PRKEVENT e) { e->Header.SignalState = 0; }
NTSTATUS NTAPI my_KeWaitForSingleObject(PVOID o, KWAIT_REASON r, KPROCESSOR_MODE m, BOOLEAN a, PLARGE_INTEGER t)
{
	(void)r; (void)m; (void)a;
	if (t && host_thread_wait())
		return STATUS_TIMEOUT;
	/* the background task may be the one that will signal it */
	if (((PRKEVENT)o)->Header.SignalState) {
		if (((PRKEVENT)o)->Header.Type == SynchronizationEvent)
			((PRKEVENT)o)->Header.SignalState = 0;
		return 0;
	}
	waited = o;
	for (int i = 0; i < 100 && waited && host_can_run(); i++)
		run_background();
	if (waited)
		fatal("attente sans fin");
	return 0;
}
/* Each thread has its own locks and critical regions. */
void run_background(void)
{
	static LONG	its_held, its_critical;
	LONG		h = held, c = critical;

	held = its_held;
	critical = its_critical;
	host_thread_run();
	its_held = held;
	its_critical = critical;
	held = h;
	critical = c;
}
static KIRQL irql;
VOID NTAPI my_IoAcquireVpbSpinLock(PKIRQL i) { if (irql) fatal("VpbSpinLock deja pris"); *i = 0; irql = 2; }
VOID NTAPI my_IoReleaseVpbSpinLock(KIRQL i) { if (!irql) fatal("VpbSpinLock non pris"); irql = i; }

NTSTATUS NTAPI my_KeExpandKernelStackAndCallout(PEXPAND_STACK_CALLOUT fn, PVOID arg, SIZE_T size)
{
	(void)size;
	host_on_kernel_stack((void (*)(void *))fn, arg);
	return STATUS_SUCCESS;
}

/* Sometimes little is left: the driver must then change of stack. */
VOID NTAPI my_IoGetStackLimits(PULONG_PTR low, PULONG_PTR high)
{
	static ULONG	calls;

	*low = ((ULONG_PTR)&low & ~(ULONG_PTR)4095) - (calls++ % 3 ? 20 * 1024 : 4 * 1024);
	*high = *low + 24 * 1024;
}

/* --- MDL and IRP --- */

PMDL NTAPI my_IoAllocateMdl(PVOID va, ULONG len, BOOLEAN sec, BOOLEAN quota, PIRP irp)
{
	PMDL	m = my_ExAllocatePoolWithTag(NonPagedPool, sizeof(MDL), 'ldM ');

	(void)sec; (void)quota;
	if (!m)
		return NULL;
	if (!len)
		fatal("MDL vide");
	memset(m, 0, sizeof(*m));
	m->StartVa = (PVOID)((ULONG_PTR)va & ~0xfffULL);
	m->ByteOffset = (ULONG_PTR)va & 0xfff;
	m->ByteCount = len;
	if (irp)
		irp->MdlAddress = m;
	return m;
}
VOID NTAPI my_IoFreeMdl(PMDL m) { my_ExFreePoolWithTag(m, 'ldM '); }
static PVOID mdl_va(PMDL m) { return (PUCHAR)m->StartVa + m->ByteOffset; }
VOID NTAPI my_MmBuildMdlForNonPagedPool(PMDL m) { m->MappedSystemVa = mdl_va(m); m->MdlFlags |= MDL_SOURCE_IS_NONPAGED_POOL; }
VOID NTAPI my_MmProbeAndLockPages(PMDL m, KPROCESSOR_MODE mode, LOCK_OPERATION op) { (void)mode; (void)op; m->MdlFlags |= MDL_PAGES_LOCKED; }
PVOID NTAPI my_MmMapLockedPagesSpecifyCache(PMDL m, KPROCESSOR_MODE mode, MEMORY_CACHING_TYPE c, PVOID b, ULONG bug, ULONG prio)
{
	(void)mode; (void)c; (void)b; (void)bug; (void)prio;
	if (!(m->MdlFlags & (MDL_PAGES_LOCKED | MDL_PARTIAL)))
		fatal("MDL non verrouille");
	return mdl_va(m);
}
VOID NTAPI my_MmUnmapLockedPages(PVOID va, PMDL m) { (void)va; (void)m; }
VOID NTAPI my_IoBuildPartialMdl(PMDL src, PMDL dst, PVOID va, ULONG len)
{
	PUCHAR	from = mdl_va(src);

	if (!(src->MdlFlags & (MDL_PAGES_LOCKED | MDL_SOURCE_IS_NONPAGED_POOL)))
		fatal("MDL source non verrouille");
	if ((PUCHAR)va < from || (PUCHAR)va + len > from + src->ByteCount || len > dst->ByteCount)
		fatal("MDL partiel hors du tampon");
	dst->MdlFlags |= MDL_PARTIAL;
}

PIRP NTAPI my_IoAllocateIrp(CCHAR n, BOOLEAN quota)
{
	SIZE_T	size = sizeof(IRP) + n * sizeof(IO_STACK_LOCATION);
	PIRP	irp = my_ExAllocatePoolWithTag(NonPagedPool, size, ' prI');

	(void)quota;
	if (!irp)
		return NULL;
	memset(irp, 0, size);
	irp->Type = IO_TYPE_IRP;
	irp->Size = (USHORT)size;
	irp->StackCount = n;
	irp->CurrentLocation = n + 1;
	irp->Tail.Overlay.CurrentStackLocation = (PIO_STACK_LOCATION)(irp + 1) + n;
	return irp;
}
VOID NTAPI my_IoReuseIrp(PIRP irp, NTSTATUS s)
{
	CCHAR	n = irp->StackCount;
	USHORT	size = irp->Size;

	memset(irp, 0, size);
	irp->Type = IO_TYPE_IRP;
	irp->Size = size;
	irp->StackCount = n;
	irp->CurrentLocation = n + 1;
	irp->Tail.Overlay.CurrentStackLocation = (PIO_STACK_LOCATION)(irp + 1) + n;
	irp->IoStatus.Status = s;
}
VOID NTAPI my_IoFreeIrp(PIRP irp) { my_ExFreePoolWithTag(irp, ' prI'); }

NTSTATUS FASTCALL my_IofCallDriver(PDEVICE_OBJECT dev, PIRP irp)
{
	PIO_STACK_LOCATION	sp;

	if (--irp->CurrentLocation <= 0)
		fatal("pile de l'IRP epuisee");
	sp = --irp->Tail.Overlay.CurrentStackLocation;
	sp->DeviceObject = dev;
	return dev->DriverObject->MajorFunction[sp->MajorFunction](dev, irp);
}

#define DONE	0x40		/* AllocationFlags: IRP completed */

VOID FASTCALL my_IofCompleteRequest(PIRP irp, CCHAR boost)
{
	PIO_STACK_LOCATION	sp;

	(void)boost;
	if (irp->AllocationFlags & DONE)
		fatal("IRP termine deux fois");
	if (irp->IoStatus.Status == STATUS_PENDING)
		fatal("IRP termine avec STATUS_PENDING");
	while (irp->CurrentLocation <= irp->StackCount) {
		sp = irp->Tail.Overlay.CurrentStackLocation++;
		irp->CurrentLocation++;
		if (sp->CompletionRoutine && (sp->Control & (SL_INVOKE_ON_SUCCESS | SL_INVOKE_ON_ERROR))) {
			PIO_COMPLETION_ROUTINE	fn = sp->CompletionRoutine;

			sp->CompletionRoutine = NULL;
			if (fn(NULL, irp, sp->Context) == STATUS_MORE_PROCESSING_REQUIRED)
				return;
		}
	}
	irp->AllocationFlags |= DONE;
	if (irp->UserIosb) {				/* IoBuildDeviceIoControlRequest */
		*irp->UserIosb = irp->IoStatus;
		if (irp->UserEvent)
			my_KeSetEvent(irp->UserEvent, 0, FALSE);
		my_IoFreeIrp(irp);
	}
}

PIRP NTAPI my_IoBuildDeviceIoControlRequest(ULONG code, PDEVICE_OBJECT dev, PVOID in, ULONG in_len, PVOID out,
		ULONG out_len, BOOLEAN internal, PKEVENT event, PIO_STATUS_BLOCK ios)
{
	PIRP			irp = my_IoAllocateIrp(dev->StackSize, FALSE);
	PIO_STACK_LOCATION	sp;

	if (!irp)
		return NULL;
	sp = IoGetNextIrpStackLocation(irp);
	sp->MajorFunction = internal ? IRP_MJ_INTERNAL_DEVICE_CONTROL : IRP_MJ_DEVICE_CONTROL;
	sp->Parameters.DeviceIoControl.IoControlCode = code;
	sp->Parameters.DeviceIoControl.InputBufferLength = in_len;
	sp->Parameters.DeviceIoControl.OutputBufferLength = out_len;
	irp->AssociatedIrp.SystemBuffer = in;
	irp->UserBuffer = out;
	irp->UserIosb = ios;
	irp->UserEvent = event;
	return irp;
}

PIRP NTAPI my_IoBuildSynchronousFsdRequest(ULONG major, PDEVICE_OBJECT dev, PVOID buf, ULONG len, PLARGE_INTEGER off,
		PKEVENT event, PIO_STATUS_BLOCK ios)
{
	PIRP	irp = my_IoBuildDeviceIoControlRequest(0, dev, buf, len, NULL, 0, FALSE, event, ios);

	(void)off;
	check(major == IRP_MJ_PNP, "IoBuildSynchronousFsdRequest");
	if (irp)
		IoGetNextIrpStackLocation(irp)->MajorFunction = (UCHAR)major;
	return irp;
}

/* alert.c: the medium left, then came back */
LONG	alerts;
NTSTATUS NTAPI my_IoReportTargetDeviceChangeAsynchronous(PDEVICE_OBJECT pdo, PVOID data, PDEVICE_CHANGE_COMPLETE_CALLBACK fn, PVOID ctx)
{
	PTARGET_DEVICE_CUSTOM_NOTIFICATION	n = data;

	(void)fn; (void)ctx;
	check(!held, "alerte avec un verrou");
	check(pdo == &disk.dev && n->Version == 1 && n->Size == sizeof(*n) && n->NameBufferOffset == -1 &&
	      n->Event.Data1 == 0xd07433c1 - (alerts & 1), "alerte mal formee");
	alerts++;
	return STATUS_PENDING;
}

/* --- Devices --- */

NTSTATUS NTAPI my_IoCreateDevice(PDRIVER_OBJECT drv, ULONG ext, PUNICODE_STRING name, DEVICE_TYPE type,
		ULONG ch, BOOLEAN excl, PDEVICE_OBJECT *out)
{
	PDEVICE_OBJECT	d = my_ExAllocatePoolWithTag(NonPagedPool, sizeof(*d) + 16 + ext, 'iveD');

	(void)name; (void)excl;
	if (!d)
		return STATUS_INSUFFICIENT_RESOURCES;
	memset(d, 0, sizeof(*d) + 16 + ext);
	d->Type = IO_TYPE_DEVICE;
	d->DriverObject = drv;
	d->DeviceType = type;
	d->Characteristics = ch;
	d->StackSize = 1;
	d->Flags = DO_DEVICE_INITIALIZING;
	d->DeviceExtension = ext ? (PVOID)(((ULONG_PTR)(d + 1) + 15) & ~15ULL) : NULL;
	devices++;
	*out = d;
	return STATUS_SUCCESS;
}
VOID NTAPI my_IoDeleteDevice(PDEVICE_OBJECT d) { devices--; my_ExFreePoolWithTag(d, 'iveD'); }
VOID NTAPI my_IoRegisterFileSystem(PDEVICE_OBJECT d) { fs_device = d; }

static PDRIVER_NOTIFICATION_CALLBACK_ROUTINE on_volume;
NTSTATUS NTAPI my_IoRegisterPlugPlayNotification(IO_NOTIFICATION_EVENT_CATEGORY c, ULONG f, PVOID data, PDRIVER_OBJECT drv,
		PDRIVER_NOTIFICATION_CALLBACK_ROUTINE fn, PVOID ctx, PVOID *entry)
{
	(void)c; (void)f; (void)data; (void)drv; (void)ctx;
	on_volume = fn;
	*entry = &on_volume;
	return STATUS_SUCCESS;
}
static struct { PIO_WORKITEM_ROUTINE fn; PVOID ctx; } work;
PIO_WORKITEM NTAPI my_IoAllocateWorkItem(PDEVICE_OBJECT d) { (void)d; return my_ExAllocatePoolWithTag(NonPagedPool, 64, 'kroW'); }
VOID NTAPI my_IoFreeWorkItem(PIO_WORKITEM w) { my_ExFreePoolWithTag(w, 'kroW'); }
VOID NTAPI my_IoQueueWorkItem(PIO_WORKITEM w, PIO_WORKITEM_ROUTINE fn, WORK_QUEUE_TYPE q, PVOID ctx) { (void)w; (void)q; work.fn = fn; work.ctx = ctx; }
void run_work_items(void) { if (work.fn) { PIO_WORKITEM_ROUTINE fn = work.fn; work.fn = NULL; fn(fs_device, work.ctx); } }

/* hidden: a partition of a Linux type; left: it goes away */
void announce_volume(BOOLEAN hidden, BOOLEAN left)
{
	static const GUID	removal = { 0xcb3a4005, 0x46f0, 0x11d0, { 0xb0, 0x8f, 0, 0x60, 0x97, 0x13, 5, 0x3f } };
	static const GUID	arrival = { 0xcb3a4004, 0x46f0, 0x11d0, { 0xb0, 0x8f, 0, 0x60, 0x97, 0x13, 5, 0x3f } };
	UNICODE_STRING		name = RTL_CONSTANT_STRING(L"\\??\\Volume{essai}");
	DEVICE_INTERFACE_CHANGE_NOTIFICATION n = { .Version = 1, .Size = sizeof(n), .Event = left ? removal : arrival, .SymbolicLinkName = &name };

	on_volume(&n, hidden ? &n : NULL);
	run_work_items();
}

NTSTATUS NTAPI my_RtlWriteRegistryValue(ULONG r, PCWSTR p, PCWSTR name, ULONG type, PVOID data, ULONG len)
{
	(void)r;
	if (!wcscmp(name, L"Stats")) {		/* make STATS=1 */
		const ULONGLONG	*t = data;
		ULONG		i;

		for (i = 0; i < len / 16; i++)
			if (t[i * 2])
				host_printf("H stats %u : %llu fois, %llu us\n", i, t[i * 2], t[i * 2 + 1]);
		return STATUS_SUCCESS;
	}
	check(!wcscmp(p, L"\\Registry\\Machine\\System\\MountedDevices") && type == REG_BINARY && len == 5 && !memcmp(data, "disk1", 5) &&
	      (!wcscmp(name, L"\\DosDevices\\E:") || !wcscmp(name, L"\\??\\Volume{1}")), "lettre gardee dans le registre");
	registry++;
	return STATUS_SUCCESS;
}

static DEVICE_OBJECT	manager, under;		/* under: the disk below BitLocker */
static FILE_OBJECT	some_file;
static LONG		file_refs;

NTSTATUS NTAPI my_IoGetDeviceObjectPointer(PUNICODE_STRING name, ACCESS_MASK a, PFILE_OBJECT *file, PDEVICE_OBJECT *dev)
{
	(void)a;
	*file = &some_file;
	file_refs++;
	if (name->Length > 32 && !memcmp(name->Buffer, L"\\Device\\Harddisk", 32)) {
		check(name->Length == 58 && !memcmp(name->Buffer, L"\\Device\\Harddisk12\\Partition0", 58), "nom du disque");
		*dev = &under;
	} else {
		*dev = name->Buffer[1] == L'D' ? &manager : &disk.dev;
	}
	return STATUS_SUCCESS;
}
/* A handle is the address of the file object. */
static POBJECT_TYPE	file_type;
static LONG		handle_refs;
NTSTATUS NTAPI my_ObReferenceObjectByHandle(HANDLE h, ACCESS_MASK a, POBJECT_TYPE t, KPROCESSOR_MODE m,
		PVOID *o, POBJECT_HANDLE_INFORMATION i)
{
	(void)a; (void)t; (void)m; (void)i;
	if (!h)
		return STATUS_INVALID_HANDLE;
	handle_refs++;
	*o = h;
	return STATUS_SUCCESS;
}
VOID NTAPI my_ProbeForRead(const VOID *p, SIZE_T l, ULONG a) { (void)p; (void)l; (void)a; }
LONG_PTR FASTCALL my_ObfReferenceObject(PVOID o) { check(o == &disk.dev, "reference inattendue"); return ++disk.refs; }
PDEVICE_OBJECT NTAPI my_IoGetAttachedDeviceReference(PDEVICE_OBJECT dev)
{
	disk.refs++;
	return dev;
}

LONG_PTR FASTCALL my_ObfDereferenceObject(PVOID o)
{
	if (o == &some_file)
		return --file_refs;
	if (handle_refs && o != &disk.dev)
		return --handle_refs;
	check(o == &disk.dev, "dereference inattendue");
	return --disk.refs;
}

/* --- The disk --- */

static NTSTATUS finish(PIRP irp, NTSTATUS s, ULONG_PTR info)
{
	irp->IoStatus.Status = s;
	irp->IoStatus.Information = info;
	my_IofCompleteRequest(irp, 0);
	return s;
}

ULONG	slow_trims;
BOOLEAN	trim_lasts;
/* The content becomes arbitrary: an error of the driver shows when reading it back. */
static NTSTATUS trim(PDEVICE_MANAGE_DATA_SET_ATTRIBUTES d)
{
	static UCHAR		junk[65536];
	PDEVICE_DATA_SET_RANGE	r = (PVOID)((PUCHAR)d + d->DataSetRangesOffset);
	ULONG			n = d->DataSetRangesLength / sizeof(*r);
	ULONGLONG		end, at, len;

	check(d->Size == sizeof(*d) && d->Action == DeviceDsmAction_Trim &&
	      (d->Flags & DEVICE_DSM_FLAG_TRIM_NOT_FS_ALLOCATED) && n, "TRIM mal forme");
	memset(junk, 0xDB, sizeof(junk));
	/* BitLocker can keep the request until its own files, on this volume, are changed */
	check(!held, "TRIM avec un verrou");
	disk.trims++;
	trim_lasts = TRUE;
	if (rnd(3) && host_thread_wait())
		slow_trims++;
	trim_lasts = FALSE;
	for (; n; n--, r++) {
		end = r->StartingOffset + r->LengthInBytes;
		check(!(r->StartingOffset % disk.sector) && !(end % disk.sector) && end <= disk.size, "TRIM hors du disque");
		disk.trimmed += r->LengthInBytes;
		for (at = r->StartingOffset; at < end; at += len) {
			/* the start and the end are enough for a large part */
			if (r->LengthInBytes > 1 << 20 && at == r->StartingOffset + (1 << 19))
				at = end - (1 << 19);
			len = min(end - at, sizeof(junk));
			host_disk_write(junk, (ULONG)len, at);
		}
	}
	return STATUS_SUCCESS;
}


/*
 * BITLOCKER="off off off off:len": the disk shows the first sector of an encrypted partition,
 * with the three places of the keys, and the one of the first sectors of the volume.
 * TOGO=1: as BitLocker To Go does; TOGO=2: the same, in a format that the driver doesn't know.
 */
#define PARTITION	1048576
static BOOLEAN bitlocker(uint64_t *place, ULONG *len)
{
	char	*p = getenv("BITLOCKER");
	int	i;

	if (!p || !*p)
		return FALSE;
	for (i = 0; i < 4; i++)
		place[i] = strtoull(p, &p, 10);
	*len = strtoul(p + 1, &p, 10);
	return TRUE;
}

uint64_t bitlocker_coded = 1ULL << 40;		/* what BitLocker says that it has encrypted */
uint64_t bitlocker_real = 1ULL << 40;		/* what it encrypts */

static void read_under(PUCHAR buf, ULONG len, LONGLONG off)
{
	uint64_t	place[4] = { 0 };
	ULONG		size;

	/* VISIBLE=1: no BitLocker, the disk shows the same as the volume */
	if (getenv("VISIBLE") && off == PARTITION) {
		check(!host_disk_read(buf, len, 0), "lecture du disque");
		return;
	}
	memset(buf, 0xDB, len);
	if (!bitlocker(place, &size) || len < 512)
		return;
	if (off - PARTITION >= (LONGLONG)bitlocker_real) {
		check(!host_disk_read(buf, len, off - PARTITION), "lecture du disque");
		return;
	}
	if (off == PARTITION && getenv("TOGO")) {
		memcpy(buf, "\xeb\x58\x90MSWIN4.1", 11);
		memcpy(buf + 510, "\x55\xaa", 2);
		memcpy(buf + 424, "\x3b\xd6\x67\x49\x29\x2e\xd8\x4a\x83\x99\xf6\xa3\x39\xe3\xd0\x01", 16);
		memcpy(buf + 440, place, 24);
		if (*getenv("TOGO") == '2')
			buf[424] ^= 1;
	} else if (off == PARTITION) {
		memcpy(buf + 3, "-FVE-FS-", 8);
		memcpy(buf + 176, place, 24);
	} else if (off == (LONGLONG)(PARTITION + place[0]) || off == (LONGLONG)(PARTITION + place[1]) ||
		   off == (LONGLONG)(PARTITION + place[2])) {
		memcpy(buf, "-FVE-FS-", 8);
		buf[10] = 2;
		memcpy(buf + 16, &bitlocker_coded, 8);
		size /= 512;
		memcpy(buf + 28, &size, 4);
		memcpy(buf + 56, &place[3], 8);
	}
}

/* a write to a place of BitLocker is a fault of the driver */
static void spared(LONGLONG off, ULONG len)
{
	uint64_t	place[4];
	ULONG		size, i;

	if (bitlocker(place, &size))
		for (i = 0; i < 4; i++)
			check((uint64_t)off + len <= place[i] || (uint64_t)off >= place[i] + (i < 3 ? 65536 : size),
			      "ecriture dans une zone de BitLocker");
}

BOOLEAN no_new_letter;			/* mountvol /N */
static NTSTATUS NTAPI disk_dispatch(PDEVICE_OBJECT dev, PIRP irp)
{
	PIO_STACK_LOCATION	sp = IoGetCurrentIrpStackLocation(irp);
	ULONG			len = sp->Parameters.Read.Length;
	LONGLONG		off = sp->Parameters.Read.ByteOffset.QuadPart;

	if (dev == &manager) {
		if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_MOUNTMGR_QUERY_AUTO_MOUNT) {
			((PMOUNTMGR_QUERY_AUTO_MOUNT)irp->UserBuffer)->CurrentState = no_new_letter ? Disabled : Enabled;
			return finish(irp, STATUS_SUCCESS, 4);
		}
		if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_MOUNTMGR_NEXT_DRIVE_LETTER) {
			PMOUNTDEV_NAME	n = irp->AssociatedIrp.SystemBuffer;

			check(sp->Parameters.DeviceIoControl.InputBufferLength == 2u + n->NameLength &&
			      n->NameLength == 46 && !memcmp(n->Name, L"\\Device\\HarddiskVolume9", 46),
			      "demande de lettre mal formee");
			letters++;
			return finish(irp, STATUS_SUCCESS, 2);
		}
		if (sp->Parameters.DeviceIoControl.IoControlCode == CTL_CODE('m', 11, METHOD_BUFFERED, FILE_READ_ACCESS)) {
			points = 2;
			return finish(irp, STATUS_SUCCESS, 0);
		}
		if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_MOUNTMGR_QUERY_POINTS ||
		    sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_MOUNTMGR_DELETE_POINTS) {
			PMOUNTMGR_MOUNT_POINT	in = irp->AssociatedIrp.SystemBuffer;
			PMOUNTMGR_MOUNT_POINTS	out = irp->UserBuffer;
			LONG			i;

			check(!in->SymbolicLinkNameLength && !in->UniqueIdLength && in->DeviceNameLength == 46 &&
			      sp->Parameters.DeviceIoControl.InputBufferLength == in->DeviceNameOffset + 46 &&
			      !memcmp((PUCHAR)in + in->DeviceNameOffset, L"\\Device\\HarddiskVolume9", 46), "points de montage : demande");
			memset(out, 0, 512);
			out->Size = 512;
			out->NumberOfMountPoints = points;
			for (i = 0; i < points; i++) {
				PWSTR	name = i ? L"\\??\\Volume{1}" : L"\\DosDevices\\E:";

				out->MountPoints[i] = (MOUNTMGR_MOUNT_POINT){ .SymbolicLinkNameOffset = 200 + 100 * i,
					.SymbolicLinkNameLength = 2 * wcslen(name), .UniqueIdOffset = 400, .UniqueIdLength = 5 };
				memcpy((PUCHAR)out + 200 + 100 * i, name, 2 * wcslen(name));
			}
			memcpy((PUCHAR)out + 400, "disk1", 5);
			if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_MOUNTMGR_DELETE_POINTS)
				points = 0;
			return finish(irp, STATUS_SUCCESS, 512);
		}
		return finish(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
	}
	if (dev == &under) {
		if (sp->MajorFunction != IRP_MJ_READ || !len || ((off | len) & (disk.sector - 1)))
			fatal("seule la lecture du disque est permise");
		read_under(mdl_va(irp->MdlAddress), len, off);
		return finish(irp, STATUS_SUCCESS, len);
	}
	if (disk.gone && sp->MajorFunction != IRP_MJ_PNP)
		return finish(irp, STATUS_NO_SUCH_DEVICE, 0);
	if (sp->MajorFunction == IRP_MJ_READ || sp->MajorFunction == IRP_MJ_WRITE || sp->MajorFunction == IRP_MJ_DEVICE_CONTROL) {
		if (disk.changed) {
			disk.dev.Flags |= DO_VERIFY_VOLUME;
			disk.media_count++;
		}
		disk.changed = FALSE;
		if ((disk.dev.Flags & DO_VERIFY_VOLUME) && !(sp->Flags & SL_OVERRIDE_VERIFY_VOLUME))
			return finish(irp, STATUS_VERIFY_REQUIRED, 0);
	}
	switch (sp->MajorFunction) {
	case IRP_MJ_READ:
	case IRP_MJ_WRITE:
		if (!len || ((off | len) & (disk.sector - 1)) || off < 0 || (uint64_t)off + len > disk.size)
			fatal("transfert mal aligne ou hors du disque");
		if (!irp->MdlAddress || irp->MdlAddress->ByteCount < len)
			fatal("transfert sans MDL suffisant");
		if (verify_next) {
			verify_next = FALSE;
			if (sp->MajorFunction == IRP_MJ_WRITE && !(sp->Flags & SL_OVERRIDE_VERIFY_VOLUME))
				return finish(irp, STATUS_VERIFY_REQUIRED, 0);
		}
		if (sp->MajorFunction == IRP_MJ_WRITE) {
			if (disk.before) {
				disk.before--;
			} else if (disk.broken) {
				disk.broken--;
				return finish(irp, disk.media ? STATUS_DEVICE_DATA_ERROR : STATUS_IO_DEVICE_ERROR, 0);
			}
			spared(off, len);
			disk.writes++;
			disk.written += len;
			if ((uint64_t)off >= disk.log_from && (uint64_t)off < disk.log_to) {
				if (*(ULONG *)mdl_va(irp->MdlAddress) == 0xbebaedfe)	/* header of a record */
					disk.log_last = off;
				disk.log_next = (uint64_t)off + len == disk.log_to ? disk.log_from : off + len;
			}
			if (!disk.writable)
				return finish(irp, STATUS_SUCCESS, len);
			if (off < 4096)
				disk.start_writes++;
			return host_disk_write(mdl_va(irp->MdlAddress), len, off) ?
				finish(irp, STATUS_IO_DEVICE_ERROR, 0) : finish(irp, STATUS_SUCCESS, len);
		}
		disk.reads++;
		if (disk.deaf) {
			disk.deaf--;
			return finish(irp, STATUS_IO_DEVICE_ERROR, 0);
		}
		return host_disk_read(mdl_va(irp->MdlAddress), len, off) ?
			finish(irp, STATUS_IO_DEVICE_ERROR, 0) : finish(irp, STATUS_SUCCESS, len);
	case IRP_MJ_DEVICE_CONTROL:
		switch (sp->Parameters.DeviceIoControl.IoControlCode) {
		case IOCTL_DISK_CHECK_VERIFY:
			*(PULONG)irp->AssociatedIrp.SystemBuffer = disk.media_count;
			return finish(irp, STATUS_SUCCESS, sizeof(ULONG));
		case IOCTL_DISK_GET_DRIVE_GEOMETRY: {
			PDISK_GEOMETRY	g = irp->UserBuffer;

			memset(g, 0, sizeof(*g));
			g->BytesPerSector = disk.sector;
			return finish(irp, STATUS_SUCCESS, sizeof(*g));
		}
		case IOCTL_DISK_GET_LENGTH_INFO:
			((PGET_LENGTH_INFORMATION)irp->UserBuffer)->Length.QuadPart = disk.size;
			return finish(irp, STATUS_SUCCESS, 8);
		case IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS: {
			PVOLUME_DISK_EXTENTS	e = irp->UserBuffer;

			if (!getenv("BITLOCKER") && !getenv("VISIBLE"))
				break;
			memset(e, 0, sizeof(*e));
			e->NumberOfDiskExtents = 1;
			e->Extents[0].DiskNumber = 12;
			e->Extents[0].StartingOffset.QuadPart = PARTITION;
			e->Extents[0].ExtentLength.QuadPart = disk.size;
			return finish(irp, STATUS_SUCCESS, sizeof(*e));
		}
		case IOCTL_DISK_IS_WRITABLE:
			return finish(irp, disk.writable ? STATUS_SUCCESS : STATUS_MEDIA_WRITE_PROTECTED, 0);
		case IOCTL_STORAGE_GET_HOTPLUG_INFO: {
			PSTORAGE_HOTPLUG_INFO	h = irp->UserBuffer;

			memset(h, 0, sizeof(*h));
			h->DeviceHotplug = disk.hotplug;
			h->WriteCacheEnableOverride = disk.hotplug == 2;
			return finish(irp, STATUS_SUCCESS, sizeof(*h));
		}
		case IOCTL_STORAGE_QUERY_PROPERTY:
			memset(irp->UserBuffer, 0, sizeof(DEVICE_TRIM_DESCRIPTOR));
			((PDEVICE_TRIM_DESCRIPTOR)irp->UserBuffer)->TrimEnabled = disk.writable;
			return finish(irp, STATUS_SUCCESS, sizeof(DEVICE_TRIM_DESCRIPTOR));
		case IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES:
			return finish(irp, trim(irp->AssociatedIrp.SystemBuffer), 0);
		case IOCTL_MOUNTDEV_QUERY_DEVICE_NAME: {
			PMOUNTDEV_NAME	n = irp->UserBuffer;

			n->NameLength = 46;
			memcpy(n->Name, L"\\Device\\HarddiskVolume9", 46);
			return finish(irp, STATUS_SUCCESS, 48);
		}
		}
		return finish(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
	case IRP_MJ_FLUSH_BUFFERS:
		if (disk.flaky && disk.broken && !disk.before)
			return finish(irp, STATUS_IO_DEVICE_ERROR, 0);
		host_trace('F', 0, NULL, 0);
		/* fall through */
	case IRP_MJ_PNP:
		if (sp->MinorFunction == IRP_MN_QUERY_DEVICE_RELATIONS && sp->Parameters.QueryDeviceRelations.Type == TargetDeviceRelation) {
			PDEVICE_RELATIONS	r = my_ExAllocatePoolWithTag(PagedPool, sizeof(*r), 'enoN');

			if (!r)
				return finish(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
			r->Count = 1;
			r->Objects[0] = &disk.dev;
			my_ObfReferenceObject(&disk.dev);
			return finish(irp, STATUS_SUCCESS, (ULONG_PTR)r);
		}
		return finish(irp, STATUS_SUCCESS, 0);
	}
	return finish(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
}

void insert_disk(void)
{
	int	i;

	memset(&disk.dev, 0, sizeof(disk.dev));
	for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
		disk.driver.MajorFunction[i] = disk_dispatch;
	disk.dev.Type = IO_TYPE_DEVICE;
	disk.dev.DeviceType = FILE_DEVICE_DISK;
	disk.dev.DriverObject = &disk.driver;
	disk.dev.StackSize = 3;
	disk.gone = FALSE;
	disk.refs = 0;
	manager = disk.dev;
	under = disk.dev;
	disk.vpb = my_ExAllocatePoolWithTag(NonPagedPool, sizeof(VPB), ' bpV');
	memset(disk.vpb, 0, sizeof(VPB));
	disk.vpb->Type = IO_TYPE_VPB;
	disk.vpb->Size = sizeof(VPB);
	disk.vpb->RealDevice = &disk.dev;
	disk.dev.Vpb = disk.vpb;
}

void drop_vpb(PVPB vpb)
{
	if (!--vpb->ReferenceCount && vpb->RealDevice->Vpb != vpb && !(vpb->Flags & VPB_PERSISTENT)) {
		LONG	f = fail_in;

		fail_in = 0;
		my_ExFreePool(vpb);
		fail_in = f;
	}
}

/* --- Calls to the driver --- */

KPROCESSOR_MODE	requestor = UserMode;	/* BitLocker works in the kernel */

PIRP new_irp(UCHAR major, UCHAR minor, PFILE_OBJECT file)
{
	LONG			f = fail_in;
	PIRP			irp;
	PIO_STACK_LOCATION	sp;

	fail_in = 0;
	rich = TRUE;
	irp = my_IoAllocateIrp(5, FALSE);
	rich = FALSE;
	fail_in = f;
	sp = IoGetNextIrpStackLocation(irp);
	sp->MajorFunction = major;
	sp->MinorFunction = minor;
	sp->FileObject = file;
	irp->RequestorMode = requestor;
	irp->Tail.Overlay.OriginalFileObject = file;
	return irp;
}

void free_irp(PIRP irp)
{
	if (irp->MdlAddress)
		my_IoFreeMdl(irp->MdlAddress);
	my_IoFreeIrp(irp);
}

NTSTATUS send(PDEVICE_OBJECT dev, PIRP irp)
{
	static int	depth;
	static UCHAR	keep[4096];
	BOOLEAN		paging = irp->Flags & IRP_PAGING_IO;
	LONG		h = held, c = critical;
	NTSTATUS	s;

	if (!depth && irp->Size <= sizeof(keep))
		memcpy(keep, irp, irp->Size);
again:
	if (!depth)
		hit = FALSE;
	depth++;
	s = my_IofCallDriver(dev, irp);
	depth--;
	if (hit && !depth && !paging && s != STATUS_PENDING && irp->IoStatus.Status == STATUS_INSUFFICIENT_RESOURCES) {
		/* refused, so nothing is done: once memory is back, the same request must succeed */
		starve = -1;
		refused++;
		if (irp->MdlAddress != ((PIRP)keep)->MdlAddress)
			my_IoFreeMdl(irp->MdlAddress);
		memcpy(irp, keep, irp->Size);
		if (held == h && !rnd(3))
			run_background();
		goto again;
	}
	if (s == STATUS_PENDING && !(irp->AllocationFlags & DONE))
		run_work_items();
	if (held != h || critical != c)
		fatal("verrou garde apres un IRP");
	if (irql)
		fatal("spinlock garde apres un IRP");
	if (s == STATUS_PENDING && (irp->AllocationFlags & DONE))
		return irp->IoStatus.Status;
	if (s == STATUS_PENDING)
		return s;
	if (!(irp->AllocationFlags & DONE))
		fatal("IRP jamais termine");
	check(irp->IoStatus.Status == s, "resultat rendu different de celui de l'IRP");
	return s;
}

NTSTATUS NTAPI my_IoVerifyVolume(PDEVICE_OBJECT dev, BOOLEAN raw)
{
	PIRP			irp;
	PIO_STACK_LOCATION	sp;
	NTSTATUS		s;
	PVPB			vpb = dev->Vpb;

	(void)raw;
	if (held)
		fatal("IoVerifyVolume avec un verrou");
	irp = new_irp(IRP_MJ_FILE_SYSTEM_CONTROL, IRP_MN_VERIFY_VOLUME, NULL);
	sp = IoGetNextIrpStackLocation(irp);
	sp->Parameters.VerifyVolume.Vpb = vpb;
	sp->Parameters.VerifyVolume.DeviceObject = dev;
	s = send(vpb->DeviceObject, irp);
	free_irp(irp);
	return s;
}

/*
 * --- Cache ---
 *
 * Written pages stay here until they are flushed, as in Windows; the others are read again
 * each time. The cache keeps a closed file as long as it has pages to write: its
 * IRP_MJ_CLOSE comes much later, in the middle of another operation if need be.
 */
#define PAGE	4096
#define SLOTS	1024

VOID NTAPI RtlRaiseStatus(NTSTATUS s);

struct page {
	struct page	*next;
	LONGLONG	no;
	BOOLEAN		dirty;
	UCHAR		data[PAGE];
};
struct cache {
	struct cache	*next;
	PSECTION_OBJECT_POINTERS section;
	PVOID		context;
	CACHE_MANAGER_CALLBACKS calls;
	PDEVICE_OBJECT	dev;
	FILE_OBJECT	file;			/* for the IRPs */
	LONG		users;
	LONGLONG	size;
	struct page	*slots[SLOTS];
	ULONG		dirty;
	struct zombie { struct zombie *next; FILE_OBJECT file; PVPB vpb; } *zombies;
};
static struct cache	*caches;
BOOLEAN			busy_close;

ULONG rnd(ULONG n)
{
	static uint64_t	x = 88172645463325252ULL;

	x ^= x << 13, x ^= x >> 7, x ^= x << 17;
	return (ULONG)((x >> 20) % n);
}

static struct cache *cache_of(PSECTION_OBJECT_POINTERS s) { return s->DataSectionObject; }

static struct page *find_page(struct cache *c, LONGLONG no)
{
	struct page	*p;

	for (p = c->slots[no % SLOTS]; p && p->no != no; p = p->next)
		;
	return p;
}

static void drop_pages(struct cache *c, LONGLONG from, LONGLONG to)
{
	struct page	**pp, *p;
	ULONG		i;

	for (i = 0; i < SLOTS; i++) {
		for (pp = &c->slots[i]; (p = *pp); ) {
			if (p->no < from || p->no >= to) {
				pp = &p->next;
				continue;
			}
			*pp = p->next;
			c->dirty -= p->dirty;
			host_free(p);
		}
	}
}

/* Nobody left, nothing left to write: the cache gives its files back. */
static void release_cache(struct cache *c)
{
	struct cache	**pp;
	struct zombie	*z, *list = c->zombies;

	if (c->users || c->dirty)
		return;
	drop_pages(c, 0, MAXLONGLONG);
	for (pp = &caches; *pp != c; pp = &(*pp)->next)
		;
	*pp = c->next;
	c->section->DataSectionObject = c->section->SharedCacheMap = NULL;
	host_free(c);
	while ((z = list)) {
		PIRP	irp = new_irp(IRP_MJ_CLOSE, 0, &z->file);

		list = z->next;
		check(NT_SUCCESS(send(z->vpb->DeviceObject, irp)), "IRP_MJ_CLOSE du cache");
		free_irp(irp);
		drop_vpb(z->vpb);
		host_free(z);
	}
}

BOOLEAN cache_keeps(PFILE_OBJECT f, PVPB vpb)
{
	struct cache	*c = f->SectionObjectPointer ? cache_of(f->SectionObjectPointer) : NULL;
	struct zombie	*z;

	if (!c)
		return FALSE;
	z = host_alloc(sizeof(*z));
	z->file = *f;
	z->vpb = vpb;
	z->next = c->zombies;
	c->zombies = z;
	release_cache(c);
	return TRUE;
}

BOOLEAN	mapping;

VOID NTAPI my_CcInitializeCacheMap(PFILE_OBJECT f, PCC_FILE_SIZES sizes, BOOLEAN pin, PCACHE_MANAGER_CALLBACKS cb, PVOID ctx)
{
	struct cache	*c = cache_of(f->SectionObjectPointer);

	(void)pin;
	check(sizes->FileSize.QuadPart == sizes->ValidDataLength.QuadPart &&
	      sizes->AllocationSize.QuadPart >= sizes->FileSize.QuadPart, "tailles donnees au cache");
	if (mapping)
		fatal("cache ouvert pendant la creation de la section : Windows attend sans fin");
	if (f->PrivateCacheMap)
		fatal("cache deja prepare pour ce fichier");
	if (!c) {
		c = host_alloc(sizeof(*c));
		memset(c, 0, sizeof(*c));
		c->section = f->SectionObjectPointer;
		c->context = ctx;
		c->calls = *cb;
		c->dev = f->Vpb->DeviceObject;
		c->file = *f;
		c->size = sizes->FileSize.QuadPart;
		c->next = caches;
		caches = c;
		c->section->DataSectionObject = c;
	}
	c->section->SharedCacheMap = c;
	c->users++;
	f->PrivateCacheMap = f;
}

VOID NTAPI my_CcSetReadAheadGranularity(PFILE_OBJECT f, ULONG size)
{
	if (!f->PrivateCacheMap || size < PAGE || (size & (size - 1)))
		fatal("CcSetReadAheadGranularity");
}

BOOLEAN NTAPI my_CcUninitializeCacheMap(PFILE_OBJECT f, PLARGE_INTEGER s, PCACHE_UNINITIALIZE_EVENT e)
{
	struct cache	*c = f->SectionObjectPointer ? cache_of(f->SectionObjectPointer) : NULL;

	(void)e;
	if (c && s)
		drop_pages(c, (s->QuadPart + PAGE - 1) / PAGE, MAXLONGLONG);
	if (f->PrivateCacheMap) {
		f->PrivateCacheMap = NULL;
		c->users--;
		if (!c->dirty && !c->zombies)
			release_cache(c);
	}
	return TRUE;
}

VOID NTAPI my_CcSetFileSizes(PFILE_OBJECT f, PCC_FILE_SIZES sizes)
{
	struct cache	*c = cache_of(f->SectionObjectPointer);

	if (!c)
		fatal("CcSetFileSizes sans cache");
	/* like Windows: the end of the last page keeps its old content */
	if (sizes->FileSize.QuadPart < c->size)
		drop_pages(c, (sizes->FileSize.QuadPart + PAGE - 1) / PAGE, MAXLONGLONG);
	c->size = sizes->FileSize.QuadPart;
}

LONG	stuck;

BOOLEAN NTAPI my_CcPurgeCacheSection(PSECTION_OBJECT_POINTERS s, PLARGE_INTEGER o, ULONG l, ULONG u)
{
	struct cache	*c = cache_of(s);

	(void)u;
	if (!o || !l)
		fatal("purge d'un fichier entier : Windows attend sans fin une page retenue");
	if (!c)
		return TRUE;
	if (stuck) {
		stuck--;
		return FALSE;
	}
	drop_pages(c, o ? o->QuadPart / PAGE : 0,
		   o && l ? (o->QuadPart + l + PAGE - 1) / PAGE : MAXLONGLONG);
	release_cache(c);
	return TRUE;
}
BOOLEAN NTAPI my_MmFlushImageSection(PSECTION_OBJECT_POINTERS s, MMFLUSH_TYPE t) { (void)s; (void)t; return TRUE; }
BOOLEAN NTAPI my_MmCanFileBeTruncated(PSECTION_OBJECT_POINTERS s, PLARGE_INTEGER n) { (void)s; (void)n; return TRUE; }
BOOLEAN NTAPI my_CcCanIWrite(PFILE_OBJECT f, ULONG n, BOOLEAN w, UCHAR r) { (void)f; (void)n; (void)w; (void)r; check(!held, "CcCanIWrite avec un verrou"); return TRUE; }

static NTSTATUS paging_io(PDEVICE_OBJECT dev, PFILE_OBJECT f, UCHAR major, PVOID buf, LONGLONG off, ULONG len, ULONG_PTR *got)
{
	PIRP			irp = new_irp(major, 0, f);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	LONG			keep = fail_in;
	NTSTATUS		s;

	irp->Flags = IRP_PAGING_IO | IRP_NOCACHE;
	irp->UserBuffer = buf;
	irp->RequestorMode = KernelMode;
	fail_in = 0;
	rich = TRUE;
	my_IoAllocateMdl(buf, len, FALSE, FALSE, irp);
	rich = FALSE;
	fail_in = keep;
	irp->MdlAddress->MdlFlags |= MDL_PAGES_LOCKED;
	sp->Parameters.Read.Length = len;
	sp->Parameters.Read.ByteOffset.QuadPart = off;
	s = send(dev, irp);
	*got = irp->IoStatus.Information;
	free_irp(irp);
	return s;
}

BOOLEAN cache_forgets;

static NTSTATUS flush_pages(struct cache *c, LONGLONG from, LONGLONG to, ULONG one_in)
{
	static UCHAR	run[16 * PAGE];
	struct page	*p, *q[16];
	NTSTATUS	s, status = STATUS_SUCCESS;
	ULONG_PTR	got;
	ULONG		i, n, k;

	for (i = 0; i < SLOTS && c->dirty; i++) {
		for (p = c->slots[i]; p; p = p->next) {
			if (!p->dirty || p->no < from || p->no >= to || rnd(one_in))
				continue;
			for (n = 0; n < 16; n++) {
				q[n] = n ? find_page(c, p->no + n) : p;
				if (!q[n] || !q[n]->dirty || q[n]->no >= to)
					break;
				memcpy(run + n * PAGE, q[n]->data, PAGE);
			}
			s = paging_io(c->dev, &c->file, IRP_MJ_WRITE, run, p->no * PAGE, n * PAGE, &got);
			if (!NT_SUCCESS(s)) {
				status = s;
				if (!cache_forgets)
					continue;
			}
			for (k = 0; k < n; k++)
				q[k]->dirty = FALSE;
			c->dirty -= n;
		}
	}
	return status;
}

VOID NTAPI my_CcFlushCache(PSECTION_OBJECT_POINTERS s, PLARGE_INTEGER o, ULONG l, PIO_STATUS_BLOCK ios)
{
	struct cache	*c = cache_of(s);

	ios->Information = 0;
	ios->Status = c ? flush_pages(c, o ? o->QuadPart / PAGE : 0,
			o && l ? (o->QuadPart + l + PAGE - 1) / PAGE : MAXLONGLONG, 1) : STATUS_SUCCESS;
}

ULONG dirty_pages(void)
{
	struct cache	*c;
	ULONG		n = 0;

	for (c = caches; c; c = c->next)
		n += c->dirty;
	return n;
}

void lazy_writer(ULONG one_in)
{
	struct cache	*c, *next;

	for (c = caches; c; c = next) {
		next = c->next;
		my_KeEnterCriticalRegion();
		if (c->dirty && c->calls.AcquireForLazyWrite(c->context, TRUE)) {
			flush_pages(c, 0, MAXLONGLONG, one_in);
			c->calls.ReleaseFromLazyWrite(c->context);
		}
		my_KeLeaveCriticalRegion();
		release_cache(c);
	}
}

/* A page to be changed. whole: its current content does not matter. */
static struct page *get_page(PFILE_OBJECT f, LONGLONG no, BOOLEAN whole)
{
	struct cache	*c = cache_of(f->SectionObjectPointer);
	struct page	*p = find_page(c, no);
	ULONG_PTR	got;
	NTSTATUS	s;

	if (!p) {
		p = host_alloc(sizeof(*p));
		memset(p, 0, sizeof(*p));
		p->no = no;
		if (!whole) {
			memset(p->data, 0xEE, PAGE);
			s = paging_io(c->dev, f, IRP_MJ_READ, p->data, no * PAGE, PAGE, &got);
			if (s == STATUS_END_OF_FILE) {
				memset(p->data, 0, PAGE);
			} else if (!NT_SUCCESS(s)) {
				host_free(p);
				RtlRaiseStatus(s);
			}
		}
		p->next = c->slots[no % SLOTS];
		c->slots[no % SLOTS] = p;
	}
	c->dirty += !p->dirty;
	p->dirty = TRUE;
	return p;
}

static void change(PFILE_OBJECT f, LONGLONG off, ULONG len, const UCHAR *from)
{
	struct cache	*c = cache_of(f->SectionObjectPointer);
	struct page	*p;
	ULONG		at, n;

	if (!f->PrivateCacheMap || !c)
		fatal("ecriture dans un cache absent");
	if (off + len > c->size)
		fatal("ecriture dans le cache apres la fin du fichier");
	for (; len; off += n, len -= n) {
		at = (ULONG)(off % PAGE);
		n = min(len, PAGE - at);
		p = get_page(f, off / PAGE, n == PAGE);
		if (from)
			memcpy(p->data + at, from, n), from += n;
		else
			memset(p->data + at, 0, n);
	}
}

BOOLEAN NTAPI my_CcCopyWrite(PFILE_OBJECT f, PLARGE_INTEGER off, ULONG len, BOOLEAN wait, PVOID from)
{
	(void)wait;
	change(f, off->QuadPart, len, from);
	if (f->Flags & FO_WRITE_THROUGH) {
		IO_STATUS_BLOCK	ios;

		my_CcFlushCache(f->SectionObjectPointer, off, len, &ios);
	}
	return TRUE;
}
BOOLEAN NTAPI my_CcCopyRead(PFILE_OBJECT f, PLARGE_INTEGER off, ULONG len, BOOLEAN wait, PVOID to, PIO_STATUS_BLOCK ios)
{
	LONGLONG	first = off->QuadPart & ~0xfffLL, end = (off->QuadPart + len + 0xfff) & ~0xfffLL, no;
	PUCHAR		pages = host_alloc((SIZE_T)(end - first));
	struct cache	*c = cache_of(f->SectionObjectPointer);
	struct page	*p;
	ULONG_PTR	got;
	NTSTATUS	s;

	(void)wait;
	memset(pages, 0xEE, (SIZE_T)(end - first));
	check(held == 0, "lecture du cache avec un verrou pris");
	s = paging_io(f->Vpb->DeviceObject, f, IRP_MJ_READ, pages, first, (ULONG)(end - first), &got);
	if (NT_SUCCESS(s)) {
		check((LONGLONG)got >= off->QuadPart - first + len, "lecture de page trop courte");
		for (no = first / PAGE; c && c->dirty && no < end / PAGE; no++)
			if ((p = find_page(c, no)))
				memcpy(pages + (no * PAGE - first), p->data, PAGE);
		memcpy(to, pages + (off->QuadPart - first), len);
	}
	host_free(pages);
	if (!NT_SUCCESS(s))
		RtlRaiseStatus(s);
	ios->Status = STATUS_SUCCESS;
	ios->Information = len;
	return TRUE;
}
/* A write in two steps: the pages are only changed in the cache at the end, if it still has the file. */
VOID NTAPI my_CcPrepareMdlWrite(PFILE_OBJECT f, PLARGE_INTEGER o, ULONG l, PMDL *m, PIO_STATUS_BLOCK i)
{
	check(f->PrivateCacheMap && o->QuadPart + l <= cache_of(f->SectionObjectPointer)->size, "CcPrepareMdlWrite");
	*m = my_IoAllocateMdl(host_alloc(l), l, FALSE, FALSE, NULL);
	(*m)->MdlFlags |= MDL_PAGES_LOCKED;
	i->Status = STATUS_SUCCESS;
	i->Information = l;
}
VOID NTAPI my_CcMdlWriteAbort(PFILE_OBJECT f, PMDL m) { (void)f; host_free(mdl_va(m)); my_IoFreeMdl(m); }
VOID NTAPI my_CcMdlWriteComplete(PFILE_OBJECT f, PLARGE_INTEGER o, PMDL m)
{
	struct cache	*c = cache_of(f->SectionObjectPointer);
	IO_STATUS_BLOCK	ios;

	check(!held, "CcMdlWriteComplete avec un verrou");
	/* once the volume is dismounted, these pages belong to no file any more */
	if (f->PrivateCacheMap && c && o->QuadPart + m->ByteCount <= c->size && (f->Vpb->Flags & VPB_MOUNTED))
		change(f, o->QuadPart, m->ByteCount, mdl_va(m));
	if (f->Flags & FO_WRITE_THROUGH) {
		my_CcFlushCache(f->SectionObjectPointer, o, m->ByteCount, &ios);
		if (!NT_SUCCESS(ios.Status))
			RtlRaiseStatus(ios.Status);	/* the MDL is not freed */
	}
	my_CcMdlWriteAbort(f, m);
}
VOID NTAPI my_CcMdlRead(PFILE_OBJECT f, PLARGE_INTEGER o, ULONG l, PMDL *m, PIO_STATUS_BLOCK i) { (void)f; (void)o; (void)l; (void)m; (void)i; fatal("CcMdlRead non simule"); }
VOID NTAPI my_CcMdlReadComplete(PFILE_OBJECT f, PMDL m) { (void)f; (void)m; fatal("CcMdlReadComplete non simule"); }
VOID NTAPI unused(VOID) { fatal("fonction FastIo appelee"); }

/* --- FsRtl and share access --- */

static int live_locks;
PFILE_LOCK NTAPI my_FsRtlAllocateFileLock(PVOID a, PVOID b)
{
	PFILE_LOCK	l = my_ExAllocatePoolWithTag(PagedPool, 128, 'kcoL');

	(void)a; (void)b;
	if (l)
		live_locks++;
	return l;
}
VOID NTAPI my_FsRtlFreeFileLock(PFILE_LOCK l) { live_locks--; my_ExFreePoolWithTag(l, 'kcoL'); }
BOOLEAN NTAPI my_FsRtlCheckLockForReadAccess(PFILE_LOCK l, PIRP i) { (void)l; (void)i; return TRUE; }
BOOLEAN NTAPI my_FsRtlFastCheckLockForRead(PFILE_LOCK l, PLARGE_INTEGER a, PLARGE_INTEGER b, ULONG k, PFILE_OBJECT f, PVOID p) { (void)l; (void)a; (void)b; (void)k; (void)f; (void)p; return TRUE; }
NTSTATUS NTAPI my_FsRtlFastUnlockAll(PFILE_LOCK l, PFILE_OBJECT f, PEPROCESS p, PVOID c) { (void)l; (void)f; (void)p; (void)c; return 0; }
NTSTATUS NTAPI my_FsRtlProcessFileLock(PFILE_LOCK l, PIRP irp, PVOID c) { (void)l; (void)c; return finish(irp, STATUS_SUCCESS, 0); }
VOID NTAPI my_FsRtlTeardownPerStreamContexts(PFSRTL_ADVANCED_FCB_HEADER h) { check(IsListEmpty(&h->FilterContexts), "contextes de filtre"); }
BOOLEAN NTAPI my_FsRtlIsNtstatusExpected(NTSTATUS s) { return s != STATUS_ACCESS_VIOLATION && s != STATUS_DATATYPE_MISALIGNMENT && s != STATUS_ILLEGAL_INSTRUCTION && s != STATUS_INSTRUCTION_MISALIGNMENT; }

/* A pending notification request. */
static struct { PIRP irp; PVOID ctx; } notify;
VOID NTAPI my_FsRtlNotifyInitializeSync(PNOTIFY_SYNC *s) { *s = my_ExAllocatePoolWithTag(PagedPool, 32, 'yfiN'); if (!*s) RtlRaiseStatus(STATUS_INSUFFICIENT_RESOURCES); }
VOID NTAPI my_FsRtlNotifyUninitializeSync(PNOTIFY_SYNC *s) { my_ExFreePoolWithTag(*s, 'yfiN'); *s = NULL; }
VOID NTAPI my_FsRtlNotifyFullChangeDirectory(PNOTIFY_SYNC s, PLIST_ENTRY l, PVOID ctx, PSTRING name, BOOLEAN tree, BOOLEAN ign,
		ULONG f, PIRP irp, PVOID a, PVOID b) { (void)s; (void)l; (void)name; (void)tree; (void)ign; (void)f; (void)a; (void)b; notify.irp = irp; notify.ctx = ctx; }
VOID NTAPI my_FsRtlNotifyCleanup(PNOTIFY_SYNC s, PLIST_ENTRY l, PVOID ctx)
{
	(void)s; (void)l;
	if (notify.irp && notify.ctx == ctx) {
		finish(notify.irp, STATUS_NOTIFY_CLEANUP, 0);
		notify.irp = NULL;
	}
}
LONG chkdsk_events;
LONG	mount_events;
NTSTATUS NTAPI my_FsRtlNotifyVolumeEvent(PFILE_OBJECT f, ULONG e) { (void)f; chkdsk_events += e == FSRTL_VOLUME_NEEDS_CHKDSK; mount_events += e == FSRTL_VOLUME_MOUNT; check(!held, "FsRtlNotifyVolumeEvent avec un verrou"); return 0; }

LONG logged_events, lost_events, lost_messages;
WCHAR lost_name[4096];
BOOLEAN NTAPI my_IoRaiseInformationalHardError(NTSTATUS s, PUNICODE_STRING n, PKTHREAD t)
{
	check(s == STATUS_LOST_WRITEBEHIND_DATA && !t && n->Length < sizeof(lost_name), "message d'ecriture perdue");
	memcpy(lost_name, n->Buffer, n->Length);
	lost_name[n->Length / 2] = 0;
	lost_messages++;
	return TRUE;
}
NTSTATUS NTAPI my_ObQueryNameString(PVOID o, POBJECT_NAME_INFORMATION n, ULONG max, PULONG used)
{
	static const WCHAR	name[] = L"\\Device\\HarddiskVolume5";

	check(o == &disk.dev, "ObQueryNameString : autre objet");
	*used = sizeof(*n) + sizeof(name);
	if (max < *used)
		return STATUS_INFO_LENGTH_MISMATCH;
	n->Name.Buffer = (PWSTR)(n + 1);
	memcpy(n->Name.Buffer, name, sizeof(name));
	n->Name.Length = sizeof(name) - sizeof(WCHAR);
	n->Name.MaximumLength = sizeof(name);
	return STATUS_SUCCESS;
}
PVOID NTAPI my_IoAllocateErrorLogEntry(PVOID d, UCHAR size)
{
	(void)d; check(size <= ERROR_LOG_MAXIMUM_SIZE, "evenement trop long");
	return my_ExAllocatePoolWithTag(NonPagedPool, size, 'gLoI');
}
VOID NTAPI my_IoWriteErrorLogEntry(PVOID e)
{
	PIO_ERROR_LOG_PACKET	p = e;

	if (p->ErrorCode == IO_LOST_DELAYED_WRITE) {
		PWSTR	n = (PWSTR)((PUCHAR)p + p->StringOffset);

		check(p->NumberOfStrings == 1 && !wcsncmp(n, lost_name, wcslen(n)), "evenement 50");
		lost_events++;
		my_ExFreePoolWithTag(e, 'gLoI');
		return;
	}
	check(!held, "IoWriteErrorLogEntry avec un verrou");
	check(p->ErrorCode == (NTSTATUS)0xC0040037 && p->NumberOfStrings == 1 &&
	      !wcscmp((PWSTR)((PUCHAR)p + p->StringOffset), L"\\Device\\HarddiskVolume5"), "evenement 55");
	logged_events++;
	my_ExFreePoolWithTag(e, 'gLoI');
}

BOOLEAN NTAPI my_FsRtlDoesNameContainWildCards(PUNICODE_STRING n)
{
	ULONG	i;

	for (i = 0; i < n->Length / 2u; i++)
		if (wcschr(L"*?<>\"", n->Buffer[i]))
			return TRUE;
	return FALSE;
}
static BOOLEAN like(const WCHAR *e, ULONG el, const WCHAR *n, ULONG nl)
{
	while (el) {
		if (*e == L'*') {
			while (el && *e == L'*')
				e++, el--;
			if (!el)
				return TRUE;
			for (;; n++, nl--) {
				if (like(e, el, n, nl))
					return TRUE;
				if (!nl)
					return FALSE;
			}
		}
		if (!nl || (*e != L'?' && *e != *n))
			return FALSE;
		e++, el--, n++, nl--;
	}
	return !nl;
}
BOOLEAN NTAPI my_FsRtlIsNameInExpression(PUNICODE_STRING e, PUNICODE_STRING n, BOOLEAN ic, PWCH t) { (void)ic; (void)t; return like(e->Buffer, e->Length / 2, n->Buffer, n->Length / 2); }

VOID NTAPI my_IoSetShareAccess(ACCESS_MASK a, ULONG s, PFILE_OBJECT f, PSHARE_ACCESS x)
{
	f->ReadAccess = !!(a & (FILE_READ_DATA | FILE_EXECUTE));
	f->WriteAccess = !!(a & (FILE_WRITE_DATA | FILE_APPEND_DATA));
	f->SharedRead = !!(s & FILE_SHARE_READ);
	f->SharedWrite = !!(s & FILE_SHARE_WRITE);
	x->OpenCount = 1;
	x->Readers = f->ReadAccess;
	x->Writers = f->WriteAccess;
	x->SharedRead = f->SharedRead;
	x->SharedWrite = f->SharedWrite;
}
NTSTATUS NTAPI my_IoCheckShareAccess(ACCESS_MASK a, ULONG s, PFILE_OBJECT f, PSHARE_ACCESS x, BOOLEAN up)
{
	SHARE_ACCESS	one;

	my_IoSetShareAccess(a, s, f, &one);
	if ((f->ReadAccess && x->SharedRead < x->OpenCount) || (f->WriteAccess && x->SharedWrite < x->OpenCount) ||
	    (x->Readers && !f->SharedRead) || (x->Writers && !f->SharedWrite))
		return STATUS_SHARING_VIOLATION;
	if (!up)
		return STATUS_SUCCESS;
	x->OpenCount++;
	x->Readers += one.Readers;
	x->Writers += one.Writers;
	x->SharedRead += one.SharedRead;
	x->SharedWrite += one.SharedWrite;
	return STATUS_SUCCESS;
}
VOID NTAPI my_IoRemoveShareAccess(PFILE_OBJECT f, PSHARE_ACCESS x)
{
	x->OpenCount--;
	x->Readers -= f->ReadAccess;
	x->Writers -= f->WriteAccess;
	x->SharedRead -= f->SharedRead;
	x->SharedWrite -= f->SharedWrite;
}
PEPROCESS NTAPI my_IoGetCurrentProcess(VOID) { return NULL; }
PEPROCESS NTAPI my_IoGetRequestorProcess(PIRP i) { (void)i; return NULL; }
PACCESS_TOKEN NTAPI my_PsReferencePrimaryToken(PEPROCESS p) { return p; }
void NTAPI my_PsDereferencePrimaryToken(PACCESS_TOKEN t) { (void)t; }
NTSTATUS NTAPI my_SeQueryInformationToken(PACCESS_TOKEN t, TOKEN_INFORMATION_CLASS c, PVOID *i) { (void)t; (void)c; (void)i; return STATUS_NOT_SUPPORTED; }
NTSTATUS NTAPI my_SeLocateProcessImageName(PEPROCESS p, PUNICODE_STRING *n) { (void)p; (void)n; return STATUS_NOT_SUPPORTED; }
VOID NTAPI my_ProbeForWrite(PVOID p, SIZE_T l, ULONG a) { (void)p; (void)l; (void)a; }
ULONG __cdecl my_DbgPrintEx(ULONG id, ULONG level, PCSTR fmt, ...)
{
	CHAR	line[300];
	va_list	ap;

	(void)id; (void)level;
	va_start(ap, fmt);
	_vsnprintf(line, sizeof(line) - 1, fmt, ap);
	va_end(ap);
	line[299] = 0;
	host_printf("# %s", line);
	return 0;
}

/* --- System thread, registry, notifications --- */

NTSTATUS NTAPI my_PsCreateSystemThread(PHANDLE h, ULONG a, POBJECT_ATTRIBUTES o, HANDLE p, PCLIENT_ID c, PKSTART_ROUTINE fn, PVOID arg)
{
	(void)a; (void)o; (void)p; (void)c;
	host_thread((void (*)(void *))fn, arg);
	*h = NULL;
	return STATUS_SUCCESS;
}
NTSTATUS NTAPI my_ZwOpenSymbolicLinkObject(PHANDLE h, ACCESS_MASK a, POBJECT_ATTRIBUTES o) { (void)h; (void)a; (void)o; return STATUS_OBJECT_NAME_NOT_FOUND; }
NTSTATUS NTAPI my_ZwQuerySymbolicLinkObject(HANDLE h, PUNICODE_STRING t, PULONG n) { (void)h; (void)t; (void)n; return STATUS_INVALID_HANDLE; }
NTSTATUS NTAPI my_IoDeleteSymbolicLink(PUNICODE_STRING name) { (void)name; return STATUS_OBJECT_NAME_NOT_FOUND; }
NTSTATUS NTAPI my_ZwClose(HANDLE h) { (void)h; return STATUS_SUCCESS; }
NTSTATUS NTAPI my_IoRegisterShutdownNotification(PDEVICE_OBJECT d) { (void)d; return STATUS_SUCCESS; }
NTSTATUS NTAPI my_RtlQueryRegistryValues(ULONG r, PCWSTR p, PVOID t, PVOID c, PVOID e) { (void)r; (void)p; (void)c; (void)e; return ((PRTL_QUERY_REGISTRY_TABLE)t)->Flags & RTL_QUERY_REGISTRY_REQUIRED ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND; }
/* Count: twice the users, and 1 once closed, like Windows */
VOID FASTCALL my_ExInitializeRundownProtection(PEX_RUNDOWN_REF r) { r->Count = 0; }
BOOLEAN FASTCALL my_ExAcquireRundownProtection(PEX_RUNDOWN_REF r) { if (r->Count & 1) return FALSE; r->Count += 2; return TRUE; }
VOID FASTCALL my_ExReleaseRundownProtection(PEX_RUNDOWN_REF r) { if (r->Count < 2) fatal("rundown non pris"); r->Count -= 2; }
VOID FASTCALL my_ExWaitForRundownProtectionRelease(PEX_RUNDOWN_REF r) 
{
	/* a TRIM can still be on its way */
	for (int i = 0; i < 100 && r->Count > 1 && host_can_run(); i++)
		run_background();
	if (r->Count > 1)
		fatal("attente d'un transfert sans fin");
	r->Count = 1;
}
VOID FASTCALL my_ExAcquireFastMutex(PFAST_MUTEX m) { if (m->Contention == 77) fatal("mutex deja pris"); m->Contention = 77; }
VOID FASTCALL my_ExReleaseFastMutex(PFAST_MUTEX m) { if (m->Contention != 77) fatal("mutex non pris"); m->Contention = 0; }
NTSTATUS NTAPI my_IoVolumeDeviceToDosName(PVOID d, PUNICODE_STRING n)
{
	(void)d;
	check(!held, "IoVolumeDeviceToDosName avec un verrou");
	n->Buffer = my_ExAllocatePoolWithTag(PagedPool, 6, 'soD ');
	if (!n->Buffer)
		return STATUS_INSUFFICIENT_RESOURCES;
	memcpy(n->Buffer, L"X:", 6);
	n->Length = 4;
	n->MaximumLength = 6;
	return STATUS_SUCCESS;
}
ULONG	reports;
WCHAR	last_report[600];
VOID NTAPI my_FsRtlNotifyFullReportChange(PNOTIFY_SYNC s, PLIST_ENTRY l, PSTRING path, USHORT at, PSTRING stream, PSTRING norm, ULONG f, ULONG action, PVOID ctx)
{
	(void)s; (void)l; (void)stream; (void)norm; (void)ctx;
	check(f && action && at < path->Length && ((PWCH)path->Buffer)[at / 2 - 1] == L'\\', "signalement mal forme");
	reports++;
	memset(last_report, 0, sizeof(last_report));
	memcpy(last_report, path->Buffer, min(path->Length, sizeof(last_report) - 2));
}
BOOLEAN NTAPI my_FsRtlCheckLockForWriteAccess(PFILE_LOCK l, PIRP i) { (void)l; (void)i; return TRUE; }
VOID NTAPI my_KeQuerySystemTimePrecise(PLARGE_INTEGER t) { t->QuadPart = host_time() + disk.later; }

/* --- LUKS --- */
BOOLEAN		no_privilege;
PCALLBACK_FUNCTION	power_changed;
BOOLEAN NTAPI my_SeSinglePrivilegeCheck(LUID p, KPROCESSOR_MODE m) { (void)m; check(p.LowPart == 28 || p.LowPart == 7, "privilege"); return !no_privilege; }
NTSTATUS NTAPI my_ExCreateCallback(PCALLBACK_OBJECT *c, POBJECT_ATTRIBUTES oa, BOOLEAN create, BOOLEAN many)
{
	(void)many;
	check(!create && !memcmp(oa->ObjectName->Buffer, L"\\Callback\\PowerState", 40), "objet de rappel");
	*c = (PVOID)&power_changed;
	return STATUS_SUCCESS;
}
PVOID NTAPI my_ExRegisterCallback(PCALLBACK_OBJECT c, PCALLBACK_FUNCTION f, PVOID x) { (void)c; (void)x; power_changed = f; return &power_changed; }

#define S(n) { #n, (void *)my_##n }
static const struct { const char *name; void *fn; } symbols[] = {
	S(ExAllocatePoolWithTag), S(ExFreePoolWithTag), S(ExFreePool), S(ExInitializeResourceLite),
	S(ExDeleteResourceLite), S(ExAcquireResourceExclusiveLite), S(ExAcquireResourceSharedLite),
	S(ExReleaseResourceLite), S(KeEnterCriticalRegion), S(KeLeaveCriticalRegion), S(KeInitializeEvent),
	S(KeSetEvent), S(KeClearEvent), S(KeDelayExecutionThread), S(KeWaitForSingleObject), S(IoAcquireVpbSpinLock), S(IoReleaseVpbSpinLock),
	S(KeExpandKernelStackAndCallout), S(IoGetStackLimits), S(IoAllocateMdl), S(IoFreeMdl),
	S(MmBuildMdlForNonPagedPool), S(MmProbeAndLockPages), S(MmMapLockedPagesSpecifyCache),
	S(IoBuildPartialMdl), S(IoAllocateIrp), S(IoFreeIrp), S(IoReuseIrp), S(MmUnmapLockedPages), S(IofCallDriver), S(IofCompleteRequest),
	S(IoBuildDeviceIoControlRequest), S(IoCreateDevice), S(IoDeleteDevice), S(IoRegisterFileSystem),
	S(IoRegisterPlugPlayNotification), S(IoAllocateWorkItem), S(IoFreeWorkItem), S(IoQueueWorkItem),
	S(IoGetDeviceObjectPointer), S(IoGetAttachedDeviceReference), S(ObfReferenceObject), S(ObfDereferenceObject), S(IoVerifyVolume),
	S(CcInitializeCacheMap), S(CcSetReadAheadGranularity), S(CcUninitializeCacheMap), S(CcPurgeCacheSection), S(MmFlushImageSection),
	S(CcCopyRead), S(CcMdlRead), S(CcMdlReadComplete), { "FsRtlCopyRead", unused },
	{ "FsRtlMdlReadDev", unused }, { "FsRtlMdlReadCompleteDev", unused }, S(FsRtlAllocateFileLock),
	S(FsRtlFreeFileLock), S(FsRtlCheckLockForReadAccess), S(FsRtlFastCheckLockForRead),
	S(FsRtlFastUnlockAll), S(FsRtlProcessFileLock), S(FsRtlTeardownPerStreamContexts),
	S(FsRtlIsNtstatusExpected), S(FsRtlNotifyInitializeSync), S(FsRtlNotifyUninitializeSync),
	S(FsRtlNotifyFullChangeDirectory), S(FsRtlNotifyCleanup), S(FsRtlNotifyVolumeEvent),
	S(FsRtlDoesNameContainWildCards), S(FsRtlIsNameInExpression), S(IoSetShareAccess),
	S(IoCheckShareAccess), S(IoRemoveShareAccess), S(IoGetCurrentProcess), S(IoGetRequestorProcess), S(SeLocateProcessImageName), S(PsReferencePrimaryToken), S(PsDereferencePrimaryToken), S(SeQueryInformationToken),
	S(ProbeForWrite), S(DbgPrintEx), S(CcSetFileSizes), S(CcFlushCache), S(CcCopyWrite),
	S(CcCanIWrite), S(CcPrepareMdlWrite), S(CcMdlWriteComplete), S(CcMdlWriteAbort), S(MmCanFileBeTruncated),
	S(PsCreateSystemThread), S(ZwClose), S(ZwOpenSymbolicLinkObject), S(ZwQuerySymbolicLinkObject), S(IoDeleteSymbolicLink), S(IoRegisterShutdownNotification), S(RtlQueryRegistryValues), S(RtlWriteRegistryValue),
	S(ExInitializeRundownProtection), S(ExAcquireRundownProtection), S(ExReleaseRundownProtection), S(ExWaitForRundownProtectionRelease),
	S(ExSetResourceOwnerPointer), S(ExReleaseResourceForThreadLite), S(ExConvertExclusiveToSharedLite), S(IoIsOperationSynchronous), S(ExAcquireFastMutex), S(ExReleaseFastMutex), S(IoVolumeDeviceToDosName),
	S(FsRtlNotifyFullReportChange), S(FsRtlCheckLockForWriteAccess),
	S(KeQuerySystemTimePrecise), S(ObReferenceObjectByHandle), S(ProbeForRead),
	S(SeSinglePrivilegeCheck), S(ExCreateCallback), S(ExRegisterCallback),
	S(ObQueryNameString), S(IoAllocateErrorLogEntry), S(IoWriteErrorLogEntry), S(IoRaiseInformationalHardError), S(IoBuildSynchronousFsdRequest), S(IoReportTargetDeviceChangeAsynchronous),
	{ "IoFileObjectType", &file_type },
};

void *mock_symbol(const char *name)
{
	ULONG	i;

	for (i = 0; i < ARRAYSIZE(symbols); i++)
		if (!strcmp(symbols[i].name, name))
			return symbols[i].fn;
	return NULL;
}
