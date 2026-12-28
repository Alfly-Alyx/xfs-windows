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
$o = "$(& C:\t\uxfs_test.exe state $s 2>&1)"; Note "  $o"; Verdict ($o -like '*sans droit : etat 1 erreur 0') 'disque illisible : connu aussi d''un programme sans droit'
Verdict ($o -like "GetVolumeInformation 'XFS' erreur 0*") 'disque illisible : Windows connait son systeme de fichiers'
Verdict (!(Test-Path "${s}:\")) 'disque illisible : pas montre comme un dossier vide'
Note "  Get-Volume : $((Get-Volume -DriveLetter $s | select HealthStatus, OperationalStatus) -join ' ')"
Verdict ($s -and (Sale $s) -eq 1) "disque illisible, lettre $s : signale a Windows"
if (!$s) { Etat (Disque 'ABIME').Number }
# Windows itself can already have read the bad folder
$s = Lettre 'BLESSE'; Verdict $s "dossier abime, lettre $s"; $null = Sale $s
$o = (cmd /c "dir ${s}:\casse" 2>&1) -join ' '; Note "  dir casse : $o"
Verdict ((Sale $s) -eq 1) 'dossier abime lu : signale a Windows'
Verdict ((Get-Content "${s}:\bon") -eq 'bon') 'le reste du disque abime se lit'
Start-Sleep 2; $e = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 55; StartTime = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime } -ErrorAction SilentlyContinue)
$e | % { Note "  evenement 55 : $($_.ProviderName) $($_.LevelDisplayName) $(@($_.Properties.Value) -join ',') : $($_.Message)" }
foreach ($n in 'ABIME', 'BLESSE') { $p = (Get-Partition -DiskNumber (Disque $n).Number | ? DriveLetter | select -First 1).DriveLetter
  $q = & C:\t\uxfs_test.exe device $p; Verdict (@($e | ? { "$(@($_.Properties.Value) -join ',')," -like "*$q,*" }).Count -ge 1) "${n} : un evenement 55 pour $q" }
if ($apres) {
  Note "journal de Windows : $((Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'Microsoft-Windows-Wininit', 'Chkdsk' } -ErrorAction SilentlyContinue | select -First 5 | % { "$($_.Id) $($_.Message -replace '\s+', ' ')" }) -join ' ; ')"
  Note "BootExecute : $((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager').BootExecute -join ' ; ')"
  # what the repair window of Windows needs: the DLL in System32, no console, and a log
  $dll = "$env:windir\System32\uxfs.dll"; Verdict (Test-Path $dll) 'uxfs.dll dans System32'
  $o = & C:\t\uxfs_test.exe fmifs $s 2>&1; Note "  fmifs ${s}: $($o -join ' ; ')"
  Verdict ((Sale $s) -eq 0) 'dossier abime : repare par le composant de Windows (fmifs)'
  $o = & C:\t\uxfs_test.exe $dll "${s}:" f s 2>&1; Verdict ("$(@($o)[-1])" -match 'ChkdskEx 1 etat [01] ') "reparation demandee, sans console : $o"
  $k = Disque 'JOURNAL'; $j = "$((Get-Partition -DiskNumber $k.Number | ? DriveLetter | select -First 1).DriveLetter)"
  Verdict ((Sale $j) -eq 1) 'journal impossible a rejouer : signale a Windows'
  Verdict ((Repare "${j}:") -like '* etat 3 *' -and (Sale $j) -eq 1) 'journal impossible a rejouer : sans /f, rien n''est repare'
  $o = & C:\t\uxfs_test.exe fmifs $j 2>&1; Note "  fmifs ${j}: $($o -join ' ; ')"
  $o = Sale $j; Verdict ($o -eq 0) 'journal impossible a rejouer : repare par le composant de Windows (fmifs)'
  if ($o -ne 0) { Verdict ((Repare "${j}:", 'f') -match 'ChkdskEx 1 etat 1 ') 'journal impossible a rejouer : reparation demandee' }
  $e = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'XFS for Windows' } -ErrorAction SilentlyContinue)
  $e | % { Note "  journal de Windows : $($_.LevelDisplayName) $($_.Message)" }
  Verdict ($e.Count -ge 3 -and "$($e.Message)" -match 'erased|efface') 'reparations notees dans le journal de Windows'
  Verdict ((Lettre 'JOURNAL') -and (Sale $j) -eq 0) 'journal impossible a rejouer : disque de nouveau utilisable'
  $s = Lettre 'BLESSE'; cmd /c "dir ${s}:\ /s" 2>&1 | Out-Null
  Verdict ((Sale $s) -eq 0) 'disque repare : plus rien a signaler'
}
