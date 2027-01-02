# Cases found by the other drivers of the same family, each compared with NTFS where NTFS can say something:
# an append that the disk refuses, a read without the cache after that, a name opened again from its handle
# then deleted, format.com over XFS and back, FSCTL_INVALIDATE_VOLUMES with open files, the root shared.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"
function Steps-Disk { $args | Set-Content dp.txt; $o = diskpart.exe /s dp.txt; if ($LASTEXITCODE) { "  diskpart : $("$o" -replace '\s+', ' ')" } }
function To-Xfs($label) { $o = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' $label 4096 1 2>&1; Check 'formatage en XFS' $LASTEXITCODE 0; Start-Sleep 2 }
function Kind { foreach ($i in 1..20) { $k = (New-Object IO.DriveInfo V).DriveFormat; if ($k) { return $k }; Start-Sleep -Milliseconds 500 } }
function Volume($name, $fs, $file = "$Files\$name.vhdx") { Steps-Disk "create vdisk file=$file maximum=700 type=expandable" 'attach vdisk' 'create partition primary' 'format fs=ntfs quick' 'assign letter=V'; Start-Sleep 2
  if ($fs -eq 'XFS') { To-Xfs $name }; Check 'systeme de fichiers' (Kind) $fs }
function Healthy { Check 'verification' (Uxfs "$dir\uxfs.dll" V:) '*ChkdskEx 1 etat 0 *' }
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class More {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetFileInformationByHandle(SafeFileHandle h, int c, byte[] b, int l);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  [DllImport("ntdll.dll")] static extern int NtOpenFile(out IntPtr h, uint access, ref Attributes a, byte[] ios, uint share, uint options);
  [DllImport("ntdll.dll")] static extern int RtlAdjustPrivilege(int p, bool on, bool thread, out bool old);
  [StructLayout(LayoutKind.Sequential)] struct Attributes { public int Length; public IntPtr Root, Name; public uint Flags; public IntPtr Security, Quality; }
  static byte[] Data(int i, int n) { var b = new byte[n]; new Random(i).NextBytes(b); return b; }
  static int Code(Exception e) { return Marshal.GetHRForException(e) & 0xffff; }
  const FileOptions Direct = (FileOptions)0x20000000 | FileOptions.WriteThrough;
  // without the cache, 64 KiB at a time, until the disk refuses: "bytes accepted ; length of the file ; error"
  public static string Append(string path, int most) { long done = 0; string e = "aucune erreur";
    using (var f = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.Read, 1, Direct)) for (int i = 0; i < most; i++) try { f.Write(Data(i, 65536), 0, 65536); done += 65536; } catch (Exception x) { e = "erreur " + Code(x); break; }
    return done + " ; " + new FileInfo(path).Length + " ; " + e; }
  // is every accepted byte there?
  public static string Same(string path, long want) { var b = new byte[65536]; using (var f = File.OpenRead(path)) { if (f.Length != want) return "longueur " + f.Length + " au lieu de " + want;
    for (int i = 0; i < want / 65536; i++) { int n = 0, k; while (n < 65536 && (k = f.Read(b, n, 65536 - n)) > 0) n += k; var d = Data(i, 65536); for (int j = 0; j < 65536; j++) if (b[j] != d[j]) return "faux a " + (i * 65536L + j); } } return "bon"; }
  // in the cache only, then read without the cache: what was written, or an error, never something else
  public static string Stale(string path, int pieces) { int good = 0, refused = 0, wrong = 0; var b = new byte[65536];
    using (var f = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.ReadWrite, 1)) { int n = 0; try { for (; n < pieces; n++) f.Write(Data(n, 65536), 0, 65536); } catch (Exception) { }
      using (var g = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 1, Direct)) for (int i = 0; i < n; i++) try { g.Position = i * 65536L; int k = g.Read(b, 0, 65536); var d = Data(i, 65536); bool same = k == 65536; for (int j = 0; same && j < 65536; j++) same = b[j] == d[j]; if (same) good++; else wrong++; } catch (Exception) { refused++; }
      try { f.Dispose(); } catch (Exception) { } }
    return wrong + " faux, " + good + " bons, " + refused + " refuses"; }
  public static string Put(string path, int i) { try { using (var f = new FileStream(path, FileMode.Create)) { var b = Data(i, 3000000); f.Write(b, 0, b.Length); f.Flush(true); } return "ok"; } catch (Exception e) { return "erreur " + Code(e); } }
  public static bool Good(string path, int i) { try { return Convert.ToBase64String(File.ReadAllBytes(path)) == Convert.ToBase64String(Data(i, 3000000)); } catch { return false; } }
  // opens path, opens the same object again with no name, closes the first, deletes through the second
  public static string Again(string path) { IntPtr s = Marshal.AllocHGlobal(16), h; for (int i = 0; i < 16; i++) Marshal.WriteByte(s, i, 0); int r;
    using (var a = CreateFileW(path, 0x80, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)) { if (a.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
      var o = new Attributes { Length = Marshal.SizeOf(typeof(Attributes)), Root = a.DangerousGetHandle(), Name = s, Flags = 0x40 }; r = NtOpenFile(out h, 0x110000, ref o, new byte[16], 7, 0x20); }
    Marshal.FreeHGlobal(s); if (r != 0) return "nouvelle ouverture " + r.ToString("x8");
    using (var b = new SafeFileHandle(h, true)) return SetFileInformationByHandle(b, 4, new byte[] { 1 }, 1) ? "ok" : "erreur " + Marshal.GetLastWin32Error(); }
  // as SYSTEM only
  public static string Invalidate(string fs, string volume) { bool old; int n; int p = RtlAdjustPrivilege(7, true, false, out old); if (p != 0) return "privilege " + p.ToString("x8");
    using (var c = CreateFileW(@"\\?\GLOBALROOT\" + fs, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (c.IsInvalid) return "systeme " + Marshal.GetLastWin32Error();
      using (var v = CreateFileW(volume, 0, 7, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (v.IsInvalid) return "volume " + Marshal.GetLastWin32Error();
        return DeviceIoControl(c, 0x90054, BitConverter.GetBytes(v.DangerousGetHandle().ToInt64()), 8, null, 0, out n, IntPtr.Zero) ? "ok" : "erreur " + Marshal.GetLastWin32Error(); } } } }
'@

foreach ($what in 'ajout', 'lecture') { foreach ($fs in 'NTFS', 'XFS') { Title "$fs, disque qui refuse, $what sans cache"
  Steps-Disk "create vdisk file=$Files\PLEIN.vhdx maximum=500 type=fixed" 'attach vdisk' 'create partition primary' 'format fs=ntfs quick' 'assign letter=W'; Start-Sleep 1
  Volume 'REFUS' $fs 'W:\petit.vhdx'; foreach ($i in 1..3) { [More]::Put("V:\avant$i", $i) | Out-Null }; Write-VolumeCache V
  fsutil file createnew W:\plein ((Get-PSDrive W).Free - 70MB) | Out-Null
  if ($what -eq 'ajout') { $r = [More]::Append('V:\f', 3200); $accepted, $length, $e = $r -split ' ; '; "  $fs : $r"
    if ($fs -eq 'XFS') { Check 'le disque a refuse' $e 'erreur *'; Check 'taille apres un ajout refuse' $length $accepted } }
  else { $r = [More]::Stale('V:\f', 3200); "  $fs : $r"; if ($fs -eq 'XFS') { Check 'jamais un ancien contenu' $r '0 faux, *' } }
  # the disk accepts again; then it leaves
  Remove-Item W:\plein; $said = foreach ($i in 4..9) { [More]::Put("V:\apres$i", $i) }; "  $fs, ecritures ensuite : $($said -join ', ')"
  Steps-Disk 'select vdisk file=W:\petit.vhdx' 'detach vdisk'; Start-Sleep 2; Steps-Disk 'select vdisk file=W:\petit.vhdx' 'attach vdisk'; Start-Sleep 4
  $lost = @(1..3 | ? { ![More]::Good("V:\avant$_", $_) } | % { "avant$_" }) + @(4..9 | ? { $said[$_ - 4] -eq 'ok' -and ![More]::Good("V:\apres$_", $_) } | % { "apres$_" }); "  $fs, perdus : $lost"
  if ($what -eq 'ajout') { $s = [More]::Same('V:\f', [long]$accepted); "  $fs, fichier ajoute : $s"; if ($fs -eq 'XFS') { Check 'tout ce qui a ete accepte est la' $s bon } }
  if ($fs -eq 'XFS') { Check 'fichiers perdus' "$lost" ''; Healthy }
  Steps-Disk 'select vdisk file=W:\petit.vhdx' 'detach vdisk'; Steps-Disk "select vdisk file=$Files\PLEIN.vhdx" 'detach vdisk'; Remove-Item $Files\PLEIN.vhdx } }

foreach ($fs in 'NTFS', 'XFS') { Title "$fs, objet rouvert sans nom puis supprime"; Volume "ROUVRE$fs" $fs
  New-Item -ItemType Directory V:\d\d | Out-Null; [IO.File]::WriteAllText('V:\d\a', 'contenu'); cmd /c 'mklink /H V:\b V:\d\a' | Out-Null
  $r = "$([More]::Again('V:\d\a')) $(Test-Path V:\d\a) $(Get-Content V:\b) ; $([More]::Again('V:\d')) $(Test-Path V:\d\d) ; $([More]::Again('V:\d\d')) $(Test-Path V:\d\d) $(Test-Path V:\d)"; Check "$fs, seul le bon nom disparait" $r 'ok False contenu ; erreur 145 True ; ok False True'

  Title "$fs, racine partagee"; $u = '\\localhost\racine'
  New-SmbShare -Name racine -Path V:\ -FullAccess ([Security.Principal.WindowsIdentity]::GetCurrent().Name) | Out-Null
  $r = try { $ErrorActionPreference = 'Stop'
    New-Item -ItemType Directory $u\p, $u\q | Out-Null; $names = 1..60 | % { 'n' + 'x' * ($_ % 23) + "$_" }; foreach ($n in $names) { [IO.File]::WriteAllText("$u\p\$n", $n) }
    $l = @(Get-ChildItem $u\p); "liste $(!(Compare-Object $names $l.Name)) $(@($l | ? { $_.Length -ne $_.Name.Length }).Count)"; "dir $(@(cmd /c "dir /b $u\p").Count)"
    "lire $(@($names | ? { [IO.File]::ReadAllText("$u\p\$_") -ne $_ }).Count)"
    [IO.File]::AppendAllText("$u\p\n1", ' suite') ; "modifier $([IO.File]::ReadAllText("$u\p\$($names[0])"))"
    Rename-Item "$u\p\$($names[1])" autre; Move-Item $u\p\autre $u\q\autre; Rename-Item $u\q r; "renommer $(Get-Content $u\r\autre) $(Test-Path $u\q)"
    Remove-Item "$u\p\$($names[2])"; "supprimer $(@(Get-ChildItem $u\p).Count) $(@(Get-ChildItem V:\p).Count)"
    [IO.File]::Replace("$u\p\$($names[3])", "$u\p\$($names[4])", "$u\p\garde"); "remplacer $([IO.File]::ReadAllText("$u\p\$($names[4])"))"
    Remove-Item $u\p -Recurse; "tout $(Test-Path $u\p) $(Test-Path V:\p)" } catch { "erreur : $("$_" -replace '\s+', ' ')" } finally { $ErrorActionPreference = 'Continue' }
  Remove-SmbShare racine -Force; if ($fs -eq 'NTFS') { $ntfs = "$r"; "  NTFS : $r"; Check 'repere' $r '*tout False False' } else { Check 'comme NTFS' "$r" $ntfs; Healthy }
  Disk "ROUVRE$fs" detach; Start-Sleep 1; Remove-Item "$Files\ROUVRE$fs.vhdx" -Force }

Title 'format.com vers un autre systeme, puis XFS de nouveau'; Volume 'FORMAT' XFS
foreach ($i in 1..8) { $to = ('NTFS', 'exFAT', 'FAT32')[$i % 3]; [More]::Put('V:\x', $i) | Out-Null; $null = Get-ChildItem V:\
  $o = cmd /c "format V: /FS:$to /Q /Y /X /V:AUTRE 2>&1"; $c = $LASTEXITCODE; $k = Kind; $a = [More]::Put('V:\y', $i)
  $o2 = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' FORMAT 4096 1 2>&1; $c2 = $LASTEXITCODE; Start-Sleep 1; Check "tour $i, $to" "$c $k $a ; $c2 $(Kind) $([More]::Put('V:\z', $i)) $([More]::Good('V:\z', $i)) $(Test-Path V:\y)" "0 $to ok ; 0 XFS ok True False" }
Healthy

Title 'FSCTL_INVALIDATE_VOLUMES, fichiers ouverts'
$code = (Get-Content $PSCommandPath -Raw); $at = $code.IndexOf('using System; using System.IO;'); $code.Substring($at, $code.IndexOf("`n'@", $at) - $at) | Set-Content $Files\more.cs
foreach ($i in 1..3) { [More]::Put('V:\ouvert', $i) | Out-Null; Write-VolumeCache V; $h = [IO.File]::Open('V:\ouvert', 'Open', 'ReadWrite', 'ReadWrite'); $null = $h.ReadByte()
  "Add-Type -TypeDefinition (Get-Content '$Files\more.cs' -Raw); [More]::Invalidate('Xfs', '\\.\V:') | Set-Content '$Files\invalide.txt'" | Set-Content $Files\invalide.ps1; Remove-Item $Files\invalide.txt -EA 0
  Register-ScheduledTask -TaskName essai-invalide -User SYSTEM -RunLevel Highest -Force -Action (New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$Files\invalide.ps1`"") | Out-Null; Start-ScheduledTask essai-invalide
  foreach ($k in 1..60) { if (Test-Path $Files\invalide.txt) { break }; Start-Sleep 1 }; Start-Sleep 1; Check "tour $i, demande" (Get-Content $Files\invalide.txt -EA 0) ok
  $old = try { $h.Position = 2000000; $null = $h.ReadByte(); 'lu' } catch { 'refuse' }; try { $h.Dispose() } catch { }
  Check "tour $i, ancien fichier ouvert, puis le volume" "$old $(Kind) $([More]::Good('V:\ouvert', $i)) $([More]::Put('V:\suite', $i))" 'refuse XFS True ok' }
Unregister-ScheduledTask essai-invalide -Confirm:$false; Remove-Item $Files\more.cs, $Files\invalide.* -EA 0; Healthy; Disk 'FORMAT' detach; Remove-Item $Files\FORMAT.vhdx -Force
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
