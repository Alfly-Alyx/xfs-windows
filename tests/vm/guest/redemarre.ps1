# Apres le redemarrage : disque interne monte seul, meme lettre. Appele par go.ps1.
Note 'redemarre'
$x = (Get-Content C:\t\lettre.txt).Trim(); $v = "${x}:"
$y = Lettre 'ECRIRE'; Verdict ($y -eq $x) "ECRIRE garde sa lettre apres le redemarrage : $x puis $y"
if (!$y) { Etat (Disque 'ECRIRE').Number; return }
$v = "${y}:"
# une lettre retiree par l'utilisateur ne revient pas
$k = Disque 'ARBRE'; $a = Lettre 'ARBRE'
if ($a) { mountvol "${a}:" /D; Update-HostStorageCache; Start-Sleep 5; Verdict (!(Test-Path "${a}:\")) "lettre $a retiree : ne revient pas toute seule" }
[IO.File]::WriteAllText("$v\apres.txt", 'apres le redemarrage')
$r = Run 'ECRIRE' 600 C:\t\win_tree.exe $v C:\t\out\ECRIRE.txt; Note "ECRIRE : code $r"
Remove-Item C:\t\out\avant.txt
Note "$((verifier /query | Select-String 'openxfs|Alloc|Fault') -join ' ; ')"
