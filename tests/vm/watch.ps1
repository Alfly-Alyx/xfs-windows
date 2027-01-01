# watch.ps1 test.ps1 ... : runs a test in another process and shows its output. When nothing comes
# for some minutes, says which threads of the kernel wait in xfsfsd (offsets of xfsfsd-debug.sys):
# without this, a test that never ends leaves no log at all.
param($Test, $Files, $VeraCrypt, $Silence = 420, $Longest = 3000, [switch]$Unplug, $More)
$ProgressPreference = 'SilentlyContinue'; $out = "$pwd\sortie-essai.txt"; New-Item $out -Force | Out-Null
$p = Start-Process powershell "-NoProfile -ExecutionPolicy Bypass -File `"$Test`" -Files `"$Files`" -VeraCrypt `"$VeraCrypt`" $(if ($Unplug) { '-Unplug' }) $(if ($More) { "-$More" })" -RedirectStandardOutput $out -NoNewWindow -PassThru; $h = $p.Handle
$f = New-Object IO.StreamReader ([IO.File]::Open($out, 'Open', 'Read', 'ReadWrite, Delete')), ([Console]::OutputEncoding)
$begin = $last = Get-Date
while ($true) {
  $end = $p.HasExited; $t = $f.ReadToEnd(); if ($t) { [Console]::Write($t); $last = Get-Date }
  if ($end) { exit $p.ExitCode }
  if (((Get-Date) - $last).TotalSeconds -gt $Silence -or ((Get-Date) - $begin).TotalSeconds -gt $Longest) { break }
  Start-Sleep 1 }
''; "ECHEC  essai bloque depuis $([int]((Get-Date) - $last).TotalSeconds) s"
Get-CimInstance Win32_Process | ? Name -match '^(xfs|powershell|manage|diskpart|vds|BitLocker|fvenotify|bdeunlock|ping|uxfs|volfmt|robocopy|cmd)' | % { "  $($_.ProcessId) $($_.ParentProcessId) $("$($_.CommandLine)" -replace '\s+', ' ')" }
Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $begin } -EA 0 | ? LevelDisplayName -ne 'Information' | select -First 12 | % { "  evenement $($_.TimeCreated) $($_.ProviderName) $($_.Id) $(("$($_.Message)" -replace '\s+', ' '))" }
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Live {
  [DllImport("ntdll")] static extern int RtlAdjustPrivilege(int p, bool on, bool thread, out bool old);
  [DllImport("ntdll")] static extern int NtSystemDebugControl(int c, byte[] i, int il, IntPtr o, int ol, out int n);
  [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  public static string Dump(string path) { bool old; int n; RtlAdjustPrivilege(20, true, false, out old);
    using (var h = CreateFileW(path, 0xC0000000, 0, IntPtr.Zero, 2, 0xA0000080, IntPtr.Zero)) { if (h.IsInvalid) return "fichier " + Marshal.GetLastWin32Error();
      var b = new byte[64]; b[0] = 1; b[4] = 0x61; b[5] = 1; BitConverter.GetBytes(h.DangerousGetHandle().ToInt64()).CopyTo(b, 40);
      return NtSystemDebugControl(37, b, b.Length, IntPtr.Zero, 0, out n).ToString("x8"); } } }
'@
"  copie de la memoire du noyau : $([Live]::Dump("$pwd\noyau.dmp")) $((Get-Item noyau.dmp -EA 0).Length)"
$kd = 'C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\kd.exe'
if (!(Test-Path $kd)) { choco install windows-sdk-10-version-2004-windbg -y --no-progress 2>&1 | select -Last 3 }
if (Test-Path $kd) {
  $k = Start-Process $kd "-z `"$pwd\noyau.dmp`" -y srv*C:\symboles*https://msdl.microsoft.com/download/symbols -c `"lm m xfsfsd; !stacks 2 xfsfsd; !locks; !stacks 2 fvevol; q`"" -RedirectStandardOutput pile.txt -NoNewWindow -PassThru
  if (!$k.WaitForExit(400000)) { $k.Kill() }; Get-Content pile.txt | select -First 900 } else { '  pas de kd.exe' }
exit 99
