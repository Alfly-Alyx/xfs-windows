# Study. Takes the place of go.ps1 in tests/vm/sleep.sh with COUPE=taille: the power goes off while the
# driver changes the size of XFS (400 ms before each write). At each start of Windows; one disk for each cut.
. C:\t\note.ps1
trap { Note "ECHEC $_"; continue }
function Verdict($ok, $what) { if ($ok) { Note "OK $what" } else { Note "ECHEC $what" } }
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Threading; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Probe {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  static string Call(string name, uint access, uint code, byte[] i, byte[] o, out int n) {
    n = 0; using (var h = CreateFileW(name, access, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
      if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
      return DeviceIoControl(h, code, i, i == null ? 0 : i.Length, o, o == null ? 0 : o.Length, out n, IntPtr.Zero) ? "0" : "" + Marshal.GetLastWin32Error(); } }
  public static string Mode(int m) { int n; return Call(@"\\?\GLOBALROOT\Xfs", 0x80, 0x93DC4, BitConverter.GetBytes(m), null, out n); }
  public static string Extend(string v, long bytes) { int n; return Call(v, 0xC0000000, 0x900F0, BitConverter.GetBytes(bytes / 512), null, out n); }
  public static string Shrink(string v, long bytes) { int n; var i = new byte[24]; BitConverter.GetBytes(1).CopyTo(i, 0); BitConverter.GetBytes(bytes / 512).CopyTo(i, 16);
    var r = Call(v, 0xC0000000, 0x901B0, i, null, out n); if (r != "0") return "preparation " + r;
    i = new byte[24]; i[0] = 2; return Call(v, 0xC0000000, 0x901B0, i, null, out n); }
  public static long Least(string v) { int n; var o = new byte[8]; return Call(v, 0x80000000, 0x93DC8, null, o, out n) == "0" ? BitConverter.ToInt64(o, 0) : -1; }
  public static volatile string Answer = "en cours";
  public static void Start(string v, long bytes, bool shrink) { new Thread(() => { Answer = shrink ? Shrink(v, bytes) : Extend(v, bytes); }).Start(); }
}
'@
$cuts = @(0, 0.1), @(0, 0.3), @(0, 0.5), @(0, 0.7), @(0, 0.9), @(1, 0.2), @(1, 0.5), @(1, 0.8)
$step = [int](Get-Content C:\t\etape -EA 0)
if (!$step) {
  Set-Content C:\t\etape 1; Note "$(bcdedit /set '{default}' recoveryenabled no) $(bcdedit /set '{default}' bootstatuspolicy ignoreallfailures)"; 'san policy=OnlineAll' | Set-Content C:\t\dp.txt; diskpart /s C:\t\dp.txt | Out-Null
  Get-Disk | ? IsOffline | % { Set-Disk $_.Number -IsOffline $false }; Get-Disk | ? IsReadOnly | % { Set-Disk $_.Number -IsReadOnly $false }
  $p = Start-Process C:\t\XFS-for-Windows-setup.exe /S -Wait -PassThru; Verdict ($p.ExitCode -eq 0) "programme d'installation : code $($p.ExitCode)"
  Restart-Computer -Force; exit }
function Find($n) { $script:d = Get-Disk | ? { "$($_.SerialNumber)" -like "*COUPE$n*" }
  foreach ($i in 1..20) { $script:p = Get-Partition -DiskNumber $d.Number -EA 0 | select -First 1; $script:l = $p.DriveLetter; if ("$l" -match '[A-Z]') { return }; Start-Sleep 1 } }
function Wrong { $n = 0; foreach ($line in Get-Content C:\t\coupe.sum) { $s, $p = $line -split '  ', 2; if ((Get-FileHash -LiteralPath "${l}:\$p" -EA 0).Hash -ne $s) { $n++ } }; $n }
function Mib { [Math]::Round((New-Object IO.DriveInfo "$l").TotalSize / 1MB, 1) }
function Checked { "$(@(& C:\t\uxfs_test.exe 'C:\Program Files\XFS for Windows\uxfs.dll' "${l}:" 2>&1) | select -Last 1)" }
function Dirty { "$(fsutil dirty query "${l}:")" -notmatch 'NOT Dirty' }
if ($step -gt 1) {
  Find ($step - 1); $c = $cuts[$step - 2]; $shrink = $c[0] -eq 1; $w = Wrong; $k = Checked
  Verdict ($w -eq 0 -and !(Dirty) -and $k -like '*ChkdskEx 1 etat 0 *') "coupure $($step - 1) : ensuite $(Mib) Mio, fichiers abimes $w, $k"
  $e = try { [IO.File]::WriteAllText("${l}:\apres", 'x'); 'oui' } catch { "$_" }; Verdict ($e -eq 'oui') "coupure $($step - 1) : ecriture ensuite : $e"
  # the operation done again, to its end
  $null = [Probe]::Mode(16); $v = "\\.\${l}:"; $r = if ($shrink) { [Probe]::Shrink($v, [Probe]::Least($v) + 8MB) } else { [Probe]::Extend($v, $p.Size) }
  $w = Wrong; $k = Checked; Verdict ($r -eq '0' -and $w -eq 0 -and $k -like '*ChkdskEx 1 etat 0 *') "coupure $($step - 1) : operation recommencee : $r, $(Mib) Mio, fichiers abimes $w, $k" }
if ($step -gt $cuts.Count) { Note 'FIN'; Stop-Computer -Force; exit }
Find $step; $c = $cuts[$step - 1]; $shrink = $c[0] -eq 1; Set-Content C:\t\etape ($step + 1); Verdict ((Wrong) -eq 0) "disque $step, lettre $l, avant : $(Mib) Mio"
Write-VolumeCache C -EA 0
$v = "\\.\${l}:"; $to = if ($shrink) { [Probe]::Least($v) + 8MB } else { $p.Size }
$null = [Probe]::Mode(48 + 400 * 256); $whole = if ($shrink) { 7 * 400 } else { 14 * 400 }
[Probe]::Start($v, $to, $shrink); Start-Sleep -Milliseconds ([int]($whole * $c[1]))
Note "HOTE couper $step, $(if ($shrink) { 'reduire' } else { 'agrandir' }) a $($c[1]), operation : $([Probe]::Answer)"; Start-Sleep 60; Note 'ECHEC pas de coupure'; Restart-Computer -Force
