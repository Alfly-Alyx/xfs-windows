# Takes the place of go.ps1 in tests/vm/sleep.sh with COUPE=1: the power goes off while BitLocker is
# being turned on for an XFS volume. Runs at each start of Windows; one disk for each cut.
. C:\t\note.ps1
trap { Note "ECHEC $_"; continue }
function Verdict($ok, $what) { if ($ok) { Note "OK $what" } else { Note "ECHEC $what" } }
$dir = 'C:\Program Files\XFS for Windows'; $secret = ConvertTo-SecureString 'essai-xfs-essai-xfs-essai' -AsPlainText -Force
# milliseconds after the false first sector; "seul": without BitLocker at all; "chiffre": during the encryption
$cuts = 'seul', '0', '300', '700', '1200', '2000', '3500', 'chiffre'
if (Test-Path C:\t\coupes.txt) { $cuts = @(Get-Content C:\t\coupes.txt) }
$step = [int](Get-Content C:\t\etape -EA 0)
# Windows was stopped by the host because it did not answer any more: which threads wait, and where?
if (Test-Path C:\Windows\MEMORY.DMP) {
  Note "copie de la memoire : $((Get-Item C:\Windows\MEMORY.DMP).Length)"
  if (!(Test-Connection 10.0.2.2 -Count 1 -Quiet)) { Note 'HOTE reseau'; Stop-Computer -Force; exit }
  [Net.ServicePointManager]::SecurityProtocol = 'Tls12'; $kd = 'C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\kd.exe'; Start-Sleep 15
  Invoke-Expression (New-Object Net.WebClient).DownloadString('https://community.chocolatey.org/install.ps1') *>&1 | Out-Null
  Note "$((& C:\ProgramData\chocolatey\bin\choco.exe install windows-sdk-10-version-2004-windbg -y --no-progress 2>&1 | select -Last 3) -join ' ')"; Note "kd : $(Test-Path $kd)"
  $k = Start-Process $kd '-z C:\Windows\MEMORY.DMP -y srv*C:\symboles*https://msdl.microsoft.com/download/symbols -c "lm m xfsfsd; lm m nt; !stacks 2 xfsfsd; !stacks 2 fvevol; !locks; !running -it; q"' -RedirectStandardOutput C:\t\pile.txt -NoNewWindow -PassThru
  # the output as it comes: the host stops a machine that says nothing
  $shown = 0; foreach ($i in 1..100) { $over = $k.WaitForExit(15000); $all = @(Get-Content C:\t\pile.txt | ? { $_.Trim() -and $_ -notmatch '^\*\*\*' }); $new = @($all | select -Skip $shown); $shown = $all.Count
    if ($new.Count) { for ($n = 0; $n -lt $new.Count; $n += 40) { Note ("PILE`n" + ($new[$n..($n + 39)] -join "`n")) } } elseif ($i % 8 -eq 0) { Note "  kd travaille, $($i * 15) s, $((Get-ChildItem C:\symboles -Recurse -File -EA 0 | measure Length -Sum).Sum) octets de symboles" }
    if ($over) { break } }; if (!$over) { $k.Kill() }
  Rename-Item C:\Windows\MEMORY.DMP vu.dmp }
if (!$step) {
  Set-Content C:\t\etape 1; Note "$(bcdedit /set '{default}' recoveryenabled no) $(bcdedit /set '{default}' bootstatuspolicy ignoreallfailures)"; 'san policy=OnlineAll' | Set-Content C:\t\dp.txt; diskpart /s C:\t\dp.txt | Out-Null
  Get-Disk | ? IsOffline | % { Set-Disk $_.Number -IsOffline $false }; Get-Disk | ? IsReadOnly | % { Set-Disk $_.Number -IsReadOnly $false }
  $k = 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'; Set-ItemProperty $k CrashDumpEnabled 2; Set-ItemProperty $k NMICrashDump 1; Set-ItemProperty $k AutoReboot 1; Set-ItemProperty $k AlwaysKeepMemoryDump 1
  Note "BitLocker : $((Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools).ExitCode)"
  . C:\t\install.ps1; $r = Steps 'C:\t\XFS for Windows' 0; Verdict ($r -eq 0) "installation, commandes du README : $r"
  Restart-Computer -Force; exit }
function Find($n) { $script:d = Get-Disk | ? { "$($_.SerialNumber)" -match "COUPE$n\b" }
  foreach ($i in 1..20) { $script:l = (Get-Partition -DiskNumber $d.Number -EA 0 | select -First 1).DriveLetter; if ("$l" -match '[A-Z]') { return }; Start-Sleep 1 } }
function First { $h = [IO.File]::Open("\\.\PhysicalDrive$($d.Number)", 'Open', 'Read', 'ReadWrite'); try { $h.Position = 1MB; $b = New-Object byte[] 512; $null = $h.Read($b, 0, 512)
    switch -Regex ([Text.Encoding]::ASCII.GetString($b, 0, 11)) { '^XFSB' { 'XFSB' } '-FVE-FS-$' { 'BitLocker' } 'NTFS    $' { 'masque' } default { "inconnu $([BitConverter]::ToString($b, 0, 16))" } } } finally { $h.Close() } }
function Fs { "$((New-Object IO.DriveInfo $l).DriveFormat)" }
function State { $v = Get-BitLockerVolume "${l}:" -EA 0; "$($v.VolumeStatus) $($v.EncryptionPercentage) $($v.LockStatus)" }
function Wrong { $n = 0; foreach ($line in Get-Content C:\t\coupe.sum) { $s, $p = $line -split '  ', 2; if ((Get-FileHash -LiteralPath "${l}:\$p" -EA 0).Hash -ne $s) { $n++ } }; $n }
Import-Module BitLocker -EA 0
if ($step -gt 1) {
  Find ($step - 1); $c = $cuts[$step - 2]; $f = First; $s = State; if ($s -like '* Locked') { $null = Unlock-BitLocker "${l}:" -Password $secret -EA Continue; Start-Sleep 2 }
  Verdict ((Fs) -eq 'XFS' -and (Wrong) -eq 0 -and (First) -match 'XFSB|BitLocker') "coupure $c : au demarrage $f, $s ; ensuite [$(Fs)] $(First), $(State), fichiers abimes $(Wrong)"
  $e = try { [IO.File]::WriteAllText("${l}:\apres", 'x'); 'oui' } catch { "$_" }; Verdict ($e -eq 'oui') "coupure $c : ecriture ensuite : $e"
  if ((State) -like 'Encryption*') { foreach ($i in 1..60) { if ((State) -notlike 'Encryption*') { break }; Start-Sleep 2 } }
  # the operation can be done again, to its end
  if ((First) -eq 'XFSB') { $r = cmd /c "`"$dir\xfsbitlocker.exe`" ${l}: powershell -NoProfile -ExecutionPolicy Bypass -File C:\t\activer.ps1 ${l}:" 2>&1; Verdict ((First) -eq 'BitLocker') "coupure $c : activation recommencee : $r"
    foreach ($i in 1..60) { if ((State) -notlike 'Encryption*') { break }; Start-Sleep 2 } }
  if ((Fs) -ne 'XFS') {
    Note "  volume illisible : $(try { [IO.Directory]::GetFiles("${l}:\").Count } catch { "$_" }) ; $((mountvol "${l}:" /L 2>&1) -join ' ') ; $((manage-bde -status "${l}:" 2>&1 | ? { "$_".Trim() } | select -Skip 3) -join ' ; ')"
    Get-WinEvent -FilterHashtable @{ LogName = 'Microsoft-Windows-BitLocker/BitLocker Management', 'System', 'Application'; StartTime = (Get-Date).AddMinutes(-2) } -EA 0 | ? { $_.ProviderName -match 'bitlocker|ntfs|xfsfsd|volmgr|disk|partmgr|volsnap|mount' } | select -First 25 | % { Note "  $($_.TimeCreated.ToString('HH:mm:ss.fff')) $($_.ProviderName) $($_.Id) : $(($_.Message -split "`n")[0..1] -join ' ')$(if ($_.Id -in 24668, 50) { ' ; ' + (@($_.Properties.Value | % { if ($_ -is [byte[]]) { [BitConverter]::ToString($_) } else { "$_" } }) -join ', ') })" } }
  # the volume can leave and come back, with another letter
  foreach ($i in 1..30) { if ((Fs) -eq 'XFS') { break }; Note "  attente $i : lettre $l, [$(Fs)] $(First), $(State) ; volumes : $((Get-Volume | % { "$($_.DriveLetter):$($_.FileSystemType)" }) -join ' ')"; Start-Sleep 2; Find ($step - 1) }
  Verdict ((Fs) -eq 'XFS' -and (Wrong) -eq 0) "coupure $c : a la fin $(State), fichiers abimes $(Wrong)"
  Note "  evenements : $(@(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime } -EA 0 | ? { $_.ProviderName -match 'ntfs|xfsfsd|chkdsk|wininit' } | % { "$($_.ProviderName) $($_.Id)" } | sort -Unique) -join ', ')" }
if ($step -gt $cuts.Count) { Note 'FIN'; Stop-Computer -Force; exit }
Find $step; $c = $cuts[$step - 1]; Set-Content C:\t\etape ($step + 1); Verdict ((Fs) -eq 'XFS' -and (Wrong) -eq 0) "disque $step, lettre $l, avant la coupure $c"
"param(`$l); `$s = ConvertTo-SecureString 'essai-xfs-essai-xfs-essai' -AsPlainText -Force; Enable-BitLocker `$l -EncryptionMethod XtsAes128 -PasswordProtector -Password `$s -WarningAction SilentlyContinue -ErrorVariable e | Out-Null; if (`$e) { `"erreur : `$e`" }" | Set-Content C:\t\activer.ps1
Write-VolumeCache C -EA 0
$command = if ($c -eq 'seul') { 'ping -n 60 127.0.0.1' } else { "powershell -NoProfile -ExecutionPolicy Bypass -File C:\t\activer.ps1 ${l}:" }
Start-Process "$dir\xfsbitlocker.exe" "${l}: $command" -RedirectStandardOutput C:\t\sortie.txt
foreach ($i in 1..600) { $f = First; if ($(if ($c -like 'chiffre*') { $f -eq 'BitLocker' } else { $f -ne 'XFSB' })) { break }; Start-Sleep -Milliseconds 20 }
if ($c -match '^\d+$') { Start-Sleep -Milliseconds ([int]$c) } elseif ($c -like 'chiffre*') { Start-Sleep -Milliseconds $(if ($c -match '\d+') { [int]$Matches[0] } else { 1000 }) }
Note "HOTE couper $c, premier secteur $(First)"; Start-Sleep 60; Note 'ECHEC pas de coupure'; Restart-Computer -Force
