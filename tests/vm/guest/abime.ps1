# Damaged disks: Windows knows it, and repairs nothing by itself. Called by go.ps1 and redemarre.ps1.
function Sale($x) {   # what Windows programs read: FSCTL_IS_VOLUME_DIRTY
  $o = (fsutil dirty query "${x}:" 2>&1) -join ' '; Note "  fsutil dirty query ${x}: $o"
  if ($o -match 'not dirty') { return 0 }; if ($o -match 'is dirty') { return 1 }; return -1 }
function Repare([string[]]$a) { $o = & C:\t\uxfs_test.exe C:\t\uxfs.dll @a 2>&1; Note "  uxfs $a : $((@($o) | select -Last 6) -join ' ; ')"; return "$(@($o)[-1])" }
foreach ($n in 'ABIME', 'BLESSE', 'JOURNAL') { $k = Disque $n; if ($k.IsOffline) { Set-Disk $k.Number -IsOffline $false }; if ((Get-Disk $k.Number).IsReadOnly) { Set-Disk $k.Number -IsReadOnly $false } }
if (!$apres) { $s = Lettre 'ARBRE'; Verdict ((Sale $s) -eq 0) 'disque sain : rien a reparer' }
$s = Lettre 'DEBRANCHE'; Verdict ((Sale $s) -eq 0) 'disque debranche sans demontage : rien a reparer'
# not "ready" for .NET: its letter comes from the partition
$k = Disque 'ABIME'; $s = "$((Get-Partition -DiskNumber $k.Number | ? DriveLetter | select -First 1).DriveLetter)"
Note "  Get-Volume : $((Get-Volume -DriveLetter $s | select HealthStatus, OperationalStatus) -join ' ')"
Verdict ($s -and (Sale $s) -eq 1) "disque illisible, lettre $s : signale a Windows"
if (!$s) { Etat (Disque 'ABIME').Number }
# Windows itself can already have read the bad folder
$s = Lettre 'BLESSE'; Verdict $s "dossier abime, lettre $s"; $null = Sale $s
$o = (cmd /c "dir ${s}:\casse" 2>&1) -join ' '; Note "  dir casse : $o"
Verdict ((Sale $s) -eq 1) 'dossier abime lu : signale a Windows'
Verdict ((Get-Content "${s}:\bon") -eq 'bon') 'le reste du disque abime se lit'
if ($apres) {
  Note "journal de Windows : $((Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'Microsoft-Windows-Wininit', 'Chkdsk' } -ErrorAction SilentlyContinue | select -First 5 | % { "$($_.Id) $($_.Message -replace '\s+', ' ')" }) -join ' ; ')"
  Note "BootExecute : $((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager').BootExecute -join ' ; ')"
  Verdict ((Repare "${s}:", 'f') -match 'ChkdskEx 1 etat [01] ') 'reparation demandee'
  $k = Disque 'JOURNAL'; $j = "$((Get-Partition -DiskNumber $k.Number | ? DriveLetter | select -First 1).DriveLetter)"
  Verdict ((Sale $j) -eq 1) 'journal impossible a rejouer : signale a Windows'
  Verdict ((Repare "${j}:") -like '* etat 3 *' -and (Sale $j) -eq 1) 'journal impossible a rejouer : sans /f, rien n''est repare'
  Verdict ((Repare "${j}:", 'f') -match 'ChkdskEx 1 etat 1 ') 'journal impossible a rejouer : reparation demandee'
  Verdict ((Lettre 'JOURNAL') -and (Sale $j) -eq 0) 'journal impossible a rejouer : disque de nouveau utilisable'
  $s = Lettre 'BLESSE'; cmd /c "dir ${s}:\ /s" 2>&1 | Out-Null
  Verdict ((Sale $s) -eq 0) 'disque repare : plus rien a signaler'
}
