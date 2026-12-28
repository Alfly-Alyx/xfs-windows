# XFS inside LUKS volumes made by Linux, on a real Windows: xfsunlock.exe, the driver, the menus.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"; $exe = "$dir\xfsunlock.exe"; $uxfs = "$dir\uxfs.dll"
[IO.File]::WriteAllText("$pwd\faux.key", 'faux')
# "code text"; the text is in UTF-8
function Luks($arguments, $key = "$Files\luks.key") {
  $p = Start-Process $exe $arguments -RedirectStandardInput $key -RedirectStandardOutput out.txt -PassThru; $h = $p.Handle
  if (!$p.WaitForExit(90000)) { $p.Kill(); return 'sans fin' }; "$($p.ExitCode) $([IO.File]::ReadAllText("$pwd\out.txt").Trim())" }
function Sum($name) { $n = Number $name; [Raw]::Look("\\.\PhysicalDrive$n", 0, 338 * $MiB)[0] }
function Fs($l) { "$((New-Object IO.DriveInfo $l).DriveFormat)" }
function Wrong($name, $l) { $n = 0; $all = 0; foreach ($line in Get-Content "$Files\$name.sum") { $all++; $s, $p = $line -split '  ', 2
    if ((Get-FileHash -LiteralPath "${l}:\$p" -EA 0).Hash -ne $s) { $n++ } }; "$n sur $all" }
$shell = New-Object -ComObject Shell.Application
function Verbs($l) { $i = $(if ($l) { $shell.NameSpace(17).ParseName("${l}:\") } else { $shell.NameSpace(17).Self }); "$(@($i.Verbs() | % { $_.Name -replace '&' } | ? { $_ -match 'XFS' }) -join ' + ')" }
function Remembered { @((Get-Item HKLM:\SYSTEM\MountedDevices).Property | ? { $_ -like '\DosDevices\*' } | % { $_.Substring(12) } | sort) -join ' ' }
function Attach($name) { Disk $name attach; Start-Sleep 3; (Get-Partition -DiskNumber (Number $name) -EA 0 | ? DriveLetter | select -First 1).DriveLetter }
# the path of the only volume without a letter, from the list
function Guid { ((Luks '/list') -split "`n" | ? { $_ -match ' \|  \| locked' } | select -First 1) -replace '^(0 )+' -replace ' \|.*' }
function Tried($a) { try { & $a; 'accepte' } catch { "refuse {0:x8}" -f $_.Exception.InnerException.HResult } }

Title 'XFS sans chiffrement, partition Linux'
$l = "$(Attach LINUX)"; Check 'une lettre' $l '?'; Check 'monte' (Fs $l) XFS; Check 'ecriture' (Tried { [IO.File]::WriteAllText("${l}:\essai", 'x') }) accepte
Disk LINUX detach; Start-Sleep 2; Check 'rebranche : meme lettre' "$(Attach LINUX)" $l; Check 'fichier' (Test-Path "${l}:\essai") True; Disk LINUX detach

Title 'menus'
"  C: [$(Verbs C)]"; Check 'aucune entree sur un disque NTFS' (Verbs C) ''; Check 'une entree sur Ce PC' (Verbs) '*(XFS)*'

Title 'menus : essais'
$k = 'HKLM:\Software\Classes\Drive\shell\XFSUnlock'; $pc = 'HKLM:\Software\Classes\CLSID\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\shell'
"  Ce PC : cles [$((Get-ChildItem -LiteralPath $pc -EA 0).PSChildName -join ' ')], commandes [$(@($shell.NameSpace(17).Self.Verbs() | % { $_.Name }) -join ' | ')]"
"  BitLocker : $(Get-ChildItem HKLM:\Software\Classes\Drive\shell | % { "$($_.PSChildName) <$($_.GetValue('AppliesTo'))>" })"
$l = "$(Attach LEXT)"; $was = (Get-ItemProperty $k).AppliesTo
foreach ($p in "${l}:\", 'C:\') { $i = $shell.NameSpace(17).ParseName($p); "  $p systeme [$($i.ExtendedProperty('System.Volume.FileSystem'))] BitLocker [$($i.ExtendedProperty('System.Volume.BitLockerProtection'))] chemin [$($i.ExtendedProperty('System.ItemPathDisplay'))] nom [$($i.ExtendedProperty('System.ItemNameDisplay'))] taille [$($i.ExtendedProperty('System.Capacity'))]" }
$b = 'System.Volume.BitLockerProtection'
foreach ($q in "${b}:=7", "${b}:7", "${b}:>=7", "${b}:=$b#Unknown", "NOT (${b}:=$b#On OR ${b}:=$b#Off OR ${b}:=$b#Encrypting OR ${b}:=$b#Decrypting OR ${b}:=$b#Suspended OR ${b}:=$b#Locked)", "${b}:=$b#Off", 'System.Volume.BitLockerCanChangePin:=System.StructuredQueryType.Boolean#False') {
  Set-ItemProperty $k AppliesTo $q; "  <$q> : $l [$(Verbs $l)], C [$(Verbs C)]" }
Set-ItemProperty $k AppliesTo $was; Disk LEXT detach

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
Check 'suppression' (Tried { [IO.File]::Delete("${l}:\programme") }) 'refuse 80070013'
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
$r = Luks "/stdin $g"; $l = "$r"[-2]; Check 'deverrouille' $r '0 *:'; Check 'verrouille' (Luks "/stdin /lock ${l}:") '0 *'; Start-Sleep 1; Check 'lettre retiree' (Test-Path "${l}:") False
Check 'rien n''est ecrit' ((Sum LUN) -eq $sum) True; Disk LUN detach

Title 'AES-CBC-ESSIV'
$l = "$(Attach LCBC)"; $sum = Sum LCBC; Check 'deverrouille' (Luks "/stdin ${l}:") '0 *'; Check 'fichiers differents' (Wrong LCBC $l) '0 sur 152'; Check 'verrouille' (Luks "/stdin /lock ${l}:") '0 *'; Check 'rien n''est ecrit' ((Sum LCBC) -eq $sum) True; Disk LCBC detach

Title 'refus'
$l = "$(Attach LSERPENT)"; $sum = Sum LSERPENT; Check 'serpent' (Luks "/stdin ${l}:") '5 *serpent*'; Check 'reste verrouille' (Fs $l) ''; Check 'rien n''est ecrit' ((Sum LSERPENT) -eq $sum) True; Disk LSERPENT detach
$l = "$(Attach LEXT)"; $sum = Sum LEXT; Check 'ext4 dedans' (Luks "/stdin ${l}:") '4 *(seen: ext)*'; Check 'reste verrouille' (Fs $l) ''; Check 'rien n''est ecrit' ((Sum LEXT) -eq $sum) True; Disk LEXT detach
Check 'disque NTFS' (Luks '/stdin C:') '2 *'

Title 'disque entier, sans partition'
$l = "$(Attach LENTIER)"; $sum = Sum LENTIER; "  lettre [$l], partitions $(@(Get-Partition -DiskNumber (Number LENTIER) -EA 0).Count), style $((Get-Disk (Number LENTIER)).PartitionStyle)"; $list = Luks '/list'; "  $list"; Check 'dans la liste' $list '*| disk |*'
Check 'rien n''est ecrit' ((Sum LENTIER) -eq $sum) True; Disk LENTIER detach

Title 'fenetres'
Add-Type -AssemblyName System.Drawing, System.Windows.Forms
function Picture($name) { $s = [Windows.Forms.Screen]::PrimaryScreen.Bounds; $b = New-Object Drawing.Bitmap $s.Width, $s.Height; $g = [Drawing.Graphics]::FromImage($b)
  try { $g.CopyFromScreen(0, 0, 0, 0, $b.Size) } catch { "  image impossible : $_"; return }; $m = New-Object IO.MemoryStream
  $c = [Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | ? MimeType -eq 'image/jpeg'; $q = New-Object Drawing.Imaging.EncoderParameters 1; $q.Param[0] = New-Object Drawing.Imaging.EncoderParameter ([Drawing.Imaging.Encoder]::Quality), ([long]40)
  $b.Save($m, $c, $q); $t = [Convert]::ToBase64String($m.ToArray()); for ($i = 0; $i -lt $t.Length; $i += 4000) { "IMAGE $name $($t.Substring($i, [Math]::Min(4000, $t.Length - $i)))" } }
(New-Object -ComObject Shell.Application).MinimizeAll()
$l = "$(Attach LARGON)"; $u = Attach LUN
$p = Start-Process $exe "${l}:" -PassThru; Start-Sleep 6; Picture passe; "  fenetre : $((Get-Process -Id $p.Id -EA 0).MainWindowTitle)"; Stop-Process -Id $p.Id -Force -EA 0; Get-Process CredentialUIBroker -EA 0 | Stop-Process -Force
$p = Start-Process $exe -PassThru; Start-Sleep 5; Picture liste; "  fenetre : $((Get-Process -Id $p.Id -EA 0).MainWindowTitle)"; Stop-Process -Id $p.Id -Force -EA 0
Disk LUN detach

Title 'desinstallation, volume deverrouille'
Check 'deverrouille' (Luks "/stdin ${l}:") '0 *'
$p = Start-Process "$dir\Uninstall.exe" "/S _?=$dir" -Wait -PassThru; Check 'desinstalle' $p.ExitCode 0
Check 'programme retire' (Test-Path $exe) False
Check 'menus retires' @('Drive\shell\XFSUnlock', 'Drive\shell\XFSLock', 'CLSID\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\shell\XFSUnlock' | ? { Test-Path -LiteralPath "HKLM:\Software\Classes\$_" }).Count 0
Disk LARGON detach
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
