# Common part of volumes.ps1 and volume_limits.ps1: installs VeraCrypt, and the driver with the commands of the README.
# the modules of Windows only look at the global value
$global:ErrorActionPreference = 'Continue'; $ErrorActionPreference = 'Continue'; $ProgressPreference = 'SilentlyContinue'
$script:bad = 0; $bitlocker = $false; $begin = Get-Date
function Check($what, $got, $want) { if ("$got" -like $want) { "OK     $what = $got" } else { "ECHEC  $what = $got, attendu $want"; $script:bad++ } }
function Title($t) { ''; "--- $t ($([int]((Get-Date) - $begin).TotalSeconds) s)" }
function Disk($name, $action) { "select vdisk file=$Files\$name.vhdx", "$action vdisk" | Set-Content dp.txt; $o = diskpart /s dp.txt; if ($LASTEXITCODE) { "  diskpart $action : $o" } }
function Number($name) { (Get-DiskImage "$Files\$name.vhdx").Number }
function Letter($name) { foreach ($i in 1..15) { $l = (Get-Partition -DiskNumber (Number $name) -EA 0 | ? DriveLetter | select -First 1).DriveLetter; if ($l) { return $l }; Start-Sleep 1 } }
function State($l) { if (($o = "$(fsutil dirty query "${l}:")") -match 'NOT Dirty') { 'sain' } elseif ($o -match 'is Dirty') { 'abime' } else { $o } }
function Events55($since) { @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 55; ProviderName = 'xfsfsd'; StartTime = $since } -EA 0) }
# what Windows says by itself
function Told($since) { (Get-WinEvent -FilterHashtable @{ LogName = 'System', 'Application'; StartTime = $since } -EA 0 | ? { $_.LevelDisplayName -ne 'Information' -or $_.ProviderName -eq 'Application Popup' } | group { "$($_.ProviderName) $($_.Id)" } | % { "$($_.Name) x$($_.Count) <$(("$($_.Group[0].Message)" -replace '\s+', ' ') -replace '^(.{150}).*', '$1')>" }) -join ' ; ' }
function Uxfs { $o = @(& $Files\uxfs_test.exe @args 2>&1); "$($o | select -Last 6)" }
function Defrag { $o = & "$env:ProgramFiles\XFS for Windows\xfsdefrag.exe" @args 2>&1; "$LASTEXITCODE, $(@($o | ? { "$_" }) -join ' ; ')" }
function Sha($p) { $s = [Security.Cryptography.SHA256]::Create(); $h = [IO.File]::Open($p, 'Open', 'Read', 'ReadWrite'); try { [BitConverter]::ToString($s.ComputeHash($h)) } finally { $h.Close() } }
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Raw {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int l, out int n, IntPtr o);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetFilePointerEx(SafeFileHandle h, long p, IntPtr n, uint m);
  static SafeFileHandle Open(string n, bool write) {
    var h = CreateFileW(n, write ? 0xC0000000 : 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
    if (h.IsInvalid) throw new IOException(n + " : " + Marshal.GetLastWin32Error());
    return h; }
  // copies length bytes; a volume that is written is locked and dismounted
  public static void Copy(string from, long at, string to, long at2, long length) {
    int n; var b = new byte[1 << 20];
    using (var i = Open(from, false)) using (var o = Open(to, true)) {
      if (to.StartsWith(@"\\.\") && to.EndsWith(":")) {
        if (!DeviceIoControl(o, 0x90018, null, 0, null, 0, out n, IntPtr.Zero)) throw new IOException("verrou : " + Marshal.GetLastWin32Error());
        DeviceIoControl(o, 0x90020, null, 0, null, 0, out n, IntPtr.Zero); }
      SetFilePointerEx(i, at, IntPtr.Zero, 0); SetFilePointerEx(o, at2, IntPtr.Zero, 0);
      while (length > 0) { int l = (int)Math.Min(length, b.Length);
        if (!ReadFile(i, b, l, out n, IntPtr.Zero) || n != l) throw new IOException("lecture : " + Marshal.GetLastWin32Error());
        if (!WriteFile(o, b, l, out n, IntPtr.Zero) || n != l) throw new IOException("ecriture : " + Marshal.GetLastWin32Error());
        length -= l; } } }
  static ulong Big(byte[] b, int at, int n) { ulong v = 0; while (n-- > 0) v = v << 8 | b[at++]; return v; }
  // makes a directory of an XFS volume unreadable: impossible format in its inode
  public static void Damage(string volume, long ino) {
    int n; var b = new byte[4096];
    using (var h = Open(volume, true)) {
      if (!DeviceIoControl(h, 0x90018, null, 0, null, 0, out n, IntPtr.Zero)) throw new IOException("verrou : " + Marshal.GetLastWin32Error());
      DeviceIoControl(h, 0x90020, null, 0, null, 0, out n, IntPtr.Zero);
      ReadFile(h, b, 4096, out n, IntPtr.Zero);
      long block = (long)Big(b, 4, 4), group = (long)Big(b, 84, 4), size = (long)Big(b, 104, 2); int per = b[123], log = b[124];
      long at = ((ino >> (per + log)) * group + (ino >> per & ((1L << log) - 1))) * block + (ino & ((1L << per) - 1)) * size, start = at & ~4095L;
      SetFilePointerEx(h, start, IntPtr.Zero, 0); if (!ReadFile(h, b, 4096, out n, IntPtr.Zero)) throw new IOException("lecture");
      int o = (int)(at - start); if (b[o] != 'I' || b[o + 1] != 'N') throw new IOException("inode absent a " + at);
      b[o + 5] = 7; SetFilePointerEx(h, start, IntPtr.Zero, 0);
      if (!WriteFile(h, b, 4096, out n, IntPtr.Zero)) throw new IOException("ecriture : " + Marshal.GetLastWin32Error()); } }
  public static byte[] Sector(string disk, long at) { int n; var b = new byte[4096]; using (var i = Open(disk, false)) { SetFilePointerEx(i, at, IntPtr.Zero, 0); if (!ReadFile(i, b, 4096, out n, IntPtr.Zero)) throw new IOException("lecture"); } return b; }
  // pieces of 64 KiB, to know which ones change
  public static string[] Pieces(string from, long at, long length) {
    int n; var b = new byte[65536]; var r = new System.Collections.Generic.List<string>(); var s = System.Security.Cryptography.SHA256.Create();
    using (var i = Open(from, false)) { SetFilePointerEx(i, at, IntPtr.Zero, 0);
      for (; length >= b.Length; length -= b.Length) { if (!ReadFile(i, b, b.Length, out n, IntPtr.Zero) || n != b.Length) throw new IOException("lecture"); r.Add(BitConverter.ToString(s.ComputeHash(b), 0, 12)); } }
    return r.ToArray(); }
  // "start end" of the journal of an XFS volume, in bytes
  public static long[] Journal(string from, long at) {
    var b = Sector(from, at); long block = (long)Big(b, 4, 4), start = (long)Big(b, 48, 8), group = (long)Big(b, 84, 4); int log = b[124];
    start = ((start >> log) * group + (start & ((1L << log) - 1))) * block; return new[] { start, start + (long)Big(b, 96, 4) * block }; }
  // where BitLocker keeps its three areas, then the first sectors of the volume
  public static string Places(string disk, long at) {
    int n; var b = new byte[4096]; var r = "";
    using (var i = Open(disk, false)) {
      SetFilePointerEx(i, at, IntPtr.Zero, 0); if (!ReadFile(i, b, 4096, out n, IntPtr.Zero)) throw new IOException("lecture");
      long[] p = { BitConverter.ToInt64(b, 176), BitConverter.ToInt64(b, 184), BitConverter.ToInt64(b, 192) };
      foreach (long o in p) { SetFilePointerEx(i, at + o, IntPtr.Zero, 0); if (!ReadFile(i, b, 4096, out n, IntPtr.Zero)) throw new IOException("lecture"); r += o + " (" + BitConverter.ToInt64(b, 56) + ") "; } }
    return r; }
  // VeraCrypt reads its options again
  public static void Reread() { int n; using (var h = Open(@"\\.\VeraCrypt", false)) if (!DeviceIoControl(h, 0x222094, null, 0, null, 0, out n, IntPtr.Zero)) throw new IOException("options : " + Marshal.GetLastWin32Error()); }
  // "sum of the bytes ; number of 64 KiB pieces full of zeros"
  public static string[] Look(string from, long at, long length) {
    int n, zero = 0; var b = new byte[65536]; var s = System.Security.Cryptography.SHA256.Create();
    using (var i = Open(from, false)) { SetFilePointerEx(i, at, IntPtr.Zero, 0);
      for (; length > 0; length -= b.Length) {
        if (!ReadFile(i, b, b.Length, out n, IntPtr.Zero) || n != b.Length) throw new IOException("lecture : " + Marshal.GetLastWin32Error());
        bool z = true; foreach (byte c in b) if (c != 0) { z = false; break; }
        if (z) zero++; s.TransformBlock(b, 0, n, null, 0); } }
    s.TransformFinalBlock(b, 0, 0); return new[] { BitConverter.ToString(s.Hash), zero.ToString() }; }
}
// devices that the kernel keeps in memory, for all drivers
public static class Devices {
  [DllImport("ntdll.dll")] static extern int NtQueryObject(IntPtr h, int c, IntPtr b, int l, out int n);
  public static int Count() {
    int n, size = 1 << 18; IntPtr b = Marshal.AllocHGlobal(size);
    try { int s = NtQueryObject(IntPtr.Zero, 3, b, size, out n); if (s != 0) throw new IOException("NtQueryObject " + s.ToString("x"));
      long at = b.ToInt64() + 8;
      for (int i = Marshal.ReadInt32(b); i > 0; i--) {
        var t = new IntPtr(at); int len = Marshal.ReadInt16(t), max = Marshal.ReadInt16(t, 2);
        if (Marshal.PtrToStringUni(Marshal.ReadIntPtr(t, 8), len / 2) == "Device") return Marshal.ReadInt32(t, 16);
        at += 104 + ((max + 7) & ~7); }
      throw new IOException("type Device absent"); } finally { Marshal.FreeHGlobal(b); } }
}
'@
$MiB = 1MB
"$([Environment]::OSVersion.Version) ; $(bcdedit | Select-String testsigning)"
. $PSScriptRoot\guest\install.ps1; $kit = "$Files\XFS for Windows"
# another test of the same batch may have installed them already
if ((Get-Service xfsfsd -EA 0).Status -ne 'Running') {
  $p = Start-Process msiexec -ArgumentList "/i `"$VeraCrypt`" /qn /norestart ACCEPTLICENSE=YES" -Wait -PassThru; Check 'VeraCrypt' $p.ExitCode '[03]*'
  Check 'installation, commandes du README' (Steps $kit 0) 0 }
Check 'driver' (Get-Service xfsfsd).Status Running
$vc = "$env:ProgramFiles\VeraCrypt"
function Lock($letter, $force) {
  if ($bitlocker) { return "$((Lock-BitLocker "${letter}:" -ForceDismount:(!!$force) -EA Continue).LockStatus -replace 'Locked', 0)" }
  $p = Start-Process "$vc\VeraCrypt.exe" "/unmount $letter $force /quit /silent" -PassThru
  if (!$p.WaitForExit(60000)) { $p.Kill(); return 'sans fin' }; $p.ExitCode }
# long password: a small number of iterations is only accepted from 20 characters
$pass = 'essai-xfs-essai-xfs-essai'
function Unlock($volume, $letter) {
  if ($volume -eq 'bitlocker') { return "$((Unlock-BitLocker "${letter}:" -Password $secret -EA Continue).LockStatus -replace 'Unlocked', 0)" }
  $p = Start-Process "$vc\VeraCrypt.exe" "/volume `"$volume`" /letter $letter /password $pass /hash sha512 /pim 1 /quit /silent" -PassThru
  if (!$p.WaitForExit(60000)) { $p.Kill(); return 'sans fin' }; $p.ExitCode }
function Enable-Feature {
  if (Get-Command Install-WindowsFeature -EA 0) {
    # Windows Server 2025 once needed more than 7 minutes: say so, or watch.ps1 takes it for a test that hangs
    $j = Start-Job { Install-WindowsFeature BitLocker -IncludeAllSubFeature -IncludeManagementTools | Out-Null }
    while (!(Wait-Job $j -Timeout 60)) { Write-Host '  BitLocker : Windows installe encore' }; Receive-Job $j | Out-Null; Remove-Job $j }
  Import-Module BitLocker -WarningAction SilentlyContinue -Scope Global }
# our entries of the context menu of a drive; without a letter: of "This PC"
$shell = New-Object -ComObject Shell.Application
function Verbs($l) { $i = $(if ($l) { $shell.NameSpace(17).ParseName("${l}:\") } else { $shell.NameSpace(17).Self }); "$(@($i.Verbs() | % { $_.Name -replace '&' } | ? { $_ -match 'XFS' }) -join ' + ')" }
Add-Type -AssemblyName System.Drawing, System.Windows.Forms
function Picture($name) { $s = [Windows.Forms.Screen]::PrimaryScreen.Bounds; $b = New-Object Drawing.Bitmap $s.Width, $s.Height; $g = [Drawing.Graphics]::FromImage($b)
  try { $g.CopyFromScreen(0, 0, 0, 0, $b.Size) } catch { "  image impossible : $_"; return }; $m = New-Object IO.MemoryStream
  $c = [Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | ? MimeType -eq 'image/jpeg'; $q = New-Object Drawing.Imaging.EncoderParameters 1; $q.Param[0] = New-Object Drawing.Imaging.EncoderParameter ([Drawing.Imaging.Encoder]::Quality), ([long]40)
  $b.Save($m, $c, $q); $t = [Convert]::ToBase64String($m.ToArray()); for ($i = 0; $i -lt $t.Length; $i += 4000) { "IMAGE $name $($t.Substring($i, [Math]::Min(4000, $t.Length - $i)))" } }
