# The disk leaves without being ejected: blocks given to another file just before, a disk that refused some
# writes before, a disk in "Quick removal" a moment after the copies, compared with NTFS, FAT32 and exFAT.
# Also: a refused write must not keep Windows busy for ever, and nothing opens below the volume itself.
#   cut.ps1 -Files directory -VeraCrypt VeraCrypt_Setup_x64.msi
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"; $uxfs = "$dir\uxfs.dll"; $sound = '*ChkdskEx 1 etat 0 *'
# the same class as in the other tests
function Take($script, $class) { $s = Get-Content -Raw "$PSScriptRoot\$script"; foreach ($m in [regex]::Matches($s, "(?s)Add-Type -TypeDefinition @'\r?\n(.*?)\r?\n'@")) { if ($m.Groups[1].Value -match "public static class $class\b") { Add-Type -TypeDefinition $m.Groups[1].Value; return } }; "ECHEC  classe $class absente"; $script:bad++ }
Take volume_limits.ps1 Unplug; Take policy.ps1 Policy
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public static class Yank {
  [StructLayout(LayoutKind.Sequential)] struct Kind { public uint Id; public Guid Vendor; }
  [DllImport("virtdisk.dll", CharSet = CharSet.Unicode)] static extern int OpenVirtualDisk(ref Kind k, string path, uint access, uint flags, IntPtr p, out IntPtr h);
  [DllImport("virtdisk.dll")] static extern int DetachVirtualDisk(IntPtr h, uint flags, uint p);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  [DllImport("ntdll.dll")] static extern int NtOpenFile(out IntPtr h, uint access, ref Attributes a, byte[] ios, uint share, uint options);
  [StructLayout(LayoutKind.Sequential)] struct Attributes { public int Length; public IntPtr Root, Name; public uint Flags; public IntPtr Security, Quality; }
  static byte[] Data(int i, int n) { var b = new byte[n]; new Random(i).NextBytes(b); return b; }
  static void Put(string p, int i, int n) { using (var f = new FileStream(p, FileMode.Create, FileAccess.Write)) { var b = Data(i, n); for (int o = 0; o < n; o += 40000) f.Write(b, o, Math.Min(40000, n - o)); } }
  static bool Good(string p, int i, int n) { try { var a = File.ReadAllBytes(p); var b = Data(i, n); if (a.Length != n) return false; for (int k = 0; k < n; k++) if (a[k] != b[k]) return false; return true; } catch { return false; } }
  // the volume is mounted again, with the rule that the disk has now
  public static string Dismount(string v) { int n; using (var h = CreateFileW(v, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (h.IsInvalid) return "erreur " + Marshal.GetLastWin32Error(); return DeviceIoControl(h, 0x90018, null, 0, null, 0, out n, IntPtr.Zero) && DeviceIoControl(h, 0x90020, null, 0, null, 0, out n, IntPtr.Zero) ? "ok" : "refuse " + Marshal.GetLastWin32Error(); } }
  // before: files to change, to rename, to delete
  public static void Before(string d, int r) { Directory.CreateDirectory(d); for (int i = 0; i < 20; i++) { Put(d + @"\change" + i, i, 9000); Put(d + @"\renomme" + i, 100 + i, 9000); Put(d + @"\supprime" + i, 200 + i, 9000); } }
  // what a person does with a key, then the disk leaves wait milliseconds after the last file was closed
  public static string Run(string d, string vhdx, int r, int wait, bool open) {
    var k = new Kind { Id = 3, Vendor = new Guid("EC984AEC-A0F9-47e9-901F-71415A66345B") }; IntPtr h; int e = OpenVirtualDisk(ref k, vhdx, 0x00040000, 0, IntPtr.Zero, out h); if (e != 0) return "disque " + e;
    FileStream f = null; if (open) { f = new FileStream(d + @"\ouvert", FileMode.Create, FileAccess.Write, FileShare.Read, 1); var b = Data(900 + r, 100000); f.Write(b, 0, b.Length); }
    Directory.CreateDirectory(d + @"\copie"); Put(d + @"\copie\grand", 300 + r, 12000000); for (int i = 0; i < 40; i++) Put(d + @"\copie\petit" + i, 400 + i + r, 1 + i * 700);
    for (int i = 0; i < 20; i++) { Put(d + @"\change" + i, 500 + i + r, 15000 - i * 500); File.Move(d + @"\renomme" + i, d + @"\nouveau" + i); File.Delete(d + @"\supprime" + i); }
    if (wait > 0) Thread.Sleep(wait); e = DetachVirtualDisk(h, 0, 0); CloseHandle(h); try { if (f != null) f.Dispose(); } catch { } return e == 0 ? "ok" : "retrait " + e; }
  public static string After(string d, int r, bool open) { var bad = new List<string>(); if (!Good(d + @"\copie\grand", 300 + r, 12000000)) bad.Add("grand"); int p = 0, c = 0, n = 0, s = 0;
    for (int i = 0; i < 40; i++) if (!Good(d + @"\copie\petit" + i, 400 + i + r, 1 + i * 700)) p++;
    for (int i = 0; i < 20; i++) { if (!Good(d + @"\change" + i, 500 + i + r, 15000 - i * 500)) c++; if (!Good(d + @"\nouveau" + i, 100 + i, 9000) || File.Exists(d + @"\renomme" + i)) n++; if (File.Exists(d + @"\supprime" + i)) s++; }
    if (p > 0) bad.Add(p + " petits"); if (c > 0) bad.Add(c + " modifies"); if (n > 0) bad.Add(n + " renommes"); if (s > 0) bad.Add(s + " supprimes revenus"); if (open && !Good(d + @"\ouvert", 900 + r, 100000)) bad.Add("ouvert"); return bad.Count == 0 ? "rien" : string.Join(", ", bad.ToArray()); }
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool CreateSymbolicLinkW(string n, string t, uint f);
  public static long Room(string v) { return new DriveInfo(v).AvailableFreeSpace; }
  public static void Fill(string p, long leave) { var b = new byte[1 << 20]; using (var f = new FileStream(p, FileMode.Create)) { while (true) { long n = Room(p.Substring(0, 3)) - leave; if (n <= 0) break; f.Write(b, 0, (int)Math.Min(n, b.Length)); if (f.Length % (8 << 20) == 0) f.Flush(true); } f.Flush(true); } }
  // links too long for their inode and directories with blocks of their own: what the journal holds of them must not come back once they are deleted
  public static string Blocks(string d) { int links = 0, n = 0; Directory.CreateDirectory(d); string t = @"C:\"; for (int k = 0; k < 4; k++) t += new string((char)('a' + k), 200) + (k < 3 ? @"\" : ""); for (int i = 0; i < 300; i++) if (CreateSymbolicLinkW(d + @"\l" + i, t, 0)) links++;
    for (int i = 0; i < 40; i++) { string e = d + @"\d" + i; Directory.CreateDirectory(e); for (int k = 0; k < 60; k++) { File.WriteAllBytes(e + @"\un-nom-de-fichier-assez-long-" + k, new byte[0]); n++; } } return links + "+" + n; }
  public static void Free(string d) { foreach (var f in Directory.GetFiles(d)) File.Delete(f); Directory.Delete(d, true); }
  // a name given relatively to an open object
  public static string Under(string path, string name, bool directory) { IntPtr t = Marshal.StringToHGlobalUni(name), u = Marshal.AllocHGlobal(16), h; Marshal.WriteInt64(u, 0, 0); Marshal.WriteInt16(u, 0, (short)(name.Length * 2)); Marshal.WriteInt16(u, 2, (short)(name.Length * 2)); Marshal.WriteIntPtr(u, 8, t);
    using (var a = CreateFileW(path, 0x80, 7, IntPtr.Zero, 3, directory ? 0x02000000u : 0, IntPtr.Zero)) { if (a.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
      var o = new Attributes { Length = Marshal.SizeOf(typeof(Attributes)), Root = a.DangerousGetHandle(), Name = u, Flags = 0x40 }; int r = NtOpenFile(out h, 0x100080, ref o, new byte[16], 7, 0x20); if (r == 0) CloseHandle(h); return r.ToString("x8"); } }
}
'@
function Attach($name) { Disk $name attach; foreach ($i in 1..25) { if (Test-Path V:\) { return }; Start-Sleep -Milliseconds 300 } }
function Kind { foreach ($i in 1..20) { $k = (New-Object IO.DriveInfo V).DriveFormat; if ($k) { return $k }; Start-Sleep -Milliseconds 500 } }
function Make-Disk($file, $size, $type = 'expandable', $letter = 'V') { "create vdisk file=$file maximum=$size type=$type", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', "assign letter=$letter" | Set-Content dp.txt; $o = diskpart /s dp.txt; if ($LASTEXITCODE) { "  diskpart : $o" }; Start-Sleep 2 }
function Format-As($fs) { if ($fs -eq 'XFS') { $o = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' COUPE 4096 1 2>&1 } else { $o = cmd /c "format V: /FS:$fs /Q /Y /X /V:COUPE 2>&1" }; Start-Sleep 1; if ((Kind) -ne $fs) { Check "formatage en $fs" "$o" $fs } }

Title 'noms relatifs au volume et a un fichier, comme NTFS'
Make-Disk $Files\NOMS.vhdx 500; $seen = @{}
foreach ($fs in 'NTFS', 'XFS') { if ($fs -eq 'XFS') { Format-As XFS }; $null = [IO.Directory]::CreateDirectory('V:\d'); [IO.File]::WriteAllText('V:\d\f', 'x'); [IO.File]::WriteAllText('V:\f', 'x')
  $seen[$fs] = "volume $([Yank]::Under('\\.\V:', 'f', $false)) $([Yank]::Under('\\.\V:', 'absent', $false)) ; dossier $([Yank]::Under('V:\d', 'f', $true)) $([Yank]::Under('V:\d', 'absent', $true)) $([Yank]::Under('V:\d', '\f', $true)) ; fichier $([Yank]::Under('V:\f', 'f', $false)) ; racine $([Yank]::Under('V:\', 'f', $true))"; "  $fs : $($seen[$fs])" }
Check 'refuse sous le volume, trouve sous un dossier' $seen.XFS 'volume c* c* ; dossier 00000000 c0000034 c* ; fichier c* ; racine 00000000'
Check 'comme NTFS' $seen.XFS $seen.NTFS; Disk NOMS detach; Remove-Item $Files\NOMS.vhdx

Title 'blocs rendus par des attributs, pris aussitot par d''autres fichiers, puis coupure'
foreach ($round in 1..6) { Copy-Item $Files\ATTR.vhdx $Files\BLOCS.vhdx; Attach BLOCS; $l = Letter BLOCS; if ($l -ne 'V') { Get-Partition -DiskNumber (Number BLOCS) | ? DriveLetter | Set-Partition -NewDriveLetter V; Start-Sleep 1 }
  $n = [Yank]::Blocks('V:\j'); if ($round % 2) { Write-VolumeCache V }
  [Yank]::Fill('V:\plein', 6000000); $free = [Yank]::Room('V:\'); $a = @([IO.Directory]::GetFiles('V:\', 'a*'))
  $a | % { [IO.File]::Delete($_) }; [Yank]::Free('V:\j'); $null = [IO.Directory]::CreateDirectory('V:\n'); $freed = [Yank]::Room('V:\')
  Check 'liens et dossiers' $n '300+2400'
  $r = [Unplug]::Run('V:\n', "$Files\BLOCS.vhdx", $true, 300 + 700 * $round, 500)
  "  tour $round : $n liens et dossiers, $($a.Count) fichiers a attributs ; libre $([int]($free / 1KB)) puis $([int]($freed / 1KB)) Kio ; retrait $r, $([Unplug]::Before) fichiers ecrits, $([Unplug]::Error)"
  Attach BLOCS; Check "tour $round, fichiers ecrits avant la coupure, faux" ([Unplug]::Lost('V:\n')) 0; Check 'verification' (Uxfs $uxfs V:) $sound; Disk BLOCS detach; Start-Sleep 1; Remove-Item $Files\BLOCS.vhdx }

Title 'disque qui refuse, accepte de nouveau, puis coupure'
foreach ($round in 1..5) { Make-Disk $Files\PLEIN.vhdx 400 fixed W; Make-Disk W:\petit.vhdx 700; Format-As XFS; 'V:\avant', 'V:\apres' | % { $null = [IO.Directory]::CreateDirectory($_) }
  1..30 | % { [IO.File]::WriteAllBytes("V:\avant\$_", (New-Object byte[] ($_ * 5000))) }; Write-VolumeCache V
  [Yank]::Fill('W:\plein', 40000000); $left = [int]([Yank]::Room('W:\') / 1MB); $b = New-Object byte[] 1MB; (New-Object Random $round).NextBytes($b); $said = 'aucun refus'
  try { $f = [IO.File]::Create('V:\gros', 1); foreach ($i in 1..300) { $f.Write($b, 0, $b.Length); if ($i % 8 -eq 0) { $f.Flush($true) } } } catch { $said = "refuse a $i Mio" } finally { try { $f.Dispose() } catch { } }
  if ($round % 2) { $p = Get-Process -Id 4; $t = $p.TotalProcessorTime; Start-Sleep 20; $busy = ((Get-Process -Id 4).TotalProcessorTime - $t).TotalSeconds; Check 'processeur pris par Windows en 20 s apres un refus (s)' ($busy -lt 4) True; "  $busy s" }
  Remove-Item W:\plein; $r = [Unplug]::Run('V:\apres', 'W:\petit.vhdx', $true, 400 + 500 * $round, 500); "  tour $round : il restait $left Mio, $said ; ensuite $([Unplug]::Before) fichiers acceptes, $([Unplug]::Error) ; retrait $r"
  Check 'le disque a refuse' $said 'refuse*'; "select vdisk file=W:\petit.vhdx", 'attach vdisk' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; foreach ($i in 1..25) { if (Test-Path V:\avant) { break }; Start-Sleep -Milliseconds 300 }
  Check "tour $round, acceptes puis perdus" ([Unplug]::Lost('V:\apres')) 0; Check 'ecrits avant le refus' @(1..30 | ? { (Get-Item "V:\avant\$_" -EA 0).Length -ne $_ * 5000 }).Count 0; Check 'verification' (Uxfs $uxfs V:) $sound
  "select vdisk file=W:\petit.vhdx", 'detach vdisk' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Disk PLEIN detach; Start-Sleep 1; Remove-Item $Files\PLEIN.vhdx }

Enable-Feature; $secret = ConvertTo-SecureString $pass -AsPlainText -Force
foreach ($crypt in 'en clair', 'BitLocker') { foreach ($fs in 'NTFS', 'FAT32', 'exFAT', 'XFS') {
  Title "arracher sans ejecter, Suppression rapide, $crypt, $fs"; Make-Disk $Files\CLE.vhdx 500
  function Open-It { if ($crypt -eq 'BitLocker') { foreach ($i in 1..20) { $s = "$((Get-BitLockerVolume V: -EA 0).LockStatus)"; if ($s) { break }; Start-Sleep 1 }; if ($s -eq 'Locked') { Unlock-BitLocker V: -Password $secret | Out-Null; Start-Sleep 1 } } }
  # the rule is read at the mount
  function Quick { [Policy]::Open((Number CLE)); $o = [Policy]::Set($true, $false); [Policy]::Close(); $d = [Yank]::Dismount('\\.\V:'); if ($d -ne 'ok' -or $o -notlike '*disque debranchable 1, cache force 0*') { "  regle : $o ; remonte : $d" }; $null = Test-Path V:\ }
  if ($fs -ne 'XFS') { Format-As $fs }
  if ($crypt -eq 'BitLocker') { Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly -WarningAction SilentlyContinue | Out-Null; foreach ($i in 1..100) { $s = "$((Get-BitLockerVolume V:).VolumeStatus)"; if ($s -like 'FullyEncrypted*') { break }; Start-Sleep 1 }; "  $s" }
  if ($fs -eq 'XFS') { Format-As XFS }
  $lost = @(); foreach ($wait in 0, 0, 200, 1000, 3000) { $round++; $open = $wait -ge 1000; Quick; [Yank]::Before("V:\t$round", $round); Write-VolumeCache V
    $r = [Yank]::Run("V:\t$round", "$Files\CLE.vhdx", $round, $wait, $open); Start-Sleep 1; Disk CLE attach; Start-Sleep 2; Open-It; foreach ($i in 1..25) { if (Test-Path "V:\t$round") { break }; Start-Sleep -Milliseconds 300 }
    $l = [Yank]::After("V:\t$round", $round, $open); $lost += $l; $state = "$(State V)"; "ARRACHER $crypt, $fs, $wait ms : retrait $r ; perdus : $l ; volume $state"
    if ($fs -eq 'XFS') { Check 'rien de perdu' $l rien; Check 'volume sain' $state sain }
    Remove-Item "V:\t$round" -Recurse -Force -EA 0 }
  if ($fs -eq 'XFS') { Check 'verification' (Uxfs $uxfs V:) $sound }
  Disk CLE detach; Start-Sleep 1; Remove-Item $Files\CLE.vhdx } }
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
