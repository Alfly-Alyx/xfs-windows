# XFS on volumes that another program decrypts (VeraCrypt), then damaged XFS disks as Windows
# sees them. Only for a disposable machine in test mode, as administrator.
#   volumes.ps1 -Files directory -VeraCrypt VeraCrypt_Setup_x64.msi
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1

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
  $m = New-Object Threading.Mutex $true, $script:turn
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
$script:turn = 'Global\VolFormatOptimize-NoDisk'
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

Enable-Feature; $secret = ConvertTo-SecureString $pass -AsPlainText -Force
foreach ($x in 'tout le volume', 'espace utilise seulement') {
  Title "creation du volume BitLocker, $x"
  # exFAT writes its first sector again when it leaves: it must be gone before XFS is written
  $name = "BIT$($x.Length)"; "create vdisk file=$Files\$name.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', "format fs=$(if ($x -like 'espace*') { 'exfat' } else { 'ntfs' }) quick", 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null
  Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly:($x -like 'espace*') | Out-Null
  foreach ($i in 1..100) { $s = Get-BitLockerVolume V:; if ("$($s.VolumeStatus)" -like 'FullyEncrypted*' -and "$($s.ProtectionStatus)" -eq 'On') { break }; Start-Sleep 2 }
  Check 'chiffre' "$($s.VolumeStatus) $($s.ProtectionStatus)" 'FullyEncrypted* On'
  $disk = Number $name; $part = Get-Partition -DiskNumber $disk; $raw = "\\.\PhysicalDrive$disk"; $size = $part.Size - $part.Size % 65536; $script:turn = "Global\VolFormatOptimize-Disk$disk"; $bitlocker = $true
  Check 'verrouille' (Lock V) 0; $sum = [Raw]::Look($raw, $part.Offset, $size)[0]
  Check 'encore verrouille : pas de systeme de fichiers' "$((Get-Volume -DriveLetter V).FileSystem)$(Test-Path V:\)" 'False'
  Check 'verification refusee' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" V: f) '*ChkdskEx 0 *'; Check 'defragmentation refusee' (Defrag V: /O) '1, *'
  Check 'rien n''est ecrit' ([Raw]::Look($raw, $part.Offset, $size)[0] -eq $sum) True
  $places = [Raw]::Places($raw, $part.Offset)
  Volume "BitLocker, $x" bitlocker partition
  # it can move them into files of its own: the driver must find them there, and still write
  "  zones : $places puis $([Raw]::Places($raw, $part.Offset))"; Check 'ecriture permise' "$(& { Unlock bitlocker V | Out-Null; fsutil fsinfo volumeinfo V: })" '*Is ReadWrite*'
  Check 'zones reservees' "$(& { Unlock bitlocker V | Out-Null; $f = Get-Item V:\.bitlocker-reserved -Force; "$($f.Length) $($f.Attributes)" })" '* ReadOnly, Hidden, System'
  Remove-Item V:\.bitlocker-reserved -Force -EA 0; Check 'et protegees' (Test-Path V:\.bitlocker-reserved) True
  manage-bde -status V: | select -Last 12; Disk $name detach; $bitlocker = $false }

Title 'le meme disque formate plusieurs fois : XFS, NTFS, exFAT, FAT32'
"create vdisk file=$Files\TOUR.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 1
foreach ($turn in 1..4) { foreach ($fs in 'XFS', 'NTFS', 'XFS', 'exFAT', 'XFS', 'FAT32') {
  if ($fs -eq 'XFS') { $o = & $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' TOUR 4096 1 2>&1 } else { $o = cmd /c "format V: /FS:$fs /Q /Y /X /V:TOUR 2>&1" }
  $r = $LASTEXITCODE; Start-Sleep 1; $b = New-Object byte[] 5000000; (New-Object Random $turn).NextBytes($b); try { [IO.File]::WriteAllBytes('V:\essai', $b) } catch { "  $_" }
  Check "tour $turn" "$r $((New-Object IO.DriveInfo V).DriveFormat) $((Get-Item V:\essai -EA 0).Length)" "0 $fs 5000000"; if ($r) { "  $o" }
  if ($fs -eq 'XFS') { Disk TOUR detach; Start-Sleep 1; Disk TOUR attach; Start-Sleep 2; Check 'rebranche' "$((New-Object IO.DriveInfo V).DriveFormat) $((Get-Item V:\essai -EA 0).Length)" 'XFS 5000000' } } }
Disk TOUR detach

Title 'un dossier deplace dans lui-meme, par MoveFileEx : comme NTFS, et fichiers gardes'
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using System.Threading;
public static class Move {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool MoveFileExW(string a, string b, uint f);
  public static int Try(string a, string b) { return MoveFileExW(a, b, 0) ? 0 : Marshal.GetLastWin32Error(); }
  public static string Codes = "";
  // two directories go below each other at nearly the same moment: never both; returns "rounds, moved, both, lost"
  public static string Cross(string top, int rounds) {
    int moved = 0, both = 0, lost = 0; var codes = new System.Collections.Generic.SortedDictionary<string, int>(); var late = new Random(5);
    for (int i = 0; i < rounds; i++) {
      string r = top + @"\c" + i, a = r + @"\a", b = r + @"\b"; int x = -1, y = -1, wait = i % 4 == 0 ? 0 : late.Next(40000);
      foreach (var d in new[] { a, b }) { Directory.CreateDirectory(d + @"\s"); File.WriteAllText(d + @"\s\f", "x"); }
      using (var go = new Barrier(2)) {
        var t = new Thread(() => { go.SignalAndWait(); x = Try(a, b + @"\s\a"); }); t.Start(); go.SignalAndWait(); Thread.SpinWait(wait); y = Try(b, a + @"\s\b"); t.Join(); }
      string c = x + "/" + y; codes[c] = codes.ContainsKey(c) ? codes[c] + 1 : 1;
      if (x == 0 || y == 0) moved++; if (x == 0 && y == 0) both++;
      if (Directory.GetFiles(r, "f", SearchOption.AllDirectories).Length != 2) lost++; }
    Codes = ""; foreach (var c in codes) Codes += " " + c.Key + " x" + c.Value;
    return rounds + ", " + (moved > 0 ? "deplaces" : "aucun") + ", " + both + ", " + lost; } }
'@
function Moves($top) {
  New-Item -ItemType Directory "$top\Haut\sous\bas", "$top\vide" | Out-Null; foreach ($d in 'Haut', 'Haut\sous', 'Haut\sous\bas') { [IO.File]::WriteAllText("$top\$d\f", $d) }
  cmd /c "mklink /J $top\jonction $top\Haut\sous & mklink /D $top\lien Haut\sous & mklink /D $top\Haut\ici ." | Out-Null
  foreach ($to in 'Haut\n', 'Haut\sous\n', 'Haut\sous\bas\n', 'HAUT\SOUS\n', 'jonction\n', 'jonction\bas\n', 'lien\n', 'Haut\ici\n', 'Haut\sous\a|b', 'Haut\a?b', 'a|b') { "Haut vers $to = $([Move]::Try("$top\Haut", "$top\$to"))" }
  "haut vers Haut\sous\n = $([Move]::Try("$top\haut", "$top\Haut\sous\n"))"
  "fichiers = $(@('Haut\f', 'Haut\sous\f', 'Haut\sous\bas\f' | ? { Test-Path "$top\$_" }).Count)"
  "permis, bas vers Haut = $([Move]::Try("$top\Haut\sous\bas", "$top\Haut\bas"))"; "permis, Haut vers vide = $([Move]::Try("$top\Haut", "$top\vide\Haut"))"
  "refuse, vide vers vide\Haut\sous = $([Move]::Try("$top\vide", "$top\vide\Haut\sous\vide"))"; "fichiers ensuite = $(@('Haut\f', 'Haut\sous\f', 'Haut\bas\f' | ? { Test-Path "$top\vide\$_" }).Count)"
  "croises = $([Move]::Cross($top, 400))"; Write-Host "  croises, codes :$([Move]::Codes)" }
"create vdisk file=$Files\DANS.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 1
$ntfs = @(Moves 'V:\essai'); $ntfs | % { "  NTFS, $_" }
Check 'formatage' "$(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' DANS 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 1
$xfs = @(Moves 'V:\essai'); for ($i = 0; $i -lt $ntfs.Count; $i++) { $a, $b = $xfs[$i] -split ' = '; Check $a $b ($ntfs[$i] -split ' = ')[1] }
Check 'verification' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" V:) '*ChkdskEx 1 etat 0 *'; Disk DANS detach

Title 'vidages et demontages du volume pendant que des fichiers sont crees, renommes et supprimes'
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public static class Busy {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool FlushFileBuffers(SafeFileHandle h);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  static bool Same(byte[] b, int w, int n) { if (b.Length != 1 + n * 977 % 90000) return false; foreach (var x in b) if (x != (byte)(n * 7 + w)) return false; return true; }
  static volatile bool stop;
  // returns "files, refused, wrong"; dismount: the errors of the files are expected then
  public static string Run(string volume, string top, int seconds, bool dismount, out int turns) {
    int files = 0, errors = 0, wrong = 0; stop = false; turns = 0; var t = new Thread[4];
    for (int k = 0; k < t.Length; k++) { int w = k; t[k] = new Thread(() => {
      string d = top + @"\w" + w; int n = 0;
      for (; !stop; n++) try {
          Directory.CreateDirectory(d); var b = new byte[1 + n * 977 % 90000]; for (int i = 0; i < b.Length; i++) b[i] = (byte)(n * 7 + w);
          File.WriteAllBytes(d + @"\t" + n, b); File.Move(d + @"\t" + n, d + @"\f" + n); Interlocked.Increment(ref files);
          if (n >= 50) { if (!dismount && !Same(File.ReadAllBytes(d + @"\f" + (n - 50)), w, n - 50)) Interlocked.Increment(ref wrong); File.Delete(d + @"\f" + (n - 50)); }
        } catch (Exception) { Interlocked.Increment(ref errors); Thread.Sleep(5); }
      if (!dismount) for (int i = Math.Max(0, n - 50); i < n; i++) if (!Same(File.ReadAllBytes(d + @"\f" + i), w, i)) Interlocked.Increment(ref wrong); }); t[k].Start(); }
    for (var end = DateTime.Now.AddSeconds(seconds); DateTime.Now < end; ) {
      int n; bool ok;
      using (var v = CreateFileW(@"\\.\" + volume, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) ok = dismount ? DeviceIoControl(v, 0x90020, null, 0, null, 0, out n, IntPtr.Zero) : FlushFileBuffers(v);
      if (ok) turns++; if (dismount) Thread.Sleep(300); }
    stop = true; foreach (var x in t) x.Join();
    return files + ", " + errors + ", " + wrong; }
  // four files stay open and grow through the cache, then the volume is dismounted: all that was accepted must be there
  // share: the same files through the file sharing of Windows, which waits for each write
  public static string Accepted(string volume, string top, int turns, string share) {
    long writes = 0; int errors = 0, wrong = 0, late = 0; string first = "";
    for (int turn = 0; turn < turns; turn++) { var done = new long[4]; var t = new Thread[4]; int go = turn; bool down = false;
      for (int k = 0; k < 4; k++) { int w = k; t[k] = new Thread(() => { try { using (var f = new FileStream((share ?? top) + go + "-" + w, FileMode.Create, FileAccess.Write, FileShare.ReadWrite, 1, share == null ? FileOptions.None : FileOptions.WriteThrough))
          for (var b = new byte[share == null ? 3000 : 90000]; ; ) { for (int i = 0; i < b.Length; i++) b[i] = (byte)((done[w] + i) * 31 >> 3); bool after = Volatile.Read(ref down); f.Write(b, 0, b.Length); done[w] += b.Length; Interlocked.Increment(ref writes); if (after) { Interlocked.Increment(ref late); break; } } }
        catch (Exception e) { Interlocked.Increment(ref errors); lock (t) if (first == "") first = (e.HResult & 0xffff) + ""; } }); t[k].Start(); }
      Thread.Sleep(40 + turn * 7 % 150); int n;
      using (var v = CreateFileW(@"\\.\" + volume, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) if (!DeviceIoControl(v, 0x90020, null, 0, null, 0, out n, IntPtr.Zero)) return "demontage refuse " + Marshal.GetLastWin32Error();
      Volatile.Write(ref down, true); foreach (var x in t) x.Join();
      for (int k = 0; k < 4; k++) { string p = top + turn + "-" + k; byte[] b = File.Exists(p) ? File.ReadAllBytes(p) : new byte[0]; bool ok = b.Length == done[k]; for (long i = 0; ok && i < b.Length; i++) ok = b[i] == (byte)(i * 31 >> 3); if (!ok) { wrong++; Console.WriteLine("  {0} : {1} octets au lieu de {2}", p, b.Length, done[k]); } File.Delete(p); } }
    return writes + " ecritures, " + errors + " refus (erreur " + first + "), " + late + " acceptees apres, " + wrong + " fichiers faux"; } }
'@
"create vdisk file=$Files\VIDE.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 1
Check 'formatage' "$(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' VIDE 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 1
$n = 0; Check 'vidages : fichiers, refus, faux' ([Busy]::Run('V:', 'V:\vidages', 45, $false, [ref]$n)) '*, 0, 0'; Check 'vidages, nombre' ($n -gt 20) True; "  $n vidages"
$n = 0; "  demontages : fichiers, refus : $([Busy]::Run('V:', 'V:\demontages', 20, $true, [ref]$n))"; Check 'demontages, nombre' ($n -gt 10) True; "  $n demontages"
Check 'ecrit pendant un demontage force : accepte donc garde' ([Busy]::Accepted('V:', 'V:\garde', 60, [NullString]::Value)) '*, 240 refus *, 0 acceptees apres, 0 fichiers faux'
New-SmbShare essai V:\ -FullAccess "$env:USERDOMAIN\$env:USERNAME" | Out-Null
Check 'de meme par un partage' ([Busy]::Accepted('V:', 'V:\partage', 30, '\\localhost\essai\partage')) '*, 120 refus *, 0 acceptees apres, 0 fichiers faux'; Remove-SmbShare essai -Force
Check 'verification' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" V:) '*ChkdskEx 1 etat 0 *'; Disk VIDE detach

Title 'peripheriques gardes en memoire apres le demontage'
# mounts and dismounts several times; returns the number of devices that stay
function Kept($open, $close) {
  foreach ($i in 0..6) { & $open | Out-Host; Set-Content V:\tour $i; if ((Get-Content V:\tour) -ne "$i") { return "tour $i : volume absent" }; & $close | Out-Host; Start-Sleep 2; if (!$i) { $count = [Devices]::Count() } }
  Start-Sleep 3; [Devices]::Count() - $count }
$coffre = { $u = Unlock $Files\coffre.hc V }; $ferme = { $u = Lock V }
$xfs = Kept $coffre $ferme; & $coffre; "  $(cmd /c 'format V: /FS:NTFS /Q /Y 2>&1' | select -Last 1)"; & $ferme; $ntfs = Kept $coffre $ferme
"  VeraCrypt, 6 montages : XFS $xfs, NTFS $ntfs"; Check 'pas plus avec XFS qu''avec NTFS, VeraCrypt' ($xfs -is [int] -and $ntfs -is [int] -and $xfs -le [Math]::Max($ntfs, 0) + 1) True
"create vdisk file=$Files\TOURS.vhdx maximum=400 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
$branche = { Disk TOURS attach; foreach ($i in 1..20) { if (Test-Path V:\) { break }; Start-Sleep -Milliseconds 300 } }; $retire = { Disk TOURS detach }
& $retire; $ntfs = Kept $branche $retire; & $branche; Check 'formatage en XFS' "$(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' TOURS 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; & $retire; $xfs = Kept $branche $retire
"  disque branche et retire 6 fois : XFS $xfs, NTFS $ntfs"; Check 'pas plus avec XFS qu''avec NTFS, disque' ($xfs -is [int] -and $ntfs -is [int] -and $xfs -le [Math]::Max($ntfs, 0) + 1) True

Title 'partition LUKS : ignoree'
Disk LUKS attach; $l = Letter LUKS; $raw = "\\.\PhysicalDrive$(Number LUKS)"; $sum = [Raw]::Look($raw, $MiB, 320 * $MiB)[0]
Check 'pas de systeme de fichiers' "$((Get-Volume -DriveLetter $l -EA 0).FileSystem)$(Test-Path "${l}:\")" 'False'
Check 'verification refusee' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" "${l}:" f) '*ChkdskEx 0 *'; Check 'defragmentation refusee' (Defrag "${l}:" /O) '1, *'
Start-Sleep 5; Check 'rien n''est ecrit' ([Raw]::Look($raw, $MiB, 320 * $MiB)[0] -eq $sum) True; Disk LUKS detach

Title 'partition plus petite que le volume XFS'
Disk PETIT attach; $l = Letter PETIT; $raw = "\\.\PhysicalDrive$(Number PETIT)"; $sum = [Raw]::Look($raw, $MiB, 320 * $MiB)[0]
Check 'ecriture refusee' $(try { [IO.File]::WriteAllText("${l}:\apres", 'x'); 'ecrit' } catch { 'refus' }) refus; Check 'etat, rien a reparer' (State $l) sain
foreach ($m in '', 'f') { Check "verification $m refusee" (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" "${l}:" $m) '*ChkdskEx 0 *' }
Check 'defragmentation refusee' (Defrag "${l}:" /O) '[14], *'
Start-Sleep 5; Check 'rien n''est ecrit' ([Raw]::Look($raw, $MiB, 320 * $MiB)[0] -eq $sum) True; Disk PETIT detach
Title 'partition plus grande que le volume XFS'
Disk GRAND attach; $l = Letter GRAND; $raw = "\\.\PhysicalDrive$(Number GRAND)"; $sum = [Raw]::Look($raw, 321 * $MiB, 80 * $MiB)[0]; $size = (New-Object IO.DriveInfo $l).TotalSize
$b = New-Object byte[] 200000000; (New-Object Random 7).NextBytes($b); [IO.File]::WriteAllBytes("${l}:\plein", $b); Write-VolumeCache $l
Check 'taille du volume' ($size -gt 250 * $MiB -and $size -le 320 * $MiB -and (New-Object IO.DriveInfo $l).TotalSize -eq $size) True
Disk GRAND detach; Disk GRAND attach; $l = Letter GRAND; Check 'fichier relu' (Get-Item "${l}:\plein").Length 200000000
Check 'verification' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" "${l}:") '*ChkdskEx 1 etat 0 *'
Check 'rien apres XFS' ([Raw]::Look($raw, 321 * $MiB, 80 * $MiB)[0] -eq $sum) True; Disk GRAND detach

# what Explorer hears: the medium left (c1), then came back (c0)
Add-Type -ReferencedAssemblies System.Windows.Forms -TypeDefinition @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Threading; using System.Windows.Forms; using Microsoft.Win32.SafeHandles;
public class Heard : NativeWindow {
  [DllImport("user32.dll", SetLastError = true)] static extern IntPtr RegisterDeviceNotificationW(IntPtr w, byte[] filter, int flags);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  static List<string> all = new List<string>();
  protected override void WndProc(ref Message m) { if (m.Msg == 0x219 && (int)m.WParam == 0x8006 && Marshal.ReadInt32(m.LParam, 4) == 6) { var g = new byte[16]; Marshal.Copy(m.LParam + 32, g, 0, 16); lock (all) all.Add(new Guid(g).ToString()); } base.WndProc(ref m); }
  public static bool Any() { lock (all) return all.Count > 0; }
  public static string Get() { lock (all) { int left = 0, back = 0; foreach (var g in all) { if (g.StartsWith("d07433c1")) left++; if (g.StartsWith("d07433c0")) back++; } all.Clear(); return "parti " + left + ", revenu " + back; } }
  public static void Listen(string letter) { var ready = new ManualResetEvent(false); string error = ""; var t = new Thread(() => { var w = new Heard(); w.CreateHandle(new CreateParams()); using (var h = CreateFileW(@"\\.\" + letter + ":", 0x80, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
      var f = new byte[56]; f[0] = 56; f[4] = 6; BitConverter.GetBytes(h.DangerousGetHandle().ToInt64()).CopyTo(f, 16); if (RegisterDeviceNotificationW(w.Handle, f, 0) == IntPtr.Zero) error = "erreur " + Marshal.GetLastWin32Error(); } ready.Set(); Application.Run(); GC.KeepAlive(w); }); t.IsBackground = true; t.SetApartmentState(ApartmentState.STA); t.Start(); ready.WaitOne(); if (error != "") throw new Exception(error); } }
'@
function Alert { $w = Get-Date; $p = [Diagnostics.Process]::Start("$env:ProgramFiles\XFS for Windows\xfsalert.exe", '/NOW'); $end = $p.WaitForExit(20000); $c = $(if ($end) { $p.ExitCode } else { $p.Kill(); 0 }); "xfsalert : fini $end, $($c -band 255) volumes XFS, $(($c -shr 8) -band 255) signales, erreur $($c -shr 16), $([int]((Get-Date) - $w).TotalMilliseconds) ms" }
'DOSSIER', 'RACINE' | % { Copy-Item $Files\$_.vhdx $Files\CHK$_.vhdx }
foreach ($name in 'DOSSIER', 'RACINE') {
  Title "disque abime $name, signale a Windows"
  $t = Get-Date; Disk $name attach; $l = Letter $name; [Heard]::Listen($l); $r = Get-Date; Get-ChildItem "${l}:\bad" -EA 0 | Out-Null
  Check 'etat' (State $l) abime; Start-Sleep 5; $e = Events55 $t; Check 'evenement 55, une seule fois' $e.Count 1
  "  branche $($t.ToString('HH:mm:ss.f')) ; dossier lu $($r.ToString('HH:mm:ss.f')) ; evenement 55 $($e | % { $_.TimeCreated.ToString('HH:mm:ss.f') })"
  Check 'signale en moins de 2 secondes' (!!$e -and ($e[0].TimeCreated - $r).TotalSeconds -lt 2) True
  # the root: damaged at the mount already, Windows looks by itself
  Check 'alerte pendant l''usage' ([Heard]::Get()) $(if ($name -eq 'DOSSIER') { 'parti 1, revenu 1' } else { 'parti 0, revenu 0' })
  "  ${l}: $((New-Object IO.DriveInfo $l).DriveType) $(try { (New-Object IO.DriveInfo $l).DriveFormat } catch { "$_" }) ; explorer : $(@(Get-Process explorer -EA 0).Count) ; $(Alert)"; foreach ($i in 1..10) { Start-Sleep 1; if ([Heard]::Any()) { Start-Sleep 1; break } }; "  apres $i s"; $h = [Heard]::Get(); Check 'alerte a l''ouverture de session' $h 'parti 1, revenu 1'; if ($h -ne 'parti 1, revenu 1') { "  encore une fois : $(Alert)"; Start-Sleep 5; "  $([Heard]::Get())" }
  Check 'toujours la, meme lettre' "$(Letter $name) $(State $l)" "$l abime"
  Check 'reparation par Windows (fmifs)' (Uxfs fmifs $l) '*fin 1*'; Check 'etat' (State $l) sain
  Check 'fichier retrouve' @(Get-ChildItem "${l}:\" -Recurse -File -EA 0 | ? { (Get-Content $_.FullName -TotalCount 1) -eq 'good' }).Count 1; Disk $name detach
}
# chkdsk.exe of Windows, through the uraw.dll of VolFormat
function Chkdsk { $o = @(cmd /c "echo n| chkdsk $args 2>&1") | ? { "$_".Trim() }; $code = $LASTEXITCODE; $o | select -First 3 | % { Write-Host "  $_" }; $o | select -Last 3 | % { Write-Host "  $_" }; $code }
$vfkey = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\VolFormat'; $entry = 'HKLM:\SOFTWARE\VolFormat\FileSystems\XFS', 'HKLM:\SOFTWARE\VolFormat\Checkers\XFS'
function Version { "$((Get-ItemProperty $vfkey -EA 0).DisplayVersion)" }
function Entries { "$(@($entry | ? { Test-Path $_ }).Count)" }
function Uraw { "$((Get-Item C:\Windows\System32\uraw.dll -EA 0).VersionInfo.ProductName)" }
Title 'chkdsk de Windows sur un volume XFS'
Check 'sans VolFormat : ni inscription, ni uraw.dll' "$(Version) $(Entries) $(Uraw)" ' 0 '
curl.exe -sfL --retry 5 -o vf.exe https://github.com/Alfly-Alyx/VolFormat-windows/releases/download/v1.1/VolFormat-setup.exe
Check 'VolFormat 1.1' (Get-FileHash vf.exe).Hash cd63ab86bc045abc18fac3c3b4c89a22dec5d07de55866503b1b6a923e92e166; Start-Process .\vf.exe /S -Wait
Check 'XFS dans VolFormat, commande du README' (Steps $kit 1) 0; Check 'version, inscriptions, uraw.dll' "$(Version) $(Entries) $(Uraw)" '1.1 2 VolFormat'
$c = Get-ItemProperty $entry[1]; Check 'bibliotheque' "$($c.Library) $(Test-Path $c.Library) $($c.Signatures)" '*uxfs.dll True 0:58465342'
"create vdisk file=$Files\SAIN.vhdx maximum=400 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
Check 'NTFS : toujours la verification de Windows' (Chkdsk V:) 0
Check 'formatage en XFS' "$(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' SAIN 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Copy-Item C:\Windows\System32\drivers\ntfs.sys V:\f; $h = Sha V:\f
Check 'volume sain' (Chkdsk V:) 0; Check 'volume sain, /f' (Chkdsk V: /f) 0
$f = [IO.File]::OpenRead('V:\f'); Check 'volume utilise, /f : refuse' (Chkdsk V: /f) 3; $f.Close()
Check 'fichier intact' ((Sha V:\f) -eq $h) True; Disk SAIN detach
foreach ($name in 'CHKDOSSIER', 'CHKRACINE') {
  Disk $name attach; $l = Letter $name; Get-ChildItem "${l}:\bad" -EA 0 | Out-Null; $raw = "\\.\PhysicalDrive$(Number $name)"; foreach ($i in 1..20) { if (Test-Path -LiteralPath "${l}:\System Volume Information\WPSettings.dat") { break }; Start-Sleep 1 }; Start-Sleep 3   # Windows adds its folder to every new volume
  # a check locks the volume: the driver then saves its journal and the counters of the first block, nothing else may change
  $p = (Get-Partition -DiskNumber (Number $name) | ? DriveLetter | select -First 1); $was = [Raw]::Pieces($raw, $p.Offset, $p.Size); $log = [Raw]::Journal($raw, $p.Offset)
  Check "$name, lecture seule : degats trouves" (Chkdsk "${l}:") 3; $now = [Raw]::Pieces($raw, $p.Offset, $p.Size); $new = @(0..($was.Count - 1) | ? { $was[$_] -ne $now[$_] } | % { $_ * 65536L }); "  change : $new ; journal $log"
  Check 'rien n''est ecrit hors du journal' @($new | ? { $_ -and ($_ + 65535 -lt $log[0] -or $_ -ge $log[1]) }).Count 0; Check 'etat' (State $l) abime
  Check "$name, /f : repare" (Chkdsk "${l}:" /f) 1; Check 'etat' (State $l) sain; Check 'ensuite' (Chkdsk "${l}:") 0
  Check 'fichier retrouve' @(Get-ChildItem "${l}:\" -Recurse -File -EA 0 | ? { (Get-Content $_.FullName -TotalCount 1) -eq 'good' }).Count 1; Disk $name detach }
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
