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

Title 'peripheriques gardes en memoire apres le demontage'
# mounts and dismounts several times; returns the number of devices that stay
function Kept($open, $close) {
  foreach ($i in 0..6) { & $open; Set-Content V:\tour $i; if ((Get-Content V:\tour) -ne "$i") { return "tour $i : volume absent" }; & $close; Start-Sleep 2; if (!$i) { $count = [Devices]::Count() } }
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
  public static string Get() { lock (all) { int left = 0, back = 0; foreach (var g in all) { if (g.StartsWith("d07433c1")) left++; if (g.StartsWith("d07433c0")) back++; } all.Clear(); return "parti " + left + ", revenu " + back; } }
  public static void Listen(string letter) { var ready = new ManualResetEvent(false); string error = ""; var t = new Thread(() => { var w = new Heard(); w.CreateHandle(new CreateParams()); using (var h = CreateFileW(@"\\.\" + letter + ":", 0x80, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
      var f = new byte[56]; f[0] = 56; f[4] = 6; BitConverter.GetBytes(h.DangerousGetHandle().ToInt64()).CopyTo(f, 16); if (RegisterDeviceNotificationW(w.Handle, f, 0) == IntPtr.Zero) error = "erreur " + Marshal.GetLastWin32Error(); } ready.Set(); Application.Run(); }); t.IsBackground = true; t.SetApartmentState(ApartmentState.STA); t.Start(); ready.WaitOne(); if (error != "") throw new Exception(error); } }
'@
'DOSSIER', 'RACINE' | % { Copy-Item $Files\$_.vhdx $Files\CHK$_.vhdx }
foreach ($name in 'DOSSIER', 'RACINE') {
  Title "disque abime $name, signale a Windows"
  $t = Get-Date; Disk $name attach; $l = Letter $name; [Heard]::Listen($l); $r = Get-Date; Get-ChildItem "${l}:\bad" -EA 0 | Out-Null
  Check 'etat' (State $l) abime; Start-Sleep 5; $e = Events55 $t; Check 'evenement 55, une seule fois' $e.Count 1
  "  branche $($t.ToString('HH:mm:ss.f')) ; dossier lu $($r.ToString('HH:mm:ss.f')) ; evenement 55 $($e | % { $_.TimeCreated.ToString('HH:mm:ss.f') })"
  Check 'signale en moins de 2 secondes' (!!$e -and ($e[0].TimeCreated - $r).TotalSeconds -lt 2) True
  # the root: damaged at the mount already, Windows looks by itself
  Check 'alerte pendant l''usage' ([Heard]::Get()) $(if ($name -eq 'DOSSIER') { 'parti 1, revenu 1' } else { 'parti 0, revenu 0' })
  Start-Process "$env:ProgramFiles\XFS for Windows\xfsalert.exe" /NOW -Wait; Start-Sleep 2; Check 'alerte a l''ouverture de session' ([Heard]::Get()) 'parti 1, revenu 1'
  Check 'toujours la, meme lettre' "$(Letter $name) $(State $l)" "$l abime"
  Check 'reparation par Windows (fmifs)' (Uxfs fmifs $l) '*fin 1*'; Check 'etat' (State $l) sain
  Check 'fichier retrouve' @(Get-ChildItem "${l}:\" -Recurse -File -EA 0 | ? { (Get-Content $_.FullName -TotalCount 1) -eq 'good' }).Count 1; Disk $name detach
}
# chkdsk.exe of Windows, through the uraw.dll of VolFormat
function Chkdsk { $o = @(cmd /c "echo n| chkdsk $args 2>&1") | ? { "$_".Trim() }; $code = $LASTEXITCODE; $o | select -First 3 | % { Write-Host "  $_" }; $o | select -Last 3 | % { Write-Host "  $_" }; $code }
$vfkey = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\VolFormat'; $entry = 'HKLM:\SOFTWARE\VolFormat\FileSystems\XFS', 'HKLM:\SOFTWARE\VolFormat\Checkers\XFS'
function Version { "$((Get-ItemProperty $vfkey -EA 0).DisplayVersion)" }
function Entries { "$(@($entry | ? { Test-Path $_ }).Count)" }
function Setup { (Start-Process $Files\XFS-for-Windows-setup.exe /S -Wait -PassThru).ExitCode }
function Uraw { "$((Get-Item C:\Windows\System32\uraw.dll -EA 0).VersionInfo.ProductName)" }
$vfexe = "$env:ProgramFiles\VolFormat\VolFormat.exe"
Title 'chkdsk de Windows sur un volume XFS'
Check 'VolFormat, absent avant, installe' (Version) 1.1; Check 'inscriptions' (Entries) 2; Check 'uraw.dll' (Uraw) VolFormat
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

Title 'installation avec VolFormat plus recent, plus ancien, absent'
$hosts = 'C:\Windows\System32\drivers\etc\hosts'; $text = [IO.File]::ReadAllText($hosts)
function Offline($on) { [IO.File]::WriteAllText($hosts, $(if ($on) { "$text`r`n127.0.0.1 github.com`r`n" } else { $text })); ipconfig /flushdns | Out-Null; Start-Sleep 1 }
function Remove-VolFormat { $u = (Get-ItemProperty $vfkey).UninstallString.Trim('"'); Copy-Item $u vfu.exe; Start-Process .\vfu.exe "/S _?=$(Split-Path $u)" -Wait; Remove-Item $entry -Recurse -EA 0 }
$h = (Get-FileHash $vfexe).Hash; Set-ItemProperty $vfkey DisplayVersion 9.9; Remove-Item $entry -Recurse
Check 'plus recent : installation' (Setup) 0; Check 'version laissee en place' "$(Version) $((Get-FileHash $vfexe).Hash -eq $h)" '9.9 True'; Check 'inscriptions' (Entries) 2
Set-ItemProperty $vfkey DisplayVersion 1.1; Remove-VolFormat; Check 'retire' "$(Version)$(Uraw)" ''
curl.exe -sfL --retry 5 -o vf10.exe https://github.com/Alfly-Alyx/VolFormat/releases/download/v1.0/VolFormat-setup.exe
Check 'VolFormat 1.0' (Get-FileHash vf10.exe).Hash 69f4bf2d9d78a44d8373d0176cd59d85a88006e93077f7fef39a2a2bcd84d0ea; Start-Process .\vf10.exe /S -Wait; Check 'plus ancien' (Version) 1.0
Offline $true; Check 'plus ancien, hors ligne : installation' (Setup) 0; Check 'version gardee, inscriptions' "$(Version) $(Entries)" '1.0 2'
Offline $false; Check 'plus ancien, en ligne : installation' (Setup) 0; Check 'mis a jour, inscriptions' "$(Version) $(Entries) $(Uraw)" '1.1 2 VolFormat'
# the window: driver always, VolFormat on demand
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes; $any = [Windows.Automation.TreeScope]::Descendants
function Part($p, $name) { foreach ($i in 1..60) { $p.Refresh(); if ($p.MainWindowHandle -ne 0) { $e = [Windows.Automation.AutomationElement]::FromHandle($p.MainWindowHandle).FindFirst($any, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), $name)); if ($e) { return $e } }; Start-Sleep 1 } }
function Press($e) { $e.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke() }
Remove-VolFormat; $p = Start-Process $Files\XFS-for-Windows-setup.exe -PassThru; $box = Part $p 'VolFormat (formatting utility)'; $toggle = $box.GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern); Start-Sleep 2; Picture INSTALLATION
Check 'fenetre : titre, pilote grise, VolFormat coche' "$($p.MainWindowTitle), $((Part $p 'Driver').Current.IsEnabled), $($toggle.Current.ToggleState)" 'XFS for Windows 0.2.0*, False, On'
$toggle.Toggle(); Press (Part $p 'Install'); foreach ($i in 1..60) { $close = Part $p 'Close'; if ($close.Current.IsEnabled) { break }; Start-Sleep 1 }; Press $close; [void]$p.WaitForExit(20000)
Check 'VolFormat decoche : code, ni version ni inscription' "$($p.ExitCode) $(Version)$(Entries)" '0 0'
Check 'VolFormat decoche, apres une installation complete' "$(Setup) $(Entries) $((Start-Process $Files\XFS-for-Windows-setup.exe '/S /VOLFORMAT=0' -Wait -PassThru).ExitCode) $(Version) $(Entries)" '0 2 0 1.1 0'
Remove-VolFormat; Offline $true; Check 'absent, hors ligne : installation' (Setup) 0; Check 'pas d''inscription' "$(Version)$(Entries)" 0; Check 'driver' (Get-Service xfsfsd).Status Running
Offline $false; Check 'absent, en ligne : installation' (Setup) 0; Check 'installe, inscriptions' "$(Version) $(Entries) $(Uraw)" '1.1 2 VolFormat'
Disk SAIN attach; $l = Letter SAIN; Check 'chkdsk apres toutes ces installations' (Chkdsk "${l}:") 0; Disk SAIN detach
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
