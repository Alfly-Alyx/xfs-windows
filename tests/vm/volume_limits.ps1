# What still limits XFS on encrypted volumes, and what NTFS does in the same place: BitLocker
# turned on or off with XFS inside, XFS without the reserved parts, TRIM through VeraCrypt,
# encrypted disk unplugged during writes. Same conditions as volumes.ps1.
#   volume_limits.ps1 -Files directory -VeraCrypt VeraCrypt_Setup_x64.msi [-Unplug]
# -Unplug: only the disks unplugged; without it, everything else.
param($Files, $VeraCrypt, [switch]$Unplug)
. $PSScriptRoot\volume_tools.ps1
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.IO; using System.Runtime.InteropServices; using System.Threading;
public static class Unplug {
  [StructLayout(LayoutKind.Sequential)] struct Kind { public uint Id; public Guid Vendor; }
  [DllImport("virtdisk.dll", CharSet = CharSet.Unicode)] static extern int OpenVirtualDisk(ref Kind k, string path, uint access, uint flags, IntPtr p, out IntPtr h);
  [DllImport("virtdisk.dll")] static extern int DetachVirtualDisk(IntPtr h, uint flags, uint p);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  static byte[] Data(int n) { var b = new byte[65536]; new Random(n).NextBytes(b); return b; }
  static string Name(string dir, int n) { return Path.Combine(dir, n.ToString("d6")); }
  // Writes files while the disk goes away. Result: written and announced good before, and after the
  // disk was gone; first error; and the numbers of the good files.
  public static int Before, After; public static string Error; public static List<int> Good;
  public static int Run(string dir, string vhdx, bool flush, int wait, int more) {
    var k = new Kind { Id = 3, Vendor = new Guid("EC984AEC-A0F9-47e9-901F-71415A66345B") }; IntPtr h;
    int r = OpenVirtualDisk(ref k, vhdx, 0x00040000, 0, IntPtr.Zero, out h); if (r != 0) return r;
    Before = After = 0; Error = ""; Good = new List<int>(); long gone = 0; bool stop = false; int failed = 0;
    var t = new Thread(() => { for (int n = 0; !Volatile.Read(ref stop) && failed < 20; n++) {
      long start = Stopwatch.GetTimestamp();
      try { using (var f = new FileStream(Name(dir, n), FileMode.Create, FileAccess.Write, FileShare.None, 4096)) { f.Write(Data(n), 0, 65536); f.Flush(flush); }
        long g = Interlocked.Read(ref gone);
        if (g != 0 && start > g) After++; else { Before++; Good.Add(n); } }
      catch (Exception e) { failed++; if (Error == "") Error = n + " : " + e.GetType().Name + " " + (e.HResult & 0xffff); } } });
    t.Start(); Thread.Sleep(wait); r = DetachVirtualDisk(h, 0, 0); CloseHandle(h);
    Interlocked.Exchange(ref gone, Stopwatch.GetTimestamp()); Thread.Sleep(more); Volatile.Write(ref stop, true); t.Join(60000); return r; }
  // files announced good, and not found with their content
  public static int Lost(string dir) {
    int lost = 0;
    foreach (int n in Good) { try { var b = File.ReadAllBytes(Name(dir, n)); var d = Data(n); bool same = b.Length == d.Length; for (int i = 0; same && i < d.Length; i++) same = b[i] == d[i]; if (!same) lost++; } catch { lost++; } }
    return lost; }
}
'@
Enable-Feature; $secret = ConvertTo-SecureString $pass -AsPlainText -Force
$uxfs = "$env:ProgramFiles\XFS for Windows\uxfs.dll"
function New-Disk($name, $size, $letter) {
  "create vdisk file=$Files\$name.vhdx maximum=$size type=expandable", 'attach vdisk', 'create partition primary offset=1024', 'format fs=ntfs quick', $(if ($letter) { "assign letter=$letter" }) | Set-Content dp.txt; $o = diskpart /s dp.txt
  if ($LASTEXITCODE) { "  diskpart : $o" }; Start-Sleep 1 }
function New-BitLocker([switch]$used) { Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly:$used -WarningAction SilentlyContinue | Out-Null }
function Wait-BitLocker($state) { foreach ($i in 1..100) { $s = "$((Get-BitLockerVolume V:).VolumeStatus)"; if ($s -like $state) { break }; Start-Sleep 2 }; $s }
function Format-Xfs { Check 'formatage en XFS' "$(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' LIMITES 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 2 }
function Fill { robocopy C:\Windows\System32\drivers V:\copie /E /R:0 /W:0 /NFL /NDL /NP /NJH /NJS | Out-Null; Check 'copie' $LASTEXITCODE '[0-7]' }
$list = @(Get-ChildItem C:\Windows\System32\drivers -Recurse -File -Force -EA 0 | % { $h = (Get-FileHash $_.FullName -EA 0).Hash; if ($h) { [pscustomobject]@{ Path = $_.FullName.Substring('C:\Windows\System32\drivers'.Length); Hash = $h } } })
# Windows can update its own files during the test: the copy is then compared with the new ones
function Different { $n = 0; foreach ($k in $list) { $h = (Get-FileHash "V:\copie$($k.Path)" -EA 0).Hash; if ($h -eq $k.Hash) { continue }
    $now = (Get-FileHash "C:\Windows\System32\drivers$($k.Path)" -EA 0).Hash; if ($n -lt 10) { [Console]::WriteLine("  $($k.Path) : au debut $($k.Hash), maintenant $now, copie $h") }; if (!$now -or $h -ne $now) { $n++ } }; $n }
function Fs { "$((New-Object IO.DriveInfo 'V').DriveFormat)" }

# full volume of numbered files: a part of BitLocker used by XFS would show as a damaged file
function Pack($dir) { New-Item -ItemType Directory $dir -Force | Out-Null; $script:sums = @{}; $g = New-Object Random 11; $b = New-Object byte[] 1MB
  foreach ($i in 0..2000) { $g.NextBytes($b); try { $f = [IO.File]::Create("$dir\$i"); $f.Write($b, 0, $b.Length); $f.Flush($true); $f.Close() } catch { try { $f.Close() } catch {}; Remove-Item "$dir\$i" -EA 0; break }
    $script:sums[$i] = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b)) }; "$($script:sums.Count)" }
function Spoiled($dir) { @($script:sums.Keys | ? { try { (Sha "$dir\$_") -ne $script:sums[$_] } catch { $true } }).Count }

if (!$Unplug) {
Title 'BitLocker To Go : volume FAT32 chiffre, puis formate en XFS'
foreach ($used in $true, $false) {
  $name = "TOGO$([int]$used)"; "create vdisk file=$Files\$name.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary offset=1024', "format fs=fat32 quick$(if (!$used) { ' unit=512' })", 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 1
  # as for a USB key: Windows 7 and older can read the start of the disk. Enable-BitLocker has no such choice
  $w = Get-CimInstance -Namespace root/cimv2/Security/MicrosoftVolumeEncryption -ClassName Win32_EncryptableVolume | ? DriveLetter -eq V:
  function Wmi($m, $a) { $r = Invoke-CimMethod -InputObject $w -MethodName $m -Arguments $a; Write-Host "  $m : 0x$('{0:x8}' -f $r.ReturnValue)"; $r }
  $r = Wmi PrepareVolume @{ DiscoveryVolumeType = 'FAT32'; ForceEncryptionType = [uint32]1 }; $r = Wmi ProtectKeyWithPassphrase @{ FriendlyName = 'essai'; Passphrase = $pass }
  $r = Wmi Encrypt @{ EncryptionMethod = [uint32]6; EncryptionFlags = [uint32][int]$used }; $r = Wmi EnableKeyProtectors @{}
  $s = Wait-BitLocker 'FullyEncrypted*'; "  espace utilise seulement : $used ; $s"
  if ($s -notlike 'FullyEncrypted*') { '  Windows ne cree pas ce volume : non essaye'; Disk $name detach; continue }
  $raw = "\\.\PhysicalDrive$(Number $name)"; $h = [Raw]::Sector($raw, $MiB); $at = if ([Text.Encoding]::ASCII.GetString($h, 3, 8) -eq '-FVE-FS-') { 176 } else { 440 }
  $c = [Raw]::Sector($raw, $MiB + [BitConverter]::ToInt64($h, $at)); "  en-tete [$([Text.Encoding]::ASCII.GetString($h, 3, 8))] identifiant $([BitConverter]::ToString($h, 424, 16)) ; copies $(0..2 | % { [BitConverter]::ToInt64($h, $at + 8 * $_) }) ; reste de la division par 4096 : $(0..2 | % { [BitConverter]::ToInt64($h, $at + 8 * $_) % 4096 }) ; debut deplace $([BitConverter]::ToInt64($c, 56)), $([BitConverter]::ToInt32($c, 28) * 512) octets"
  Format-Xfs; if ((Fs) -ne 'XFS') { Disk $name detach; continue }
  Check 'ecriture permise' "$(fsutil fsinfo volumeinfo V:)" '*Is ReadWrite*'; Check 'reservation, plus de 5 Mo si To Go' ((Get-Item V:\.bitlocker-reserved -Force).Length -ge $(if ($at -eq 440) { 5MB } else { 192KB })) True
  "  fichiers de 1 Mio, volume plein : $(Pack V:\plein)"; $bitlocker = $true
  foreach ($i in 1..3) { Check 'verrouille' (Lock V) 0; Check 'deverrouille' (Unlock bitlocker V) 0; Check 'fichiers abimes' (Spoiled V:\plein) 0 }
  $r = Remove-Item V:\plein\*7, V:\plein\*3 -EA 0; Check 'defragmentation' (Defrag V: /D) '0, *'; foreach ($i in @($sums.Keys)) { if ("$i" -match '[37]$') { $sums.Remove($i) } }
  $u = Lock V; $u = Unlock bitlocker V; Check 'fichiers abimes' (Spoiled V:\plein) 0; Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'
  $u = Lock V; $bitlocker = $false; Disk $name detach }

Title 'BitLocker active sur un volume deja en XFS'
New-Disk DEJA 700 V; Format-Xfs; Fill
$Error.Clear(); New-BitLocker -used 2>$null; $e = $Error[0]; $o = "$(manage-bde -on V: -used -rp 2>&1)"; Start-Sleep 3
"  reponse de Windows : $e ; $o ; etat : $((Get-BitLockerVolume V: -EA 0).VolumeStatus)"
Check 'toujours en XFS' (Fs) XFS; Check 'fichiers differents' (Different) 0; Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'
Disk DEJA detach

foreach ($used in $false, $true) {
$name = "OFF$([int]$used)"; Title "formatage pendant le chiffrement, volume plein, puis BitLocker desactive ; espace utilise seulement : $used"
New-Disk $name 700 V; New-BitLocker -used:$used; "  au formatage : $((Get-BitLockerVolume V:).VolumeStatus) $((Get-BitLockerVolume V:).EncryptionPercentage) %"
Format-Xfs; Fill; Check 'chiffre' (Wait-BitLocker 'FullyEncrypted*') 'FullyEncrypted*'; Check 'fichiers differents' (Different) 0
"  fichiers de 1 Mio, volume plein : $(Pack V:\plein)"; $raw = "\\.\PhysicalDrive$(Number $name)"; $bitlocker = $true
foreach ($i in 1..5) { Check 'verrouille' (Lock V) 0; Check 'deverrouille' (Unlock bitlocker V) 0; Check 'fichiers abimes' (Spoiled V:\plein) 0
  "  zones : $([Raw]::Places($raw, $MiB))"; Check 'ecriture permise' "$(fsutil fsinfo volumeinfo V:)" '*Is ReadWrite*' }
$home2 = 'V:\System Volume Information'; $own = @(Get-ChildItem -LiteralPath $home2 -Force -Filter 'FVE2.*' -EA 0); "  fichiers de BitLocker : $(@($own | % { "$($_.Name) $($_.Length)" }) -join ' ; ')"
foreach ($k in $own | ? Length | select -First 3) {
  $h = (fsutil file queryextents $k.FullName) -join ' '
  [IO.File]::SetAttributes($k.FullName, 'Normal'); foreach ($do in { [IO.File]::Delete($k.FullName) }, { [IO.File]::Move($k.FullName, 'V:\pris') }, { [IO.File]::Open($k.FullName, 'Open', 'Write').Close() }, { [IO.File]::Open($k.FullName, 'Create').Close() }) { try { & $do } catch {} }
  Check "$($k.Name) : ni supprime, ni deplace, ni modifie" "$(Test-Path V:\pris) $((Get-Item -LiteralPath $k.FullName -Force).Length)" "False $($k.Length)"
  Check '  meme place' (((fsutil file queryextents $k.FullName) -join ' ') -eq $h) True }
$r = Remove-Item V:\plein\*7, V:\plein\*3 -EA 0; foreach ($i in @($sums.Keys)) { if ("$i" -match '[37]$') { $sums.Remove($i) } }
Check 'defragmentation' (Defrag V: /D) '0, *'; Check 'reparation' (Uxfs $uxfs V: f) '*ChkdskEx 1 etat 0 *'
Check 'verrouille' (Lock V) 0; Check 'deverrouille' (Unlock bitlocker V) 0; Check 'ecriture permise' "$(fsutil fsinfo volumeinfo V:)" '*Is ReadWrite*'; Check 'fichiers abimes' (Spoiled V:\plein) 0
"  manage-bde -off : $(manage-bde -off V: 2>&1)"
# files written while Windows decrypts, and the disk taken away in the middle
$g = New-Object Random 21; $b = New-Object byte[] 300000; $during = @{}; function Write-Some($t) { foreach ($i in 1..60) { $g.NextBytes($b); $f = [IO.File]::Create("V:\pendant$t$i"); $f.Write($b, 0, $b.Length); $f.Flush($true); $f.Close(); $during["V:\pendant$t$i"] = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b)) } }
Write-Some a; "  au debranchement : $((Get-BitLockerVolume V:).VolumeStatus) $((Get-BitLockerVolume V:).EncryptionPercentage) %"
$bitlocker = $false; Disk $name detach; Start-Sleep 1; Disk $name attach; Start-Sleep 3; if ("$((Get-BitLockerVolume V: -EA 0).LockStatus)" -eq 'Locked') { $bitlocker = $true; Check 'deverrouille' (Unlock bitlocker V) 0; $bitlocker = $false }
"  au rebranchement : $((Get-BitLockerVolume V:).VolumeStatus) $((Get-BitLockerVolume V:).EncryptionPercentage) %"; Write-Some b
# once decrypted, BitLocker does not list the volume any more: it only knows the first sector of the file systems of Windows
foreach ($i in 1..150) { $s = "$((Get-BitLockerVolume V: -EA 0).VolumeStatus)"; if ($s -in '', 'FullyDecrypted') { break }; Start-Sleep 2 }
Check 'dechiffrement fini' ($s -in '', 'FullyDecrypted') True; Write-Some c
Disk $name detach; Start-Sleep 1; Disk $name attach; Start-Sleep 3
Check 'le disque commence par XFS, sans BitLocker' ([Text.Encoding]::ASCII.GetString([Raw]::Sector("\\.\PhysicalDrive$(Number $name)", $MiB), 0, 4)) XFSB; Check 'monte tout seul' (Fs) XFS
Check 'fichiers differents' (Different) 0; Check 'fichiers abimes' (Spoiled V:\plein) 0; Check "fichiers ecrits pendant le dechiffrement, abimes sur $($during.Count)" @($during.Keys | ? { try { (Sha $_) -ne $during[$_] } catch { $true } }).Count 0
Check 'ecriture' "$(Set-Content V:\apres bonjour; Get-Content V:\apres)" bonjour; Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'
"  fichiers restants de BitLocker : $(@(Get-ChildItem -LiteralPath $home2 -Force -EA 0).Name -join ' ; ')"
Disk $name detach }

Title 'XFS sans zones reservees dans BitLocker (copie d''une image de Linux)'
New-Disk SANS 700 V; New-BitLocker -used; "  $(Wait-BitLocker 'FullyEncrypted*')"
$e = ''; try { [Raw]::Copy("$Files\linux.img", 0, '\\.\V:', 0, (Get-Item $Files\linux.img).Length) } catch { $e = "$_" }; "  copie : $e"
$bitlocker = $true; $u = Lock V; $sum = [Raw]::Look("\\.\PhysicalDrive$(Number SANS)", $MiB, 698 * $MiB)[0]; $u = Unlock bitlocker V; Start-Sleep 2
Check 'monte' (Fs) XFS; Check 'lecture seule' "$(fsutil fsinfo volumeinfo V:)" '*Is ReadOnly*'
Check 'ecriture refusee' "$(try { [IO.File]::WriteAllText('V:\essai', 'x'); 'acceptee' } catch { '{0:x}' -f $_.Exception.InnerException.HResult })" 80070013
Check 'reparation refusee' (Uxfs $uxfs V: f) '*ChkdskEx 0 *erreur 19*'
$u = Lock V; Check 'rien n''est ecrit' ([Raw]::Look("\\.\PhysicalDrive$(Number SANS)", $MiB, 698 * $MiB)[0] -eq $sum) True; $u = Unlock bitlocker V
Format-Xfs; Fill; $u = Lock V; $u = Unlock bitlocker V; Check 'formate a nouveau, fichiers differents' (Different) 0
$u = Lock V /force; $bitlocker = $false; Disk SANS detach

Title 'BitLocker de 20 Gio : zones retrouvees sur le disque, puis entourees de fichiers'
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Big {
  static byte[] At(FileStream f, long at) { var b = new byte[4096]; f.Position = at; f.Read(b, 0, 4096); return b; }
  // "place length" of each part that BitLocker keeps: header, then each of the three copies
  public static long[][] Places(string disk, long start) {
    using (var f = new FileStream(new SafeFileHandle(CreateFileW(disk, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero), true), FileAccess.Read, 4096)) {
      var h = At(f, start); var r = new long[6][];
      for (int i = 0; i < 3; i++) { long p = BitConverter.ToInt64(h, 176 + 8 * i); r[i] = new long[] { p, 65536 };
        var c = At(f, start + p); if (System.Text.Encoding.ASCII.GetString(c, 0, 8) != "-FVE-FS-") throw new IOException("copie " + i);
        r[3 + i] = new long[] { BitConverter.ToInt64(c, 56), BitConverter.ToInt32(c, 28) * 512L }; }
      return r; } }
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(IntPtr h, uint c, long[] i, int il, IntPtr o, int ol, out int n, IntPtr v);
  // puts the start of a file at this cluster of the volume; 0, or the error
  public static int Move(string volume, string file, long cluster, int count) { int n, e = 0;
    IntPtr v = CreateFileW(volume, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero), f = CreateFileW(file, 0x80, 7, IntPtr.Zero, 3, 0, IntPtr.Zero);
    if (!DeviceIoControl(v, 0x90074, new long[] { f.ToInt64(), 0, cluster, count }, 32, IntPtr.Zero, 0, out n, IntPtr.Zero)) e = Marshal.GetLastWin32Error();
    CloseHandle(f); CloseHandle(v); return e; }
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  static void Stamp(byte[] b, int n) { for (int i = 0; i < b.Length; i += 4096) BitConverter.GetBytes((long)n << 32 | (uint)i | 1).CopyTo(b, i); }
  static byte[] Base() { var b = new byte[4 << 20]; new Random(3).NextBytes(b); return b; }
  public static int Fill(string dir, int max) { var b = Base(); int n = 0;
    try { for (; n < max; n++) { Stamp(b, n); using (var f = File.Create(Path.Combine(dir, "g" + n))) f.Write(b, 0, b.Length); } } catch (IOException) { File.Delete(Path.Combine(dir, "g" + n)); } return n; }
  public static int Bad(string dir, int count) { var b = Base(); int bad = 0;
    for (int n = 0; n < count; n++) { Stamp(b, n); var r = File.ReadAllBytes(Path.Combine(dir, "g" + n)); bool same = r.Length == b.Length;
      for (int i = 0; same && i < b.Length; i += 8) same = BitConverter.ToInt64(r, i) == BitConverter.ToInt64(b, i); if (!same) bad++; } return bad; }
}
'@
"create vdisk file=C:\GRAND.vhdx maximum=20500 type=expandable", 'attach vdisk', 'create partition primary offset=1024', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 1
New-BitLocker -used; "  $(Wait-BitLocker 'FullyEncrypted*')"; Format-Xfs; $bitlocker = $true
$n = (Get-DiskImage C:\GRAND.vhdx).Number; $z = [Big]::Places("\\.\PhysicalDrive$n", (Get-Partition -DiskNumber $n | select -First 1).Offset)
"  zones (position longueur) : $(@($z | % { "$($_[0]) $($_[1])" }) -join ' ; ')"
function Extents($f) { @(fsutil file queryextents $f | % { if ($_ -match 'Clusters: 0x(\w+)\s+LCN: 0x(\w+)') { , @([Convert]::ToInt64($matches[2], 16), [Convert]::ToInt64($matches[1], 16)) } }) }
function Room($when) { $r = [int]((Get-PSDrive C).Free / 1MB); "  place libre sur C: $when : $r Mio"; Check '  assez de place pour le disque virtuel' ($r -gt 500) True }
function Holder($files, $c) { foreach ($k in $files.Keys) { foreach ($x in $files[$k]) { if ($c -ge $x[0] -and $c -lt $x[0] + $x[1]) { return $k } } } }
Room 'avant'; New-Item -ItemType Directory V:\plein | Out-Null; $count = [Big]::Fill('V:\plein', 1000); "  $($count * 4) Mio ecrits ($([int]((Get-Date) - $begin).TotalSeconds) s)"
Room 'apres'
Check 'les trois copies donnent la meme zone' @($z[3..5] | % { "$_" } | select -Unique).Count 1
Check 'ecriture permise : le driver a trouve toutes les zones dans le fichier reserve' "$(fsutil fsinfo volumeinfo V:)" '*Is ReadWrite*'
# a file moved right before each place, and another one that must not go into it
New-Item -ItemType Directory V:\bord | Out-Null; $g = New-Object Random 4; $b = New-Object byte[] 65536; $edge = @{}
foreach ($p in $z[0..3]) { $first = $p[0] / 4096; $f = "V:\bord\$first"; $g.NextBytes($b); foreach ($k in $f, "$f.non", "$f.apres") { $o = [IO.File]::Create($k); $o.Write($b, 0, $b.Length); $o.Flush($true); $o.Close() }; $edge[$f] = Sha $f
  Check "zone $($p[0]) : fichier place juste avant, ou place deja prise" ([Big]::Move('\\.\V:', $f, $first - 16, 16)) '[05]'
  Check '  et juste apres, ou place deja prise' ([Big]::Move('\\.\V:', "$f.apres", $first + $p[1] / 4096, 16)) '[05]'
  Check '  deplacement dans la zone refuse' ([Big]::Move('\\.\V:', "$f.non", $first, 16)) 5 }
$all = @{}; Get-ChildItem V:\plein, V:\bord | % { $all[$_.Name] = @(Extents $_.FullName) }
$both = 0
foreach ($p in $z[0..3]) { $first = $p[0] / 4096; $last = ($p[0] + $p[1]) / 4096 - 1
  Check "zone $($p[0]) : aucun fichier dedans" "$(foreach ($c in $first..$last) { Holder $all $c })" ''
  # the structures of XFS can have the place of a file
  $a = Holder $all ($first - 1); $b = Holder $all ($last + 1); "  juste avant [$a], juste apres [$b]"; if ($a -or $b) { $both++ } }
# the other side has the reserved file, or one of the files of BitLocker, which are not in this list
Check 'zones avec un fichier contre elles : au moins trois' ($both -ge 3) True
Check 'verrouille' (Lock V) 0; Check 'deverrouille' (Unlock bitlocker V) 0; Check 'fichiers abimes a la relecture' ([Big]::Bad('V:\plein', $count)) 0; Check 'fichiers du bord abimes' @($edge.Keys | ? { (Sha $_) -ne $edge[$_] -or (Sha "$_.non") -ne $edge[$_] -or (Sha "$_.apres") -ne $edge[$_] }).Count 0
Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'; Room 'a la fin'; $u = Lock V; $bitlocker = $false
Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $begin; Level = 1, 2, 3 } -EA 0 | ? { $_.ProviderName -match 'disk|vhd|ntfs|volsnap|xfs' } | select -First 8 | % { "  evenement $($_.ProviderName) $($_.Id) $("$($_.Message)" -replace '\s+', ' ')" }
"select vdisk file=C:\GRAND.vhdx", 'detach vdisk' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Remove-Item C:\GRAND.vhdx
}

$p = Start-Process "$vc\VeraCrypt Format.exe" "/create $Files\petit.hc /size 400M /password $pass /encryption AES /hash sha512 /filesystem None /pim 1 /silent" -PassThru
if (!$p.WaitForExit(120000)) { $p.Kill(); 'sans fin' }; $size = (Get-Item $Files\petit.hc).Length
New-Disk PART 420; $disk = Number PART; $part = Get-Partition -DiskNumber $disk
if ($part.DriveLetter) { Remove-PartitionAccessPath -InputObject $part -AccessPath "$($part.DriveLetter):\" }
Set-Disk $disk -IsOffline $true; Set-Disk $disk -IsReadOnly $false; [Raw]::Copy("$Files\petit.hc", 0, "\\.\PhysicalDrive$disk", $part.Offset, $size); Set-Disk $disk -IsOffline $false; Start-Sleep 3
$device = { "\Device\Harddisk$(Number PART)\Partition$((Get-Partition -DiskNumber (Number PART) | select -First 1).PartitionNumber)" }

if (!$Unplug) {
Title 'TRIM dans une partition VeraCrypt, option laissee desactivee'
# an earlier test on this machine can have set it
$key = 'HKLM:\SYSTEM\CurrentControlSet\Services\veracrypt'; Set-ItemProperty $key VeraCryptConfig ([int](Get-ItemProperty $key).VeraCryptConfig -band -bnot 0x280) -Type DWord; [Raw]::Reread()
$u = Unlock (& $device) V; Format-Xfs; Fill
$z = [Raw]::Look("\\.\PhysicalDrive$disk", $part.Offset, $size - $size % 65536)[1]; Check 'TRIM : option de VeraCrypt demandee' (Defrag V: /L) '4, *VeraCrypt*'; Check 'ce qui convient au disque' (Defrag V: /O) '0, *'; "  fsutil : $(fsutil behavior query disabledeletenotify)"
"  morceaux de 64 Kio a zero sur le disque : $z avant, $([Raw]::Look("\\.\PhysicalDrive$disk", $part.Offset, $size - $size % 65536)[1]) apres"; $u = Lock V
} else {
function Ntfs { $o = cmd /c 'format V: /FS:NTFS /Q /Y /V:LIMITES 2>&1'; Start-Sleep 1; "  NTFS : $LASTEXITCODE $(Fs)" }

# the place is prepared once for each file system, then the disk is unplugged several times
function Unplugged($what, $vhdx, $open, $close) {
  foreach ($fs in 'XFS', 'NTFS') {
    Title "disque debranche pendant l'ecriture : $what, $fs"
    & $open; if ($fs -eq 'XFS') { Format-Xfs } else { Ntfs }
    # format.com may take BitLocker away: the reference is then not encrypted
    if ($bitlocker) { $k = Get-BitLockerVolume V: -EA 0; "  apres le formatage : $($k.VolumeStatus) $($k.EncryptionPercentage) % $($k.ProtectionStatus)" }
    foreach ($round in 1..$(if ($fs -eq 'XFS') { 4 } else { 3 })) {
      $flush = $round -ne 3; New-Item -ItemType Directory "V:\t$round" -EA 0 | Out-Null
      $t = Get-Date; $r = [Unplug]::Run("V:\t$round", "$Files\$vhdx.vhdx", $flush, 900 + 370 * $round, 4000)
      $s = "  $(if ($flush) { 'vide' } else { 'non vide' }) : retrait $r ; $([Unplug]::Before) ecrits avant, $([Unplug]::After) annonces reussis disque absent ; premiere erreur $([Unplug]::Error)"
      & $close; Disk $vhdx attach; Start-Sleep 3; & $open
      foreach ($try in 1..3) { if (Test-Path "V:\t$round") { break }; "  volume absent, nouvel essai"; Stop-Process -Name VeraCrypt -Force -EA 0; & $close; Start-Sleep 2; & $open }
      $lost = [Unplug]::Lost("V:\t$round"); Remove-Item "V:\t$round" -Recurse -Force -EA 0; "$s ; perdus parmi ceux d'avant : $lost ; etat $(State V)"; if ($round -in 1, 3) { "    signale : $(Told $t)" }
      if ($fs -eq 'XFS' -and $flush) { Check 'aucun fichier vide sur le disque n''est perdu' $lost 0; Check 'aucun faux succes, disque absent' ([Unplug]::After) 0 } }
    if ($fs -eq 'XFS') { Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *' } } }
New-Disk CLAIR 420 V; Unplugged 'sans chiffrement' CLAIR { Start-Sleep 1 } { }; Disk CLAIR detach
Unplugged 'partition VeraCrypt' PART { $u = Unlock (& $device) V; if ("$u" -ne '0') { "  deverrouillage $u" }; Start-Sleep 1 } { $u = Lock V /force; "  demontage $u" }
$u = Lock V /force; Disk PART detach
New-Disk HOTE 600 H; Copy-Item $Files\petit.hc H:\petit.hc
Unplugged 'fichier VeraCrypt sur le disque debranche' HOTE { $u = Unlock H:\petit.hc V; if ("$u" -ne '0') { "  deverrouillage $u" }; Start-Sleep 1 } { $u = Lock V /force; "  demontage $u" }
$u = Lock V /force; Disk HOTE detach
New-Disk BITL 500 V; New-BitLocker -used; "  $(Wait-BitLocker 'FullyEncrypted*')"
$bitlocker = $true; Unplugged 'BitLocker' BITL { if ("$((Get-BitLockerVolume V:).LockStatus)" -eq 'Locked') { $u = Unlock bitlocker V; if ("$u" -ne '0') { "  deverrouillage $u" } }; Start-Sleep 1 } { }; $bitlocker = $false; Disk BITL detach
}
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
