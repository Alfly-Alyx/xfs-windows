# Writes in a real Windows, on the disk ECRIRE. Called by go.ps1.
$k = Disque 'ECRIRE'; Set-Disk $k.Number -IsOffline $false
$x = Lettre 'ECRIRE'; Verdict $x "ECRIRE monte tout seul, lettre $x"
if (!$x) { Etat $k.Number; return }
$v = "${x}:"
Note "lecteur : $((New-Object IO.DriveInfo $x).DriveType) ; $((Get-Volume -DriveLetter $x | select DriveType, FileSystem, HealthStatus, OperationalStatus, SizeRemaining) -join '')"
function Vide { $r = & fsutil volume flush $v 2>&1; if ($LASTEXITCODE) { Note "vidage du volume : $r" } }
function Sha($f) { (Get-FileHash $f -Algorithm SHA1).Hash }
function Essai($what, $act) { try { Verdict (& $act) $what } catch { Note "ECHEC $what : $($_.Exception.Message)" } }

Essai 'creer et relire' { [IO.File]::WriteAllText("$v\neuf.txt", 'bonjour'); [IO.File]::ReadAllText("$v\neuf.txt") -eq 'bonjour' }
Essai 'ajouter' { [IO.File]::AppendAllText("$v\neuf.txt", ' et suite'); [IO.File]::ReadAllText("$v\neuf.txt") -eq 'bonjour et suite' }
Essai 'renommer, majuscules' { [IO.File]::Move("$v\neuf.txt", "$v\a.txt"); Rename-Item "$v\a.txt" 'A.TXT'; (Get-ChildItem $v -Filter a.txt).Name -ceq 'A.TXT' }
Essai 'remplacer (ReplaceFile)' { [IO.File]::WriteAllText("$v\b.txt", 'b'); [IO.File]::Replace("$v\b.txt", "$v\A.TXT", "$v\ancien.txt")
  [IO.File]::ReadAllText("$v\A.TXT") -eq 'b' -and [IO.File]::ReadAllText("$v\ancien.txt") -eq 'bonjour et suite' -and !(Test-Path "$v\b.txt") }
Essai 'attributs et dates' { $f = Get-Item "$v\A.TXT"; $d = [datetime]'2020-02-03 04:05:06'; $f.LastWriteTime = $d; $f.CreationTime = $d; $f.Attributes = 'Hidden, ReadOnly'
  $g = Get-Item "$v\A.TXT" -Force; $ok = $g.LastWriteTime -eq $d -and $g.CreationTime -eq $d -and "$($g.Attributes)" -eq 'ReadOnly, Hidden'; $g.Attributes = 'Normal'; $ok }
Essai 'copie reflink de Linux : modifier une copie ne change pas l''autre' { $a = Sha "$v\linux\a"; $f = [IO.File]::OpenWrite("$v\linux\b"); $f.Position = 1000001; $f.Write([byte[]](1..200), 0, 200); $f.Close(); Vide
  (Sha "$v\linux\a") -eq $a -and (Sha "$v\linux\b") -ne $a -and (Sha "$v\linux\a2") -eq $a }
Essai 'ecriture par projection en memoire' {
  $m = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile("$v\projection", 'Create', [NullString]::Value, 20000000); $w = $m.CreateViewAccessor()
  foreach ($i in 0..4999) { $w.Write([long]$i * 4000, [int]$i) }; $w.Flush(); $w.Dispose(); $m.Dispose()
  $b = [IO.File]::ReadAllBytes("$v\projection"); $ok = $b.Length -eq 20000000; foreach ($i in 0..4999) { if ([BitConverter]::ToInt32($b, $i * 4000) -ne $i) { $ok = $false } }; $ok }
Essai 'programme lance depuis le volume' { Copy-Item C:\t\win_tree.exe "$v\prog.exe"; (Run 'programme' 60 "$v\prog.exe" 'Z:') -ne -1 }
Remove-Item "$v\prog.exe"; Verdict (!(Test-Path "$v\prog.exe")) 'programme supprime ensuite'

# a real directory tree
$t0 = Get-Date
$r = Run 'robocopy' 600 robocopy.exe "C:\Windows\System32\drivers $v\copie /E /R:0 /W:0 /MT:8 /NFL /NDL /NP"; Verdict ($r -ge 0 -and $r -lt 8) "robocopy vers XFS : code $r"
$r = Run 'robocopy' 600 robocopy.exe "C:\Windows\Fonts $v\polices /E /R:0 /W:0 /NFL /NDL /NP"
Vide
$n = 0; $bad = 0; $sz = 0
foreach ($p in @('C:\Windows\System32\drivers', "$v\copie"), @('C:\Windows\Fonts', "$v\polices")) {
  Get-ChildItem $p[0] -Recurse -File -Force -ErrorAction SilentlyContinue | % { $q = $p[1] + $_.FullName.Substring($p[0].Length); $a = Sha $_.FullName
    if ($a) { $n++; $sz += $_.Length; if ($a -ne (Sha $q)) { $bad++; if ($bad -lt 5) { Note "  different : $q" } } } } }
Verdict ($n -gt 100 -and !$bad) "copie : $n fichiers, $([int]($sz / 1MB)) Mio, $bad differents, $([int]((Get-Date) - $t0).TotalSeconds) s"
Essai 'archive zip creee et extraite' { Compress-Archive "$v\polices\a*" "$v\p.zip"; Expand-Archive "$v\p.zip" "$v\extrait"; $ok = $true
  Get-ChildItem "$v\extrait" -File | % { if ((Sha $_.FullName) -ne (Sha "$v\polices\$($_.Name)")) { $ok = $false } }; $ok -and @(Get-ChildItem "$v\extrait").Count -gt 5 }
Essai 'suppression d''une arborescence' { Remove-Item "$v\polices" -Recurse -Force; !(Test-Path "$v\polices") }

# links
New-Item -ItemType Directory "$v\liens", "$v\cible" | Out-Null; Set-Content "$v\cible\f" 'contenu'; $l = "$v\liens"
function Mk($a) { $r = cmd /c "mklink $a" 2>&1; if ($LASTEXITCODE) { Note "  mklink $a : $r" } }
Mk "$l\rel ..\cible\f"; Mk "$l\abs $v\cible\f"; Mk "/D $l\drel ..\cible"; Mk "/D $l\dabs $v\cible"; Mk "/J $l\jonc $v\cible"; Mk "/J $l\jc C:\t"; Mk "$l\casse ..\rien"; Mk "$l\boucle boucle"
foreach ($n in 'rel', 'abs', 'drel\f', 'dabs\f', 'jonc\f') { Essai "lien $n suivi" { (Get-Content "$l\$n") -eq 'contenu' } }
Essai 'jonction vers C:' { Test-Path "$l\jc\load.exe" }
Essai 'lien casse et boucle : erreur, pas de blocage' { $e = 0; foreach ($n in 'casse', 'boucle') { try { [IO.File]::ReadAllText("$l\$n") } catch { $e++ } }; $e -eq 2 }
Note "dir : $((cmd /c "dir /A $l" | Select-String '<') -join ' ; ')"
Essai 'types vus par PowerShell' { "$((Get-Item "$l\jonc").LinkType) $((Get-Item "$l\drel").LinkType) $((Get-Item "$l\rel").LinkType)" -eq 'Junction SymbolicLink SymbolicLink' }
Essai 'renommer, lier et creer a travers un lien vers un dossier' {
	New-Item -ItemType Directory "$v\tr\vrai" | Out-Null; Mk "/D $v\tr\lien vrai"; Mk "/J $v\tr\jonc $v\tr\vrai"
	'un' | Set-Content "$v\tr\un"; 'deux' | Set-Content "$v\tr\deux"
	cmd /c "move $v\tr\un $v\tr\lien\a" | Out-Null; cmd /c "move $v\tr\deux $v\tr\jonc\b" | Out-Null
	Mk "/H $v\tr\lien\c $v\tr\vrai\a"; 'trois' | Set-Content "$v\tr\jonc\d"
	$r = "$(Get-Content "$v\tr\vrai\a") $(Get-Content "$v\tr\vrai\b") $(Get-Content "$v\tr\vrai\c") $(Get-Content "$v\tr\vrai\d") $((Get-ChildItem "$v\tr").Count)"
	cmd /c "rd /s /q $v\tr"; if ($r -ne 'un deux un trois 3') { Note "  $r" }; $r -eq 'un deux un trois 3' }
Essai 'dossier : pas un lien physique' { cmd /c "mklink /H $v\cible\g $v\cible\f" | Out-Null; $r = "[$((Get-Item "$v\cible").LinkType)] $((Get-Item "$v\cible\g").LinkType)"; Remove-Item "$v\cible\g"; $r -eq '[] HardLink' }
Essai 'fsutil reparsepoint' { (fsutil reparsepoint query "$l\jonc") -join ' ' -match '0xa0000003' }
Essai 'ecrire a travers un lien' { Add-Content "$l\rel" 'deux'; (Get-Content "$v\cible\f").Count -eq 2 -and (Get-Item "$l\rel").LinkType -eq 'SymbolicLink' }
# short targets are kept in the inode, long ones in a block of their own: the name of each link is the length of its target
Add-Type -Namespace Liens -Name W -MemberDefinition '[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] public static extern byte CreateSymbolicLinkW(string l, string t, uint f);'
New-Item -ItemType Directory "$v\longs" | Out-Null; $lengths = @(50..70) + @(120..135) + @(250..345) + 400, 511, 512, 513, 700, 1000
function Cible($n) { ('d\' * [Math]::Floor(($n - 1) / 2)) + $(if ($n % 2) { 'x' } else { 'xy' }) }
function Faux { @($lengths | ? { (Get-Item -LiteralPath "$v\longs\$_" -Force).Target -ne (Cible $_) }) }
Essai "liens de 50 a 1000 caracteres : $($lengths.Count) crees" { $e = @($lengths | ? { ![Liens.W]::CreateSymbolicLinkW("$v\longs\$_", (Cible $_), 0) }); if ($e) { Note "  refuses : $e" }; !$e }
Essai 'liens longs relus' { $e = Faux; if ($e) { Note "  faux : $e" }; !$e }
Essai 'liens longs relus apres demontage' { fsutil volume dismount $v | Out-Null; Start-Sleep 2; $e = Faux; if ($e) { Note "  faux : $e" }; !$e }
Essai 'supprimer un lien laisse la cible' { cmd /c "rmdir $l\drel & rmdir $l\jonc & del $l\abs" | Out-Null; !(Test-Path "$l\drel") -and !(Test-Path "$l\jonc") -and (Test-Path "$v\cible\f") }
Essai 'suppression recursive : la cible des jonctions reste' { New-Item -ItemType Directory "$v\sup" | Out-Null; Mk "/J $v\sup\j $v\cible"; cmd /c "rd /s /q $v\sup"; !(Test-Path "$v\sup") -and (Test-Path "$v\cible\f") }
Essai 'renommer un lien' { Rename-Item "$l\dabs" 'dabs2'; (Get-Content "$l\dabs2\f").Count -eq 2 }
Essai 'point de montage dans un dossier de C:' { New-Item -ItemType Directory C:\monte | Out-Null; $g = (mountvol $v /L).Trim(); mountvol C:\monte $g | Out-Null; $ok = Test-Path C:\monte\cible\f; mountvol C:\monte /D | Out-Null; $ok }
Mk "/H $v\cible\h $v\cible\f"
Essai 'lien physique : meme contenu, meme fichier' { Add-Content "$v\cible\h" 'trois'; (Get-Content "$v\cible\f").Count -eq 3 -and (fsutil file queryfileid "$v\cible\h") -eq (fsutil file queryfileid "$v\cible\f") }
Note "fsutil hardlink list : $((fsutil hardlink list "$v\cible\f" 2>&1) -join ' ; ')"
Essai 'supprimer un lien physique garde l''autre' { Remove-Item "$v\cible\f"; (Get-Content "$v\cible\h").Count -eq 3 }
Essai 'raccourci .lnk' { $s = New-Object -ComObject WScript.Shell; $c = $s.CreateShortcut("$v\r.lnk"); $c.TargetPath = "$v\cible\h"; $c.Save(); $s.CreateShortcut("$v\r.lnk").TargetPath -eq "$v\cible\h" }

Essai 'changer l''etiquette du volume' { cmd /c "label $v Etiq-xfs" | Out-Null; $e = (New-Object IO.DriveInfo $v).VolumeLabel; cmd /c "label $v ECRIRE" | Out-Null; $e -eq 'Etiq-xfs' -and (New-Object IO.DriveInfo $v).VolumeLabel -eq 'ECRIRE' }

# defragmentation and TRIM. Model: what Windows does on NTFS
Note "ScheduledDefrag : $((schtasks /query /tn \Microsoft\Windows\Defrag\ScheduledDefrag /xml) -join '')"
$nous = [xml]((schtasks /query /tn 'XFS for Windows\Optimisation' /xml) -join "`n"); $w = [xml]((schtasks /query /tn \Microsoft\Windows\Defrag\ScheduledDefrag /xml) -join "`n")
Note "tache XFS for Windows : $($nous.Task.Settings.OuterXml)"
# The period differs between Windows versions (every week in Windows 10 and 11)
function Reglages($t) { $s = $t.Task.Settings; "$($s.DisallowStartIfOnBatteries) $($s.StopIfGoingOnBatteries) $($s.StartWhenAvailable) $($s.IdleSettings.StopOnIdleEnd) $($s.IdleSettings.RestartOnIdle) $($s.MaintenanceSettings.Deadline)" }
Verdict ((Reglages $nous) -eq (Reglages $w)) "tache XFS for Windows : memes conditions que celle de Windows : $(Reglages $w)"
schtasks /run /tn 'XFS for Windows\Optimisation' | Out-Null
foreach ($i in 1..60) { Start-Sleep 2; $e = (Get-ScheduledTask -TaskPath '\XFS for Windows\' -TaskName Optimisation).State; if ("$e" -ne 'Running') { break } }
$e = (Get-ScheduledTaskInfo -TaskPath '\XFS for Windows\' -TaskName Optimisation).LastTaskResult; Verdict ($e -eq 0) "tache XFS for Windows lancee a la demande : code $e"
# from here on, Windows must not start it by itself in the middle of a test
Disable-ScheduledTask -TaskPath '\XFS for Windows\' -TaskName Optimisation | Out-Null
while (Get-Process xfsdefrag -ErrorAction SilentlyContinue) { Start-Sleep 1 }
Note "defrag C: $((defrag C: /A | ? { $_ }) -join ' ; ')"
Note "fsutil DisableDeleteNotify : $((fsutil behavior query DisableDeleteNotify) -join ' ; ')"
function Defrag([string[]]$a) { $o = & C:\t\xfsdefrag.exe @a 2>&1; $c = $LASTEXITCODE; Note "  xfsdefrag $a : $c, $($o -join ' ; ')"; return $c }
$b = New-Object byte[] 262144; $g = New-Object Random 5; $f = 0..3 | % { [IO.File]::Create("$v\frag$_") }
foreach ($i in 1..60) { foreach ($h in $f) { $g.NextBytes($b); $h.Write($b, 0, $b.Length); $h.Flush($true) } }
$f | % { $_.Close() }; $avant = 0..3 | % { Sha "$v\frag$_" }
Verdict ((Defrag $v, '/A') -eq 0) 'xfsdefrag : analyse'
Verdict ((Defrag $v, '/D', '/V') -eq 0) 'xfsdefrag : defragmentation'
$n = (fsutil file queryextents "$v\frag1" 2>&1) -join ' ; '; Note "  morceaux de frag1 : $n"
Verdict (!(Compare-Object $avant (0..3 | % { Sha "$v\frag$_" }))) 'contenu intact apres la defragmentation'
Verdict ((Defrag $v, '/L') -eq 0) 'xfsdefrag : TRIM'
$m = New-Object Threading.Mutex $true, "Global\VolFormatOptimize-Disk$((Get-Partition -DriveLetter $x).DiskNumber)"
Verdict ((Defrag $v, '/L') -eq 6 -and (Defrag $v, '/A') -eq 0) 'xfsdefrag : une seule optimisation a la fois par disque'; $m.ReleaseMutex(); $m.Dispose()
$p = Lettre 'ARBRE'; Verdict ((Defrag "${p}:", '/O', '/V') -eq 0) 'xfsdefrag : SSD'
Note "dates de TRIM : $((Get-ItemProperty 'HKLM:\SOFTWARE\XFS for Windows\Trim' | Out-String).Trim())"
Verdict ((& C:\t\xfsdefrag.exe "${p}:" /O /S) -match 'mois|month') 'xfsdefrag : un TRIM par mois au plus pour la tache'
Verdict ((Defrag 'C:', '/O') -eq 1) 'xfsdefrag refuse NTFS'
Defrag '/C', '/A' | Out-Null

# chkdsk module
$c = Get-ItemProperty 'HKLM:\SOFTWARE\VolFormat\Checkers\XFS' -ErrorAction SilentlyContinue
if (Test-Path 'HKLM:\SOFTWARE\VolFormat\FileSystems\XFS') { Verdict ($c.Library -eq 'C:\Program Files\XFS for Windows\uxfs.dll' -and $c.Signatures -eq '0:58465342' -and (Test-Path $c.OptimizeProgram) -and $c.OptimizeArguments -eq '%1 /O') 'cle Checkers pour chkdsk et defrag' }
function Verifie([string[]]$a) { $o = & C:\t\uxfs_test.exe C:\t\uxfs.dll @a 2>&1; Note "  uxfs $a : $((@($o) | select -Last 8) -join ' ; ')"; return "$(@($o)[-1])" }
Verdict ((Verifie $v) -like 'ChkdskEx 1 etat 0 *') 'chkdsk : lecture seule'
Verdict ((Verifie $v, 'f') -match 'ChkdskEx 1 etat [01] ') 'chkdsk /f'
Verdict ((Verifie 'C:', 'f') -eq 'ChkdskEx 0 etat 3 erreur 1005') 'chkdsk /f : NTFS refuse, rien n''est ecrit'
$h = [IO.File]::OpenRead("$v\cible\h"); Verdict ((Verifie $v, 'f') -like 'ChkdskEx 0 etat 3 *') 'chkdsk /f : volume utilise'
Verdict ((Verifie $v, 'f', 'x') -match 'ChkdskEx 1 etat [01] ') 'chkdsk /f /x'; try { $h.Close() } catch {}
Verdict (Test-Path "$v\cible\h") 'le volume est de nouveau utilisable'

# removal by software and return
Essai 'mise hors ligne puis en ligne' { $a = Sha "$v\projection"; Vide; Set-Disk $k.Number -IsOffline $true; Set-Disk $k.Number -IsOffline $false; Start-Sleep 3; $y = Lettre 'ECRIRE'; Note "  lettre $y"; $y -eq $x -and (Sha "$v\projection") -eq $a }
Essai 'verrou et demontage (fsutil)' { fsutil volume dismount $v | Out-Null; (Test-Path "$v\cible\h") }
$r = Run 'ECRIRE' 600 C:\t\win_tree.exe $v C:\t\out\avant.txt; Note "ECRIRE : code $r"
