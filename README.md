[Français](README.fr.md)

# XFS for Windows

A driver that lets Windows 10 and 11 (x64) read and write XFS disks, with the tools that
go with it. It was called openXFS before version 0.2.

**This is a test version.** The driver has a test signature: Windows only loads it in
test mode. Try it in a virtual machine first, with disks whose content you can lose.

| | |
|---|---|
| `xfsfsd.sys` | the driver: mounts, reads and writes XFS volumes |
| `xfsfmt.dll` | adds XFS to [VolFormat](https://github.com/Alfly-Alyx/VolFormat-windows), the formatting tool |
| `xfsdefrag.exe` | TRIM and defragmentation |
| `uxfs.dll`, `xfs_check.exe` | check and repair, for `chkdsk` and the repair window |
| `xfsunlock.exe` | asks for the password of a LUKS volume, for the driver ([LUKS](#luks)) |
| `xfsalert.exe` | at logon, has Windows offer the repair of damaged XFS disks |
| `xfsbitlocker.exe`, `xfsmenu.dll` | turn on BitLocker for an XFS volume; show our entries of the context menu only where they are of use |
| `mkfs.xfs.exe`, `xfs_repair.exe`, `xfs_replay.exe` | the Linux tools, for image files only; not installed |

The driver uses the XFS code of Linux 6.6 and xfsprogs 6.6.0. It does not use WinFsp.

## The driver

- XFS volumes are mounted by themselves and get a drive letter, on internal and external
  disks, also when Linux made the partition. An internal disk keeps its letter after a restart, as
  with NTFS.
- Changes go through the XFS journal, in the format of Linux. When a disk is unplugged
  without being ejected, the next mount, on Windows or on Linux, replays the journal: the
  filesystem stays consistent. As with NTFS, what a program had not saved yet is lost.
- When a disk refuses a write, Windows says which file is concerned. The volume then stays readable, but
  no more changes are saved until the disk is connected again, or Windows restarts: a disk that refuses
  a write may also have lost others. A defect at one place of the disk only concerns the file there.
- The removal policy of the Device Manager is followed. With "Quick removal", the default for
  USB disks, a large write goes to the disk at once and a small one within about a second, as
  with FAT, and everything is written when the file is closed. With "Better performance",
  XFS writes later, as NTFS and FAT do: this is faster, but the disk must be ejected. Unplugged
  without that, the filesystem stays consistent, but the last files can be lost.
- Symbolic links, junctions, hard links and shortcuts work. A junction or a link to
  another drive is stored as a symbolic link, with an extended attribute
  (`user.xfsfsd.reparse`) that keeps its exact form for Windows.
- Deleted files are reported to SSDs with TRIM, unless Windows is set not to do it
  (`fsutil behavior set DisableDeleteNotify 1`).

### Limits

- Mounted read-only, or refused: quotas, realtime section, external journal, and features
  newer than Linux 6.6. The old v4 format is read-only.
- Files and folders protected on Linux by `chattr +i` or `+a` can't be changed on Windows.
- Access rights are not translated: every user of Windows can access the whole volume. New
  files get the owner and the rights of their directory.
- No extended attributes, named streams, compression, encryption or `fsutil hardlink list`.
- `xfsdefrag` does not move files that share blocks (`cp --reflink`).
- On a full volume, a write is refused at once. Only a program that maps a file in memory (some
  databases) can't be told: if it writes into a hole of this file, or into blocks shared with
  another file, Windows reports the lost write later. The other file is not changed.
- When Windows has no memory left, an operation is refused before it changes anything, and can be done
  again. To finish what has begun, the driver always keeps 4 MiB of memory.
- `mountvol /R` does not forget the letter of an unplugged disk whose partition was made by Linux, until
  Windows restarts.
- If you take its letter away from a volume whose partition was made by Linux, Windows can give it a letter
  again when the disk is plugged in the next time.

## Installation

There is no installer: the files are copied by hand, from the folder `XFS for Windows` (made by
`make files`, see [Building](#building)).

1. If openXFS or an older XFS for Windows is there, remove it first, then restart Windows: in the
   installed apps of Windows if it is listed there, otherwise as described [below](#uninstallation).
2. Put Windows in test mode, because the driver has a test signature. Secure Boot must be off. In a
   command prompt (`cmd`) opened as administrator, then restart:

       bcdedit /set testsigning on

3. In a command prompt opened as administrator, go to the folder with `cd /d`, then type:

    xcopy /i . "C:\Program Files\XFS for Windows"
    copy xfsfsd.sys C:\Windows\System32\drivers
    copy uxfs.dll C:\Windows\System32
    reg import xfs-windows.reg
    schtasks /create /tn "XFS for Windows\Optimisation" /xml optimisation.xml
    schtasks /create /tn "XFS for Windows\Alert" /xml alert.xml
    sc create xfsfsd type= filesys start= system group= "File System" binPath= System32\drivers\xfsfsd.sys DisplayName= "XFS for Windows"
    "C:\Program Files\XFS for Windows\xfsunlock.exe" /menu
    sc start xfsfsd

4. To format in XFS and to use `chkdsk` on XFS disks, install
   [VolFormat](https://github.com/Alfly-Alyx/VolFormat-windows/releases) 1.1 or later, then add XFS to it:

    reg import "C:\Program Files\XFS for Windows\volformat.reg"

What each step does: the files of the tools, the driver, the tool of the repair window, the settings
(events and entries of the context menu), the two scheduled tasks, the driver as a service, the entry of
"This PC", and the start of the driver, without a restart.

- If `copy` says that `uxfs.dll` is already in `System32`, another program put it there: answer no. The
  repair window of Windows then uses that one.
- If `sc start` fails with the error 577, Windows is not in test mode. If `sc create` fails with the
  error 1072, an older version is not completely removed: restart Windows.
- If Windows is not on `C:`, change this letter in the commands and in the `.reg` files.
- To install a newer version, uninstall the old one, restart, then install the new one.

### Uninstallation

In a command prompt opened as administrator:

    reg import "C:\Program Files\XFS for Windows\remove.reg"
    schtasks /delete /f /tn "XFS for Windows\Optimisation"
    schtasks /delete /f /tn "XFS for Windows\Alert"
    sc delete xfsfsd

Windows can't unload the driver of a filesystem while it is running: restart it, then type this, without the
second line if the `uxfs.dll` in `System32` came from another program:

    del C:\Windows\System32\drivers\xfsfsd.sys
    del C:\Windows\System32\uxfs.dll
    rmdir /s /q "C:\Program Files\XFS for Windows"

VolFormat stays; it is removed in the installed apps of Windows. `bcdedit /set testsigning off`, then a restart, ends
the test mode.

## Formatting

In VolFormat, choose XFS.

- Volumes of at least 300 MiB, labels of at most 12 bytes.
- Block sizes offered: 1024, 2048 and 4096 bytes (4096 by default). Linux only mounts
  larger blocks since version 6.12.
- The superblock is written last: an interrupted format leaves an unformatted volume,
  never an incomplete XFS volume.

## Changing the size of a volume

XFS volumes are made larger and smaller with the tools of Windows, while they are in use: Disk Management
(Extend Volume, Shrink Volume) and `diskpart` (`extend`, `shrink`). To make a volume smaller, the driver first moves
the files that are in the part to be removed, then changes the size with one write. After a power cut, the volume has
the old size or the new one, and the operation can be done again.

Limits:

- A volume can only be extended into the free space that follows it on the disk.
- The smallest size keeps the files, the journal, and at least two of the groups that XFS divides a volume into. Windows
  proposes it. If files are added meanwhile and there is no more room, the request is refused and the size does not
  change.
- Making a volume smaller changes the inode number of the files that have to move. A program that recognizes files by this
  number, for example some backup programs, can take them for new ones.
- BitLocker: the size changes while the volume is unlocked, and the protection stays on. When a volume grows, XFS first
  waits until BitLocker has declared the added room encrypted, usually one second. If that has not happened after two
  minutes, XFS keeps its size inside the larger partition and nothing is lost. During this wait, making the volume
  smaller is refused ("The requested resource is in use"): try again afterwards. After a power cut, unlock the volume: if it still has its old size, `extend filesystem` in `diskpart` finishes the operation.
- PowerShell: `Resize-Partition` answers "Not Supported" and changes nothing. Use Disk Management or `diskpart`.
- LUKS volumes are read-only, so their size does not change.
- After a power cut during the operation, let Windows mount the disk again before you check it on Linux: the driver then
  updates the spare copies of the superblock. Linux mounts the disk without them, but `xfs_repair` reports them.
- The disk services of Windows only change the size of filesystems that they know. The driver tells these services, and
  VeraCrypt Expander, that the volume is NTFS: Disk Management shows this name. Other programs see XFS, except those that [optimize the disks](#optimization-trim-and-defragmentation).

## Optimization (TRIM and defragmentation)

    xfsdefrag.exe X:        what suits the disk: TRIM (SSD) or defragmentation (hard disk)
    xfsdefrag.exe /C /O /S  every fixed XFS volume, as the scheduled task does

The `XFS for Windows\Optimisation` task has the settings of the task Windows
uses for NTFS: every week, when the PC is idle and plugged in. It repeats the TRIM of an SSD
at most once a month. Exit codes: 0 success, 1 not an XFS volume, 2 bad arguments, 3 access denied
(administrator rights are needed), 4 failure or impossible request (`/L`
on a disk without TRIM, for example), 5 interrupted, 6 the disk is already being
optimized (0 with `/S`: the task will come back). The mutex
`Global\VolFormatOptimize-Disk<disk number>` is held during an optimization, or
`Global\VolFormatOptimize-NoDisk` when Windows gives no disk for an encrypted volume. With `/C`,
the last non-zero code is returned.

The **Optimize Drives** window of Windows, its weekly task and its `defrag` command also work on an XFS
volume. Nothing of Windows is replaced: to these programs only, the driver says that the volume is
FAT32 on a hard disk, which Windows then defragments, and NTFS on an SSD, whose free space the driver sends to the disk (TRIM)
when Windows asks. Two limits: on an SSD, the report of `defrag` says "0 bytes trimmed", because Windows only
counts what it does itself; and a volume that is read-only or damaged is
not optimized.

`volformat.reg` also declares `xfsdefrag.exe` to VolFormat (`Optimize...` values of the `Checkers\XFS`
key). The version of VolFormat that comes after 1.1 is to install a `defrag` command: with it, `defrag X:`
runs `xfsdefrag.exe`. VolFormat 1.1 does not have it.

## Check and repair

`uxfs.dll` exports `ChkdskEx`, which runs `xfs_repair` on the volume in a separate process.
It first checks that the volume is XFS, and never writes to another one. The chkdsk of Windows
sees an XFS disk as RAW and loads `uraw.dll`; the one of VolFormat 1.1 finds this DLL with the
`Checkers\XFS` key of `volformat.reg`, so `chkdsk X:` and `chkdsk X: /f` work. XFS for Windows does not install,
change or remove `uraw.dll`.

When the driver finds damage, at the mount or while reading, it reports it to Windows
(`FSCTL_IS_VOLUME_DIRTY`, the `FSRTL_VOLUME_NEEDS_CHKDSK` event, and event 55 of the System
log), so that Windows can offer a repair. Windows only looks at a disk when it arrives: for damage found
while the disk is in use, the driver tells it that the medium left and came back. The disk stays there, but
a folder of it that is open in Explorer is closed. At logon, the task `XFS for Windows\Alert` does the same
for the damaged disks that are already there. Nothing is repaired without your consent. A disk that
was only unplugged is not damaged: its journal is replayed. A disk where only an old XFS header
is left, under a RAID or LVM for example, is neither mounted nor repaired.

The copy of `uxfs.dll` in `System32` is for the repair window of Windows, which looks there for
the tool of a filesystem. This window only shows whether the repair succeeded: the messages are
in the Application log of Windows (source `XFS for Windows`). If the driver can't replay the
journal of the disk, a repair that you ask for erases it, with a message there: the last changes
made before the disk was unplugged can be lost.

## Encrypted volumes

XFS works inside a volume that another program unlocked: VeraCrypt or BitLocker. Mount, writes,
repair and defragmentation are the same as on an ordinary disk. While the volume is locked,
nothing is mounted, checked or written there.

- **VeraCrypt**: create the volume without a filesystem, unlock it, then format it with VolFormat.
  TRIM only works on an encrypted partition or disk, if it is allowed in the options of VeraCrypt.
  Without a disk type given by VeraCrypt, `xfsdefrag X: /D` defragments, and the task does nothing.
  Dismount the volume in VeraCrypt before you change a memory card: VeraCrypt tells no filesystem,
  not even NTFS, that the card was replaced.
- **BitLocker**, on a volume that is already XFS: right-click the drive, then "Turn on BitLocker
  (XFS)" ([how it works](#turning-on-bitlocker)). The files stay in place.
- **BitLocker**, on a new volume: encrypt it with NTFS first, unlock it, then format it as XFS with
  VolFormat. BitLocker keeps its keys in three places inside the volume, where nothing can be
  written: they are reserved in the file `.bitlocker-reserved`, which can't be changed or deleted.
  A volume formatted there by a tool that does not do this, such as `mkfs.xfs` on Linux, is
  read-only: XFS could lose files in these places. Copy its files, then format it again.
  BitLocker can also move them into its own files, `FVE2.*` in `System Volume Information`: only
  Windows can change those. Windows can turn BitLocker off: the files stay, and the volume becomes
  an ordinary XFS volume.

### Turning on BitLocker

Windows only offers BitLocker on its own filesystems, and recognizes them by the first sector of the
disk. `xfsbitlocker.exe` asks the driver to replace this sector with one that looks like NTFS, opens the
BitLocker window of Windows, and has the XFS header put back as soon as BitLocker has started, or when
you close the window. Windows Home has no such window: the entry is not shown there.

The XFS header is never lost: a copy of it is inside the replaced sector, and both are written in one piece.
If the disk is unplugged or the PC stops at this moment, the driver puts the header back the next time that
the disk is mounted by XFS for Windows. **Until then, Linux and a PC without XFS for Windows do not
recognize this disk: do not format it, connect it again to a PC that has XFS for Windows.**

With a command instead of the window: `xfsbitlocker.exe X: manage-bde -on X: -pw`.

**Known problem.** After a power cut *while BitLocker is encrypting*, turning BitLocker on again can fail,
and the volume then can't be opened until Windows restarts. After it, the volume was read again and no file was
damaged. Seen 2 times out of 8 in one test on a virtual machine with Windows Server 2022, and not in the 15
tries that followed: the cause is not known. The hang of Windows at the start after such a cut, in the first
versions, is fixed.

So keep a backup, plug in a laptop, and do not cut the power until the encryption is over. Unplugging the
disk at that moment did not cause this in our tests.

### LUKS

XFS for Windows unlocks LUKS volumes by itself and reads the XFS inside. **They are read-only**:
nothing is ever written to a LUKS volume.

A program can't be avoided: a driver has no window to ask for a password. `xfsunlock.exe` is a
piece of the driver, copied and removed with it. It has no window of its own and no entry in the
Start menu: it only shows the password window of Windows and short messages. It does three things:
it turns the password into the key of the volume, checks that there is XFS inside, and gives the
key to the driver. It asks for administrator rights.

- **Unlock**: right-click the drive in the Explorer, then "Unlock with XFS". Windows gives no letter
  to a partition made by Linux: right-click "This PC", then "LUKS volumes (XFS)", which shows all of them,
  with or without a letter. The letter given then lasts until the disk is unplugged or locked.
  On Windows 11, these entries are under "Show more options".
- **Lock**: "Lock with XFS", at the same places. Unplugging the disk or restarting also locks it.
- A locked LUKS volume is never mounted or changed. If it does not contain XFS, the program says
  what it saw, when it knows it, erases the key and leaves the volume as it was.
- `chkdsk X:` checks an unlocked volume. `chkdsk X: /f`, defragmentation and TRIM are refused.
- Supported: LUKS1 and LUKS2, on a partition, with AES-XTS or AES-CBC (`plain`, `plain64`, `essiv:sha256`),
  and passwords of at most 255 characters (PBKDF2, Argon2i or Argon2id). Refused, with a message:
  Serpent, Twofish and other ciphers, a detached header, dm-integrity, a reencryption that
  is not finished. Key files and tokens are not supported.
- **LVM inside LUKS**, as the installers of Linux do: XFS is found in the logical volumes. If several
  have XFS, the program asks which one to open; only one is open at a time. Supported: ordinary (linear)
  volumes, in up to 128 pieces, on one disk. Refused, with their names and the reason: thin volumes,
  mirrors and RAID, stripes, caches, volumes on several disks, and a volume whose snapshot is being merged.
  LVM without LUKS is not supported.

The password and the key are never written to a file or a log. The key only stays in memory that
Windows does not write to its paging file, and is erased when the volume is locked, when the disk
is removed and when Windows stops. Two limits:

- **Sleep and hibernation**: hibernation writes the memory of the PC to the disk. Before each sleep,
  hibernation or shutdown, the driver locks all LUKS volumes and erases their keys; Windows does
  not tell it whether the PC will sleep or hibernate, so both do it. They must be unlocked again
  after, and a program that was reading a file from them gets an error. In our tests, the key was no longer
  in memory when Windows wrote its hibernation file; waking up from it could not be tested yet.
- What programs read from the volume is in the memory of Windows, like any file: a part of it can end up in
  the paging file, the hibernation file or a crash dump. A complete crash dump, or a kernel dump, also
  contains the key if a volume was unlocked. To avoid it, encrypt the disk of Windows, or choose the small memory dump.

## Links

Symbolic links, junctions, hard links and shortcuts work as on NTFS. `mklink /J` and
`mklink /H` only accept a volume called NTFS: the driver gives this name to `cmd.exe`, and
XFS to all other programs. `fsutil hardlink list` does not work.

## Tools for image files

    fsutil file createnew test.img 1073741824
    mkfs.xfs.exe test.img
    xfs_repair.exe -n test.img

    xfs_replay.exe -n copy.img      (tells whether the journal must be replayed)
    xfs_replay.exe copy.img

`essai-windows.cmd` creates and checks an image in `%TEMP%`, then replays the journal of
`journal-a-rejouer.img`, an image cut off in the middle of writes on Linux.

- Only **image files** are accepted. Any Windows disk, volume or device is refused
  (`win/src/win_image.c`).
- `xfs_repair` refuses an image whose journal is not empty: run `xfs_replay` first.
  The `-L` option of `xfs_repair` **erases** the journal, and with it the last
  operations it holds.
- `xfs_replay` works directly on the image: **make a copy first**. If it is
  interrupted during its last phase (unfinished operations, deleted files), the image
  can be left inconsistent. A driver will journal this phase, as Linux does.
- `xfs_replay` refuses, before writing anything: the v4 format, quotas, the realtime
  section, an external journal and logged extended attributes.
- `mkfs.xfs -p` only accepts numeric user and group identifiers.

## Building

    make            # Linux: gcc-mingw-w64-x86-64-posix
    make driver     # clang, lld and llvm
    make files      # folder to copy to Windows: osslsigncode and openssl
    make CROSS=     # Windows, MSYS2 MINGW64 (planned, not tried)

## Tests

`tests/run.sh`, as root on Linux with xfsprogs, wine and the xfs module. The images are
compared with those of the Linux mkfs, read by `xfs_repair` and mounted by the Linux
kernel.

`tests/journal.sh` causes sudden stops on Linux during a random workload
(`tests/journal_workload.py`), then compares the replay of `xfs_replay` with that of the
kernel: names, contents, attributes, dates, space used, free space and the verdict of
`xfs_repair`. Each case is repeated with the last journal write damaged. `SEED=n` changes
the workload.

`tests/volformat.sh` calls `xfsfmt.dll` as VolFormat does, on volumes simulated by image
files: formatting, previous contents, refusals, cancellations and failures.

`tests/fsd.sh` and `tests/fsd_write.sh` load the driver in an ordinary program that plays
the part of the Windows kernel, and compare what it reads and writes with Linux, including
after simulated power cuts. `tests/vm/run.sh` installs it with the commands of this file and tests it in a virtual machine
with Windows Server 2022, under Driver Verifier.

`tests/luks.sh` opens LUKS headers made by cryptsetup, and `tests/lvm.sh` finds the logical volumes of
disks made by the LVM tools.

These tests do not replace a trial on Windows 10 or 11.

## Contents

- `third_party/xfsprogs`: xfsprogs 6.6.0. The first commit holds the original version, so
  `git log -p` shows every change.
- `third_party/inih`: inih 55 (3-clause BSD).
- `third_party/linux`: replay code of Linux 6.6; likewise, the "Import" commits hold the
  original files.
- `core/`: access to an XFS volume, used by the driver; `driver/`: the Windows part.
- `replay/`: `xfs_replay` and the layer between this code and libxfs.
- `third_party/volformat`: VolFormat interfaces (MIT), unmodified.
- `luks/`: LUKS headers, keys and decryption, LVM metadata; `win/luks`: `xfsunlock.exe`.
- `win/alert`: `xfsalert.exe`; `win/bitlocker`: `xfsbitlocker.exe`; `win/menu`: `xfsmenu.dll`.
- `win/volformat`: `xfsfmt.dll`; `win/registry` and `win/tasks`: registry entries and scheduled tasks.
- `win/`: Windows adaptation layer.

## Contributing

This project is open source. You may reuse it, change it and share it. If possible, propose
your changes here, with an issue or a pull request, so that everyone benefits from them.

## License and authors

XFS for Windows has no single author.

- **The XFS code** comes from Linux (kernel and xfsprogs). Silicon Graphics, Inc. created XFS;
  Red Hat, Inc., Oracle, Christoph Hellwig, Dave Chinner, Christoph Lameter, Barry Naujok,
  Momchil Velikov, Jie Liu, Deepa Dinamani, NetApp, Inc., Intel Corporation, Google LLC and
  others then worked on it. They keep their copyright; the notice in each source file is
  authoritative.
- **`inih`**, a small library, is by Ben Hoyt (3-clause BSD).
- **The code written for this project**, mostly the Windows part:
  Copyright (c) 2026 XFS for Windows contributors.

The whole is under GPL-2.0 (see `LICENSE`).
