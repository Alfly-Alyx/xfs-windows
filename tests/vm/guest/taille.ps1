# Takes the place of go.ps1 in tests/vm/sleep.sh with COUPE=taille: the power goes off while the driver
# changes the size of XFS, slowed down (tests/vm/probe.patch), then USB disks are unplugged instead.
# At each start of Windows; one disk for each cut. Disks 1 and 2: the whole operation, to know its duration.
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
  public static volatile string Answer = "en cours";
  public static void Start(string v, long bytes, bool shrink) { new Thread(() => { Answer = shrink ? Shrink(v, bytes) : Extend(v, bytes); }).Start(); }
}
'@
$small = 235MB; $slow = 40 * 256
$cuts = @(1, 0.03), @(1, 0.15), @(1, 0.3), @(1, 0.45), @(1, 0.6), @(1, 0.75), @(1, 0.9), @(1, 0.98), @(0, 0.3), @(0, 0.7)
$pulls = @(1, 0.1), @(1, 0.4), @(1, 0.8), @(0, 0.5), @(1, 0.95)
$step = [int](Get-Content C:\t\etape -EA 0)
if (!$step) {
  Set-Content C:\t\etape 1; Note "$(bcdedit /set '{default}' recoveryenabled no) $(bcdedit /set '{default}' bootstatuspolicy ignoreallfailures)"; 'san policy=OnlineAll' | Set-Content C:\t\dp.txt; diskpart /s C:\t\dp.txt | Out-Null
  Get-Disk | ? IsOffline | % { Set-Disk $_.Number -IsOffline $false }; Get-Disk | ? IsReadOnly | % { Set-Disk $_.Number -IsReadOnly $false }
  . C:\t\install.ps1; $r = Steps 'C:\t\XFS for Windows' 0; Verdict ($r -eq 0) "installation, commandes du README : $r"
  Restart-Computer -Force; exit }
function Find($n) { foreach ($i in 1..40) { $script:d = Get-Disk | ? { "$($_.SerialNumber)".Trim() -match "COUPE$n(\D|$)" } | select -First 1
    if ($d) { if ($d.IsOffline) { Set-Disk $d.Number -IsOffline $false }; if ($d.IsReadOnly) { Set-Disk $d.Number -IsReadOnly $false }; $script:p = Get-Partition -DiskNumber $d.Number -EA 0 | select -First 1; $script:l = $p.DriveLetter; if ("$l" -match '[A-Z]') { return } }; Start-Sleep 1 }; Note "ECHEC disque $n absent" }
function Wrong { $n = 0; foreach ($line in Get-Content C:\t\coupe.sum) { $s, $p = $line -split '  ', 2; if ((Get-FileHash -LiteralPath "${l}:\$p" -EA 0).Hash -ne $s) { $n++ } }; $n }
function Mib { [Math]::Round((New-Object IO.DriveInfo "$l").TotalSize / 1MB, 1) }
function Checked { "$(@(& C:\t\uxfs_test.exe 'C:\Program Files\XFS for Windows\uxfs.dll' "${l}:" 2>&1) | select -Last 1)" }
function Dirty { "$(fsutil dirty query "${l}:")" -notmatch 'NOT Dirty' }
function Sound($what, $shrink) {
  $w = Wrong; $k = Checked; Verdict ($w -eq 0 -and !(Dirty) -and $k -like '*ChkdskEx 1 etat 0 *') "$what : ensuite $(Mib) Mio, fichiers abimes $w, $k"
  $e = try { [IO.File]::WriteAllText("${l}:\apres", 'x'); 'oui' } catch { "$_" }; Verdict ($e -eq 'oui') "$what : ecriture ensuite : $e"
  # the operation done again, to its end; error 87: it was already over
  $null = [Probe]::Mode(0); $v = "\\.\${l}:"; $r = if ($shrink) { [Probe]::Shrink($v, $small) } else { [Probe]::Extend($v, $p.Size) }
  $w = Wrong; $k = Checked; Verdict ($r -match '^(0|preparation 87)$' -and $w -eq 0 -and $k -like '*ChkdskEx 1 etat 0 *') "$what : operation recommencee : $r, $(Mib) Mio, fichiers abimes $w, $k" }
function Start-Size($c) { $null = [Probe]::Mode($slow); [Probe]::Answer = 'en cours'; [Probe]::Start("\\.\${l}:", $(if ($c[0]) { $small } else { $p.Size }), ($c[0] -eq 1)); Start-Sleep -Milliseconds ([int]([int](Get-Content "C:\t\duree$($c[0])") * $c[1])) }
function What($c) { "$(if ($c[0]) { 'reduire' } else { 'agrandir' }) a $($c[1])" }
if ($step -eq 1) { foreach ($n in 1, 2) { Find $n; Verdict ((Wrong) -eq 0) "disque $n, lettre $l, avant : $(Mib) Mio"; $null = [Probe]::Mode($slow); $w = [Diagnostics.Stopwatch]::StartNew(); $v = "\\.\${l}:"
    $r = if ($n -eq 1) { [Probe]::Shrink($v, $small) } else { [Probe]::Extend($v, $p.Size) }; $w = $w.ElapsedMilliseconds; Set-Content "C:\t\duree$(2 - $n)" $w; $null = [Probe]::Mode(0); $b = Wrong; $k = Checked
    Verdict ($r -eq '0' -and $b -eq 0 -and $k -like '*ChkdskEx 1 etat 0 *') "sans coupure, disque $n : $r en $w ms, $(Mib) Mio, fichiers abimes $b, $k" } }
else { $c = $cuts[$step - 2]; Find ($step + 1); Sound "coupure $($step - 1), $(What $c)" ($c[0] -eq 1) }
if ($step -le $cuts.Count) {
  $c = $cuts[$step - 1]; Find ($step + 2); Set-Content C:\t\etape ($step + 1); Verdict ((Wrong) -eq 0) "disque $($step + 2), lettre $l, avant : $(Mib) Mio"; Write-VolumeCache C -EA 0
  Start-Size $c; Note "HOTE couper $step, $(What $c), operation : $([Probe]::Answer)"; Start-Sleep 60; Note 'ECHEC pas de coupure'; Restart-Computer -Force; exit }
$n = 12; foreach ($c in $pulls) { $n++; Note "HOTE usb brancher $n"; Find $n; Verdict ((Wrong) -eq 0) "disque USB $n, lettre $l, avant : $(Mib) Mio"
  Start-Size $c; Note "HOTE usb arracher $n"; $a = [Probe]::Answer; Start-Sleep 15; Note "arrachage $n, $(What $c), au moment du retrait : $a, ensuite : $([Probe]::Answer)"; $null = [Probe]::Mode(0)
  Note "HOTE usb brancher $n"; Start-Sleep 3; Find $n; Sound "arrachage $n, $(What $c)" ($c[0] -eq 1); Write-VolumeCache $l -EA 0; Start-Sleep 1 }
Note 'FIN'; Stop-Computer -Force
