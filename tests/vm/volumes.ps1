# XFS on volumes that another program decrypts (VeraCrypt), then damaged XFS disks as Windows
# sees them. Only for a disposable machine in test mode, as administrator.
#   volumes.ps1 -Files directory -VeraCrypt VeraCrypt_Setup_x64.msi
param($Files, $VeraCrypt)
$ErrorActionPreference = 'Continue'; $ProgressPreference = 'SilentlyContinue'
$script:bad = 0; $bitlocker = $false; $begin = Get-Date
function Check($what, $got, $want) { if ("$got" -like $want) { "OK     $what = $got" } else { "ECHEC  $what = $got, attendu $want"; $script:bad++ } }
function Title($t) { ''; "--- $t ($([int]((Get-Date) - $begin).TotalSeconds) s)" }
function Disk($name, $action) { "select vdisk file=$Files\$name.vhdx", "$action vdisk" | Set-Content dp.txt; $o = diskpart /s dp.txt; if ($LASTEXITCODE) { "  diskpart $action : $o" } }
function Number($name) { (Get-DiskImage "$Files\$name.vhdx").Number }
function Letter($name) { foreach ($i in 1..15) { $l = (Get-Partition -DiskNumber (Number $name) -EA 0 | ? DriveLetter | select -First 1).DriveLetter; if ($l) { return $l }; Start-Sleep 1 } }
function State($l) { if (($o = "$(fsutil dirty query "${l}:")") -match 'NOT Dirty') { 'sain' } elseif ($o -match 'is Dirty') { 'abime' } else { $o } }
function Events55($since) { @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 55; ProviderName = 'xfsfsd'; StartTime = $since } -EA 0) }
function Uxfs { $o = @(& $Files\uxfs_test.exe @args 2>&1); "$($o | select -Last 6)" }
function Defrag { $o = & "$env:ProgramFiles\XFS for Windows\xfsdefrag.exe" @args 2>&1; "$LASTEXITCODE, $(@($o | ? { "$_" }) -join ' ; ')" }
function Sha($p) { $s = [Security.Cryptography.SHA256]::Create(); $h = [IO.File]::Open($p, 'Open', 'Read', 'ReadWrite'); try { [BitConverter]::ToString($s.ComputeHash($h)) } finally { $h.Close() } }
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Raw {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long p, IntPtr n, uint m);
  static SafeFileHandle Open(string n, bool write) {
    var h = CreateFileW(n, write ? 0xC0000000 : 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
    if (h.IsInvalid) throw new IOException(n + " : " + Marshal.GetLastWin32Error());
    return h; }
  // copies length bytes; a volume that is written is locked and dismounted
  public static void Copy(string from, long at, string to, long at2, long length) {
    int n; var b = new byte[1 << 20];
    using (var i = Open(from, false)) using (var o = Open(to, true)) {
      if (to.StartsWith(@"\\.\") && to.EndsWith(":")) {
        if (!DeviceIoControl(o, 0x90018, null, 0, null, 0, out n, IntPtr.Zero)) throw new IOException("verrou : " + Marshal.GetLastWin32Error());
        DeviceIoControl(o, 0x90020, null, 0, null, 0, out n, IntPtr.Zero); }
      SetFilePointerEx(i, at, IntPtr.Zero, 0); SetFilePointerEx(o, at2, IntPtr.Zero, 0);
      while (length > 0) { int l = (int)Math.Min(length, b.Length);
        if (!ReadFile(i, b, l, out n, IntPtr.Zero) || n != l) throw new IOException("lecture : " + Marshal.GetLastWin32Error());
        if (!WriteFile(o, b, l, out n, IntPtr.Zero) || n != l) throw new IOException("ecriture : " + Marshal.GetLastWin32Error());
        length -= l; } } }
  static ulong Big(byte[] b, int at, int n) { ulong v = 0; while (n-- > 0) v = v << 8 | b[at++]; return v; }
  // makes a directory of an XFS volume unreadable: impossible format in its inode
  public static void Damage(string volume, long ino) {
    int n; var b = new byte[4096];
    using (var h = Open(volume, true)) {
      if (!DeviceIoControl(h, 0x90018, null, 0, null, 0, out n, IntPtr.Zero)) throw new IOException("verrou : " + Marshal.GetLastWin32Error());
      DeviceIoControl(h, 0x90020, null, 0, null, 0, out n, IntPtr.Zero);
      ReadFile(h, b, 4096, out n, IntPtr.Zero);
      long block = (long)Big(b, 4, 4), group = (long)Big(b, 84, 4), size = (long)Big(b, 104, 2); int per = b[123], log = b[124];
      long at = ((ino >> (per + log)) * group + (ino >> per & ((1L << log) - 1))) * block + (ino & ((1L << per) - 1)) * size, start = at & ~4095L;
      SetFilePointerEx(h, start, IntPtr.Zero, 0); if (!ReadFile(h, b, 4096, out n, IntPtr.Zero)) throw new IOException("lecture");
      int o = (int)(at - start); if (b[o] != 'I' || b[o + 1] != 'N') throw new IOException("inode absent a " + at);
      b[o + 5] = 7; SetFilePointerEx(h, start, IntPtr.Zero, 0);
      if (!WriteFile(h, b, 4096, out n, IntPtr.Zero)) throw new IOException("ecriture : " + Marshal.GetLastWin32Error()); } }
  // VeraCrypt reads its options again
  public static void Reread() { int n; using (var h = Open(@"\\.\VeraCrypt", false)) if (!DeviceIoControl(h, 0x222094, null, 0, null, 0, out n, IntPtr.Zero)) throw new IOException("options : " + Marshal.GetLastWin32Error()); }
  // "sum of the bytes ; number of 64 KiB pieces full of zeros"
  public static string[] Look(string from, long at, long length) {
    int n, zero = 0; var b = new byte[65536]; var s = System.Security.Cryptography.SHA256.Create();
    using (var i = Open(from, false)) { SetFilePointerEx(i, at, IntPtr.Zero, 0);
      for (; length > 0; length -= b.Length) {
        if (!ReadFile(i, b, b.Length, out n, IntPtr.Zero) || n != b.Length) throw new IOException("lecture : " + Marshal.GetLastWin32Error());
        bool z = true; foreach (byte c in b) if (c != 0) { z = false; break; }
        if (z) zero++; s.TransformBlock(b, 0, n, null, 0); } }
    s.TransformFinalBlock(b, 0, 0); return new[] { BitConverter.ToString(s.Hash), zero.ToString() }; }
}
'@
$MiB = 1MB
"$([Environment]::OSVersion.Version) ; $(bcdedit | Select-String testsigning)"
$p = Start-Process msiexec -ArgumentList "/i `"$VeraCrypt`" /qn /norestart ACCEPTLICENSE=YES" -Wait -PassThru; Check 'VeraCrypt' $p.ExitCode '[03]*'
Check 'XFS for Windows' (Start-Process $Files\XFS-for-Windows-setup.exe /S -Wait -PassThru).ExitCode 0
Check 'driver' (Get-Service xfsfsd).Status Running
$vc = "$env:ProgramFiles\VeraCrypt"
function Lock($letter, $force) {
  if ($bitlocker) { return "$((Lock-BitLocker "${letter}:" -ForceDismount:(!!$force) -EA Continue).LockStatus -replace 'Locked', 0)" }
  $p = Start-Process "$vc\VeraCrypt.exe" "/unmount $letter $force /quit /silent" -PassThru
  if (!$p.WaitForExit(60000)) { $p.Kill(); return 'sans fin' }; $p.ExitCode }
# long password: a small number of iterations is only accepted from 20 characters
$pass = 'essai-xfs-essai-xfs-essai'
function Unlock($volume, $letter) {
  if ($volume -eq 'bitlocker') { return "$((Unlock-BitLocker "${letter}:" -Password $secret -EA Continue).LockStatus -replace 'Unlocked', 0)" }
  $p = Start-Process "$vc\VeraCrypt.exe" "/volume `"$volume`" /letter $letter /password $pass /hash sha512 /pim 1 /quit /silent" -PassThru
  if (!$p.WaitForExit(60000)) { $p.Kill(); return 'sans fin' }; $p.ExitCode }

# everything that a volume must do; $kind: file or partition
function Volume($what, $volume, $kind) {
  $v = 'V:'
  Title "$what : formatage et montage"
  $u = Unlock $volume V; Check 'deverrouille' $u 0; if ("$u" -ne '0') { return }
  Check 'formatage en XFS' "$(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' CHIFFRE 4096 1 2>&1) / $LASTEXITCODE" '* / 0'
  Start-Sleep 2; $d = New-Object IO.DriveInfo 'V'
  Check 'monte' "$($d.DriveFormat) $($d.VolumeLabel) $($d.DriveType)" 'XFS CHIFFRE Fixed'
  Title "$what : ecriture, relecture, verrouillage"
  robocopy C:\Windows\System32\drivers $v\copie /E /R:0 /W:0 /NFL /NDL /NP /NJH /NJS | Out-Null; Check 'copie' $LASTEXITCODE '[0-7]'
  $list = @(Get-ChildItem C:\Windows\System32\drivers -Recurse -File -Force -EA 0 | % { $h = (Get-FileHash $_.FullName -EA 0).Hash; if ($h) { [pscustomobject]@{ Path = $_.FullName.Substring('C:\Windows\System32\drivers'.Length); Hash = $h } } })
  $same = { @($list | ? { (Get-FileHash "$v\copie$($_.Path)" -EA 0).Hash -ne $_.Hash }).Count }
  Check "fichiers differents sur $($list.Count)" (& $same) 0
  Check 'verrouille' (Lock V) 0; Check 'plus accessible' (Test-Path $v\copie) False
  Check 'deverrouille' (Unlock $volume V) 0; Check 'fichiers differents apres remontage' (& $same) 0
  Title "$what : verrouillage force pendant une ecriture"
  $f = New-Object IO.FileStream "$v\ouvert", 'Create', 'ReadWrite', 'ReadWrite'; $b = New-Object byte[] 3000000; (New-Object Random 7).NextBytes($b); $f.Write($b, 0, $b.Length); $f.Flush($true)
  Check 'verrouille de force' (Lock V /force) 0; try { $f.Close() } catch {}
  Check 'deverrouille' (Unlock $volume V) 0
  Check 'fichier vide sur le disque avant : intact' ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b)) -eq (Sha $v\ouvert)) True
  Check 'fichiers differents' (& $same) 0; Check 'etat' (State V) sain
  Title "$what : defragmentation et TRIM"
  $b = New-Object byte[] 262144; $g = New-Object Random 5; $h = 0..3 | % { [IO.File]::Create("$v\frag$_") }
  foreach ($i in 1..40) { foreach ($o in $h) { $g.NextBytes($b); $o.Write($b, 0, $b.Length); $o.Flush($true) } }; $h | % { $_.Close() }
  $before = 0..3 | % { Sha "$v\frag$_" }; $n = @(fsutil file queryextents $v\frag1).Count
  Check 'analyse' (Defrag $v /A /V) '0, *'
  Check 'defragmentation' (Defrag $v /D /V) '0, *'
  Check "morceaux de frag1 : $n, puis moins" (@(fsutil file queryextents $v\frag1).Count -lt $n) True
  Check 'contenu intact' (!(Compare-Object $before (0..3 | % { Sha "$v\frag$_" }))) True
  Check 'ce qui convient au disque' (Defrag $v /O /V) '0, *'
  $m = New-Object Threading.Mutex $true, $(if ($kind -eq 'file') { "Global\VolFormatOptimize-Volume$((Uxfs device V).Replace('\', '-'))" } else { $script:turn })
  Check 'une seule optimisation a la fois' (Defrag $v /D) '6, *'; $m.ReleaseMutex(); $m.Dispose()
  Check 'fichiers differents' (& $same) 0
  Remove-Item $v\frag*, $v\ouvert; Start-Sleep 1
  if ($kind -eq 'file') { Check 'TRIM refuse : le volume ne l''accepte pas' (Defrag $v /L) '4, *' }
  else { $z = [Raw]::Look($raw, $part.Offset, $size)[1]; Check 'TRIM' (Defrag $v /L) '0, *'; Start-Sleep 2; $y = [Raw]::Look($raw, $part.Offset, $size)[1]
    "  morceaux de 64 Kio a zero sur la partition chiffree : $z avant, $y apres" }
  Check 'fichiers differents' (& $same) 0
  Title "$what : volume plein"
  $f = [IO.File]::Create("$v\plein"); $h = [Security.Cryptography.SHA256]::Create(); $b = New-Object byte[] 1048576; $n = 0; $why = ''
  try { while ($true) { $g.NextBytes($b); $f.Write($b, 0, $b.Length); $h.TransformBlock($b, 0, $b.Length, $null, 0) | Out-Null; $n++ } } catch { $why = '{0:x}' -f $_.Exception.InnerException.HResult }
  $h.TransformFinalBlock($b, 0, 0) | Out-Null; try { $f.SetLength($n * 1048576); $f.Flush($true) } finally { $f.Close() }
  Check "erreur apres $n Mio" $why 80070070; Check 'verrouille' (Lock V) 0; Check 'deverrouille' (Unlock $volume V) 0
  Check 'fichier relu' ((Sha $v\plein) -eq [BitConverter]::ToString($h.Hash)) True; Check 'fichiers differents' (& $same) 0; Remove-Item $v\plein
  Title "$what : verification et reparation"
  Check 'lecture seule' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" $v) '*ChkdskEx 1 etat 0 *'
  New-Item -ItemType Directory $v\bad | Out-Null; Set-Content $v\bon.txt good; 1..50 | % { Set-Content "$v\bad\$_.txt" $_ }
  $ino = [Convert]::ToInt64(((fsutil file queryfileid $v\bad) -replace '.*0x').Trim(), 16); Check 'verrouille' (Lock V) 0; Check 'deverrouille' (Unlock $volume V) 0
  [Raw]::Damage('\\.\V:', $ino); Check 'verrouille' (Lock V) 0; $t = Get-Date; Check 'deverrouille' (Unlock $volume V) 0
  Check 'dossier abime' "$(Get-ChildItem $v\bad -EA 0 -ErrorVariable e)$($e.Count)" 1; Check 'etat' (State V) abime; Start-Sleep 5
  Check 'evenement 55' "$(@(Events55 $t).Count)" 1; "  $(@(Events55 $t | % { "$($_.TimeCreated.ToString('HH:mm:ss.f')) $($_.Properties[1].Value)" }))"
  Check 'reparation par Windows (fmifs)' (Uxfs fmifs V) '*fin 1*'
  Check 'etat' (State V) sain
  Check 'fichier retrouve' @(Get-ChildItem $v\ -Recurse -File -EA 0 | ? { (Get-Content $_.FullName -TotalCount 1) -eq 'good' }).Count 1
  Check 'verrouille' (Lock V) 0; Check 'deverrouille' (Unlock $volume V) 0; Check 'verification' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" $v) '*ChkdskEx 1 etat 0 *'
  Check 'verrouille' (Lock V) 0
}

Title 'creation du volume chiffre'
$p = Start-Process "$vc\VeraCrypt Format.exe" "/create $Files\coffre.hc /size 400M /password $pass /encryption AES /hash sha512 /filesystem None /pim 1 /silent" -PassThru
if (!$p.WaitForExit(120000)) { $p.Kill(); 'sans fin' }; Check 'volume cree' "$($p.ExitCode) $((Get-Item $Files\coffre.hc -EA 0).Length)" '0 4194304*'
Volume 'volume dans un fichier' "$Files\coffre.hc" file

# the same volume in a partition: same format, so a raw copy is enough
$size = (Get-Item $Files\coffre.hc).Length
"create vdisk file=$Files\PART.vhdx maximum=402 type=expandable", 'attach vdisk', 'create partition primary offset=1024 size=400' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null
$disk = Number PART; $raw = "\\.\PhysicalDrive$disk"; $part = Get-Partition -DiskNumber $disk
if ($part.DriveLetter) { Remove-PartitionAccessPath -InputObject $part -AccessPath "$($part.DriveLetter):\" }
"  partition : $($part.Offset) $($part.Size), $(($d = Get-PhysicalDisk | ? DeviceId -eq $disk).MediaType)"
Copy-Item $Files\coffre.hc $Files\copie.hc
Set-Disk $disk -IsOffline $true; Set-Disk $disk -IsReadOnly $false
[Raw]::Copy("$Files\copie.hc", 0, $raw, $MiB, $size); Set-Disk $disk -IsOffline $false; Start-Sleep 5
$script:turn = "Global\VolFormatOptimize-Volume$('\Device\VeraCryptVolumeV'.Replace('\', '-'))"
Title 'partition encore verrouillee : ignoree'
$sum = [Raw]::Look($raw, $MiB, $size)[0]; $part = Get-Partition -DiskNumber $disk; Set-Partition -InputObject $part -NewDriveLetter P -EA 0; Start-Sleep 2
Check 'pas de systeme de fichiers' "$((Get-Volume -DriveLetter P -EA 0).FileSystem)$(Test-Path P:\)" 'False'
Check 'verification refusee' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" P: f) '*ChkdskEx 0 *'; Check 'defragmentation refusee' (Defrag P: /O) '1, *'
Check 'rien n''est ecrit' ([Raw]::Look($raw, $MiB, $size)[0] -eq $sum) True
Remove-PartitionAccessPath -InputObject $part -AccessPath 'P:\' -EA 0
# TRIM: an option of VeraCrypt, not set by default
$key = 'HKLM:\SYSTEM\CurrentControlSet\Services\veracrypt'; "  options de VeraCrypt : $((Get-ItemProperty $key).VeraCryptConfig)"
Set-ItemProperty $key VeraCryptConfig ([int](Get-ItemProperty $key).VeraCryptConfig -bor 0x80) -Type DWord
[Raw]::Reread()
Volume 'partition chiffree' "\Device\Harddisk$disk\Partition$($part.PartitionNumber)" partition
Set-ItemProperty $key VeraCryptConfig ([int](Get-ItemProperty $key).VeraCryptConfig -bor 0x280) -Type DWord
[Raw]::Reread()
Check 'deverrouille' (Unlock "\Device\Harddisk$disk\Partition$($part.PartitionNumber)" V) 0
$m = New-Object Threading.Mutex $true, "Global\VolFormatOptimize-Disk$disk"; Check 'une seule optimisation par disque, si VeraCrypt donne le disque' (Defrag V: /D) '6, *'; $m.ReleaseMutex(); $m.Dispose()
Check 'ce qui convient au disque' (Defrag V: /O /V) '0, *'; Check 'verrouille' (Lock V) 0; Disk PART detach

if (Get-Command Install-WindowsFeature -EA 0) { Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools | Out-Null }
Import-Module BitLocker -WarningAction SilentlyContinue; $secret = ConvertTo-SecureString $pass -AsPlainText -Force
foreach ($x in 'tout le volume', 'espace utilise seulement') {
  Title "creation du volume BitLocker, $x"
  $name = "BIT$($x.Length)"; "create vdisk file=$Files\$name.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null
  Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly:($x -like 'espace*') | Out-Null
  foreach ($i in 1..100) { $s = Get-BitLockerVolume V:; if ("$($s.VolumeStatus)" -like 'FullyEncrypted*' -and "$($s.ProtectionStatus)" -eq 'On') { break }; Start-Sleep 2 }
  Check 'chiffre' "$($s.VolumeStatus) $($s.ProtectionStatus)" 'FullyEncrypted* On'
  $disk = Number $name; $part = Get-Partition -DiskNumber $disk; $raw = "\\.\PhysicalDrive$disk"; $size = $part.Size - $part.Size % 65536; $script:turn = "Global\VolFormatOptimize-Disk$disk"; $bitlocker = $true
  Check 'verrouille' (Lock V) 0; $sum = [Raw]::Look($raw, $part.Offset, $size)[0]
  Check 'encore verrouille : pas de systeme de fichiers' "$((Get-Volume -DriveLetter V).FileSystem)$(Test-Path V:\)" 'False'
  Check 'verification refusee' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" V: f) '*ChkdskEx 0 *'; Check 'defragmentation refusee' (Defrag V: /O) '1, *'
  Check 'rien n''est ecrit' ([Raw]::Look($raw, $part.Offset, $size)[0] -eq $sum) True
  Volume "BitLocker, $x" bitlocker partition
  Check 'zones reservees' "$(& { Unlock bitlocker V | Out-Null; $f = Get-Item V:\.bitlocker-reserved -Force; "$($f.Length) $($f.Attributes)" })" '* ReadOnly, Hidden, System'
  Remove-Item V:\.bitlocker-reserved -Force -EA 0; Check 'et protegees' (Test-Path V:\.bitlocker-reserved) True
  manage-bde -status V: | select -Last 12; Disk $name detach; $bitlocker = $false }

Title 'partition LUKS : ignoree'
Disk LUKS attach; $l = Letter LUKS; $raw = "\\.\PhysicalDrive$(Number LUKS)"; $sum = [Raw]::Look($raw, $MiB, 320 * $MiB)[0]
Check 'pas de systeme de fichiers' "$((Get-Volume -DriveLetter $l -EA 0).FileSystem)$(Test-Path "${l}:\")" 'False'
Check 'verification refusee' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" "${l}:" f) '*ChkdskEx 0 *'; Check 'defragmentation refusee' (Defrag "${l}:" /O) '1, *'
Start-Sleep 5; Check 'rien n''est ecrit' ([Raw]::Look($raw, $MiB, 320 * $MiB)[0] -eq $sum) True; Disk LUKS detach

foreach ($name in 'DOSSIER', 'RACINE') {
  Title "disque abime $name, signale a Windows"
  $t = Get-Date; Disk $name attach; $l = Letter $name; $r = Get-Date; Get-ChildItem "${l}:\bad" -EA 0 | Out-Null
  Check 'etat' (State $l) abime; Start-Sleep 5; $e = Events55 $t; Check 'evenement 55, une seule fois' $e.Count 1
  "  branche $($t.ToString('HH:mm:ss.f')) ; dossier lu $($r.ToString('HH:mm:ss.f')) ; evenement 55 $($e | % { $_.TimeCreated.ToString('HH:mm:ss.f') })"
  Check 'signale en moins de 2 secondes' (!!$e -and ($e[0].TimeCreated - $r).TotalSeconds -lt 2) True
  Check 'reparation par Windows (fmifs)' (Uxfs fmifs $l) '*fin 1*'; Check 'etat' (State $l) sain
  Check 'fichier retrouve' @(Get-ChildItem "${l}:\" -Recurse -File -EA 0 | ? { (Get-Content $_.FullName -TotalCount 1) -eq 'good' }).Count 1; Disk $name detach
}
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
