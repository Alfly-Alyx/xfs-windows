# A program dismounts a volume and keeps its handle, as a format tool or Lock-BitLocker does, while others
# never stop opening this volume: none of them may mount it again before the handle is closed. NTFS is the
# reference. Then BitLocker must stay locked, and nothing may be lost.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
Enable-Feature; $secret = ConvertTo-SecureString $pass -AsPlainText -Force; $bitlocker = $true
$dir = "$env:ProgramFiles\XFS for Windows"
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.IO; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public class Held {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long o, IntPtr n, uint m);
  public int Opened, Refused; volatile bool stop; Thread[] t = new Thread[4]; public SortedDictionary<int, int> Codes = new SortedDictionary<int, int>();
  static SafeFileHandle Volume(uint access) { return CreateFileW(@"\\.\V:", access, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); }
  // programs that open the volume, its root and a file again and again
  public Held() { for (int i = 0; i < 4; i++) { int k = i; t[i] = new Thread(() => { string[] n = { @"\\.\V:", @"V:\", @"V:\f", @"V:\f" };
      while (!stop) using (var h = CreateFileW(n[k], k == 1 ? 0x80u : 0x80000000u, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)) { int e = Marshal.GetLastWin32Error();
        if (h.IsInvalid) { Interlocked.Increment(ref Refused); lock (Codes) { int c; Codes.TryGetValue(e, out c); Codes[e] = c + 1; } } else Interlocked.Increment(ref Opened); } }); t[i].Start(); } }
  public void Stop() { stop = true; foreach (var x in t) x.Join(30000); }
  // "opened by others ; refused ; errors of the one who holds the volume"
  public static string Hold(bool locked) { int n; Held others = null; string error = ""; var b = new byte[65536];
    using (var h = Volume(0xC0000000)) { if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
      if (locked) { bool ok = false; for (int i = 0; i < 50 && !(ok = DeviceIoControl(h, 0x90018, null, 0, null, 0, out n, IntPtr.Zero)); i++) Thread.Sleep(100); if (!ok) return "verrou " + Marshal.GetLastWin32Error(); }
      if (!DeviceIoControl(h, 0x90020, null, 0, null, 0, out n, IntPtr.Zero)) return "demontage " + Marshal.GetLastWin32Error();
      // only now: the dismount itself writes there what the volume still had in memory
      if (!SetFilePointerEx(h, 0, IntPtr.Zero, 0) || !ReadFile(h, b, b.Length, out n, IntPtr.Zero)) return "lecture " + Marshal.GetLastWin32Error();
      others = new Held(); var end = DateTime.Now.AddSeconds(3);
      while (DateTime.Now < end) { if (error == "" && (!SetFilePointerEx(h, 0, IntPtr.Zero, 0) || !WriteFile(h, b, b.Length, out n, IntPtr.Zero))) error = "ecriture " + Marshal.GetLastWin32Error(); Thread.Sleep(20); }
      others.Stop(); }
    return others.Opened + " ouvertures, " + (others.Refused > 0 ? "refus" : "aucun refus") + ", " + (error == "" ? "ecritures ok" : error) + " (codes " + string.Join(" ", others.Codes.Keys) + ")"; }
  public static byte[] Data(int seed) { var b = new byte[9000000]; new Random(seed).NextBytes(b); return b; }
  public static string Read(int seed) { string e = ""; for (int i = 0; i < 20; i++) try { return Convert.ToBase64String(File.ReadAllBytes(@"V:\f")) == Convert.ToBase64String(Data(seed)) ? "bon" : "faux"; } catch (Exception x) { e = x.Message.Trim(); Thread.Sleep(500); } return e; } }
'@
foreach ($fs in 'NTFS', 'XFS') { $n = "TENU$fs"; Title "$fs, volume demonte et garde"
  "create vdisk file=$Files\$n.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
  if ($fs -eq 'XFS') { $f = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' TENU 4096 1 2>&1; Check 'formatage' $LASTEXITCODE 0; Start-Sleep 1 }
  Check 'systeme de fichiers' (New-Object IO.DriveInfo V).DriveFormat $fs
  foreach ($i in 1..10) { [IO.File]::WriteAllBytes('V:\f', [Held]::Data($i)); $r = [Held]::Hold($i % 2 -eq 0); $c = [Held]::Read($i); "  tour $i, $(if ($i % 2) { 'sans verrou' } else { 'verrou' }) : $r ; fichier $c"
    if ($fs -eq 'XFS') { Check "tour $i" $r '0 ouvertures, refus, ecritures ok*'; Check "tour $i, fichier" $c bon } }
  Title "$fs, Lock-BitLocker pendant des ouvertures sans fin"
  if ($fs -eq 'XFS') { @'
Enable-BitLocker -MountPoint V: -EncryptionMethod XtsAes128 -PasswordProtector -Password (ConvertTo-SecureString 'essai-xfs-essai-xfs-essai' -AsPlainText -Force) -UsedSpaceOnly -WarningAction SilentlyContinue -EA Stop | Out-Null
'@ | Set-Content activer.ps1; $p = Start-Process "$dir\xfsbitlocker.exe" "V: powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$pwd\activer.ps1`"" -PassThru; $h = $p.Handle; Check 'BitLocker se termine' ($p.WaitForExit(120000)) True; Check 'BitLocker active' $p.ExitCode 0 }
  else { Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly -WarningAction SilentlyContinue | Out-Null }
  foreach ($i in 1..60) { $s = Get-BitLockerVolume V:; if ("$($s.VolumeStatus)" -like 'FullyEncrypted*' -and "$($s.ProtectionStatus)" -eq 'On') { break }; Start-Sleep 2 }; Check 'chiffrement fini' $s.VolumeStatus 'FullyEncrypted*'
  foreach ($i in 11..20) { [IO.File]::WriteAllBytes('V:\f', [Held]::Data($i)); $o = New-Object Held; Start-Sleep -Milliseconds 300; $e = ''
    try { Lock-BitLocker V: -ForceDismount -EA Stop | Out-Null } catch { $e = "$_".Trim() }
    Start-Sleep 2; $l = "$((Get-BitLockerVolume V:).LockStatus)"; $o.Stop(); if ($l -eq 'Locked') { Unlock bitlocker V | Out-Null }; $c = [Held]::Read($i)
    "  tour $i : $l $e ; $($o.Opened) ouvertures, $($o.Refused) refus (codes $($o.Codes.Keys)) ; fichier $c"
    if ($fs -eq 'XFS') { Check "tour $i, fichier" $c bon; if ($l -ne 'Locked') { $script:open++ } } else { if ($l -ne 'Locked') { $script:openNtfs++ } } }
  Disk $n detach; Start-Sleep 1; Remove-Item $Files\$n.vhdx -Force }
"  restes ouverts malgre Lock-BitLocker : NTFS $(0 + $openNtfs) sur 10, XFS $(0 + $open) sur 10"; Check 'pas moins bien que NTFS' ((0 + $open) -le (0 + $openNtfs)) True
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
