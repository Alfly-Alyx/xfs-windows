# After the restart: internal disk mounted by itself, same letter. Called by go.ps1.
Note 'redemarre'
Verdict ((Get-Service xfsfsd).Status -eq 'Running') 'driver demarre avec Windows'
$x = (Get-Content C:\t\lettre.txt).Trim(); $v = "${x}:"
$y = Lettre 'ECRIRE'; Verdict ($y -eq $x) "ECRIRE garde sa lettre apres le redemarrage : $x puis $y"
if (!$y) { Etat (Disque 'ECRIRE').Number; return }
$v = "${y}:"
foreach ($n in 'LGPT', 'LMBR') { $a = "$(Get-Content "C:\t\$n.txt")".Trim(); $b = Lettre $n; Verdict ($a -and $a -eq $b) "$n, type Linux, garde sa lettre apres le redemarrage : $a puis $b" }
$q = Get-Partition -DiskNumber (Disque 'LSANS').Number; Verdict (!($q | ? { $_.DriveLetter -match '[A-Z]' })) "LSANS, type Linux, lettre retiree avant le redemarrage : ne revient pas [$($q.DriveLetter)]"
# a letter removed by the user does not come back
$k = Disque 'ARBRE'; $a = Lettre 'ARBRE'
if ($a) { mountvol "${a}:" /D; Update-HostStorageCache; Start-Sleep 5; Verdict (!(Test-Path "${a}:\")) "lettre $a retiree : ne revient pas toute seule" }
[IO.File]::WriteAllText("$v\apres.txt", 'apres le redemarrage')
$r = Run 'ECRIRE' 600 C:\t\win_tree.exe $v C:\t\out\ECRIRE.txt; Note "ECRIRE : code $r"
Remove-Item C:\t\out\avant.txt
Note "$((verifier /query | Select-String 'xfsfsd|Alloc|Fault') -join ' ; ')"
$apres = $true; . C:\t\abime.ps1
# uninstalled as the README says; the end after another restart, in retire.ps1
$r = Steps $xfs 2; Verdict ($r -eq 0) "desinstallation, commandes du README : $r"
$r = "$(sc.exe create xfsfsd type= filesys binPath= System32\drivers\xfsfsd.sys)"; Verdict ($r -match '1072') "service recree sans redemarrer : refuse par Windows, $r"
Set-Content C:\t\retire.txt 1
