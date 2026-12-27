# Essais proprement dits, sous Driver Verifier. Resultats dans C:\t\out.
. C:\t\note.ps1
New-Item -ItemType Directory -Force C:\t\out | Out-Null
trap { Note "ECHEC $_"; continue }
function Verdict($ok, $what) { if ($ok) { Note "OK $what" } else { Note "ECHEC $what" } }
# Une commande qui se bloque ne doit pas arreter tout l'essai.
function Run($what, $sec, $exe, $arg, $to) {
  $a = @{ FilePath = $exe; ArgumentList = $arg; PassThru = $true; WindowStyle = 'Hidden' }; if ($to) { $a.RedirectStandardOutput = $to }
  $p = Start-Process @a; $null = $p.Handle
  if (!$p.WaitForExit($sec * 1000)) { Note "ECHEC $what : bloque apres $sec s"; return -1 }; return $p.ExitCode }
function Disque($s) { Get-Disk | ? { $_.SerialNumber -and $_.SerialNumber.Trim().Trim('.') -like "*$s*" } | select -First 1 }
function Lettre($nom) {   # attend que Windows ou le driver donne une lettre
  foreach ($i in 1..40) { foreach ($d in [IO.DriveInfo]::GetDrives()) { try { if ($d.IsReady -and $d.VolumeLabel -eq $nom) { return $d.Name.Substring(0, 1) } } catch {} }; Start-Sleep 1 } }
function Etat($n) {       # pourquoi un volume n'est pas monte
  $q = Get-Partition -DiskNumber $n -ErrorAction SilentlyContinue
  foreach ($v in $q) {
    Note "  partition $($v.PartitionNumber) type [$($v.Type)] $($v.MbrType) $($v.GptType) lettre [$($v.DriveLetter)] chemins $($v.AccessPaths -join ' ')"
    $w = $v | Get-Volume -ErrorAction SilentlyContinue; Note "  volume [$($w.FileSystem)] [$($w.FileSystemLabel)] $($w.DriveType) $($w.OperationalStatus) $($w.Size)"
    foreach ($a in $v.AccessPaths) { Note "  dir $a : $((cmd /c "dir `"$a`"" 2>&1 | select -First 6) -join ' ; ')" } }
  if (!$q) { Note "  aucune partition : $((Get-Disk -Number $n | select PartitionStyle, IsOffline, OperationalStatus) -join '')" }
  Note "  mountvol : $((mountvol | Select-String 'Volume\{' -Context 0, 1) -join ' ; ')"
  Note "  fltmc : $((fltmc volumes) -join ' ; ')" }
function Refuse($what, $act) { try { & $act; Note "ECHEC accepte : $what" } catch { Note "OK refuse : $what" } }

Note "demarre ; $((bcdedit | Select-String testsigning) -replace '\s+', ' ')"
Import-Certificate -FilePath C:\t\essai.cer -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
$r = & C:\t\load.exe openxfs
Verdict ($r -eq '0x00000000') "openxfs.sys demarre : $r"
if ($r -ne '0x00000000') {
  # chercher pourquoi : probe.sys lie ou signe autrement ; charge, il rend 0xc00000a3
  $d = 'C:\Windows\System32\drivers'
  function Essaie($f, $n) {
    Copy-Item $f "$d\$n.sys"; sc.exe create $n type= kernel start= demand binPath= "$d\$n.sys" | Out-Null
    $q = & C:\t\load.exe $n; sc.exe delete $n | Out-Null; $q }
  Note "temoin de Microsoft : $(Essaie "$d\null.sys" 'temoin')"
  Copy-Item C:\t\styles\nonsigne-probe.sys C:\t\styles\windows-probe.sys
  $c = New-SelfSignedCertificate -Type CodeSigningCert -Subject 'CN=essai windows' -CertStoreLocation Cert:\LocalMachine\My
  Set-AuthenticodeSignature C:\t\styles\windows-probe.sys $c -HashAlgorithm SHA256 | Out-Null
  $bon = $null
  Get-ChildItem C:\t\styles\*-probe.sys | % {
    $s = $_.Name -replace '-probe.sys'; $q = Essaie $_.FullName "p$s"; Note "style $s : $q"
    if ($q -eq '0xc00000a3' -and !$bon -and (Test-Path "C:\t\styles\$s-openxfs.sys")) { $bon = $s } }
  if ($bon) {
    Note "style choisi : $bon"
    Copy-Item "C:\t\styles\$bon-openxfs.sys" "$d\openxfs.sys"; $r = & C:\t\load.exe openxfs
    Verdict ($r -eq '0x00000000') "openxfs.sys ($bon) demarre : $r" }
}
if ($r -ne '0x00000000') { Note 'FIN'; Stop-Computer -Force; exit }
Note "$(verifier /query | Select-String -Pattern 'openxfs' -Context 0, 4)"
Get-Disk | % { Note "disque $($_.Number) [$($_.SerialNumber)] $($_.Size) secteur $($_.LogicalSectorSize)" }

foreach ($n in 'ARBRE', 'DEBRANCHE', 'SECTEUR4K') {
  $k = Disque $n; if (!$k) { Note "ECHEC $n : disque absent"; continue }
  Set-Disk $k.Number -IsOffline $false
  $x = Lettre $n; Verdict $x "$n monte tout seul, lettre $x"; if (!$x) { Etat $k.Number; continue }
  Note "$n : $((New-Object IO.DriveInfo $x).DriveFormat)"
  $r = Run $n 900 C:\t\win_tree.exe "${x}:" "C:\t\out\$n.txt"; Note "$n : code $r"
  if ($n -eq 'ARBRE') {
    # quatre lectures en meme temps
    $p = 1..4 | % { $q = Start-Process C:\t\win_tree.exe "${x}:" -PassThru -WindowStyle Hidden -RedirectStandardOutput "C:\t\p$_.txt"; $null = $q.Handle; $q }
    foreach ($q in $p) { if (!$q.WaitForExit(900000)) { Note 'ECHEC lectures simultanees : bloque' } }
    $h = 1..4 | % { (Get-FileHash "C:\t\p$_.txt").Hash } | select -Unique
    Verdict ($h -eq (Get-FileHash C:\t\out\ARBRE.txt).Hash) 'quatre lectures simultanees identiques'
    Verdict ((Get-Item "${x}:\DONNEES").Length -eq 5000000) 'nom en majuscules'
    Refuse 'creer' { [IO.File]::WriteAllText("${x}:\neuf", 'x') }
    Refuse 'modifier' { [IO.File]::WriteAllText("${x}:\un", 'x') }
    Refuse 'supprimer' { [IO.File]::Delete("${x}:\un") }
    Refuse 'renommer' { [IO.File]::Move("${x}:\un", "${x}:\deux") }
    Note "fsutil : $((fsutil fsinfo volumeinfo "${x}:") -join ' ; ')"
    Note "chkdsk : $((cmd /c "echo n| chkdsk ${x}:" 2>&1) -join ' ; ')"
  }
  # retrait avec un fichier ouvert, puis retour
  if ($n -eq 'SECTEUR4K') {
    $f = [IO.File]::OpenRead("${x}:\gros"); $null = $f.ReadByte()
    try { Set-Disk $k.Number -IsOffline $true } catch { Note "hors ligne : $_" }
    try { $f.Position = 20000000; $null = $f.ReadByte(); Note 'lecture apres mise hors ligne : reussie (cache)' } catch { Note 'lecture apres mise hors ligne : refusee' }
    $f.Close(); Set-Disk $k.Number -IsOffline $false; Start-Sleep 3
    Verdict (Lettre $n) 'remonte apres une mise hors ligne'
  }
}

# cle USB : lecture complete, puis arrachage pendant une lecture, plusieurs fois
foreach ($tour in 1..4) {
  Note 'HOTE brancher'
  foreach ($i in 1..30) { Start-Sleep 1; $k = Get-Disk | ? BusType -eq 'USB'; if ($k) { break } }
  if (!$k) { Note 'ECHEC cle USB absente'; break }
  if ($k.IsOffline) { Set-Disk $k.Number -IsOffline $false }
  $x = Lettre 'USB'; Verdict $x "cle USB montee toute seule, lettre $x (tour $tour)"; if (!$x) { Etat $k.Number; break }
  if ($tour -eq 1) { $r = Run 'USB' 600 C:\t\win_tree.exe "${x}:" C:\t\out\USB.txt; Note "USB : code $r" }
  $p = Start-Process C:\t\win_tree.exe "${x}:" -PassThru -WindowStyle Hidden -RedirectStandardOutput C:\t\u.txt; $null = $p.Handle
  Start-Sleep -Milliseconds (300 * $tour); Note 'HOTE arracher'
  Verdict $p.WaitForExit(120000) "arrachage pendant une lecture : le programme se termine (tour $tour)"
  foreach ($i in 1..30) { if (!(Get-Disk | ? BusType -eq 'USB')) { break }; Start-Sleep 1 }
  Verdict (!(Test-Path "${x}:\")) "lettre $x retiree"
}
Verdict (Test-Path "$(Lettre 'ARBRE'):\un") 'les autres volumes repondent toujours'
Note "$((verifier /query | Select-String 'openxfs|Alloc|Fault') -join ' ; ')"
Note 'FIN'
Stop-Computer -Force
