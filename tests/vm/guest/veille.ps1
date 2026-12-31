# Takes the place of go.ps1 in tests/vm/sleep.sh: a LUKS volume when Windows hibernates and sleeps.
. C:\t\note.ps1
trap { Note "ECHEC $_"; continue }
function Verdict($ok, $what) { if ($ok) { Note "OK $what" } else { Note "ECHEC $what" } }
$turn = [int](Get-Content C:\t\commence -EA 0)
if ($turn) {
  Note "Windows a redemarre au lieu de se reveiller, essai $turn"
  Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Boot', 'Microsoft-Windows-Kernel-Power', 'Microsoft-Windows-WER-SystemErrorReporting', 'EventLog' } -MaxEvents 40 -EA 0 | ? { $_.TimeCreated -gt (Get-Date).AddMinutes(-15) } | % { Note "  $($_.TimeCreated.ToString('HH:mm:ss')) $($_.ProviderName -replace '.*-') $($_.Id) $(("$($_.Message)" -replace '\s+', ' ') -replace '^(.{170}).*', '$1')" }
  if ($turn -ge 3) { Note 'ECHEC pas de reveil en trois essais'; Note 'FIN'; Stop-Computer -Force; exit } }
Set-Content C:\t\commence ($turn + 1)
if (!$turn) {
$p = Start-Process C:\t\XFS-for-Windows-setup.exe /S -Wait -PassThru; Verdict ($p.ExitCode -eq 0) "programme d'installation : code $($p.ExitCode)" }
$exe = 'C:\Program Files\XFS for Windows\xfsunlock.exe'
function Luks($arguments) { $p = Start-Process $exe $arguments -RedirectStandardInput C:\t\luks.key -RedirectStandardOutput C:\t\out.txt -PassThru; $null = $p.Handle
  if (!$p.WaitForExit(120000)) { $p.Kill(); return 'sans fin' }; "$($p.ExitCode) $([IO.File]::ReadAllText('C:\t\out.txt').Trim())" }
function Fs { "$((New-Object IO.DriveInfo $l).DriveFormat)" }
# the host looks for the key in the memory of the machine

function Memory($what) { Start-Sleep 2; Note "HOTE memoire $what"; Start-Sleep 25 }
function Same { "$((Get-FileHash "${l}:\grand" -EA 0).Hash)" -eq (Get-Content C:\t\grand.sum).Trim() }
# this program goes on after the pause: the clock then jumps
function Pause-Windows($what, $command) {
  Note "HOTE $what"; $t = Get-Date; & $command
  foreach ($i in 1..240) { $before = Get-Date; Start-Sleep 1; if (((Get-Date) - $before).TotalSeconds -gt 12) { Note "reveille, $([int]((Get-Date) - $t).TotalSeconds) s"; return $true } }
  Note "ECHEC $what : pas de pause"; $false }
$d = Get-Disk | ? { "$($_.SerialNumber)" -like '*CHIFFRE*' }; Set-Disk $d.Number -IsOffline $false; Start-Sleep 3
$q = Get-Partition -DiskNumber $d.Number | select -First 1; if (!($q.DriveLetter -match '[A-Z]')) { Add-PartitionAccessPath -InputObject $q -AssignDriveLetter; $q = Get-Partition -DiskNumber $d.Number | select -First 1 }; $l = $q.DriveLetter
Note "lettre $l"; Note "powercfg : $((powercfg /h on 2>&1) -join ' ') ; $((powercfg /a) -join ' ' -replace '\s+', ' ')"
# the boot manager looks for the memory file where this entry says; the disk was made without Windows
Note "powercfg : $((powercfg /h /type full 2>&1) -join ' ')"
$resume = [regex]::Match("$(bcdedit /enum '{current}' /v)", 'resumeobject\s+(\{[^}]+\})').Groups[1].Value
Note "avant : $resume $((bcdedit /enum all /v | Out-String) -replace '\s+', ' ')"
$efi = "$((bcdedit /enum '{current}') -match '^path')" -like '*.efi*'
if (!$resume) { $resume = [regex]::Match("$(bcdedit /create /d 'Windows Resume' /application resume)", '\{[^}]+\}').Value; Note "cree : $resume $(bcdedit /set '{current}' resumeobject $resume)" }
foreach ($v in 'device partition=C:', "path \Windows\system32\winresume$(if ($efi) { '.efi' } else { '.exe' })", 'filedevice partition=C:', 'filepath \hiberfil.sys') { $k, $w = $v -split ' '; Note "$k : $(bcdedit /set $resume $k $w)" }
Note "winresume : $((Get-Item C:\Windows\System32\winresume.*).Name -join ', ') ; hiberfil : $((cmd /c 'dir /a C:\*.sys') -match 'sys|free' -join ' / ') ; $((fsutil file layout C:\hiberfil.sys 2>&1 | select -First 60) -join ' ' -replace '\s+', ' ')"
Memory avant
foreach ($how in 'hibernation', 'veille') {
  if ($how -eq 'veille' -and "$((powercfg /a) -join ' ')" -notmatch 'Standby \(S3\).*(not available|following)') { Note 'veille S3 : pas proposee par Windows' }
  $r = Luks "/stdin ${l}:"; Verdict ($r -like '0 *' -and (Fs) -eq 'XFS' -and (Same)) "$how : deverrouille avant, fichiers lus : $r"
  if ($how -eq 'hibernation') { Memory deverrouille }
  $h = [IO.File]::Open("${l}:\grand", 'Open', 'Read', 'ReadWrite'); $b = New-Object byte[] 4096; $null = $h.Read($b, 0, 4096)
  if ($how -eq 'hibernation') { $ok = Pause-Windows $how { shutdown.exe /h } } else { $ok = Pause-Windows $how { Add-Type -AssemblyName System.Windows.Forms; $null = [Windows.Forms.Application]::SetSuspendState('Suspend', $true, $false) } }
  if ($ok) {
    Verdict ((Fs) -eq '') "$how : verrouille au reveil"
    $h.Position = 40MB; $e = try { $null = $h.Read($b, 0, 4096); 'lu' } catch { 'refuse' }; Verdict ($e -eq 'refuse') "$how : fichier ouvert avant : $e"
    if ($how -eq 'hibernation') { Memory reveil } }
  $h.Close(); if ((Fs) -eq 'XFS') { Note "  $(Luks "/stdin /lock /force ${l}:")" } }
$r = Luks "/stdin ${l}:"; Verdict ($r -like '0 *' -and (Same)) "deverrouille de nouveau : $r"
$r = Luks "/stdin /lock ${l}:"; Verdict ($r -like '0 *') "verrouille : $r"; Memory verrouille
Note 'FIN'; Stop-Computer -Force
