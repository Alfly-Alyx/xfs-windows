/*
 * volume.h: access to a volume that gets formatted.
 *
 * VolFormat uses this for FAT32. Libraries for other filesystems can use it
 * too, but they don't have to.
 */

#ifndef _VOLUME_H_
#define _VOLUME_H_

#include <windows.h>
#include "volfmt.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _VOLUME {
    PCWSTR      Name;               /* NT path */
    HANDLE      Handle;
    PUCHAR      Buffer;             /* page aligned */
    ULONGLONG   Size;               /* in bytes */
    ULONGLONG   PartitionOffset;    /* from the start of the disk, 0 if
                                       there is no partition */
    ULONG       SectorSize;
} VOLUME, *PVOLUME;

/*
 * All functions return a Win32 error code.
 *
 * VolumeAcquire locks the volume and dismounts the old filesystem. It returns
 * ERROR_ACCESS_DENIED if the volume is in use and VOLFMT_FORCE is not set.
 */
DWORD VolumeAcquire(const VOLFMT_REQUEST *Request, PVOLUME Volume);

/* Offset and Length must be multiples of the sector size */
DWORD VolumeWrite(PVOLUME Volume, ULONGLONG Offset, const void *Data,
                  ULONG Length);

/*
 * Returns when everything is on the disk. Remove the signatures of the old
 * filesystem before the first call, the volume can get mounted again here.
 */
DWORD VolumeFlush(PVOLUME Volume);

/* unlocks the volume, Windows then looks for a filesystem on it again */
void VolumeRelease(const VOLFMT_REQUEST *Request, PVOLUME Volume);

/*
 * Changes the type of the partition: to MbrType on a MBR disk, and from a
 * Linux type to a normal Windows partition on a GPT disk. Windows gives no
 * drive letter to a partition with a Linux type. Does nothing for types that
 * are not used for ordinary filesystems.
 */
DWORD VolumeSetType(PCWSTR Name, BYTE MbrType);

#ifdef __cplusplus
}
#endif

#endif /* _VOLUME_H_ */
