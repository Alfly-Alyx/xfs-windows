# Volumes of XFS without any room left. What Windows accepted to write later must be on the disk in the
# end, even if thousands of names want the last blocks, in a file with holes, and in a file whose blocks
# Linux shares with another one (cp --reflink): that other file must not change. The disks are made by
# volume_disks.sh. Everything is read again after the disk was removed and came back.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.IO; using System.Runtime.InteropServices; using System.Threading;
public class Full {
  string root; int bs; Random r; byte[] source, clone; public int Names, NamesRefused, WritesRefused; public long Accepted; public string Other = "";
  Dictionary<string, long> files = new Dictionary<string, long>();     // accepted bytes of each one
  List<string> names = new List<string>(); bool[] holes; volatile bool stop;
  public Full(string root, int bs, int seed) { this.root = root; this.bs = bs; r = new Random(seed); source = File.ReadAllBytes(root + "source"); clone = File.ReadAllBytes(root + "clone"); }
  static byte At(int seed, long o) { return (byte)((o * 31 + (o >> 9) * 7 + seed * 13 + 1) % 251 + 1); }
  static byte[] Piece(int seed, long o, int len) { var b = new byte[len]; for (int i = 0; i < len; i++) b[i] = At(seed, o + i); return b; }
  static bool IsFull(Exception e) { return (Marshal.GetHRForException(e) & 0xffff) == 112; }
  void Say(string what, Exception e) { lock (this) if (Other.Length < 600) Other += what + " : " + e.Message.Trim() + " ; "; }
  static FileStream Open(string p) { return new FileStream(p, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.ReadWrite, 1); }
  public void Fill(long left) { using (var f = Open(root + "bourrage")) { var b = new byte[1 << 20]; f.Seek(0, SeekOrigin.End);
    while (new DriveInfo(root.Substring(0, 1)).AvailableFreeSpace > left + b.Length) f.Write(b, 0, b.Length); f.Flush(true); } }
  void Files() { for (int i = 0; i < 400 && !stop; i++) { string p = "promis" + i; long done = 0;
    try { using (var f = Open(root + p)) { files[p] = 0; for (; done < 1000000; done += 50000) { f.Write(Piece(i, done, 50000), 0, 50000); files[p] = done + 50000; } } }
    catch (Exception e) { if (!IsFull(e)) Say(p, e); WritesRefused++; if (WritesRefused > 20) break; }
    Accepted += done; } }
  void Holes() { holes = new bool[20000]; using (var f = Open(root + "creux")) for (int i = 0; i < holes.Length; i++)
    try { f.Seek((2L * i + 1) * bs, SeekOrigin.Begin); f.Write(Piece(77, 2L * i * bs, bs), 0, bs); holes[i] = true; Accepted += bs; } catch (Exception e) { if (!IsFull(e)) Say("creux", e); if (++WritesRefused > 50) break; } }
  void Clone() { using (var f = Open(root + "clone")) for (int i = 0; i < 600; i++) { int o = r.Next(clone.Length - 70000), len = 1 + r.Next(66000); var b = Piece(i + 300, o, len);
    try { f.Seek(o, SeekOrigin.Begin); f.Write(b, 0, len); Buffer.BlockCopy(b, 0, clone, o, len); Accepted += len; } catch (Exception e) { if (!IsFull(e)) Say("clone", e); if (++WritesRefused > 50) break; } } }
  void Create(int who) { string d = ""; int refused = 0; for (int i = 0; refused < 40 && i < 30000; i++)
    try { if (i % 150 == 0) { d = "d" + who + "-" + i; Directory.CreateDirectory(root + d); lock (names) names.Add(d); }
      string p = d + "\\" + new string('n', 150) + i; using (File.Create(root + p)) { } lock (names) names.Add(p);
      if (i % 20 == 0) File.SetAttributes(root + p, FileAttributes.Hidden); refused = 0; }
    catch (Exception e) { refused++; Interlocked.Increment(ref NamesRefused); if (!IsFull(e) && !(e is DirectoryNotFoundException)) Say("nom", e); } }
  public void Run(string what) { Names = NamesRefused = WritesRefused = 0; Accepted = 0; Other = ""; files.Clear(); names.Clear(); holes = null; stop = false;
    var all = new List<Thread> { new Thread(what == "fichiers" ? new ThreadStart(Files) : what == "creux" ? new ThreadStart(Holes) : new ThreadStart(Clone)) };
    for (int i = 0; i < 3; i++) { int who = i; all.Add(new Thread(() => Create(who))); }
    foreach (var t in all) t.Start(); foreach (var t in all) t.Join(); Names = names.Count; }
  static bool Same(byte[] a, byte[] b) { if (a.Length != b.Length) return false; for (int i = 0; i < a.Length; i++) if (a[i] != b[i]) return false; return true; }
  public string Wrong() { var bad = new List<string>();
    foreach (var k in files) try { var a = File.ReadAllBytes(root + k.Key); if (a.Length < k.Value) bad.Add(k.Key + " court"); int s = int.Parse(k.Key.Substring(6)); for (long i = 0; i < Math.Min(k.Value, a.Length); i++) if (a[i] != At(s, i)) { bad.Add(k.Key + " a " + i); break; } } catch (Exception e) { bad.Add(k.Key + " " + e.Message); }
    if (holes != null) try { var a = File.ReadAllBytes(root + "creux"); int n = 0; for (int i = 0; i < holes.Length; i++) { bool ok = true; for (int j = 0; j < bs && ok; j++) { long o = (2L * i + 1) * bs + j; byte got = o < a.Length ? a[o] : (byte)0; ok = got == (holes[i] ? At(77, 2L * i * bs + j) : 0); o -= bs; ok = ok && (o >= a.Length || a[o] == 0); } if (!ok) n++; } if (n > 0) bad.Add("creux, " + n + " blocs"); } catch (Exception e) { bad.Add("creux " + e.Message); }
    try { if (!Same(source, File.ReadAllBytes(root + "source"))) bad.Add("ORIGINAL ABIME"); if (!Same(clone, File.ReadAllBytes(root + "clone"))) bad.Add("clone"); } catch (Exception e) { bad.Add("source ou clone " + e.Message); }
    int lost = 0; foreach (var n in names) if (!File.Exists(root + n) && !Directory.Exists(root + n)) lost++; if (lost > 0) bad.Add(lost + " noms perdus");
    return bad.Count == 0 ? "aucun" : bad.Count + " : " + string.Join(", ", bad.ToArray(), 0, Math.Min(6, bad.Count)); }
  public void Clean() { foreach (var n in names) try { if (Directory.Exists(root + n)) Directory.Delete(root + n, true); } catch { } foreach (var k in files.Keys) File.Delete(root + k); File.Delete(root + "creux"); File.Delete(root + "bourrage"); } }
'@
# what a virtual disk gives back after a TRIM, as with NTFS: it only frees whole pieces of its own
function Size($name) { [int]((Get-Item "$Files\$name.vhdx").Length / 1MB) }
foreach ($max in 300, 1500) { $after = @{}
  foreach ($fs in 'NTFS', 'XFS') { $name = "TRIM$fs$max"; Title "TRIM, disque virtuel de $max Mio, $fs"
    "create vdisk file=$Files\$name.vhdx maximum=$max type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
    if ($fs -eq 'XFS') { "  formatage : $(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' $name 4096 1 2>&1)"; Start-Sleep 2 }
    $b = New-Object byte[] (1MB); (New-Object Random 3).NextBytes($b); $f = [IO.File]::Create('V:\gros'); for ($i = 0; $i -lt $max * 0.7; $i++) { $f.Write($b, 0, $b.Length) }; $f.Close(); Write-VolumeCache V
    $full = Size $name; Remove-Item V:\gros; Write-VolumeCache V; Start-Sleep 5; $deleted = Size $name
    "  TRIM : $(if ($fs -eq 'XFS') { Defrag V: /L } else { "$(Optimize-Volume -DriveLetter V -ReTrim -Verbose 4>&1)" })"; Start-Sleep 2; $trimmed = Size $name; Disk $name detach; Start-Sleep 2; $after[$fs] = Size $name
    "  taille : $full Mio plein, $deleted Mio efface, $trimmed Mio apres le TRIM, $($after[$fs]) Mio detache" }
  Check "$max Mio, place rendue comme avec NTFS, a 64 Mio pres" ($after.XFS -le $after.NTFS + 64) True }
foreach ($bs in 1024, 4096) { $name = "CLONE$bs"; Disk $name attach; $l = Letter $name; $f = New-Object Full "${l}:\", $bs, 5
  foreach ($round in 1..3) { foreach ($what in 'fichiers', 'creux', 'clone') { Title "blocs de $bs, $what, tour $round"
    $left = $(if ($what -eq 'creux') { 21000 * $bs * $round / 2 } else { 12MB * $round }); $f.Fill($left); $t = Get-Date; $f.Run($what)
    "  reste $([int]($left / 1MB)) Mio ; accepte $([int]($f.Accepted / 1MB)) Mio, $($f.WritesRefused) ecritures refusees ; $($f.Names) noms, $($f.NamesRefused) refus ; $([int]((Get-Date) - $t).TotalSeconds) s"
    Check 'refuses : seulement faute de place' $f.Other ''; Check 'fichiers abimes' $f.Wrong() aucun; Write-VolumeCache $l
    Disk $name detach; Start-Sleep 1; Disk $name attach; $l2 = Letter $name; if ($l2 -ne $l) { Check 'lettre' $l2 $l; break }
    Check 'fichiers abimes, disque rebranche' $f.Wrong() aucun
    Check 'evenements de perte' @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $t } -EA 0 | ? { $_.Id -in 50, 55, 140, 141 }).Count 0
    $f.Clean() } }
  Check 'verification' (Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" "${l}:") '*ChkdskEx 1 etat 0 *'; Disk $name detach }
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
