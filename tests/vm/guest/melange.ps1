# The end of verrou.ps1 for COUPE=melange: several programs read and write all the time, under Driver
# Verifier, while the size changes again and again, without BitLocker (disk 1) and under BitLocker.
$random = New-Object Random ([int]$env:PROCESSOR_LEVEL + (Get-Date).Second); $rounds = 2
Note "$((verifier /query | Select-String 'xfsfsd|Special|Allocations' | select -First 6) -join ' ; ')"
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Size {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  static string Call(string v, uint code, byte[] i) { int n; using (var h = CreateFileW(v, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return h.IsInvalid ? "ouverture " + Marshal.GetLastWin32Error() : DeviceIoControl(h, code, i, i.Length, null, 0, out n, IntPtr.Zero) ? "0" : "" + Marshal.GetLastWin32Error(); }
  public static string Extend(string v, long bytes) { return Call(v, 0x900F0, BitConverter.GetBytes(bytes / 512)); }
  public static string Shrink(string v, long bytes) { var i = new byte[24]; BitConverter.GetBytes(1).CopyTo(i, 0); BitConverter.GetBytes(bytes / 512).CopyTo(i, 16); var r = Call(v, 0x901B0, i); if (r != "0") return "preparation " + r; i = new byte[24]; i[0] = 2; return Call(v, 0x901B0, i); }
}
'@
function Plain($n) { Find $n; Format-Volume -DriveLetter $l -FileSystem NTFS -Confirm:$false | Out-Null; $f = & C:\t\volfmt_test.exe 'C:\Program Files\XFS for Windows\xfsfmt.dll' "\??\${l}:" MELANGE 4096 1 2>&1; Start-Sleep 2; Copy-Item C:\t\source\* "${l}:\"; Write-VolumeCache $l
  $r = Ask 'extend'; Find $n; Verdict ((Mib) -gt 500 -and (Wrong) -eq 0) "disque $n, lettre $l, sans BitLocker : $(Mib) Mio, $r" }
function Places($n) { Note "disque $n, BitLocker : $(@(Get-ChildItem "${l}:\System Volume Information" -Force -Recurse -File -EA 0 | ? Name -like '*FVE2*' | % { "$($_.Name) $($_.Length) $((fsutil file queryextents $_.FullName 2>&1) -join ', ')" }) -join ' ; ') ; XFS $(Mib) Mio" }
function Same-As-Before($what) { foreach ($n in 1..3) { Find $n; Open-It; $w = Wrong; $k = Checked; Verdict ($w -eq 0 -and $k -like '*ChkdskEx 1 etat 0 *' -and !(Dirty)) "$what, disque $n : $(State), partition $($p.Size / 1MB) Mio, XFS $(Mib) Mio, fichiers d'origine abimes $w, $k"
    if ($k -notlike '*etat 0 *') { Note "$((& C:\t\uxfs_test.exe 'C:\Program Files\XFS for Windows\uxfs.dll' "${l}:" v 2>&1 | select -First 25) -join "`n")" } } }
if ($step -eq 1) { mkdir C:\t\source | Out-Null; foreach ($i in 1..100) { $b = New-Object byte[] ($random.Next(1, 300000)); $random.NextBytes($b); [IO.File]::WriteAllBytes("C:\t\source\f$i", $b) }
  Get-ChildItem C:\t\source | % { "$((Get-FileHash $_.FullName).Hash)  $($_.Name)" } | Set-Content C:\t\verrou.sum; Plain 1; Make 2; Make 3 } else { Same-As-Before 'apres un arret' }
if ($step -le $rounds) { Set-Content C:\t\etape ($step + 1); Remove-Item C:\t\assez, C:\t\charge*.txt -EA 0; Write-VolumeCache C -EA 0; $letters = @{}; $run = @()
  foreach ($n in 1..3) { Find $n; Open-It; $letters[$n] = $l; foreach ($who in 1..2) { $run += Start-Process powershell "-ExecutionPolicy Bypass -File C:\t\charge.ps1 ${l}:\prog$step$who $($n * 100 + $who * 10) C:\t\charge$n$who.txt" -WindowStyle Hidden -PassThru } }
  Start-Sleep 30; Note "programmes en marche : $(@($run | ? { !$_.HasExited }).Count) sur 6 $(Get-Content C:\t\charge??.txt -EA 0)"
  $seen = @{}; $begin = Get-Date; $told = Get-Date; $turn = 0
  while (((Get-Date) - $begin).TotalMinutes -lt 22) { $turn++; $v = "\\.\$($letters[1]):"; $r = @()
    foreach ($i in 1..4) { $to = $random.Next(230, 600); $r += "1 reduire $([Size]::Shrink($v, $to * 1MB))"; Start-Sleep -Milliseconds $random.Next(0, 600); $r += "1 agrandir $([Size]::Extend($v, $random.Next($to, 636) * 1MB))"; Start-Sleep -Milliseconds $random.Next(0, 600) }
    $null = [Size]::Extend($v, 636MB)
    foreach ($n in 2, 3) { $l = $letters[$n]; if ($turn % 2) { $a = Ask "shrink desired=$($random.Next(50, 250))"; $what = 'reduire' } else { $a = Ask 'extend'; $what = 'agrandir' }; $a = $a -replace '\s+[0-9]+ [MK]B', ' N'; if (!$seen["$n $what $a"]) { Note "$n $what $a"; if ($a -notlike '0 :*') { Places $n } }; $r += "$n $what $a" }
    if ($turn % 3 -eq 0) { $null = & 'C:\Program Files\XFS for Windows\xfsdefrag.exe' "$($letters[[int](1 + $turn % 9 / 3)]):" 2>&1 }
    $r | % { $seen[$_]++ }; if (((Get-Date) - $told).TotalSeconds -gt 120) { $told = Get-Date; Note "tour $turn, XFS $(foreach ($n in 1..3) { $l = $letters[$n]; Mib }) Mio" } }
  Set-Content C:\t\assez 1; $run | % { if (!$_.WaitForExit(120000)) { Note "ECHEC programme bloque"; $_.Kill() } }
  Note "$turn tours : $(@($seen.Keys | sort | % { "$($seen[$_]) x $_" }) -join ' ; ')"
  Get-ChildItem C:\t\charge*.txt | % { $t = "$(Get-Content $_.FullName)"; Verdict ($t -match 'faux 0,' -and $t -match 'erreurs 0 ' -and $t -notmatch 'BLOQUE') "$($_.BaseName) : $t" }
  Same-As-Before 'apres les changements de taille'; foreach ($n in 2, 3) { Find $n; Lock-BitLocker "${l}:" -ForceDismount -EA Continue | Out-Null }; Same-As-Before 'deverrouille a nouveau' }
$stops = @(Get-ChildItem C:\Windows\Minidump\*.dmp -EA 0).Count; Verdict ($stops -eq 0) "arrets du systeme : $stops"; Note 'FIN'; Stop-Computer -Force
