// SPDX-License-Identifier: GPL-2.0
/* Ordinary Windows side of the test bench: files, memory, loading of the .sys. */
#include <windows.h>
#include <bcrypt.h>
#include <stdarg.h>
#include <stdio.h>
#include "host.h"

#define STACK	0x11800		/* expanded stack: KERNEL_LARGE_STACK_SIZE - 2 KiB */

static HANDLE	image;
static int	writable;
static FILE	*trace, *lines;

/*
 * Each block ends against a forbidden page: any overflow stops the test. Small blocks go
 * through a heap, with a mark at the end (see ntos.c).
 */
/* GARDE_MEMOIRE=1: each block ends with its page and is never used again: any late access is caught */
static int	guard = -1;

static LONG CALLBACK late_access(EXCEPTION_POINTERS *x)
{
	MEMORY_BASIC_INFORMATION	m;
	void				*at;

	if (x->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
		return EXCEPTION_CONTINUE_SEARCH;
	at = (void *)x->ExceptionRecord->ExceptionInformation[1];
	if (!VirtualQuery(at, &m, sizeof(m)) || m.State != MEM_RESERVE)
		return EXCEPTION_CONTINUE_SEARCH;
	printf("ERREUR GRAVE memoire deja liberee, ou apres la fin d'un bloc : %p, par %p\n", at, x->ExceptionRecord->ExceptionAddress);
	fflush(stdout);
	ExitProcess(3);
}

void *host_alloc(size_t size)
{
	size_t	all = (size + 15) & ~(size_t)15, pages = (all + 4095) & ~(size_t)4095;
	static char	*next, *end;
	char	*base;

	if (guard < 0) {
		guard = getenv("GARDE_MEMOIRE") != NULL;
		if (guard)
			AddVectoredExceptionHandler(1, late_access);
	}
	if (!guard)
		return HeapAlloc(GetProcessHeap(), 0, size);
	if (next + pages + 4096 > end) {
		next = VirtualAlloc(NULL, 64ULL << 30, MEM_RESERVE, PAGE_READWRITE);
		end = next ? next + (64ULL << 30) : NULL;
	}
	base = next;
	if (!base || !VirtualAlloc(base, pages, MEM_COMMIT, PAGE_READWRITE)) {
		printf("ERREUR GRAVE plus de memoire sous surveillance\n");
		fflush(stdout);
		ExitProcess(3);
	}
	next += pages + 4096;
	return base + pages - all;
}

void host_free(void *p)
{
	MEMORY_BASIC_INFORMATION	m;

	if (!guard) {
		HeapFree(GetProcessHeap(), 0, p);
		return;
	}
	VirtualQuery(p, &m, sizeof(m));		/* up to the forbidden page */
	VirtualFree(m.BaseAddress, m.RegionSize, MEM_DECOMMIT);
}

int host_disk_open(const char *path, uint64_t *size)
{
	LARGE_INTEGER	n;

	if (image)
		CloseHandle(image);
	image = CreateFileA(path, GENERIC_READ | (writable ? GENERIC_WRITE : 0), FILE_SHARE_READ,
			    NULL, OPEN_EXISTING, 0, NULL);
	if (image == INVALID_HANDLE_VALUE || !GetFileSizeEx(image, &n))
		return -1;
	*size = n.QuadPart;
	return 0;
}

int host_disk_read(void *buf, uint32_t len, uint64_t off)
{
	OVERLAPPED	at = { .Offset = (DWORD)off, .OffsetHigh = off >> 32 };
	DWORD		n;

	return !ReadFile(image, buf, len, &n, &at) || n != len;
}

void host_trace(char type, uint64_t off, const void *data, uint32_t len)
{
	if (!trace)
		return;
	fputc(type, trace);
	fwrite(&off, 8, 1, trace);
	fwrite(&len, 4, 1, trace);
	fwrite(data, 1, len, trace);
}

int host_disk_write(const void *buf, uint32_t len, uint64_t off)
{
	OVERLAPPED	at = { .Offset = (DWORD)off, .OffsetHigh = off >> 32 };
	DWORD		n;

	host_trace('W', off, buf, len);
	if (!WriteFile(image, buf, len, &n, &at) || n != len) { printf("# HOTE ecriture refusee, erreur %lu\n", GetLastError()); return 1; }
	return 0;
}

void host_disk_writable(const char *path)
{
	writable = 1;
	if (path && !trace) {
		trace = fopen(path, "wb");
		setvbuf(trace, NULL, _IOFBF, 1 << 20);
	}
}

int host_file(const char *path, void *buf, uint32_t len)
{
	FILE	*f = fopen(path, "rb");
	size_t	n = f ? fread(buf, 1, len, f) : 0;

	if (f)
		fclose(f);
	return n != len;
}

char *host_line(const char *path)
{
	static char	line[9000];

	if (!lines)
		lines = fopen(path, "r");
	return lines ? fgets(line, sizeof(line), lines) : NULL;
}

struct scopes {
	DWORD	Count;
	struct { DWORD BeginAddress, EndAddress, HandlerAddress, JumpTarget; } ScopeRecord[];
};

/*
 * The one of wine 9 does not pass the exception code to the __except block; Windows passes
 * it in RAX.
 */
static EXCEPTION_DISPOSITION seh_handler(PEXCEPTION_RECORD rec, PVOID frame, PCONTEXT ctx,
					 PDISPATCHER_CONTEXT d)
{
	struct scopes	*t = d->HandlerData;
	ULONG64		base = d->ImageBase, pc = d->ControlPc - base;
	EXCEPTION_POINTERS ptrs = { rec, ctx };
	DWORD		i;
	LONG		r;

	for (i = d->ScopeIndex; i < t->Count; i++) {
		if (pc < t->ScopeRecord[i].BeginAddress || pc >= t->ScopeRecord[i].EndAddress)
			continue;
		if (rec->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) {
			if ((rec->ExceptionFlags & EXCEPTION_TARGET_UNWIND) &&
			    d->TargetIp == base + t->ScopeRecord[i].JumpTarget)
				break;
			if (!t->ScopeRecord[i].JumpTarget) {
				d->ScopeIndex = i + 1;
				((void (*)(BOOLEAN, PVOID))(base + t->ScopeRecord[i].HandlerAddress))(TRUE, frame);
			}
		} else if (t->ScopeRecord[i].JumpTarget) {
			r = t->ScopeRecord[i].HandlerAddress == 1 ? 1 :
				((LONG (*)(PEXCEPTION_POINTERS, PVOID))(base + t->ScopeRecord[i].HandlerAddress))(&ptrs, frame);
			if (r < 0)
				return ExceptionContinueExecution;
			if (r > 0)
				RtlUnwindEx(frame, (PVOID)(base + t->ScopeRecord[i].JumpTarget), rec,
					    (PVOID)(ULONG64)rec->ExceptionCode, d->ContextRecord,
					    d->HistoryTable);
		}
	}
	return ExceptionContinueSearch;
}

/* wine does not know the flag of the kernel (keys that can be used up to DISPATCH_LEVEL) */
static NTSTATUS WINAPI open_provider(BCRYPT_ALG_HANDLE *h, LPCWSTR id, LPCWSTR provider, ULONG flags)
{
	return flags == BCRYPT_PROV_DISPATCH ? BCryptOpenAlgorithmProvider(h, id, provider, 0) : STATUS_INVALID_PARAMETER;
}

/* "mov rax, cr8": the current IRQL, that a program can't read. Always 0 here. */
static LONG CALLBACK read_irql(EXCEPTION_POINTERS *e)
{
	const BYTE	*code = (const BYTE *)e->ContextRecord->Rip;

	if (e->ExceptionRecord->ExceptionCode != EXCEPTION_PRIV_INSTRUCTION ||
	    code[0] != 0x44 || code[1] != 0x0f || code[2] != 0x20 || (code[3] & 0xf8) != 0xc0)
		return EXCEPTION_CONTINUE_SEARCH;
	(&e->ContextRecord->Rax)[code[3] & 7] = 0;
	e->ContextRecord->Rip += 4;
	return EXCEPTION_CONTINUE_EXECUTION;
}

void *host_load_driver(const char *path)
{
	HANDLE			f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
						OPEN_EXISTING, 0, NULL);
	DWORD			size = GetFileSize(f, NULL), n, i;
	BYTE			*raw = malloc(size), *base;
	IMAGE_NT_HEADERS64	*nt;
	IMAGE_SECTION_HEADER	*s;
	IMAGE_DATA_DIRECTORY	*d;
	IMAGE_IMPORT_DESCRIPTOR	*imp;
	IMAGE_BASE_RELOCATION	*rel;
	ULONG64			delta, *slot;

	if (!ReadFile(f, raw, size, &n, NULL) || n != size)
		return NULL;
	CloseHandle(f);
	nt = (void *)(raw + ((IMAGE_DOS_HEADER *)raw)->e_lfanew);
	base = VirtualAlloc(NULL, nt->OptionalHeader.SizeOfImage, MEM_COMMIT | MEM_RESERVE,
			    PAGE_EXECUTE_READWRITE);
	memcpy(base, raw, nt->OptionalHeader.SizeOfHeaders);
	s = IMAGE_FIRST_SECTION(nt);
	for (i = 0; i < nt->FileHeader.NumberOfSections; i++)
		memcpy(base + s[i].VirtualAddress, raw + s[i].PointerToRawData,
		       min(s[i].SizeOfRawData, s[i].Misc.VirtualSize));
	delta = (ULONG64)base - nt->OptionalHeader.ImageBase;
	d = nt->OptionalHeader.DataDirectory;
	rel = (void *)(base + d[IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress);
	while ((BYTE *)rel < base + d[IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress +
			d[IMAGE_DIRECTORY_ENTRY_BASERELOC].Size) {
		WORD	*e = (WORD *)(rel + 1);

		for (i = 0; i < (rel->SizeOfBlock - sizeof(*rel)) / 2; i++)
			if (e[i] >> 12 == IMAGE_REL_BASED_DIR64)
				*(ULONG64 *)(base + rel->VirtualAddress + (e[i] & 0xfff)) += delta;
		rel = (void *)((BYTE *)rel + rel->SizeOfBlock);
	}
	imp = (void *)(base + d[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
	for (; imp->Name; imp++) {
		slot = (void *)(base + imp->FirstThunk);
		for (; *slot; slot++) {
			const char	*name = (char *)base + *slot + 2;
			void		*fn = mock_symbol(name);

			if (!strcmp(name, "__C_specific_handler"))
				fn = seh_handler;
			if (!fn)
				fn = (void *)GetProcAddress(GetModuleHandleA("ntdll"), name);
			if (!strcmp(name, "BCryptOpenAlgorithmProvider"))
				fn = open_provider;
			if (!fn)
				fn = (void *)GetProcAddress(LoadLibraryA("bcrypt"), name);
			if (!fn) {
				printf("fonction absente du faux noyau : %s\n", name);
				return NULL;
			}
			*slot = (ULONG64)fn;
		}
	}
	RtlAddFunctionTable((void *)(base + d[IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress),
			    d[IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size / 12, (ULONG64)base);
	AddVectoredExceptionHandler(1, read_irql);
	printf("driver charge en %p\n", base);
	return base + nt->OptionalHeader.AddressOfEntryPoint;
}

/* A real stack of the size of the kernel one, to measure how much of it is used. */
static void	*main_fiber, *kernel_fiber, *thread_fiber, *caller;
static void	(*job_fn)(void *);
static void	*job_arg;

static VOID CALLBACK kernel_loop(PVOID unused)
{
	(void)unused;
	for (;;) {
		job_fn(job_arg);
		SwitchToFiber(caller);
	}
}

void host_on_kernel_stack(void (*fn)(void *), void *arg)
{
	if (!main_fiber)
		main_fiber = ConvertThreadToFiber(NULL);
	if (!kernel_fiber) {
		kernel_fiber = CreateFiberEx(0x40000, 0x40000, 0, kernel_loop, NULL);
	}
	if (GetCurrentFiber() == kernel_fiber) {	/* already on it */
		fn(arg);
		return;
	}
	job_fn = fn;
	job_arg = arg;
	caller = GetCurrentFiber();
	SwitchToFiber(kernel_fiber);
}

static void	(*thread_fn)(void *);
static void	*thread_arg;

static VOID CALLBACK thread_start(PVOID unused)
{
	(void)unused;
	thread_fn(thread_arg);
	host_exit(9);
}

void host_thread(void (*fn)(void *), void *arg)
{
	thread_fn = fn;
	thread_arg = arg;
}

void host_thread_run(void)
{
	if (!main_fiber)
		main_fiber = ConvertThreadToFiber(NULL);
	if (!kernel_fiber)
		kernel_fiber = CreateFiberEx(0x40000, 0x40000, 0, kernel_loop, NULL);
	if (!thread_fiber)
		thread_fiber = CreateFiberEx(0x40000, 0x40000, 0, thread_start, NULL);
	SwitchToFiber(thread_fiber);
}

int host_can_run(void)
{
	return thread_fn && (!main_fiber || GetCurrentFiber() == main_fiber);
}

int host_thread_wait(void)
{
	if (!thread_fiber || GetCurrentFiber() != thread_fiber)
		return 0;
	SwitchToFiber(main_fiber);
	return 1;
}

/* The stack is never cleared: its first byte written tells the deepest use. */
size_t host_stack_used(void)
{
	MEMORY_BASIC_INFORMATION	mbi;
	BYTE				*top, *low;

	if (!kernel_fiber)
		return 0;
	top = ((BYTE **)kernel_fiber)[2];	/* StackBase */
	VirtualQuery(top - 1, &mbi, sizeof(mbi));
	for (low = mbi.BaseAddress; VirtualQuery(low - 1, &mbi, sizeof(mbi)) &&
	     mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)); )
		low = mbi.BaseAddress;
	while (low < top && !*(ULONG64 *)low)
		low += 8;
	return top - low;
}

void host_sha1(int step, const void *data, uint32_t len, char *hex)
{
	static BCRYPT_ALG_HANDLE	alg;
	static BCRYPT_HASH_HANDLE	hash;
	UCHAR				digest[20];
	int				i;

	if (step == 0) {
		if (!alg)
			BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, NULL, 0);
		BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0);
	} else if (step == 1) {
		BCryptHashData(hash, (PUCHAR)data, len, 0);
	} else {
		BCryptFinishHash(hash, digest, 20, 0);
		BCryptDestroyHash(hash);
		for (i = 0; i < 20; i++)
			sprintf(hex + 2 * i, "%02x", digest[i]);
	}
}

int host_printf(const char *fmt, ...)
{
	va_list	ap;
	int	n;

	va_start(ap, fmt);
	n = vprintf(fmt, ap);
	if (*fmt == '#' || *fmt == 'E')
		fflush(stdout);
	va_end(ap);
	return n;
}

void host_exit(int code)
{
	fflush(stdout);
	ExitProcess(code);
}

int main(int argc, char **argv)
{
	int	r = test_main(argc, argv);

	fflush(stdout);
	return r;
}

long long host_time(void)
{
	ULARGE_INTEGER	t;
	FILETIME	f;

	GetSystemTimeAsFileTime(&f);
	t.u.LowPart = f.dwLowDateTime;
	t.u.HighPart = f.dwHighDateTime;
	return t.QuadPart;
}
