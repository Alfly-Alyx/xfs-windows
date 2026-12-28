# After the restart: internal disk mounted by itself, same letter. Called by go.ps1.
Note 'redemarre'
$tmp = { @(Get-ChildItem C:\Windows\System32\drivers, C:\Windows\System32 -File -Force | ? { $_.Name -match '^ns.*\.tmp$|^(xfsfsd|uxfs)\.new$' }).Count }
Verdict ((Test-Path C:\Windows\System32\drivers\xfsfsd.sys) -and (Test-Path C:\Windows\System32\uxfs.dll) -and (Get-Service xfsfsd).Status -eq 'Running' -and !(& $tmp)) "driver present et demarre apres deux reinstallations ; $(& $tmp) fichiers temporaires"
$x = (Get-Content C:\t\lettre.txt).Trim(); $v = "${x}:"
$y = Lettre 'ECRIRE'; Verdict ($y -eq $x) "ECRIRE garde sa lettre apres le redemarrage : $x puis $y"
if (!$y) { Etat (Disque 'ECRIRE').Number; return }
$v = "${y}:"
# a letter removed by the user does not come back
$k = Disque 'ARBRE'; $a = Lettre 'ARBRE'
if ($a) { mountvol "${a}:" /D; Update-HostStorageCache; Start-Sleep 5; Verdict (!(Test-Path "${a}:\")) "lettre $a retiree : ne revient pas toute seule" }
[IO.File]::WriteAllText("$v\apres.txt", 'apres le redemarrage')
$r = Run 'ECRIRE' 600 C:\t\win_tree.exe $v C:\t\out\ECRIRE.txt; Note "ECRIRE : code $r"
Remove-Item C:\t\out\avant.txt
Note "$((verifier /query | Select-String 'xfsfsd|Alloc|Fault') -join ' ; ')"
$apres = $true; . C:\t\abime.ps1
# uninstalled, then installed again without a restart: refused, because Windows will delete the service
$r = Run 'desinstallation' 120 'C:\Program Files\XFS for Windows\Uninstall.exe' /S
foreach ($i in 1..60) { if (!(Test-Path 'C:\Program Files\XFS for Windows\Uninstall.exe')) { break }; Start-Sleep 1 }
Verdict (!(Test-Path 'C:\Program Files\XFS for Windows') -and !(Test-Path C:\Windows\System32\drivers\xfsfsd.sys) -and !(Test-Path C:\Windows\System32\uxfs.dll)) 'desinstalle : plus de fichiers'
$r = Run 'installation' 300 C:\t\XFS-for-Windows-setup.exe /S; Verdict ($r -eq 4 -and !(Test-Path 'C:\Program Files\XFS for Windows')) "installe juste apres la desinstallation : redemarrage demande, code $r"
