// SPDX-License-Identifier: GPL-2.0
/*
 * xfsmenu.dll: tells Explorer on which drives our entries of the context menu are shown. The
 * entries themselves are in the registry, their texts in xfsmenu.rc; each one names here a class whose
 * only answer is "shown" or "hidden". The driver knows the answer. Nothing is written.
 */
#define COBJMACROS
#include <windows.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <winioctl.h>
#include "../../driver/xfsfsd_ioctl.h"

/* {4D1C3A60-7B0E-4E0B-9C55-0E1B7A5F58F1} and the two that follow; see win/registry/xfs-windows.reg */
static const GUID classes[] = {
	{ 0x4d1c3a60, 0x7b0e, 0x4e0b, { 0x9c, 0x55, 0x0e, 0x1b, 0x7a, 0x5f, 0x58, 0xf1 } },
	{ 0x4d1c3a60, 0x7b0e, 0x4e0b, { 0x9c, 0x55, 0x0e, 0x1b, 0x7a, 0x5f, 0x58, 0xf2 } },
	{ 0x4d1c3a60, 0x7b0e, 0x4e0b, { 0x9c, 0x55, 0x0e, 0x1b, 0x7a, 0x5f, 0x58, 0xf3 } },
};
/* "Unlock", "Lock", "Turn on BitLocker" */
static const ULONG wanted[] = { XFSWIN_LUKS_LOCKED, XFSWIN_LUKS_UNLOCKED, XFSWIN_CAN_ENCRYPT };

static LONG	used;

static ULONG
look(const WCHAR *root)
{
	WCHAR		name[] = L"\\\\.\\X:";
	ULONGLONG	in;
	ULONG		kind = XFSWIN_OTHER;
	DWORD		done;
	HANDLE		volume, driver;

	if (!root || !root[0] || root[1] != L':' || (root[2] && (root[2] != L'\\' || root[3])))
		return kind;
	name[4] = root[0];
	/* the attributes only: any user can, and no disk is started nor mounted for it */
	volume = CreateFileW(name, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
			     OPEN_EXISTING, 0, NULL);
	if (volume == INVALID_HANDLE_VALUE)
		return kind;
	driver = CreateFileW(L"\\\\?\\GLOBALROOT\\Xfs", FILE_READ_ATTRIBUTES,
			     FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (driver != INVALID_HANDLE_VALUE) {
		in = (ULONG_PTR)volume;
		if (!DeviceIoControl(driver, FSCTL_XFSWIN_LOOK, &in, sizeof(in), &kind, sizeof(kind), &done, NULL) ||
		    done != sizeof(kind))
			kind = XFSWIN_OTHER;
		CloseHandle(driver);
	}
	CloseHandle(volume);
	return kind;
}

/* Windows Home has no window to turn BitLocker on. */
static BOOL
has_wizard(void)
{
	WCHAR	path[MAX_PATH];
	UINT	len = GetSystemDirectoryW(path, MAX_PATH - 40);

	if (!len || len >= MAX_PATH - 40)
		return FALSE;
	lstrcatW(path, L"\\BitLockerWizardElev.exe");
	return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

struct state {
	IExplorerCommandState	com;
	LONG			refs;
	int			which;
};

static HRESULT STDMETHODCALLTYPE
state_query(IExplorerCommandState *me, REFIID id, void **out)
{
	if (!out)
		return E_POINTER;
	*out = NULL;
	if (!IsEqualIID(id, &IID_IUnknown) && !IsEqualIID(id, &IID_IExplorerCommandState))
		return E_NOINTERFACE;
	*out = me;
	IExplorerCommandState_AddRef(me);
	return S_OK;
}

static ULONG STDMETHODCALLTYPE
state_ref(IExplorerCommandState *me)
{
	return InterlockedIncrement(&((struct state *)me)->refs);
}

static ULONG STDMETHODCALLTYPE
state_release(IExplorerCommandState *me)
{
	ULONG	left = InterlockedDecrement(&((struct state *)me)->refs);

	if (!left) {
		HeapFree(GetProcessHeap(), 0, me);
		InterlockedDecrement(&used);
	}
	return left;
}

static HRESULT STDMETHODCALLTYPE
state_get(IExplorerCommandState *me, IShellItemArray *items, BOOL slow, EXPCMDSTATE *answer)
{
	int		which = ((struct state *)me)->which;
	IShellItem	*item;
	WCHAR		*path = NULL;
	DWORD		count = 0;

	if (!answer)
		return E_POINTER;
	*answer = ECS_HIDDEN;
	if (!items || FAILED(IShellItemArray_GetCount(items, &count)) || count != 1)
		return S_OK;
	if (!slow)
		return E_PENDING;		/* asked again in another thread */
	if (FAILED(IShellItemArray_GetItemAt(items, 0, &item)))
		return S_OK;
	if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path))) {
		if ((wanted[which] != XFSWIN_CAN_ENCRYPT || has_wizard()) && look(path) == wanted[which])
			*answer = ECS_ENABLED;
		CoTaskMemFree(path);
	}
	IShellItem_Release(item);
	return S_OK;
}

static IExplorerCommandStateVtbl state_calls = { state_query, state_ref, state_release, state_get };

/* one factory for each class; they are never freed */
struct factory {
	IClassFactory	com;
	int		which;
};

static HRESULT STDMETHODCALLTYPE
factory_query(IClassFactory *me, REFIID id, void **out)
{
	if (!out)
		return E_POINTER;
	*out = NULL;
	if (!IsEqualIID(id, &IID_IUnknown) && !IsEqualIID(id, &IID_IClassFactory))
		return E_NOINTERFACE;
	*out = me;
	InterlockedIncrement(&used);
	return S_OK;
}

static ULONG STDMETHODCALLTYPE
factory_ref(IClassFactory *me)
{
	(void)me;
	return InterlockedIncrement(&used);
}

static ULONG STDMETHODCALLTYPE
factory_release(IClassFactory *me)
{
	(void)me;
	return InterlockedDecrement(&used);
}

static HRESULT STDMETHODCALLTYPE
factory_create(IClassFactory *me, IUnknown *outer, REFIID id, void **out)
{
	struct state	*s;
	HRESULT		hr;

	if (!out)
		return E_POINTER;
	*out = NULL;
	if (outer)
		return CLASS_E_NOAGGREGATION;
	s = HeapAlloc(GetProcessHeap(), 0, sizeof(*s));
	if (!s)
		return E_OUTOFMEMORY;
	s->com.lpVtbl = &state_calls;
	s->refs = 1;
	s->which = ((struct factory *)me)->which;
	InterlockedIncrement(&used);
	hr = state_query(&s->com, id, out);
	state_release(&s->com);
	return hr;
}

static HRESULT STDMETHODCALLTYPE
factory_lock(IClassFactory *me, BOOL lock)
{
	(void)me;
	if (lock)
		InterlockedIncrement(&used);
	else
		InterlockedDecrement(&used);
	return S_OK;
}

static IClassFactoryVtbl factory_calls = {
	factory_query, factory_ref, factory_release, factory_create, factory_lock,
};
static struct factory factories[] = {
	{ { &factory_calls }, 0 }, { { &factory_calls }, 1 }, { { &factory_calls }, 2 },
};

STDAPI
DllGetClassObject(REFCLSID class, REFIID id, void **out)
{
	int	i;

	if (!out)
		return E_POINTER;
	*out = NULL;
	for (i = 0; i < 3; i++)
		if (IsEqualCLSID(class, &classes[i]))
			return factory_query(&factories[i].com, id, out);
	return CLASS_E_CLASSNOTAVAILABLE;
}

STDAPI
DllCanUnloadNow(void)
{
	return used ? S_FALSE : S_OK;
}
