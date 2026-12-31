# Speed of XFS and of NTFS, in turns, on the same virtual disk (fixed size) of the same machine.
# DiskSpd is the tool of Microsoft; the rest is what a person does: copies and many small files.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"; $rounds = 5; $name = 'VITESSE'
curl.exe -sfL --retry 5 -o "$pwd\diskspd.zip" https://github.com/microsoft/diskspd/releases/download/v2.2/DiskSpd.ZIP; Expand-Archive diskspd.zip diskspd -Force; $spd = "$pwd\diskspd\amd64\diskspd.exe"; Check 'diskspd' (Test-Path $spd) True
Add-Type -TypeDefinition @'
using System; using System.IO;
public static class Work {
  static readonly byte[] big = new byte[1 << 20];
  public static long Write(string path, int mb) { new Random(1).NextBytes(big); using (var f = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None, 4096)) for (int i = 0; i < mb; i++) f.Write(big, 0, big.Length); return (long)mb << 20; }
  public static long Read(string path) { long all = 0; int n; using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 4096, FileOptions.SequentialScan)) while ((n = f.Read(big, 0, big.Length)) > 0) all += n; return all; }
  public static void Small(string dir, int count) { var b = new byte[8192]; new Random(2).NextBytes(b); for (int i = 0; i < count; i++) { if (i % 500 == 0) Directory.CreateDirectory(dir + "\\" + i / 500); File.WriteAllBytes(dir + "\\" + i / 500 + "\\f" + i, b); } }
  public static int ReadSmall(string dir) { int n = 0; foreach (var f in Directory.EnumerateFiles(dir, "*", SearchOption.AllDirectories)) if (File.ReadAllBytes(f).Length == 8192) n++; return n; } }
'@
Set-MpPreference -DisableRealtimeMonitoring $true -EA 0; "antivirus en temps reel : $((Get-MpComputerStatus -EA 0).RealTimeProtectionEnabled)"
$os = Get-CimInstance Win32_OperatingSystem; "machine : $($os.Caption) $($os.Version), $((Get-CimInstance Win32_Processor | select -First 1).Name), $($env:NUMBER_OF_PROCESSORS) processeurs, $([int]($os.TotalVisibleMemorySize / 1MB)) Gio"
"create vdisk file=$Files\$name.vhdx maximum=8192 type=fixed", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
$real = Get-Partition -DriveLetter "$Files"[0] | Get-Disk; "disque virtuel fixe de 8 Gio sur $("$Files"[0]): ($($real.FriendlyName)), $((Get-Partition -DriveLetter V | Get-Disk).PhysicalSectorSize) octets par secteur"
$all = @{}
function Add-Result($what, $fs, $value) { if (!$all["$what|$fs"]) { $all["$what|$fs"] = @() }; $all["$what|$fs"] += [double]$value }
function Time($what, $fs, $bytes, $do) { $t = [Diagnostics.Stopwatch]::StartNew(); & $do; $s = $t.Elapsed.TotalSeconds; Add-Result $what $fs $(if ($bytes) { $bytes / 1MB / $s } else { $s }) }
# what was written is no longer in memory
function Cold { Write-VolumeCache V; Disk $name detach; Start-Sleep 1; Disk $name attach; foreach ($i in 1..20) { if (Test-Path V:\) { break }; Start-Sleep -Milliseconds 300 }; Start-Sleep 1 }
function Spd($what, $fs, $options, $unit) {
  [xml]$x = & $spd -Rxml -d8 -W2 -Su -L -Z1M @options V:\banc.dat; $n = 0; foreach ($t in $x.Results.TimeSpan.Thread) { foreach ($g in $t.Target) { $n += $(if ($unit -eq 'Mo/s') { [double]$g.BytesCount / 1MB } else { [double]$g.IOCount }) } }
  Add-Result $what $fs ($n / [double]$x.Results.TimeSpan.TestTimeSeconds) }
foreach ($round in 1..$rounds) { foreach ($fs in $(if ($round % 2) { 'NTFS', 'XFS' } else { 'XFS', 'NTFS' })) {
  if ($fs -eq 'XFS') { $o = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' VITESSE 4096 1 2>&1 } else { $o = cmd /c 'format V: /FS:NTFS /A:4096 /Q /Y /V:VITESSE 2>&1' }
  Start-Sleep 2; if ((New-Object IO.DriveInfo V).DriveFormat -ne $fs) { Check 'formatage' "$o" $fs; continue }
  # through the cache of Windows, until everything is on the disk
  Time 'gros fichier, ecriture (Mio/s)' $fs 2GB { $null = [Work]::Write('V:\gros', 2048); Write-VolumeCache V }
  Cold; Time 'gros fichier, lecture (Mio/s)' $fs 2GB { if ([Work]::Read('V:\gros') -ne 2GB) { 'ECHEC  taille' } }; Remove-Item V:\gros
  Time '10000 fichiers de 8 Kio, creation (s)' $fs 0 { [Work]::Small('V:\petits', 10000); Write-VolumeCache V }
  Cold; Time '10000 fichiers de 8 Kio, lecture (s)' $fs 0 { $n = [Work]::ReadSmall('V:\petits'); if ($n -ne 10000) { "ECHEC  $n fichiers" } }
  Time '10000 fichiers de 8 Kio, suppression (s)' $fs 0 { [IO.Directory]::Delete('V:\petits', $true); Write-VolumeCache V }
  # without the cache of Windows
  & $spd -c2G -d1 -w100 -b1M -Su V:\banc.dat | Out-Null; Write-VolumeCache V; Start-Sleep 5
  Spd 'sans cache, suivi, 1 Mio x8, lecture (Mio/s)' $fs @('-b1M', '-o8', '-t1', '-s', '-w0') 'Mo/s'; Spd 'sans cache, suivi, 1 Mio x8, ecriture (Mio/s)' $fs @('-b1M', '-o8', '-t1', '-s', '-w100') 'Mo/s'
  Spd 'sans cache, au hasard, 4 Kio x32, lecture (op/s)' $fs @('-b4K', '-o32', '-t1', '-r', '-w0') 'op'; Spd 'sans cache, au hasard, 4 Kio x32, ecriture (op/s)' $fs @('-b4K', '-o32', '-t1', '-r', '-w100') 'op'
  Spd 'sans cache, au hasard, 4 Kio x1, lecture (op/s)' $fs @('-b4K', '-o1', '-t1', '-r', '-w0') 'op'; Spd 'sans cache, au hasard, 4 Kio x1, ecriture (op/s)' $fs @('-b4K', '-o1', '-t1', '-r', '-w100') 'op'
  "tour $round, $fs : fait ($([int]((Get-Date) - $begin).TotalSeconds) s)" } }
''; "mediane de $rounds tours (du plus petit au plus grand)"
foreach ($what in $all.Keys | % { ($_ -split '\|')[0] } | sort -Unique) {
  $r = foreach ($fs in 'NTFS', 'XFS') { $v = @($all["$what|$fs"] | sort); "$fs {0:n1} ({1:n1} a {2:n1})" -f $v[[int][Math]::Floor($v.Count / 2)], $v[0], $v[-1] }
  $a = @($all["$what|NTFS"] | sort); $b = @($all["$what|XFS"] | sort); "VITESSE $what : $($r -join ' ; ') ; XFS / NTFS = {0:p0}" -f ($b[[int][Math]::Floor($b.Count / 2)] / $a[[int][Math]::Floor($a.Count / 2)]) }
Disk $name detach; "echecs : $script:bad"; exit $script:bad
