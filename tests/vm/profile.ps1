# Where XFS spends its time with many small files; the driver is built with STATS=1 (driver/stats.c).
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"; $name = 'PROFIL'
Add-Type -TypeDefinition @'
using System; using System.IO;
public static class Work {
  public static void Small(string dir, int count) { var b = new byte[8192]; new Random(2).NextBytes(b); for (int i = 0; i < count; i++) { if (i % 500 == 0) Directory.CreateDirectory(dir + "\\" + i / 500); File.WriteAllBytes(dir + "\\" + i / 500 + "\\f" + i, b); } }
  public static int ReadSmall(string dir) { int n = 0; foreach (var f in Directory.EnumerateFiles(dir, "*", SearchOption.AllDirectories)) if (File.ReadAllBytes(f).Length == 8192) n++; return n; } }
'@
Set-MpPreference -DisableRealtimeMonitoring $true -EA 0
"create vdisk file=$Files\$name.vhdx maximum=8192 type=fixed", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
$names = @{ 0 = 'CREATE'; 2 = 'CLOSE'; 3 = 'READ'; 4 = 'WRITE'; 5 = 'QUERY_INFORMATION'; 6 = 'SET_INFORMATION'; 9 = 'FLUSH'; 10 = 'QUERY_VOLUME'; 12 = 'DIRECTORY'; 13 = 'FSCTL'; 17 = 'LOCK'; 18 = 'CLEANUP'; 28 = 'coeur, attente'; 29 = 'coeur'; 30 = 'journal'; 31 = 'disque, lecture'; 32 = 'disque, ecriture'; 33 = 'disque, vidage'; 34 = 'disque, ioctl'; 35 = 'PAGINATION' }
function Stats { Start-Sleep 3; $b = (Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\xfsfsd).Stats; 0..($b.Length / 8 - 1) | % { [BitConverter]::ToInt64($b, $_ * 8) } }
function Time($what, $do) { $t = [Diagnostics.Stopwatch]::StartNew(); & $do; $s = $t.Elapsed.TotalMilliseconds; Write-VolumeCache V; "PROFIL $fs $what : {0:n0} ms, puis vidage {1:n0} ms" -f $s, ($t.Elapsed.TotalMilliseconds - $s) }
function Cold { Write-VolumeCache V; Disk $name detach; Start-Sleep 1; Disk $name attach; foreach ($i in 1..20) { if (Test-Path V:\) { break }; Start-Sleep -Milliseconds 300 }; Start-Sleep 1 }
function Phase($what, $do) {
  if ($fs -eq 'XFS') { $a = @(Stats) }; Time $what $do
  if ($fs -eq 'XFS') { $b = @(Stats); foreach ($i in 0..($b.Count / 2 - 1)) { $n = $b[2 * $i] - $a[2 * $i]; $t = $b[2 * $i + 1] - $a[2 * $i + 1]; if ($n) { "PROFIL     {0,-20} {1,7} fois {2,9:n1} ms {3,9:n1} us" -f $(if ($names[$i]) { $names[$i] } else { $i }), $n, ($t / 1000), ($t / $n) } } } }
foreach ($round in 1, 2) { foreach ($fs in 'NTFS', 'XFS') { Title "$fs, tour $round"
  if ($fs -eq 'XFS') { $o = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' PROFIL 4096 1 2>&1 } else { $o = cmd /c 'format V: /FS:NTFS /A:4096 /Q /Y /V:PROFIL 2>&1' }; Start-Sleep 2
  Phase 'creation' { [Work]::Small('V:\petits', 10000) }; Cold
  Phase 'liste' { [IO.Directory]::GetFiles('V:\petits', '*', 'AllDirectories').Count }; Cold
  Phase 'lecture' { [Work]::ReadSmall('V:\petits') }
  Phase 'relecture' { [Work]::ReadSmall('V:\petits') }
  Phase 'suppression' { [IO.Directory]::Delete('V:\petits', $true) } } }
Disk $name detach; "echecs : $script:bad"; exit $script:bad
