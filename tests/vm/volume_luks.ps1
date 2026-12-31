# XFS inside LUKS volumes made by Linux, on a real Windows: xfsunlock.exe, the driver, the menus.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"; $exe = "$dir\xfsunlock.exe"; $uxfs = "$dir\uxfs.dll"
[IO.File]::WriteAllText("$pwd\faux.key", 'faux')
# "code text"; the text is in UTF-8
function Luks($arguments, $key = "$Files\luks.key") {
  $p = Start-Process $exe $arguments -RedirectStandardInput $key -RedirectStandardOutput out.txt -PassThru; $h = $p.Handle
  if (!$p.WaitForExit(90000)) { $p.Kill(); return 'sans fin' }; "$($p.ExitCode) $([IO.File]::ReadAllText("$pwd\out.txt").Trim())" }
function Sum($name) { $n = Number $name; [Raw]::Look("\\.\PhysicalDrive$n", 0, (Get-Disk $n).Size)[0] }
function Fs($l) { "$((New-Object IO.DriveInfo $l).DriveFormat)" }
function Wrong($name, $l) { $n = 0; $all = 0; foreach ($line in Get-Content "$Files\$name.sum") { $all++; $s, $p = $line -split '  ', 2
    if ((Get-FileHash -LiteralPath "${l}:\$p" -EA 0).Hash -ne $s) { $n++ } }; "$n sur $all" }
function Remembered { @((Get-Item HKLM:\SYSTEM\MountedDevices).Property | ? { $_ -like '\DosDevices\*' } | % { $_.Substring(12) } | sort) -join ' ' }
function Attach($name) { Disk $name attach; Start-Sleep 3; (Get-Partition -DiskNumber (Number $name) -EA 0 | ? DriveLetter | select -First 1).DriveLetter }
# the path of the only volume without a letter, from the list
function Guid { ((Luks '/list') -split "`n" | ? { $_ -match ' \|  \| locked' } | select -First 1) -replace '^(0 )+' -replace ' \|.*' }
function Tried($a) { try { & $a; 'accepte' } catch { "refuse {0:x8}" -f $_.Exception.InnerException.HResult } }

Title 'XFS sans chiffrement, partition Linux'
$l = "$(Attach LINUX)"; Check 'une lettre' $l '?'; Check 'monte' (Fs $l) XFS; Check 'ecriture' (Tried { [IO.File]::WriteAllText("${l}:\essai", 'x') }) accepte
foreach ($i in 1, 2) {
  Disk LINUX detach; Start-Sleep 3; Check 'debranche : lettre liberee' "$((mountvol) -match "^\s+${l}:")" ''; Check 'lettre gardee pour son retour' (Remembered) "*${l}:*"
  Check 'rebranche : meme lettre' "$(Attach LINUX)" $l; Check 'fichier' (Test-Path "${l}:\essai") True }
Disk LINUX detach

Title 'refus d''ecrire : ce que fait NTFS sur un disque en lecture seule'
"create vdisk file=$Files\LECTURE.vhdx maximum=100 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2; [IO.File]::WriteAllText('V:\f', 'x'); Disk LECTURE detach
"select vdisk file=$Files\LECTURE.vhdx", 'attach vdisk readonly' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 3
$ntfs = @((Tried { [IO.File]::WriteAllText('V:\n', 'x') }), (Tried { [IO.File]::OpenWrite('V:\f').Close() }), (Tried { [IO.File]::Delete('V:\f') }), (Tried { [IO.Directory]::CreateDirectory('V:\d') })) -join ', '; "  creer, ouvrir pour ecrire, supprimer, creer un dossier : $ntfs"; Disk LECTURE detach

Title 'menus'
"  C: [$(Verbs C)]"; Check 'aucune entree sur un disque NTFS' (Verbs C) ''; Check 'une entree sur Ce PC' (Verbs) '*(XFS)*'

Title 'LUKS2, Argon2id 1 Gio, secteurs de 4096'
$l = "$(Attach LARGON)"; "  lettre [$l]"; $sum = Sum LARGON; Check 'verrouille : pas de systeme de fichiers' (Fs $l) ''
Check 'entree Deverrouiller' (Verbs $l) 'Unlock with XFS'
Check 'reparation refusee' (Uxfs $uxfs "${l}:" f) '*ChkdskEx 0 *'; Check 'defragmentation refusee' (Defrag "${l}:" /O) '1, *'
Check 'mot de passe faux' (Luks "/stdin ${l}:" "$pwd\faux.key") '3 *'; Check 'toujours verrouille' (Fs $l) ''
$t = Get-Date; Check 'deverrouille' (Luks "/stdin ${l}:") "0 *$l`:"; "  en $([int]((Get-Date) - $t).TotalMilliseconds) ms"
Check 'monte' (Fs $l) XFS; "  $(Luks '/list')"; Check 'entree Verrouiller' (Verbs $l) 'Lock with XFS'
Check 'fichiers differents' (Wrong LARGON $l) '0 sur 152'; Check 'lecture seule' "$(fsutil fsinfo volumeinfo "${l}:")" '*Is ReadOnly*'
Check 'lien symbolique lu' ([IO.File]::ReadAllBytes("${l}:\lien").Length -eq [IO.File]::ReadAllBytes("${l}:\dossier\f1").Length) True
Check 'ecriture' (Tried { [IO.File]::WriteAllText("${l}:\essai", 'x') }) 'refuse 80070013'
Check 'refus d''ecrire, comme NTFS' (@((Tried { [IO.File]::WriteAllText("${l}:\n", 'x') }), (Tried { [IO.File]::OpenWrite("${l}:\programme").Close() }), (Tried { [IO.File]::Delete("${l}:\programme") }), (Tried { [IO.Directory]::CreateDirectory("${l}:\d") })) -join ', ') ($ntfs -replace 'accepte', 'refuse 80070005')
Check 'chkdsk, sans reparer' (Uxfs $uxfs "${l}:") '*ChkdskEx 1 etat 0 *'; Check 'chkdsk /f refuse' (Uxfs $uxfs "${l}:" f) '*LUKS volume*ChkdskEx 0 *'
Check 'toujours deverrouille' (Fs $l) XFS; Check 'defragmentation refusee' (Defrag "${l}:" /O) '[1-9]*, *'; Check 'TRIM refuse' (Defrag "${l}:" /L) '[1-9]*, *'
Check 'verrouille' (Luks "/stdin /lock ${l}:") '0 *'; Check 'plus de fichiers' "$(Fs $l)$(Test-Path "${l}:\programme")" False; Check 'entrees apres' (Verbs $l) 'Unlock with XFS'
Check 'verrouiller deux fois' (Luks "/stdin /lock ${l}:") '2 *'
Check 'deverrouille de nouveau' (Luks "/stdin ${l}:") '0 *'; $h = [IO.File]::Open("${l}:\dossier\autre\grand", 'Open', 'Read', 'ReadWrite'); $b = New-Object byte[] 4096; $u = $h.Read($b, 0, 4096)
Check 'fichier ouvert : occupe' (Luks "/stdin /lock ${l}:") '6 *'; Check 'lisible' (Tried { $h.Position = 30MB; $u = $h.Read($b, 0, 4096) }) accepte
Check 'verrouille de force' (Luks "/stdin /lock /force ${l}:") '0 *'; $h.Position = 50MB; Check 'plus lisible' (Tried { $u = $h.Read($b, 0, 4096) }) 'refuse*'; $h.Close()
Check 'deverrouille' (Luks "/stdin ${l}:") '0 *'; Disk LARGON detach; Start-Sleep 2; $l = "$(Attach LARGON)"; Check 'rebranche : verrouille' (Fs $l) ''
Check 'rien n''est ecrit' ((Sum LARGON) -eq $sum) True; Disk LARGON detach

Title 'LUKS1, partition Linux sans lettre'
$known = Remembered; $l = "$(Attach LUN)"; $sum = Sum LUN; Check 'pas de lettre' "[$l]" '[[]]'; $g = Guid; "  $g"; $list = Luks '/list'; "  $list"; Check 'dans la liste' $list '*locked*'
$r = Luks "/stdin $g"; Check 'deverrouille' $r '0 *:'; $l = "$r"[-2]; Check 'monte' (Fs $l) XFS; Check 'fichiers differents' (Wrong LUN $l) '0 sur 152'
Check 'lettre pas gardee par Windows' ((Remembered) -eq $known) True; "  lettres : $(Remembered)"
Disk LUN detach; Start-Sleep 2; $l = "$(Attach LUN)"; Check 'rebranche : pas de lettre' "[$l]" '[[]]'
$g = Guid; $r = Luks "/stdin $g"; $l = "$r"[-2]; Check 'deverrouille' $r '0 *:'; Check 'verrouille' (Luks "/stdin /lock ${l}:") '0 *'; Start-Sleep 1; Check 'lettre retiree' (Test-Path "${l}:") False
Check 'rien n''est ecrit' ((Sum LUN) -eq $sum) True; Disk LUN detach

Title 'AES-CBC-ESSIV'
$l = "$(Attach LCBC)"; $sum = Sum LCBC; Check 'deverrouille' (Luks "/stdin ${l}:") '0 *'; Check 'fichiers differents' (Wrong LCBC $l) '0 sur 152'; Check 'verrouille' (Luks "/stdin /lock ${l}:") '0 *'; Check 'rien n''est ecrit' ((Sum LCBC) -eq $sum) True; Disk LCBC detach

Title 'refus'
$l = "$(Attach LSERPENT)"; $sum = Sum LSERPENT; Check 'serpent' (Luks "/stdin ${l}:") '5 *serpent*'; Check 'reste verrouille' (Fs $l) ''; Check 'rien n''est ecrit' ((Sum LSERPENT) -eq $sum) True; Disk LSERPENT detach
$l = "$(Attach LEXT)"; $sum = Sum LEXT; Check 'ext4 dedans' (Luks "/stdin ${l}:") '4 *(seen: ext)*'; Check 'reste verrouille' (Fs $l) ''; Check 'rien n''est ecrit' ((Sum LEXT) -eq $sum) True; Disk LEXT detach
Check 'disque NTFS' (Luks '/stdin C:') '2 *'

Title 'LVM dans LUKS'
$l = "$(Attach LVM1)"; $sum = Sum LVM1; Check 'deverrouille' (Luks "/stdin ${l}:") "0 *$l`:"; Check 'monte' "$(Fs $l) $((New-Object IO.DriveInfo $l).VolumeLabel)" 'XFS SECRET'; Check 'fichiers differents' (Wrong LVM1 $l) '0 sur 152'
Check 'taille' "$([int]((New-Object IO.DriveInfo $l).TotalSize / 1MB))" '2??'; Check 'ecriture' (Tried { [IO.File]::WriteAllText("${l}:\essai", 'x') }) 'refuse 80070013'
Check 'chkdsk, sans reparer' (Uxfs $uxfs "${l}:") '*ChkdskEx 1 etat 0 *'; Check 'chkdsk /f refuse' (Uxfs $uxfs "${l}:" f) '*LUKS volume*ChkdskEx 0 *'; Check 'toujours deverrouille' (Fs $l) XFS
Check 'verrouille' (Luks "/stdin /lock ${l}:") '0 *'; Check 'plus de fichiers' "$(Fs $l)" ''; Check 'nom qui n''existe pas' (Luks "/stdin /volume fedora/rien ${l}:") '4 *fedora/swap: swap, fedora/root: XFS*'; Check 'rien n''est ecrit' ((Sum LVM1) -eq $sum) True; Disk LVM1 detach
$l = "$(Attach LVM2)"; $sum = Sum LVM2; Check 'deux volumes : sans nom' (Luks "/stdin ${l}:") '4 *deux/*: XFS, deux/*: XFS*'; Check 'reste verrouille' (Fs $l) ''
Check 'le premier' (Luks "/stdin /volume deux/root ${l}:") '0 *'; Check 'monte' "$(Fs $l) $((New-Object IO.DriveInfo $l).VolumeLabel)" 'XFS RACINE'; Check 'verrouille' (Luks "/stdin /lock ${l}:") '0 *'
Check 'l''autre' (Luks "/stdin /volume deux/home ${l}:") '0 *'; Check 'monte' "$(Fs $l) $((New-Object IO.DriveInfo $l).VolumeLabel)" 'XFS SECRET'; Check 'fichiers differents' (Wrong LVM2 $l) '0 sur 152'; Check 'verrouille' (Luks "/stdin /lock ${l}:") '0 *'
Check 'rien n''est ecrit' ((Sum LVM2) -eq $sum) True; Disk LVM2 detach
$l = "$(Attach LVM3)"; $sum = Sum LVM3; Check 'miroir refuse' (Luks "/stdin /volume miroir/double ${l}:") '4 *miroir/double: raid1*'; Check 'son voisin' (Luks "/stdin ${l}:") '0 *'; Check 'fichiers differents' (Wrong LVM3 $l) '0 sur 152'
Disk LVM3 detach; Start-Sleep 2; $l = "$(Attach LVM3)"; Check 'rebranche : verrouille' (Fs $l) ''; Check 'rien n''est ecrit' ((Sum LVM3) -eq $sum) True; Disk LVM3 detach

Title 'disque entier, sans partition'
$l = "$(Attach LENTIER)"; $sum = Sum LENTIER; "  lettre [$l], partitions $(@(Get-Partition -DiskNumber (Number LENTIER) -EA 0).Count), style $((Get-Disk (Number LENTIER)).PartitionStyle)"; $list = Luks '/list'; "  $list"; Check 'dans la liste' $list '*| disk |*'
Check 'rien n''est ecrit' ((Sum LENTIER) -eq $sum) True; Disk LENTIER detach

Title 'fenetres'
(New-Object -ComObject Shell.Application).MinimizeAll()
$l = "$(Attach LARGON)"; $u = Attach LUN
$p = Start-Process $exe "${l}:" -PassThru; Start-Sleep 6; Picture passe; "  fenetre : $((Get-Process -Id $p.Id -EA 0).MainWindowTitle)"; Stop-Process -Id $p.Id -Force -EA 0; Get-Process CredentialUIBroker -EA 0 | Stop-Process -Force
$p = Start-Process $exe -PassThru; Start-Sleep 5; Picture liste; "  fenetre : $((Get-Process -Id $p.Id -EA 0).MainWindowTitle)"; Stop-Process -Id $p.Id -Force -EA 0
Disk LUN detach
$l2 = "$(Attach LVM2)"; $p = Start-Process $exe "${l2}:" -PassThru; Start-Sleep 5; [Windows.Forms.SendKeys]::SendWait([IO.File]::ReadAllText("$Files\luks.key") + '{ENTER}'); Start-Sleep 5; Picture choix; Stop-Process -Id $p.Id -Force -EA 0; Get-Process CredentialUIBroker -EA 0 | Stop-Process -Force; Disk LVM2 detach

Title 'desinstallation, volume deverrouille'
Check 'deverrouille' (Luks "/stdin ${l}:") '0 *'
Check 'desinstallation, commandes du README' (Steps $kit 2) 0; Check 'sans redemarrer : installation refusee' (Steps $kit 0) '*1072*'; Check 'retire a nouveau' (Steps $kit 2) '*'
Check 'menus retires' @('Drive\shell\XFSUnlock', 'Drive\shell\XFSLock', 'Drive\shell\XFSBitLocker', 'CLSID\{4D1C3A60-7B0E-4E0B-9C55-0E1B7A5F58F1}', 'CLSID\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\shell\XFSUnlock' | ? { Test-Path -LiteralPath "HKLM:\Software\Classes\$_" }).Count 0
Disk LARGON detach
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
