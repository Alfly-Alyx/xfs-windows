[Français](README.fr.md)

# openXFS: XFS for Windows

`mkfs.xfs.exe` (formatting) and `xfs_repair.exe` (check and repair) are built for
Windows x64 from xfsprogs 6.6.0. `xfs_replay.exe` replays the journal of a volume that
was cut off without being unmounted, with the code of the Linux 6.6 kernel. Everything
runs in user space: no driver is installed. The kernel driver is being developed on the
`driver` branch. It has never been loaded in a real Windows: do not install it.

## Limits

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
- `xfsfmt.dll` is the only part that writes to a real volume: the one VolFormat gives
  it, after confirmation. It opens nothing else.

## Formatting disks with VolFormat

[VolFormat](https://github.com/Alfly-Alyx/VolFormat) is the formatting tool.
`openXFS-setup.exe` adds XFS to it (`xfsfmt.dll` and a registry key). If VolFormat is
missing, `get_volformat.exe` downloads version 1.0 from GitHub, checks its SHA-256 hash
and installs it silently. The XFS entry is only added once VolFormat is present: if it
can't be installed (no connection, for instance), openXFS is still installed, without
the XFS entry; run the installer again later. `/S` installs openXFS silently.

- Volumes of at least 300 MiB, labels of at most 12 bytes.
- Block sizes offered: 1024, 2048 and 4096 bytes (4096 by default). Linux only mounts
  larger blocks since version 6.12.
- The superblock is written last: an interrupted format leaves an unformatted volume,
  never an incomplete XFS volume.

## Usage

    fsutil file createnew test.img 1073741824
    mkfs.xfs.exe test.img
    xfs_repair.exe -n test.img

    xfs_replay.exe -n copy.img      (tells whether the journal must be replayed)
    xfs_replay.exe copy.img

`essai-windows.cmd` creates and checks an image in `%TEMP%`, then replays the journal of
`journal-a-rejouer.img`, an image cut off in the middle of writes on Linux.

## Optimization (TRIM and defragmentation)

    xfsdefrag.exe X:        what suits the disk: TRIM (SSD) or defragmentation (hard disk)
    xfsdefrag.exe /C /O /S  every fixed XFS volume, as the scheduled task does

Setup creates the `openXFS\Optimisation` task, with the settings of the task Windows uses
for NTFS. Exit codes: 0 success, 1 not an XFS volume, 2 bad arguments, 3 access denied
(administrator rights are needed), 4 failure, 5 interrupted, 6 the disk is already being
optimized (0 with `/S`: the task will come back). The mutex
`Global\VolFormatOptimize-Disk<disk number>` is held during an optimization. With `/C`, the last non-zero code is returned.

## Building

    make            # Linux, gcc-mingw-w64-x86-64-posix package
    make setup      # installer, nsis package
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

Wine is not Windows: these tests do not replace a trial on Windows 10 or 11.

## Contents

- `third_party/xfsprogs`: xfsprogs 6.6.0. The first commit holds the original version, so
  `git log -p` shows every change.
- `third_party/inih`: inih 55 (3-clause BSD).
- `third_party/linux`: replay code of Linux 6.6; likewise, the "Import" commits hold the
  original files.
- `replay/`: `xfs_replay` and the layer between this code and libxfs.
- `third_party/volformat`: VolFormat interface (MIT), unmodified.
- `win/volformat`: `xfsfmt.dll`; `setup/`: installer.
- `win/`: Windows adaptation layer.

License: GPL-2.0 (see `LICENSE`).
