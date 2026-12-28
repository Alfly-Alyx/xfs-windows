# The tests themselves, under Driver Verifier. Results in C:\t\out.
. C:\t\note.ps1
New-Item -ItemType Directory -Force C:\t\out | Out-Null
trap { Note "ECHEC $_"; continue }
function Verdict($ok, $what) { if ($ok) { Note "OK $what" } else { Note "ECHEC $what" } }
# A command that hangs must not stop the whole test.
function Run($what, $sec, $exe, $arg, $to) {
  $a = @{ FilePath = $exe; ArgumentList = $arg; PassThru = $true; WindowStyle = 'Hidden' }; if ($to) { $a.RedirectStandardOutput = $to }
  $p = Start-Process @a; $null = $p.Handle
  if (!$p.WaitForExit($sec * 1000)) { Note "ECHEC $what : bloque apres $sec s"; return -1 }; return $p.ExitCode }
function Disque($s) { Get-Disk | ? { $_.SerialNumber -and $_.SerialNumber.Trim().Trim('.') -like "*$s*" } | select -First 1 }
function Lettre($nom) {   # waits until Windows or the driver gives a letter
  foreach ($i in 1..40) { foreach ($d in [IO.DriveInfo]::GetDrives()) { try { if ($d.IsReady -and $d.VolumeLabel -eq $nom) { return $d.Name.Substring(0, 1) } } catch {} }; Start-Sleep 1 } }
function Etat($n) {       # why a volume is not mounted
  $q = Get-Partition -DiskNumber $n -ErrorAction SilentlyContinue
  foreach ($v in $q) {
    Note "  partition $($v.PartitionNumber) type [$($v.Type)] $($v.MbrType) $($v.GptType) lettre [$($v.DriveLetter)] chemins $($v.AccessPaths -join ' ')"
    $w = $v | Get-Volume -ErrorAction SilentlyContinue; Note "  volume [$($w.FileSystem)] [$($w.FileSystemLabel)] $($w.DriveType) $($w.OperationalStatus) $($w.Size)"
    foreach ($a in $v.AccessPaths) { Note "  dir $a : $((cmd /c "dir `"$a`"" 2>&1 | select -First 6) -join ' ; ')" } }
  if (!$q) { Note "  aucune partition : $((Get-Disk -Number $n | select PartitionStyle, IsOffline, OperationalStatus) -join '')" }
  Note "  mountvol : $((mountvol | Select-String 'Volume\{' -Context 0, 1) -join ' ; ')"
  Note "  fltmc : $((fltmc volumes) -join ' ; ')" }

# After a blue screen, Windows restarts and saves it: no second try
if (Test-Path C:\Windows\Minidump\*.dmp) { Note 'ECHEC ecran bleu'; sc.exe config xfsfsd start= disabled | Out-Null; verifier /reset | Out-Null; Note 'FIN'; Stop-Computer -Force; exit }
$court = Test-Path C:\t\court
if (Test-Path C:\t\lettre.txt) { . C:\t\redemarre.ps1; Note 'FIN'; Stop-Computer -Force; exit }
Note "demarre ; $((bcdedit | Select-String testsigning) -replace '\s+', ' ')"
$uraw = Test-Path C:\Windows\System32\uraw.dll
$r = Run 'installation' 300 C:\t\XFS-for-Windows-setup.exe /S; Verdict ($r -eq 0) "programme d'installation : code $r"
# only VolFormat adds uraw.dll, if it can be downloaded
$vf = Get-ItemProperty HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\VolFormat -ErrorAction SilentlyContinue; Note "VolFormat : [$($vf.DisplayVersion)]"
if (!$vf) { Verdict ((Test-Path C:\Windows\System32\uraw.dll) -eq $uraw) 'uraw.dll : ni ajoute, ni retire' } else { Verdict ((Get-Item C:\Windows\System32\uraw.dll).VersionInfo.ProductName -eq 'VolFormat') 'uraw.dll : celui de VolFormat' }
Note "installe : $((Get-ChildItem 'C:\Program Files\XFS for Windows').Name -join ' ')"
$r = & C:\t\load.exe xfsfsd
Verdict ($r -eq '0xc000010e') "xfsfsd.sys deja demarre par l'installation : $r"
if ($r -ne '0xc000010e') { Note 'FIN'; Stop-Computer -Force; exit }
Note "$(verifier /query | Select-String -Pattern 'xfsfsd' -Context 0, 4)"
Get-Disk | % { Note "disque $($_.Number) [$($_.SerialNumber)] $($_.Size) secteur $($_.LogicalSectorSize)" }


foreach ($n in 'ARBRE', 'DEBRANCHE', 'SECTEUR4K') {
  $k = Disque $n; if (!$k) { Note "ECHEC $n : disque absent"; continue }
  Set-Disk $k.Number -IsOffline $false
  $x = Lettre $n; Verdict $x "$n monte tout seul, lettre $x"; if (!$x) { Etat $k.Number; continue }
  Note "$n : $((New-Object IO.DriveInfo $x).DriveFormat)"
  if ($court) { continue }
  $r = Run $n 900 C:\t\win_tree.exe "${x}:" "C:\t\out\$n.txt"; Note "$n : code $r"
  if ($n -eq 'ARBRE') {
    # four readers at the same time
    $p = 1..4 | % { $q = Start-Process C:\t\win_tree.exe "${x}:" -PassThru -WindowStyle Hidden -RedirectStandardOutput "C:\t\p$_.txt"; $null = $q.Handle; $q }
    # the host stops everything after 7 minutes without a message
    foreach ($t in 1..15) { if (!@($p | ? { !$_.HasExited })) { break }; $null = ($p | ? { !$_.HasExited })[0].WaitForExit(60000)
      Note "  lectures simultanees : $(@($p | % { [int]$_.TotalProcessorTime.TotalSeconds }) -join ' ') s de calcul, $((Get-Item C:\t\p?.txt).Length -join ' ') octets" }
    if (@($p | ? { !$_.HasExited })) { Note 'ECHEC lectures simultanees : bloque' }
    $h = 1..4 | % { (Get-FileHash "C:\t\p$_.txt").Hash } | select -Unique
    Verdict ($h -eq (Get-FileHash C:\t\out\ARBRE.txt).Hash) 'quatre lectures simultanees identiques'
    Verdict ((Get-Item "${x}:\DONNEES").Length -eq 5000000) 'nom en majuscules'
    Note "fsutil : $((fsutil fsinfo volumeinfo "${x}:") -join ' ; ')"
    Note "chkdsk : $((cmd /c "echo n| chkdsk ${x}:" 2>&1) -join ' ; ')"
  }
  # removal with an open file, then return
  if ($n -eq 'SECTEUR4K') {
    $f = [IO.File]::OpenRead("${x}:\gros"); $null = $f.ReadByte()
    try { Set-Disk $k.Number -IsOffline $true } catch { Note "hors ligne : $_" }
    try { $f.Position = 20000000; $null = $f.ReadByte(); Note 'lecture apres mise hors ligne : reussie (cache)' } catch { Note 'lecture apres mise hors ligne : refusee' }
    $f.Close(); Set-Disk $k.Number -IsOffline $false; Start-Sleep 3
    Verdict (Lettre $n) 'remonte apres une mise hors ligne'
  }
}

. C:\t\ecrire.ps1

. C:\t\abime.ps1

# USB key: read completely, then unplugged during a read, several times
foreach ($tour in 1..$(if ($court) { 40 } else { 10 })) {
  Note 'HOTE brancher'
  foreach ($i in 1..30) { Start-Sleep 1; $k = Get-Disk | ? BusType -eq 'USB'; if ($k) { break } }
  if (!$k) { Note 'ECHEC cle USB absente'; break }
  # with the policy OfflineAll, a new disk is also read-only
  Note "  cle USB : hors ligne $($k.IsOffline), lecture seule $($k.IsReadOnly)"
  if ($k.IsReadOnly) { Set-Disk $k.Number -IsOffline $true -ErrorAction SilentlyContinue; Set-Disk $k.Number -IsReadOnly $false }
  if ((Get-Disk $k.Number).IsOffline) { Set-Disk $k.Number -IsOffline $false }
  $x = Lettre 'USB'; Verdict $x "cle USB montee toute seule, lettre $x (tour $tour)"; if (!$x) { Etat $k.Number; break }
  if ($tour -eq 1) { $r = Run 'USB' 600 C:\t\win_tree.exe "${x}:" C:\t\out\USB.txt; Note "USB : code $r" }
  if ($tour -eq 1) { Verdict ((Defrag "${x}:", '/L') -eq 4) 'xfsdefrag : TRIM demande sur un disque qui n''en a pas : code 4' }
  $p = Start-Process C:\t\win_tree.exe "${x}:" -PassThru -WindowStyle Hidden -RedirectStandardOutput C:\t\u.txt; $null = $p.Handle
  # what is saved (flushed) must survive being unplugged during other writes
  if ($tour -gt 1) { Verdict (Test-Path "${x}:\garde$($tour - 1)") "cle USB : fichier du tour precedent" }
  $b = New-Object byte[] 3000000; (New-Object Random $tour).NextBytes($b)
  $f = [IO.File]::Create("${x}:\garde$tour"); $f.Write($b, 0, $b.Length); $f.Flush($true); $f.Close()
  [IO.File]::AppendAllText("${x}:\garde.sha", "$((Get-FileHash "${x}:\garde$tour").Hash.ToLower())  garde$tour`n")
  $f = [IO.File]::OpenWrite("${x}:\garde.sha"); $f.Flush($true); $f.Close()
  $w = Start-Process powershell "-Command foreach (`$i in 1..100000) { [IO.File]::WriteAllBytes('${x}:\t${tour}_' + `$i, (New-Object byte[] (`$i * 997 % 300000))) }" -PassThru -WindowStyle Hidden
  Start-Sleep -Milliseconds (1500 * (1 + ($tour - 1) % 4)); Note 'HOTE arracher'
  Verdict $p.WaitForExit(120000) "arrachage pendant une lecture : le programme se termine (tour $tour)"
  foreach ($i in 1..30) { if (!(Get-Disk | ? BusType -eq 'USB')) { break }; Start-Sleep 1 }
  Verdict (!(Test-Path "${x}:\")) "lettre $x retiree"
  try { $w.Kill(); $null = $w.WaitForExit(20000) } catch {}
}
Verdict (Test-Path "$(Lettre 'ARBRE'):\un") 'les autres volumes repondent toujours'
Note "$((verifier /query | Select-String 'xfsfsd|Alloc|Fault') -join ' ; ')"
# installed again twice over a running driver: its files must still be there after the restart
foreach ($i in 1, 2) { $r = Run 'installation' 300 C:\t\XFS-for-Windows-setup.exe /S; Verdict ($r -eq 0 -and (Test-Path C:\Windows\System32\drivers\xfsfsd.sys) -and (Test-Path C:\Windows\System32\uxfs.dll)) "installe a nouveau sans redemarrer ($i) : code $r" }
# internal disk: same letter after a restart, without doing anything
Set-Content C:\t\lettre.txt (Lettre 'ECRIRE')
Restart-Computer -Force
