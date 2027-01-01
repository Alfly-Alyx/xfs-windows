# Takes the place of go.ps1 in tests/vm/sleep.sh with COUPE=verrou: XFS under BitLocker is made larger by
# diskpart, and the power goes off, or the USB disk is unplugged: before BitLocker has declared the new room
# encrypted, after that but before XFS grows, while XFS grows. Then a normal restart. One disk for each case.
. C:\t\note.ps1
trap { Note "ECHEC $_"; continue }
function Verdict($ok, $what) { if ($ok) { Note "OK $what" } else { Note "ECHEC $what" } }
Add-Type -TypeDefinition @'
using System; using System.Text; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Probe {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  static string Call(string name, uint access, uint code, byte[] i, byte[] o, out int n) {
    n = 0; using (var h = CreateFileW(name, access, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
      if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
      return DeviceIoControl(h, code, i, i == null ? 0 : i.Length, o, o == null ? 0 : o.Length, out n, IntPtr.Zero) ? "0" : "" + Marshal.GetLastWin32Error(); } }
  public static string Mode(int m) { int n; return Call(@"\\?\GLOBALROOT\Xfs", 0x80, 0x93DC4, BitConverter.GetBytes(m), null, out n); }
  public static string Log() { int n; var o = new byte[262144]; var r = Call(@"\\?\GLOBALROOT\Xfs", 0x80, 0x93DC0, null, o, out n); return r == "0" ? Encoding.ASCII.GetString(o, 0, n) : "journal : " + r; }
}
'@
# mode of the driver, line of its log to wait for, milliseconds after it
$slow = 300 * 256
$cases = [ordered]@{ 'temoins ecrits' = @(3, 'BitLocker attend', 0); 'temoins ecrits, plus tard' = @(3, 'BitLocker attend', 2500); 'BitLocker finit' = @(3, 'BitLocker attend', 4000); 'place chiffree, XFS pas agrandi' = @(1, 'place chiffree', 0)
  'XFS grandit, debut' = @($slow, 'place chiffree', 500); 'XFS grandit, milieu' = @($slow, 'place chiffree', 2000); 'XFS grandit, fin' = @($slow, 'place chiffree', 4000)
  'USB, temoins ecrits' = @(3, 'BitLocker attend', 0); 'USB, place chiffree, XFS pas agrandi' = @(1, 'place chiffree', 0); 'USB, XFS grandit' = @($slow, 'place chiffree', 1500); 'redemarrage normal' = @(0, 'XFS agrandi', 0) }
$names = @($cases.Keys); $cuts = 7; $pass = 'essai-xfs-essai-xfs-essai'; $secret = ConvertTo-SecureString $pass -AsPlainText -Force
$step = [int](Get-Content C:\t\etape -EA 0)
# Windows stopped, or the host stopped it because it did not answer any more: why, which threads wait, and where?
if (Test-Path C:\Windows\MEMORY.DMP) {
  Note "copie de la memoire : $((Get-Item C:\Windows\MEMORY.DMP).Length)"
  if (!(Test-Connection 10.0.2.2 -Count 1 -Quiet)) { Note 'HOTE reseau'; Stop-Computer -Force; exit }
  [Net.ServicePointManager]::SecurityProtocol = 'Tls12'; $kd = 'C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\kd.exe'; Start-Sleep 15
  Invoke-Expression (New-Object Net.WebClient).DownloadString('https://community.chocolatey.org/install.ps1') *>&1 | Out-Null
  Note "$((& C:\ProgramData\chocolatey\bin\choco.exe install windows-sdk-10-version-2004-windbg -y --no-progress 2>&1 | select -Last 3) -join ' ')"; Note "kd : $(Test-Path $kd)"
  $k = Start-Process $kd '-z C:\Windows\MEMORY.DMP -y srv*C:\symboles*https://msdl.microsoft.com/download/symbols -c "lm m xfsfsd; lm m nt; !analyze -v; kv; !stacks 2 xfsfsd; !stacks 2 fvevol; !locks; !running -it; q"' -RedirectStandardOutput C:\t\pile.txt -NoNewWindow -PassThru
  # the output as it comes: the host stops a machine that says nothing
  $shown = 0; foreach ($i in 1..100) { $over = $k.WaitForExit(15000); $all = @(Get-Content C:\t\pile.txt | ? { $_.Trim() -and $_ -notmatch '^\*\*\*' }); $new = @($all | select -Skip $shown); $shown = $all.Count
    if ($new.Count) { for ($n = 0; $n -lt $new.Count; $n += 40) { Note ("PILE`n" + ($new[$n..($n + 39)] -join "`n")) } } elseif ($i % 8 -eq 0) { Note "  kd travaille, $($i * 15) s, $((Get-ChildItem C:\symboles -Recurse -File -EA 0 | measure Length -Sum).Sum) octets de symboles" }
    if ($over) { break } }; if (!$over) { $k.Kill() }
  Remove-Item C:\Windows\MEMORY.DMP }
if (!$step) {
  Set-Content C:\t\etape 1; Note "$(bcdedit /set '{default}' recoveryenabled no) $(bcdedit /set '{default}' bootstatuspolicy ignoreallfailures)"; 'san policy=OnlineAll' | Set-Content C:\t\dp.txt; diskpart /s C:\t\dp.txt | Out-Null
  Get-Disk | ? IsOffline | % { Set-Disk $_.Number -IsOffline $false }; Get-Disk | ? IsReadOnly | % { Set-Disk $_.Number -IsReadOnly $false }
  $k = 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'; Set-ItemProperty $k CrashDumpEnabled 2; Set-ItemProperty $k NMICrashDump 1; Set-ItemProperty $k AutoReboot 1; Set-ItemProperty $k AlwaysKeepMemoryDump 1
  Note "BitLocker : $((Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools).ExitCode)"
  . C:\t\install.ps1; $r = Steps 'C:\t\XFS for Windows' 0; Verdict ($r -eq 0) "installation, commandes du README : $r"
  Restart-Computer -Force; exit }
Import-Module BitLocker -EA 0
function Find($n) { foreach ($i in 1..40) { $script:d = Get-Disk | ? { "$($_.SerialNumber)".Trim() -match "COUPE$n(\D|$)" } | select -First 1
    if ($d) { if ($d.IsOffline) { Set-Disk $d.Number -IsOffline $false }; if ($d.IsReadOnly) { Set-Disk $d.Number -IsReadOnly $false }; $script:p = Get-Partition -DiskNumber $d.Number -EA 0 | select -First 1; $script:l = $p.DriveLetter; if ("$l" -match '[A-Z]') { return }
      if ($p -and $i -gt 5) { Add-PartitionAccessPath -InputObject $p -AssignDriveLetter -EA 0 } }; Start-Sleep 1 }; Note "ECHEC disque $n absent" }
function Wrong { $n = 0; foreach ($line in Get-Content C:\t\verrou.sum) { $s, $f = $line -split '  ', 2; if ((Get-FileHash -LiteralPath "${l}:\$f" -EA 0).Hash -ne $s) { $n++ } }; $n }
function Mib { [Math]::Round((New-Object IO.DriveInfo "$l").TotalSize / 1MB, 1) }
function Checked { "$(@(& C:\t\uxfs_test.exe 'C:\Program Files\XFS for Windows\uxfs.dll' "${l}:" 2>&1) | select -Last 1)" }
function Dirty { "$(fsutil dirty query "${l}:")" -notmatch 'NOT Dirty' }
function State { $v = Get-BitLockerVolume "${l}:" -EA 0; "$($v.VolumeStatus) $($v.ProtectionStatus) $($v.EncryptionPercentage) % $($v.LockStatus)" }
function Ask($what) { "select volume $l", $what | Set-Content C:\t\dp.txt; $o = diskpart /s C:\t\dp.txt; "$LASTEXITCODE : $(@($o | ? { "$_".Trim() } | select -Last 2) -join ' | ')" }
function Open-It($with) { if ((State) -like '*Locked' -and (State) -notlike '*Unlocked') { $null = if ($with -eq 'cle') { Unlock-BitLocker "${l}:" -RecoveryPassword (Get-Content "C:\t\cle$n") -EA Continue } else { Unlock-BitLocker "${l}:" -Password $secret -EA Continue }; Start-Sleep 3 } }
function Make($n) { Find $n; Format-Volume -DriveLetter $l -FileSystem NTFS -Confirm:$false | Out-Null
  Enable-BitLocker "${l}:" -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly -WarningAction SilentlyContinue | Out-Null
  ((Add-BitLockerKeyProtector "${l}:" -RecoveryPasswordProtector -WarningAction SilentlyContinue).KeyProtector | ? RecoveryPassword | select -First 1).RecoveryPassword | Set-Content "C:\t\cle$n"
  foreach ($i in 1..90) { if ((State) -like 'FullyEncrypted*') { break }; Start-Sleep 1 }
  $f = & C:\t\volfmt_test.exe 'C:\Program Files\XFS for Windows\xfsfmt.dll' "\??\${l}:" VERROU 4096 1 2>&1; Start-Sleep 2; Copy-Item C:\t\source\* "${l}:\"; Write-VolumeCache $l
  Verdict ((New-Object IO.DriveInfo "$l").DriveFormat -eq 'XFS' -and (Wrong) -eq 0 -and (State) -like 'FullyEncrypted On*') "disque $n, lettre $l, pret : $(Mib) Mio, $(State), $f" }
# makes the volume larger and comes back at the wanted moment
function Grow($n) { Find $n; Open-It; $mode, $want, $ms = $cases[$names[$n - 1]]; $null = [Probe]::Mode($mode); $null = [Probe]::Log(); $script:log = ''; $script:before = Mib
  "select volume $l", 'extend' | Set-Content C:\t\dp.txt; Start-Process diskpart '/s C:\t\dp.txt' -RedirectStandardOutput C:\t\extend.txt -WindowStyle Hidden
  foreach ($i in 1..1500) { $script:log += [Probe]::Log(); if ($log -match $want) { break }; Start-Sleep -Milliseconds 20 }
  if ($log -notmatch $want) { Note "ECHEC $($names[$n - 1]) : jamais [$want] ; $(Get-Content C:\t\extend.txt)" }; Start-Sleep -Milliseconds $ms }
function Seen { (@($log -split "`n" | ? { $_ -match 'driver' } | % { ($_ -replace '^.*driver ' -replace ' = 0+$').Trim() } | select -Unique) -join ' ; ') }
# the volume as it came back: the files, the end of the operation, then the new room filled, locked, unlocked
function Sound($n) { $what = $names[$n - 1]; Find $n; $s = State; Open-It; $w = Wrong; $k = Checked
  Verdict ((New-Object IO.DriveInfo "$l").DriveFormat -eq 'XFS' -and $w -eq 0 -and !(Dirty) -and $k -like '*ChkdskEx 1 etat 0 *') "$what : ensuite $s puis $(State), partition $($p.Size / 1MB) Mio, XFS $(Mib) Mio, fichiers abimes $w, $k"
  foreach ($i in 1..60) { if ((State) -notlike '*InProgress*') { break }; Start-Sleep 1 }; $s = State
  if ((Mib) -lt $p.Size / 1MB - 90) { $r = Ask 'extend filesystem' } else { $r = Ask 'extend' }; foreach ($i in 1..40) { if ((Mib) -gt 500) { break }; Start-Sleep 1 }; Find $n
  Verdict ((Mib) -gt 500 -and (Wrong) -eq 0) "$what : terminer l'operation : $r ; partition $($p.Size / 1MB) Mio, XFS $(Mib) Mio, $s puis $(State)"
  $b = New-Object byte[] (32MB); $sums = @(); for ($i = 0; (New-Object IO.DriveInfo "$l").TotalFreeSpace -gt 50MB; $i++) { $random.NextBytes($b); [IO.File]::WriteAllBytes("${l}:\plein$i", $b); $sums += (Get-FileHash "${l}:\plein$i").Hash }
  Write-VolumeCache $l; Lock-BitLocker "${l}:" -ForceDismount | Out-Null; Open-It 'cle'; $x = 0; for ($i = 0; $i -lt $sums.Count; $i++) { if ((Get-FileHash "${l}:\plein$i" -EA 0).Hash -ne $sums[$i]) { $x++ } }
  $w = Wrong; $k = Checked; Verdict ($w -eq 0 -and $x -eq 0 -and $k -like '*ChkdskEx 1 etat 0 *' -and (State) -like 'FullyEncrypted On*') "$what : place ajoutee remplie ($($sums.Count) fichiers), cle de recuperation : abimes $w et $x, $(State), $k" }
$random = New-Object Random 7
if ($step -eq 1) { mkdir C:\t\source | Out-Null; foreach ($i in 1..100) { $b = New-Object byte[] ($random.Next(1, 300000)); $random.NextBytes($b); [IO.File]::WriteAllBytes("C:\t\source\f$i", $b) }
  $b = New-Object byte[] 40MB; $random.NextBytes($b); [IO.File]::WriteAllBytes('C:\t\source\grand', $b); Get-ChildItem C:\t\source | % { "$((Get-FileHash $_.FullName).Hash)  $($_.Name)" } | Set-Content C:\t\verrou.sum
  foreach ($n in 1..$cuts + 11) { Make $n } } else { $n = $step - 1; if ($n -le $cuts) { Sound $n } }
if ($step -le $cuts) { $n = $step; Set-Content C:\t\etape ($step + 1); Write-VolumeCache C -EA 0; Grow $n; Note "HOTE couper $n, $($names[$n - 1]) ; avant $before Mio, maintenant $(Mib) ; $(Seen)"; Start-Sleep 60; Note 'ECHEC pas de coupure'; Restart-Computer -Force; exit }
if ($step -eq $cuts + 1) {
  foreach ($n in 8..10) { Note "HOTE usb brancher $n"; Make $n; Grow $n; Note "HOTE usb arracher $n"; Start-Sleep 12; $null = [Probe]::Mode(0); Note "arrachage $n : $(Seen) ; diskpart : $(@(Get-Content C:\t\extend.txt | ? { $_.Trim() } | select -Last 1))"; Get-Process diskpart -EA 0 | Stop-Process -Force
    Note "HOTE usb brancher $n"; Start-Sleep 5; Sound $n; Write-VolumeCache $l -EA 0; Start-Sleep 1; Note "HOTE usb arracher $n"; Start-Sleep 4 }
  $n = 11; Grow $n; Start-Sleep 3; Verdict ((Mib) -gt 500 -and (Wrong) -eq 0 -and (State) -like 'FullyEncrypted On*') "redemarrage normal, avant : $(Mib) Mio, $(State)"; Set-Content C:\t\etape ($step + 1); Restart-Computer -Force; exit }
$n = 11; Sound $n
Note "arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump\*.dmp -EA 0).Count)"; Note 'FIN'; Stop-Computer -Force
