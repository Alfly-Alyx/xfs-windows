# Kernel memory of the driver in a real Windows: the same work again and again, then the count of
# the blocks that stay for each tag, once the disk has left. NTFS does the same work for comparison.
#   memory.ps1 -Files directory -VeraCrypt VeraCrypt_Setup_x64.msi
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"; $uxfs = "$dir\uxfs.dll"
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.IO; using System.Runtime.InteropServices; using System.Text; using System.Threading;
public static class Pool {
  [DllImport("ntdll.dll")] static extern int NtQuerySystemInformation(int c, IntPtr b, int l, out int n);
  [DllImport("user32.dll")] public static extern int GetGuiResources(IntPtr p, int f);
  // tag: blocks, bytes ; paged and nonpaged together
  public static Dictionary<string, long[]> Tags() {
    int n, size = 1 << 20; IntPtr b = Marshal.AllocHGlobal(size);
    try { int s = NtQuerySystemInformation(22, b, size, out n); if (s != 0) throw new IOException("etiquettes : " + s.ToString("x"));
      var r = new Dictionary<string, long[]>(StringComparer.Ordinal); var t = new byte[4];
      for (int i = Marshal.ReadInt32(b); i > 0; i--) { IntPtr p = new IntPtr(b.ToInt64() + 8 + 40L * (i - 1)); Marshal.Copy(p, t, 0, 4);
        string k = Encoding.ASCII.GetString(t).TrimEnd('\0', ' '); long[] v; if (!r.TryGetValue(k, out v)) r[k] = v = new long[2];
        v[0] += (uint)(Marshal.ReadInt32(p, 4) - Marshal.ReadInt32(p, 8)); v[0] += (uint)(Marshal.ReadInt32(p, 24) - Marshal.ReadInt32(p, 28));
        v[1] += Marshal.ReadInt64(p, 16) + Marshal.ReadInt64(p, 32); }
      return r; } finally { Marshal.FreeHGlobal(b); } } }
public static class Job {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool CreateHardLinkW(string n, string o, IntPtr s);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool CreateSymbolicLinkW(string n, string o, int f);
  static void Refused(Action a) { try { a(); } catch (Exception) { } }
  // what programs do with files, and what is refused; everything is deleted at the end
  public static int Files(string root, int count) {
    int wrong = 0; string d = root + @"\travail"; Directory.CreateDirectory(d); var b = new byte[70000]; new Random(4).NextBytes(b);
    using (var w = new FileSystemWatcher(d)) { w.IncludeSubdirectories = true; w.EnableRaisingEvents = true;
      for (int i = 0; i < count; i++) { string s = d + @"\" + i / 100, f = s + @"\f" + i; int n = 1 + i * 997 % b.Length; if (i % 100 == 0) Directory.CreateDirectory(s);
        using (var o = new FileStream(f, FileMode.Create, FileAccess.ReadWrite, FileShare.ReadWrite | FileShare.Delete, 4096, i % 3 == 0 ? FileOptions.Asynchronous : i % 3 == 1 ? FileOptions.WriteThrough : 0)) {
          if (i % 3 == 0) o.WriteAsync(b, 0, n).Wait(); else o.Write(b, 0, n);
          if (i % 5 == 0) { o.Lock(0, 100); Refused(() => { using (var p = File.OpenRead(f)) p.Read(new byte[50], 0, 50); }); o.Unlock(0, 100); }
          if (i % 7 == 0) o.SetLength(n / 2); if (i % 11 == 0) o.Flush(true); }
        if (i % 7 != 0) { var r = File.ReadAllBytes(f); if (r.Length != n || r[n - 1] != b[n - 1]) wrong++; }
        if (i % 6 == 0) { CreateHardLinkW(s + @"\dur" + i, f, IntPtr.Zero); CreateSymbolicLinkW(s + @"\lien" + i, "f" + i, 0); Refused(() => File.ReadAllBytes(s + @"\lien" + i)); }
        if (i % 4 == 0) { File.Move(f, f + "r"); File.SetAttributes(f + "r", FileAttributes.Hidden); File.SetLastWriteTime(f + "r", DateTime.Now); }
        Refused(() => File.ReadAllBytes(s + @"\absent" + i)); Refused(() => Directory.CreateDirectory(f + @"\sous")); Refused(() => Directory.Delete(s)); Refused(() => new FileStream(f, FileMode.CreateNew).Close()); }
      if (Directory.GetFileSystemEntries(d, "*", SearchOption.AllDirectories).Length < count) wrong++; }
    Directory.Delete(d, true); return wrong; }
  // one operation many times: which one keeps memory in Windows; what is prepared first is not counted
  public static readonly string[] Names = { "lire par un lien", "lire par un lien casse", "attributs par un lien casse", "second nom", "renommer", "renommer un fichier a deux noms", "creer un lien", "supprimer un lien",
    "supprimer un lien casse", "supprimer un fichier a deux noms", "ouvrir un nom absent", "creer un nom present", "dossier sous un fichier", "lister", "verrou refuse", "supprimer un dossier plein",
    "lister par un lien de dossier", "lister un dossier sous un lien", "lire un fichier sous un lien", "supprimer un lien de dossier", "lister par un lien de fichier vers un dossier" };
  public static void One(string d, int what, int count, bool prepare) {
    for (int i = 0; i < count; i++) { string f = d + @"\f" + i, l = d + @"\l" + i, g = d + @"\g" + i;
      if (prepare && what >= 16) { Directory.CreateDirectory(f + @"\sous"); File.WriteAllText(f + @"\sous\x", "x"); CreateSymbolicLinkW(l, "f" + i, what == 20 ? 0 : 1); continue; }
      if (prepare) { File.WriteAllText(f, "x"); if (what <= 2 || what == 7 || what == 8) CreateSymbolicLinkW(l, "f" + i, 0); if (what == 1 || what == 2 || what == 8) File.Delete(f); if (what == 5 || what == 9) CreateHardLinkW(g, f, IntPtr.Zero); continue; }
      switch (what) {
        case 0: case 1: Refused(() => File.ReadAllBytes(l)); break; case 2: Refused(() => { using (new FileStream(l, FileMode.Open, FileAccess.Write)) { } }); break;
        case 3: CreateHardLinkW(g, f, IntPtr.Zero); break; case 4: case 5: File.Move(f, f + "r"); break; case 6: CreateSymbolicLinkW(l, "f" + i, 0); break;
        case 7: case 8: File.Delete(l); break; case 9: File.Delete(f); break; case 10: Refused(() => File.ReadAllBytes(l)); break; case 11: Refused(() => new FileStream(f, FileMode.CreateNew).Close()); break;
        case 12: Refused(() => Directory.CreateDirectory(f + @"\sous")); break; case 13: Directory.GetFiles(d); break;
        case 14: using (var o = new FileStream(f, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite)) { o.Lock(0, 1); Refused(() => { using (var p = new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) p.Read(new byte[1], 0, 1); }); o.Unlock(0, 1); } break;
        case 15: Refused(() => Directory.Delete(d)); break;
        case 16: if (Directory.GetDirectories(l).Length != 1) throw new Exception("lien vide"); break; case 20: Refused(() => Directory.GetFiles(l)); break; case 17: Refused(() => Directory.GetFiles(l + @"\sous")); break; case 18: Refused(() => File.ReadAllBytes(l + @"\sous\x")); break; case 19: Refused(() => Directory.Delete(l)); break; } } }
  [StructLayout(LayoutKind.Sequential)] struct Kind { public uint Id; public Guid Vendor; }
  [DllImport("virtdisk.dll", CharSet = CharSet.Unicode)] static extern int OpenVirtualDisk(ref Kind k, string path, uint access, uint flags, IntPtr p, out IntPtr h);
  [DllImport("virtdisk.dll")] static extern int DetachVirtualDisk(IntPtr h, uint flags, uint p);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  // the disk goes away while files are written and a large one is read; gives the number of writes that failed
  public static int Unplug(string root, string vhdx, int wait) {
    var k = new Kind { Id = 3, Vendor = new Guid("EC984AEC-A0F9-47e9-901F-71415A66345B") }; IntPtr h; int r = OpenVirtualDisk(ref k, vhdx, 0x00040000, 0, IntPtr.Zero, out h); if (r != 0) return -r;
    int failed = 0; var b = new byte[65536]; string d = root + @"\arrache"; Directory.CreateDirectory(d);
    var t = new Thread(() => { for (int n = 0; n < 100000 && failed < 20; n++) try { using (var f = new FileStream(d + @"\" + n % 500, FileMode.Create)) { f.Write(b, 0, b.Length); if (n % 3 == 0) f.Flush(true); } } catch (Exception) { failed++; Thread.Sleep(5); } });
    var q = new Thread(() => { try { using (var f = new FileStream(root + @"\gros", FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) { var c = new byte[1 << 20]; while (f.Read(c, 0, c.Length) > 0) { } } } catch (Exception) { } });
    q.Start(); t.Start(); Thread.Sleep(wait); r = DetachVirtualDisk(h, 0, 0); CloseHandle(h); if (!t.Join(60000) | !q.Join(60000)) return -99999; return r != 0 ? -r : failed; }
}
'@
$ours = 'XFSd', 'XFSc', 'XLuk'
function Ours($t) { $n = 0; $b = 0; foreach ($k in $ours) { if ($t.ContainsKey($k)) { $n += $t[$k][0]; $b += $t[$k][1] } }; $n, $b }
# Windows gives some things back a little later: the smallest count of ours in a few seconds
function Snapshot($least) { foreach ($i in 1..40) { $t = [Pool]::Tags(); $n = (Ours $t)[0]; if (!$best -or $n -lt (Ours $best)[0]) { $best = $t }; if ($null -ne $least -and $n -le $least) { break }; if ($null -eq $least -and $i -ge 12) { break }; Start-Sleep -Milliseconds 500 }; $best }
function Seen($name) { Disk $name attach; foreach ($i in 1..30) { if (Test-Path V:\garde) { return }; Start-Sleep -Milliseconds 300 }; if ($script:gone++ -gt 3) { "ECHEC  $name ne revient pas sur V:"; exit 1 } }
$grown = @{}
# $do once per round, ending without any disk of the test; the first rounds are not counted
function Rounds($what, $fs, $count, $do) {
  $said = @{}; foreach ($i in 1..3) { foreach ($o in & $do) { $said["$o"]++ } }
  $a = Snapshot $null; $n = Ours $a
  foreach ($i in 1..$count) { foreach ($o in & $do) { $said["$o"]++ } }
  $z = Snapshot $n[0]; $m = Ours $z
  "  $what, $fs, $count tours : $(@($said.Keys | sort | % { "$_ x$($said[$_])" }) -join ' ; ')"
  if ($fs -ne 'NTFS') { Check "$what, $fs : blocs du driver en plus apres $count tours (au depart $($n[0]) blocs, $([int]($n[1] / 1KB)) Kio)" ([Math]::Max($m[0] - $n[0], 0)) 0; if ($m[0] -lt $n[0]) { "  $($n[0] - $m[0]) blocs de moins : un volume retire etait encore garde par Windows au depart" } }
  $more = @{}; foreach ($k in $z.Keys) { $was = $(if ($a.ContainsKey($k)) { $a[$k][0] } else { 0 }); if ($z[$k][0] - $was -ge $count) { $more[$k] = "$k +$($z[$k][0] - $was) blocs, $([int](($z[$k][1] - $(if ($a.ContainsKey($k)) { $a[$k][1] } else { 0 })) / 1KB)) Kio" } }
  $grown["$what|$fs"] = $more; "  etiquettes de Windows qui gagnent au moins un bloc par tour : $(@($more.Values | sort) -join ' ; ')"
  $o = $grown["$what|NTFS"]; if ($fs -ne 'NTFS' -and $o) { "  A REGARDER, seulement avec $fs : $(@($more.Keys | ? { !$o.ContainsKey($_) } | sort | % { $more[$_] }) -join ' ; ')" } }

Title 'preparation'; $t = Snapshot $null; "  au depart, sans disque XFS : $((Ours $t)[0]) blocs, $((Ours $t)[1]) octets"
# one after the other: the letter goes to the last disk that asked for it
foreach ($fs in 'NTFS', 'XFS') {
  "create vdisk file=$Files\M$fs.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
  if ($fs -eq 'XFS') { Check 'formatage' "$(& $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' MEMOIRE 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 2 }
  [IO.File]::WriteAllBytes('V:\garde', (New-Object byte[] 3MB)); Check 'monte' (New-Object IO.DriveInfo V).DriveFormat $fs; Disk "M$fs" detach
  Title "brancher, lire, retirer : $fs"
  Rounds 'brancher' $fs 25 { Seen "M$fs"; "lu $(try { [IO.File]::ReadAllBytes('V:\garde').Length } catch { 'rien' })"; Disk "M$fs" detach }
  Title "travail sur les fichiers : $fs"
  Rounds 'fichiers' $fs 12 { Seen "M$fs"; "fautes $([Job]::Files('V:', 400))"
    if ($fs -eq 'XFS') { "defrag $((Defrag V: /O) -replace ',.*')"; "chkdsk $((Uxfs $uxfs V:) -replace '.*(ChkdskEx \d etat \d).*', '$1')" }
    "vidage $(try { Write-VolumeCache V -EA Stop; 0 } catch { 'refuse' })"; "demontage $((fsutil volume dismount V:) -replace '\s+', ' ')"; "encore $(Test-Path V:\garde)"; Disk "M$fs" detach }
  Title "retire pendant les ecritures, 70 fois : $fs"
  Seen "M$fs"; $f = [IO.File]::Create('V:\gros'); $b = New-Object byte[] 1MB; (New-Object Random 5).NextBytes($b); foreach ($i in 1..250) { $b[0] = $i; $f.Write($b, 0, $b.Length) }; $f.Close(); Write-VolumeCache V; Disk "M$fs" detach
  $n = 0; Rounds 'arrachage' $fs 67 { Seen "M$fs"; $script:n++; $r = $(if (Test-Path V:\garde) { [Job]::Unplug('V:', "$Files\M$fs.vhdx", 60 + 37 * ($script:n % 9)) } else { 'pas monte' }); $(if ($r -is [int] -and $r -gt 0) { 'arrache' } else { "$r" }) }
  Seen "M$fs"; Check "$fs, encore monte apres 70 arrachages" "$(Test-Path V:\garde) $((New-Object IO.DriveInfo V).DriveFormat)" "True $fs"
  if ($fs -eq 'XFS') { Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *' }

  Title "une operation a la fois, 300 fois : $fs"
  for ($o = 0; $o -lt [Job]::Names.Count; $o++) { New-Item -ItemType Directory V:\une | Out-Null; [Job]::One('V:\une', $o, 300, $true); Write-VolumeCache V; Start-Sleep 1; $a = [Pool]::Tags(); [Job]::One('V:\une', $o, 300, $false); Start-Sleep 1; $z = [Pool]::Tags()
    [Job]::One('V:\une', 13, 1, $false); "  $([Job]::Names[$o]) : $(@($z.Keys | ? { $z[$_][0] - $(if ($a.ContainsKey($_)) { $a[$_][0] } else { 0 }) -ge 280 } | sort | % { "$_ +$($z[$_][0] - $a[$_][0])" }) -join ' ; ')"; Remove-Item V:\une -Recurse -Force -EA 0; cmd /c 'rd /s /q V:\une 2>nul' }

  Title "longtemps, sans demonter : $fs"
  $turns = $(if ($fs -eq 'XFS') { 120 } else { 30 }); $k = @{}
  foreach ($i in 1..$turns) { $w = [Job]::Files('V:', 400); if ($w) { "ECHEC  $w fautes" }; Write-VolumeCache V
    if ($i % 10 -eq 0) { Start-Sleep 2; $t = [Pool]::Tags(); $k[$i] = (Ours $t)[1] / 1KB; "  tour $i : $(@($ours + 'File', 'MmSt', 'CcSc' | ? { $t.ContainsKey($_) } | % { "$_ $($t[$_][0]) blocs $([int]($t[$_][1] / 1KB)) Kio" }) -join ', '), NTFS $([int](($t.Keys | ? { $_ -clike 'Ntf*' } | % { $t[$_][1] } | measure -Sum).Sum / 1KB)) Kio" } }
  Start-Sleep 30; $t = [Pool]::Tags(); "  30 s sans rien faire : $((Ours $t)[0]) blocs, $([int]((Ours $t)[1] / 1KB)) Kio"
  if ($fs -eq 'XFS') { Check 'pas plus de memoire au tour 120 qu''au tour 60, a 10 % pres' ($k[120] -le 1.1 * $k[60] + 256) True }
  Disk "M$fs" detach }

Title 'disques abimes'
foreach ($name in 'DOSSIER', 'RACINE', 'PETIT') { Rounds "disque $name" XFS 10 { Disk $name attach; $l = "$(Letter $name)"; "etat $(if ($l) { $u = Test-Path "${l}:\bad"; $u = Get-ChildItem "${l}:\bad" -EA 0; State $l })"; Disk $name detach } }

Title 'LUKS : deverrouiller et verrouiller'
[IO.File]::WriteAllText("$pwd\cle", 'essai')
function Luks($a) { $p = Start-Process "$dir\xfsunlock.exe" $a -RedirectStandardInput "$pwd\cle" -RedirectStandardOutput out.txt -PassThru; $h = $p.Handle; if (!$p.WaitForExit(60000)) { $p.Kill(); 'sans fin' } else { $p.ExitCode } }
Rounds 'LUKS' XFS 12 { Disk LUKS attach; $l = "$(Letter LUKS)"; "deverrouille $(Luks "/stdin ${l}:")"; "lu $((New-Object IO.DriveInfo $l).DriveFormat)"; "verrouille $(Luks "/stdin /lock ${l}:")"; "encore $(Luks "/stdin ${l}:")"; Disk LUKS detach }

Title 'menus du clic droit, dans ce programme'
$me = Get-Process -Id $pid; function Mine { [GC]::Collect(); [GC]::WaitForPendingFinalizers(); $me.Refresh(); $me.HandleCount, [Pool]::GetGuiResources($me.Handle, 0), [int]($me.PrivateMemorySize64 / 1KB) }
Seen MXFS; foreach ($l in 'C', 'V', 'V', 'V') { foreach ($i in 1..50) { $u = Verbs $l }; $a = Mine; foreach ($i in 1..300) { $u = Verbs $l }; $z = Mine
  "  ${l}: 300 menus [$u] : $($z[0] - $a[0]) poignees, $($z[1] - $a[1]) objets graphiques, $($z[2] - $a[2]) Kio de plus" }
Disk MXFS detach
Title 'BitLocker : verrouiller et deverrouiller'
Enable-Feature; $secret = ConvertTo-SecureString $pass -AsPlainText -Force; $bitlocker = $true
"create vdisk file=$Files\MB.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly -WarningAction SilentlyContinue | Out-Null
foreach ($i in 1..60) { if ("$((Get-BitLockerVolume V:).VolumeStatus)" -like 'FullyEncrypted*') { break }; Start-Sleep 1 }
Check 'formatage' "$(& $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' MEMOIRE 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 2
Rounds 'BitLocker' XFS 10 { "deverrouille $(Unlock bitlocker V)"; "$((New-Object IO.DriveInfo V).DriveFormat), fautes $([Job]::Files('V:', 100))"; "verrouille $(Lock V)" }
Disk MB detach

$t = Snapshot $null; ''; "a la fin, sans disque XFS : $((Ours $t)[0]) blocs, $((Ours $t)[1]) octets ; echecs : $script:bad"; exit $script:bad
