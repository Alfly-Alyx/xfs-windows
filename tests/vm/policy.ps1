# What Windows does with the data that a program has just written, without closing its file, for each
# removal policy of the Device Manager: internal disk, "Quick removal" (the default of USB disks) and
# "Better performance". NTFS, exFAT and FAT32 are the reference, XFS must do the same.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"; $name = 'REGLE'
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Diagnostics; using System.Threading; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Policy {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  static SafeFileHandle disk;
  public static void Open(int number) { if (disk != null) disk.Close(); disk = CreateFileW(@"\\.\PhysicalDrive" + number, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); if (disk.IsInvalid) throw new IOException("disque " + Marshal.GetLastWin32Error()); }
  public static void Close() { if (disk != null) disk.Close(); disk = null; }
  public static string Get() { int n; var b = new byte[8]; if (!DeviceIoControl(disk, 0x2D0C14, null, 0, b, 8, out n, IntPtr.Zero)) return "erreur " + Marshal.GetLastWin32Error(); return "media amovible " + b[4] + ", media debranchable " + b[5] + ", disque debranchable " + b[6] + ", cache force " + b[7]; }
  public static string Set(bool hot, bool cache) { int n; var b = new byte[8]; if (!DeviceIoControl(disk, 0x2D0C14, null, 0, b, 8, out n, IntPtr.Zero)) return "erreur " + Marshal.GetLastWin32Error(); b[0] = 8; b[6] = (byte)(hot ? 1 : 0); b[7] = (byte)(cache ? 1 : 0); return DeviceIoControl(disk, 0x2DCC18, b, 8, null, 0, out n, IntPtr.Zero) ? Get() : "refuse " + Marshal.GetLastWin32Error(); }
  public static long Written() { int n; var b = new byte[88]; if (!DeviceIoControl(disk, 0x70020, null, 0, b, 88, out n, IntPtr.Zero)) throw new IOException("compteur " + Marshal.GetLastWin32Error()); return BitConverter.ToInt64(b, 8); }
  static void Quiet() { long a = Written(); for (int i = 0, same = 0; i < 300 && same < 30; i++) { Thread.Sleep(100); long c = Written(); same = c == a ? same + 1 : 0; a = c; } }
  // milliseconds until everything is on the disk; then what the closing of the file writes
  public static string Try(string path, int size, int times, int offset) {
    var b = new byte[size]; new Random(3).NextBytes(b); if (File.Exists(path)) File.Delete(path); File.WriteAllBytes(path, new byte[offset]); Quiet(); long start = Written(), want = (long)size * times, now = 0, half = -1; string when = "jamais en 15 s";
    using (var f = new FileStream(path, FileMode.Open, FileAccess.Write, FileShare.ReadWrite, 1)) { f.Position = offset; var t = Stopwatch.StartNew(); for (int i = 0; i < times; i++) f.Write(b, 0, size); long done = t.ElapsedMilliseconds, at = Written() - start;
      while (t.ElapsedMilliseconds < 15000) { now = Written() - start; if (half < 0 && now > 0) half = t.ElapsedMilliseconds; if (now >= want) { when = t.ElapsedMilliseconds + " ms"; break; } Thread.Sleep(20); }
      when = "ecrire prend " + done + " ms, deja " + at / 1024 + " Kio sur le disque ; premier octet a " + half + " ms, tout a " + when; Quiet(); now = Written(); }
    Thread.Sleep(300); return when + " ; a la fermeture " + (Written() - now) / 1024 + " Kio"; }
  public static string Cache() { int n; var b = new byte[24]; return DeviceIoControl(disk, 0x740D4, null, 0, b, 24, out n, IntPtr.Zero) ? "cache d'ecriture du disque " + b[2] : "cache du disque inconnu, erreur " + Marshal.GetLastWin32Error(); }
  // names: when does the disk know?
  public static string Name(string what, string dir) {
    string a = dir + "nom", b = dir + "nom2"; if (what == "renommer" || what == "supprimer") { if (File.Exists(b)) File.Delete(b); File.WriteAllBytes(a, new byte[5000]); } else { if (File.Exists(a)) File.Delete(a); if (Directory.Exists(a)) Directory.Delete(a); }
    Quiet(); long start = Written(), all = 0; long first = -1, last = -1; var t = Stopwatch.StartNew();
    if (what == "creer") File.Create(a).Close(); else if (what == "dossier") Directory.CreateDirectory(a); else if (what == "renommer") File.Move(a, b); else File.Delete(a);
    long done = t.ElapsedMilliseconds, at = Written() - start; while (t.ElapsedMilliseconds < 12000) { long c = Written() - start; if (c != all) { all = c; last = t.ElapsedMilliseconds; if (first < 0) first = last; } Thread.Sleep(10); }
    if (what == "dossier") Directory.Delete(a); return "operation " + done + " ms, deja " + at / 1024.0 + " Kio ; premiere ecriture a " + first + " ms, derniere a " + last + " ms, " + all / 1024.0 + " Kio"; } }
'@
"create vdisk file=$Files\$name.vhdx maximum=1500 type=fixed", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
$c = (Get-PSDrive C).Name; Get-PhysicalDisk | % { $p = $_; try { $a = $_ | Get-StorageAdvancedProperty -EA Stop; "  $($p.FriendlyName) $($p.BusType) : cache du disque $($a.IsDeviceCacheEnabled), protege $($a.IsPowerProtected)" } catch { "  $($p.FriendlyName) $($p.BusType) : $_" } }
foreach ($q in 'disablelastaccess', 'disabledeletenotify', 'memoryusage', 'mftzone') { "  $q : $((fsutil behavior query $q) -join ' / ')" }
foreach ($fs in 'NTFS', 'exFAT', 'FAT32', 'XFS') { Title $fs
  foreach ($rule in 'disque interne', 'suppression rapide', 'meilleures performances') {
    [Policy]::Open((Number $name)); "  $rule : $([Policy]::Set($rule -ne 'disque interne', $rule -eq 'meilleures performances'))"
    # the rule is read at the mount: a format mounts again
    if ($fs -eq 'XFS') { $o = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' REGLE 4096 1 2>&1 } else { $o = cmd /c "format V: /FS:$fs /Q /Y /X /V:REGLE 2>&1" }; Start-Sleep 2
    if ((New-Object IO.DriveInfo V).DriveFormat -ne $fs) { Check 'formatage' "$o" $fs; continue }
    "REGLE $fs, $rule : $([Policy]::Cache())"
    foreach ($w in 'creer', 'dossier', 'renommer', 'supprimer') { "REGLE $fs, $rule, nom, $w : $([Policy]::Name($w, 'V:\'))" }
    "REGLE $fs, $rule, 1 Mio aligne x8 : $([Policy]::Try('V:\a', 1MB, 8, 0))"
    "REGLE $fs, $rule, 4 Kio alignes x16 : $([Policy]::Try('V:\b', 4096, 16, 0))"
    "REGLE $fs, $rule, 100 octets x50, pas alignes : $([Policy]::Try('V:\c', 100, 50, 10))"
    "REGLE $fs, $rule, 100 Kio pas alignes x4 : $([Policy]::Try('V:\d', 100KB, 4, 10))" } }
[Policy]::Close(); Disk $name detach; "echecs : $script:bad"; exit $script:bad
