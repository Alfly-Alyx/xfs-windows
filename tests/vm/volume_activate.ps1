# BitLocker turned on for a volume that is already XFS (xfsbitlocker.exe, driver/mask.c): no file
# may change, and the disk must stay XFS when it is unplugged at any moment of the operation.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
Enable-Feature; $secret = ConvertTo-SecureString $pass -AsPlainText -Force; $bitlocker = $true
$dir = "$env:ProgramFiles\XFS for Windows"; $exe = "$dir\xfsbitlocker.exe"; $uxfs = "$dir\uxfs.dll"
# what replaces the window of Windows: -used, or everything
@'
param($Used, $Wait)
Start-Sleep -Milliseconds ([int]$Wait)
$s = ConvertTo-SecureString 'essai-xfs-essai-xfs-essai' -AsPlainText -Force
$a = @{ MountPoint = 'V:'; EncryptionMethod = 'XtsAes128'; PasswordProtector = $true; Password = $s; WarningAction = 'SilentlyContinue' }; if ($Used -eq 'oui') { $a.UsedSpaceOnly = $true }
try { $r = Enable-BitLocker @a -EA Stop; "accepte : $($r.VolumeStatus)" } catch { "refuse : $_" }
'@ | Set-Content activer.ps1
function Fs { "$((New-Object IO.DriveInfo V).DriveFormat)" }
function First { try { $b = [Raw]::Sector("\\.\PhysicalDrive$(Number $name)", $MiB); $t = [Text.Encoding]::ASCII.GetString($b, 0, 11); if ($t.StartsWith('XFSB')) { 'XFSB' } elseif ($t.Substring(3) -eq '-FVE-FS-') { 'BitLocker' } elseif ($t.Substring(3) -eq 'NTFS    ') { 'masque' } else { "inconnu $([BitConverter]::ToString($b, 0, 16))" } } catch { "illisible $_" } }
function Make($n) { $script:name = $n; "create vdisk file=$Files\$n.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary offset=1024', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 1
  $r = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' ACTIVE 4096 1 2>&1; Check 'formatage' "$(Fs) $(First)" 'XFS XFSB'
  robocopy C:\Windows\System32\drivers V:\copie /E /R:0 /W:0 /NFL /NDL /NP /NJH /NJS | Out-Null
  $script:sums = @{}; Get-ChildItem V:\copie -Recurse -File | % { $sums[$_.FullName] = Sha $_.FullName } }
function Spoiled { "$(@($sums.Keys | ? { try { (Sha $_) -ne $sums[$_] } catch { $true } }).Count) sur $($sums.Count)" }
$none = '0 sur [1-9]*'
function Status { $v = Get-BitLockerVolume V: -EA 0; "$($v.VolumeStatus) $($v.LockStatus)" }
function Finish { foreach ($i in 1..90) { $s = "$((Get-BitLockerVolume V: -EA 0).VolumeStatus)"; if ($s -notlike '*InProgress*') { return $s }; Start-Sleep 2 }; "pas fini : $s" }
function Start-Exe($arguments) { Start-Process $exe $arguments -RedirectStandardOutput sortie.txt -PassThru }
function Command($used, $wait) { "V: powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$pwd\activer.ps1`" $used $wait" }
# its name for the kernel: another one each time that the disk is connected
Add-Type -Namespace Win -Name Dos -MemberDefinition '[DllImport("kernel32", CharSet = CharSet.Unicode)] public static extern int QueryDosDevice(string n, System.Text.StringBuilder s, int m);'
function Device { $b = New-Object Text.StringBuilder 300; [void][Win.Dos]::QueryDosDevice('V:', $b, 300); "$b" -replace '.*Volume' }
# connected again after having been unplugged: XFS again, whatever happened
function Again { Start-Sleep 1; Disk $name attach; Start-Sleep 3; if ((First) -eq 'BitLocker' -and (Status) -like '* Locked') { $u = Unlock bitlocker V; Start-Sleep 1 } }

Title 'menus'
Make MENU; Check 'entree sur XFS' (Verbs V) 'Turn on BitLocker (XFS)'; Check 'aucune entree sur C:' (Verbs C) ''
Check 'pas un volume XFS' "$((Start-Exe 'C: cmd /c exit' | % { $_.WaitForExit(20000) | Out-Null; $_ }).HasExited) $(Get-Content sortie.txt)" 'True *not an XFS volume*'

Title 'la commande ne fait rien'
$p = Start-Exe 'V: ping -n 6 127.0.0.1'; Start-Sleep 3; Check 'pendant' (First) masque; Check 'fichiers lisibles' (Spoiled) $none; [IO.File]::WriteAllText('V:\ecrit', 'pendant')
Check 'un programme voit XFS' ([Text.Encoding]::ASCII.GetString([Raw]::Sector('\\.\V:', 0), 0, 4)) XFSB
$h = $p.WaitForExit(60000); Check 'apres' (First) XFSB; Check 'toujours en XFS' (Fs) XFS
$p = Start-Exe 'V: ping -n 60 127.0.0.1'; Start-Sleep 2; Check 'pendant' (First) masque; Stop-Process -Id $p.Id -Force; Start-Sleep 1; Check 'programme arrete de force' (First) XFSB; Get-Process ping -EA 0 | Stop-Process -Force
$p = Start-Exe 'V: ping -n 60 127.0.0.1'; Start-Sleep 2; Check 'pendant' (First) masque; Disk $name detach; Again; Check 'debranche pendant' "$(Fs) $(First)" 'XFS XFSB'; Check 'fichiers abimes' (Spoiled) $none; Get-Process xfsbitlocker, ping -EA 0 | Stop-Process -Force
Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'; Disk $name detach

foreach ($used in 'oui', 'non') {
  Title "activation, espace utilise seulement : $used"; Make "ACT$used"
  $p = Start-Exe (Command $used 0); $h = $p.Handle; $seen = @(); $t = Get-Date; while (!$p.HasExited -and ((Get-Date) - $t).TotalSeconds -lt 120) { $f = First; if ($f -ne $seen[-1]) { $seen += $f }; Start-Sleep -Milliseconds 50 }
  "  premier secteur du disque : $($seen -join ', puis ') ; $(Get-Content sortie.txt)"; Check 'code' $p.ExitCode 0
  Check 'chiffre' (Finish) 'FullyEncrypted*'; Check 'premier secteur' (First) BitLocker; Check 'toujours en XFS' (Fs) XFS; Check 'fichiers abimes' (Spoiled) $none
  Check 'un programme voit XFS' ([Text.Encoding]::ASCII.GetString([Raw]::Sector('\\.\V:', 0), 0, 4)) XFSB; Check 'plus d''entree' (Verbs V) ''
  Check 'verrouille' (Lock V) 0; Check 'deverrouille' (Unlock bitlocker V) 0; Start-Sleep 1; Check 'en XFS' (Fs) XFS; Check 'fichiers abimes' (Spoiled) $none
  Disk $name detach; Again; Check 'rebranche' "$(Fs) $(First)" 'XFS BitLocker'; Check 'fichiers abimes' (Spoiled) $none
  Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'; Check 'ecriture' $(try { [IO.File]::WriteAllText('V:\apres', 'x'); 'oui' } catch { "$_" }) oui
  Check 'deja active' "$((Start-Exe 'V: cmd /c exit' | % { $_.WaitForExit(20000) | Out-Null; $_ }).HasExited) $(Get-Content sortie.txt)" 'True *already on*'
  Disk $name detach
}

# almost full, then without any free block: BitLocker needs some room for its own files
# the end of the volume too: blocks that the driver forgot in its map would be taken for free ones
foreach ($case in '12 oui', '12 non', '0 non') { $left, $used = $case -split ' '; $left = [int]$left
  Title "volume rempli, $left Mio libres, espace utilise seulement : $used"; Make "PLEIN$left$used"; $g = New-Object Random 9; $b = New-Object byte[] 1MB; $i = 0
  while ((New-Object IO.DriveInfo V).AvailableFreeSpace -gt $left * 1MB) { $g.NextBytes($b); $i++; $f = "V:\plein$i"; try { [IO.File]::WriteAllBytes($f, $b) } catch { Remove-Item $f -EA 0; break }; $sums[$f] = Sha $f }
  if (!$left) { $b = New-Object byte[] 4096; try { foreach ($k in 1..5000) { $g.NextBytes($b); $f = "V:\petit$k"; [IO.File]::WriteAllBytes($f, $b); $sums[$f] = Sha $f } } catch { $sums.Remove($f); Remove-Item $f -EA 0 } }
  "  libre : $((New-Object IO.DriveInfo V).AvailableFreeSpace) octets, $($sums.Count) fichiers"; Write-VolumeCache V
  $end = [int64]((Get-Partition -DriveLetter V).Size / 4096); $at = @($sums.Keys | ? { $_ -like 'V:\plein*' } | % { fsutil file queryextents $_ } | % { if ($_ -match 'Clusters: 0x([0-9a-f]+)\s+LCN: 0x([0-9a-f]+)') { [Convert]::ToInt64($Matches[1], 16) + [Convert]::ToInt64($Matches[2], 16) } })
  Check 'fichiers dans les derniers 64 Mio' (@($at | ? { $_ -gt $end - 16384 }).Count -gt 20) True; "  derniers blocs : $(@($at | sort | select -Last 3) -join ' '), volume $end"
  $p = Start-Exe (Command $used 0); $h = $p.Handle; $u = $p.WaitForExit(180000); "  code $($p.ExitCode) ; $(Get-Content sortie.txt) ; $(Finish)"
  if ($left) { Check 'chiffre' "$(Status)" 'FullyEncrypted*' } else { "  BitLocker, sans place libre : $(Status), premier secteur $(First)" }
  Check 'fichiers abimes' (Spoiled) $none; Check 'toujours en XFS' (Fs) XFS
  if ((First) -eq 'BitLocker') { "  zones : $([Raw]::Places("\\.\PhysicalDrive$(Number $name)", $MiB))"; Get-ChildItem 'V:\System Volume Information' -Force -Filter 'FVE2.*' -EA 0 | % { "  $($_.Name) $($_.Length) : $((fsutil file queryextents $_.FullName) -join ' ')" } }
  Disk $name detach; Again; Check 'rebranche' "$(Fs) $(First)" 'XFS [XB]*'; Check 'fichiers abimes' (Spoiled) $none; Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'
  # and back: BitLocker gives its places back without touching a file
  if ((Status) -like 'FullyEncrypted*') { $o = manage-bde -off V: 2>&1; foreach ($i in 1..90) { Start-Sleep 2; if ((Status) -notlike '*Encrypt*' -and (Status) -notlike 'Decryption*') { break } }
    Check 'desactive, fichiers abimes' (Spoiled) $none; Disk $name detach; Again; Check 'rebranche' "$(Fs) $(First)" 'XFS XFSB'; Check 'fichiers abimes' (Spoiled) $none }
  Disk $name detach
}

# unplugged at every moment: before, while BitLocker starts, during the encryption
Title 'debranche a tout moment'
$count = @{}; $n = 0
foreach ($used in 'oui', 'non') { Make "COUP$used"; Disk $name detach; Copy-Item "$Files\$name.vhdx" "$Files\modele.vhdx" -Force
  foreach ($wait in 200, 500, 800, 1100, 1300, 1500, 1700, 1900, 2100, 2300, 2500, 2700, 2900, 3100, 3300, 3600, 4000, 4500, 5000, 6000, 8000) {
    $n++; Copy-Item "$Files\modele.vhdx" "$Files\$name.vhdx" -Force; Disk $name attach; Start-Sleep 2
    $p = Start-Exe (Command $used 0); Start-Sleep -Milliseconds $wait; $f = First; $s = Status; $was = Device; Disk $name detach; $count[$f]++
    Again; $got = "$(Fs) $(First)"; $spoiled = Spoiled; $chk = Uxfs $uxfs V:
    if ($got -notlike 'XFS [XB]*' -or $spoiled -notlike $none -or $chk -notlike '*ChkdskEx 1 etat 0 *') { Check "debranche apres $wait ms ($f, $s, $was puis $(Device))" "$got ; $spoiled ; $(Status) ; $chk" 'XFS'; Get-Volume V -EA 0 | Out-String }
    else { "OK     $wait ms : $f, $s ; ensuite $got, $(Status) ; $was puis $(Device)" }
    if (!$p.WaitForExit(20000)) { $p.Kill() }; Get-CimInstance Win32_Process -Filter "ParentProcessId=$PID or Name='xfsbitlocker.exe'" | ? Name -match '^(xfsbitlocker|powershell)' | % { Stop-Process -Id $_.ProcessId -Force -EA 0 }; Disk $name detach } }
"  $n essais ; premier secteur au moment du retrait : $(@($count.Keys | % { "$_ $($count[$_])" }) -join ', ')"

Title 'assistant de Windows'
Make ASSIST; (New-Object -ComObject Shell.Application).MinimizeAll(); $p = Start-Process $exe V: -PassThru; Start-Sleep 3; Picture question
[Windows.Forms.SendKeys]::SendWait('{ENTER}'); Start-Sleep 12; Picture assistant; $w = Get-Process | ? { $_.ProcessName -like 'BitLockerWizard*' }; Check 'fenetre de Windows' "$($w.MainWindowTitle)" '*(V:)*'; "  pendant : $(First), $(Status)"
# "Cancel": BitLocker takes its own data away; if it does not, it does when the disk comes back
$u = (New-Object -ComObject WScript.Shell).AppActivate($w.Id); Start-Sleep 1; [Windows.Forms.SendKeys]::SendWait('{ESC}'); Start-Sleep 3; Picture annule; if (!$w.HasExited) { '  fenetre toujours ouverte'; $w.Kill() }
$h = $p.WaitForExit(30000); Check 'annule' "$h $($p.ExitCode) $(Fs)" 'True [01] XFS'; "  ensuite : $(First), $(Status), entree [$(Verbs V)]"; Check 'fichiers abimes' (Spoiled) $none
Disk $name detach; Again; Check 'rebranche' "$(Fs) $(First)" 'XFS XFSB'; Check 'fichiers abimes' (Spoiled) $none; Check 'entree sur XFS' (Verbs V) 'Turn on BitLocker (XFS)'; Disk $name detach

Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
