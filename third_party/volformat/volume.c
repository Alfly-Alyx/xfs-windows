/*
 * volume.c: access to a volume that gets formatted.
 */

#include <windows.h>
#include <winioctl.h>
#include <winternl.h>
#include <string.h>
#include "volume.h"

#ifndef FILE_OPEN
#define FILE_OPEN                       0x00000001
#endif
#ifndef FILE_NO_INTERMEDIATE_BUFFERING
#define FILE_NO_INTERMEDIATE_BUFFERING  0x00000008
#endif
#ifndef FILE_SYNCHRONOUS_IO_NONALERT
#define FILE_SYNCHRONOUS_IO_NONALERT    0x00000020
#endif

#define BUFFER_SIZE     (1024 * 1024)
#define LOCK_RETRIES    10

/* Name is an NT path, CreateFile can't open all of them */
static DWORD OpenVolume(PCWSTR Name, PHANDLE Handle)
{
    UNICODE_STRING      Path;
    OBJECT_ATTRIBUTES   Attributes;
    IO_STATUS_BLOCK     Iosb;
    NTSTATUS            Status;

    if (wcslen(Name) > 0x7FFF / sizeof(WCHAR)) {
        return ERROR_INVALID_PARAMETER;
    }

    Path.Buffer = (PWSTR)Name;
    Path.Length = (USHORT)(wcslen(Name) * sizeof(WCHAR));
    Path.MaximumLength = Path.Length;
    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE,
                               NULL, NULL);

    Status = NtCreateFile(Handle, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
                          &Attributes, &Iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT |
                          FILE_NO_INTERMEDIATE_BUFFERING, NULL, 0);

    return NT_SUCCESS(Status) ? ERROR_SUCCESS : RtlNtStatusToDosError(Status);
}

static DWORD Control(HANDLE Handle, DWORD Code, PVOID In, DWORD InSize,
                     PVOID Out, DWORD OutSize)
{
    DWORD Bytes;

    if (DeviceIoControl(Handle, Code, In, InSize, Out, OutSize, &Bytes, NULL)) {
        return ERROR_SUCCESS;
    }
    return GetLastError();
}

static DWORD LockVolume(HANDLE Handle)
{
    DWORD rc = ERROR_SUCCESS;
    int i;

    /* somebody like an antivirus might have a file open for a moment */
    for (i = 0; i < LOCK_RETRIES; i++) {
        rc = Control(Handle, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0);
        if (rc == ERROR_SUCCESS) {
            break;
        }
        Sleep(200);
    }

    return rc;
}

/* filesystems hide the sectors after their own end, ignore errors */
static void AllowAllSectors(HANDLE Handle)
{
    Control(Handle, FSCTL_ALLOW_EXTENDED_DASD_IO, NULL, 0, NULL, 0);
}

static DWORD LockAndDismount(const VOLFMT_REQUEST *Request, PHANDLE Handle)
{
    DWORD rc;

    rc = OpenVolume(Request->Volume, Handle);
    if (rc) {
        /* somebody has opened it without sharing */
        return rc == ERROR_SHARING_VIOLATION ? ERROR_ACCESS_DENIED : rc;
    }

    rc = LockVolume(*Handle);
    if (rc && (Request->Flags & VOLFMT_FORCE)) {
        /* invalidate the open files, and lock what is mounted after that */
        rc = Control(*Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0);
        CloseHandle(*Handle);
        if (rc == ERROR_SUCCESS) {
            rc = OpenVolume(Request->Volume, Handle);
        }
        if (rc) {
            return rc;
        }
        rc = LockVolume(*Handle);
    }

    /*
     * The old filesystem has to go before anything is written, otherwise it
     * could write its cached metadata on top of the new filesystem.
     */
    if (rc == ERROR_SUCCESS) {
        rc = Control(*Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0);
    }
    if (rc) {
        CloseHandle(*Handle);
    }

    return rc;
}

DWORD VolumeAcquire(const VOLFMT_REQUEST *Request, PVOLUME Volume)
{
    PARTITION_INFORMATION_EX    Partition;
    GET_LENGTH_INFORMATION      Length;
    DISK_GEOMETRY               Geometry;
    DWORD                       rc;

    memset(Volume, 0, sizeof(*Volume));
    Volume->Name = Request->Volume;
    memset(&Length, 0, sizeof(Length));
    memset(&Geometry, 0, sizeof(Geometry));
    Volume->Buffer = (PUCHAR)VirtualAlloc(NULL, BUFFER_SIZE, MEM_COMMIT,
                                          PAGE_READWRITE);
    if (Volume->Buffer == NULL) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    rc = LockAndDismount(Request, &Volume->Handle);
    if (rc) {
        VirtualFree(Volume->Buffer, 0, MEM_RELEASE);
        return rc;
    }

    rc = Control(Volume->Handle, IOCTL_DISK_IS_WRITABLE, NULL, 0, NULL, 0);
    if (rc != ERROR_WRITE_PROTECT) {
        /* spanned volumes only support the old geometry request */
        rc = Control(Volume->Handle, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0,
                     &Geometry, sizeof(Geometry));
    }
    if (rc == ERROR_SUCCESS) {
        rc = Control(Volume->Handle, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0,
                     &Length, sizeof(Length));
    }
    if (rc) {
        VolumeRelease(Request, Volume);
        return rc;
    }

    AllowAllSectors(Volume->Handle);
    Volume->Size = (ULONGLONG)Length.Length.QuadPart;
    Volume->SectorSize = Geometry.BytesPerSector;
    if (Control(Volume->Handle, IOCTL_DISK_GET_PARTITION_INFO_EX, NULL, 0,
                &Partition, sizeof(Partition)) == ERROR_SUCCESS) {
        Volume->PartitionOffset = (ULONGLONG)Partition.StartingOffset.QuadPart;
    }

    return ERROR_SUCCESS;
}

DWORD VolumeWrite(PVOLUME Volume, ULONGLONG Offset, const void *Data,
                  ULONG Length)
{
    const UCHAR *p = (const UCHAR *)Data;
    LARGE_INTEGER Position;
    DWORD Bytes, Size;

    Position.QuadPart = (LONGLONG)Offset;
    if (!SetFilePointerEx(Volume->Handle, Position, NULL, FILE_BEGIN)) {
        return GetLastError();
    }

    while (Length) {
        /* the disk needs an aligned buffer */
        Size = Length < BUFFER_SIZE ? Length : BUFFER_SIZE;
        memcpy(Volume->Buffer, p, Size);
        if (!WriteFile(Volume->Handle, Volume->Buffer, Size, &Bytes, NULL)) {
            return GetLastError();
        }
        if (Bytes != Size) {
            return ERROR_WRITE_FAULT;
        }
        p += Size;
        Length -= Size;
    }

    return ERROR_SUCCESS;
}

DWORD VolumeFlush(PVOLUME Volume)
{
    HANDLE Handle;
    DWORD rc;

    if (FlushFileBuffers(Volume->Handle)) {
        return ERROR_SUCCESS;
    }
    rc = GetLastError();

    /*
     * The drivers for FAT and exFAT don't flush a volume that is dismounted.
     * Their signature is gone by now, so Windows doesn't use them any more
     * for a new handle.
     */
    if (rc == ERROR_NOT_READY) {
        Control(Volume->Handle, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0);
        CloseHandle(Volume->Handle);
        Volume->Handle = INVALID_HANDLE_VALUE;
        rc = OpenVolume(Volume->Name, &Handle);
        if (rc) {
            return rc;
        }
        Volume->Handle = Handle;
        if (LockVolume(Handle)) {
            /* not ERROR_ACCESS_DENIED, something has been written */
            return ERROR_BUSY;
        }
        AllowAllSectors(Handle);
        if (FlushFileBuffers(Handle)) {
            return ERROR_SUCCESS;
        }
        rc = GetLastError();
    }

    /* not all devices have a cache to flush */
    if (rc == ERROR_INVALID_FUNCTION || rc == ERROR_NOT_SUPPORTED) {
        return ERROR_SUCCESS;
    }
    return rc;
}

void VolumeRelease(const VOLFMT_REQUEST *Request, PVOLUME Volume)
{
    HANDLE Handle;

    if (Volume->Handle != INVALID_HANDLE_VALUE) {
        Control(Volume->Handle, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0);
        CloseHandle(Volume->Handle);
    }
    VirtualFree(Volume->Buffer, 0, MEM_RELEASE);

    /*
     * Something could have tried to mount the volume while it was formatted,
     * and the system then remembers it as unrecognized. Dismount it once more
     * to have the new filesystem recognized with the next access.
     */
    if (OpenVolume(Request->Volume, &Handle) == ERROR_SUCCESS) {
        if (LockVolume(Handle) == ERROR_SUCCESS) {
            Control(Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0);
        }
        CloseHandle(Handle);
    }
}

DWORD VolumeSetType(PCWSTR Name, BYTE MbrType)
{
    static const GUID BasicData =
        {0xEBD0A0A2, 0xB9E5, 0x4433,
            {0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7}};
    static const GUID LinuxData =
        {0x0FC63DAF, 0x8483, 0x4772,
            {0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4}};
    /* FAT12, FAT16, NTFS, FAT32 and Linux */
    static const BYTE Ordinary[] = {0x01, 0x04, 0x06, 0x07, 0x0B, 0x0C, 0x0E,
                                    0x83};
    PARTITION_INFORMATION_EX    Old;
    SET_PARTITION_INFORMATION_EX New;
    HANDLE                      Handle;
    BOOL                        Change = FALSE;
    DWORD                       rc;

    rc = OpenVolume(Name, &Handle);
    if (rc) {
        return rc;
    }

    rc = Control(Handle, IOCTL_DISK_GET_PARTITION_INFO_EX, NULL, 0,
                 &Old, sizeof(Old));
    if (rc == ERROR_SUCCESS) {
        memset(&New, 0, sizeof(New));
        New.PartitionStyle = Old.PartitionStyle;
        if (Old.PartitionStyle == PARTITION_STYLE_GPT) {
            New.Gpt = Old.Gpt;
            New.Gpt.PartitionType = BasicData;
            Change = memcmp(&Old.Gpt.PartitionType, &LinuxData,
                            sizeof(GUID)) == 0;
        } else if (Old.PartitionStyle == PARTITION_STYLE_MBR) {
            New.Mbr.PartitionType = MbrType;
            Change = Old.Mbr.PartitionType != MbrType &&
                     memchr(Ordinary, Old.Mbr.PartitionType,
                            sizeof(Ordinary)) != NULL;
        }
    }
    if (Change) {
        rc = Control(Handle, IOCTL_DISK_SET_PARTITION_INFO_EX,
                     &New, sizeof(New), NULL, 0);
    }
    CloseHandle(Handle);

    return rc;
}
