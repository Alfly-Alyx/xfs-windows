# Windows has no memory left: Driver Verifier refuses, at random, what the driver asks for. An operation
# that is refused must have done nothing, and be possible again; what was accepted must be on the disk.
#   starved.ps1 -Files directory -VeraCrypt VeraCrypt_Setup_x64.msi
param($Files, $VeraCrypt)
# before the driver is loaded: Verifier then sees all of it. No refusal yet.
verifier /volatile /flags 0x0 /adddriver xfsfsd.sys | Out-Host
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"; $uxfs = "$dir\uxfs.dll"
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.IO; using System.Threading;
public class Starved {
  public int Refusals, Done; public List<string> Wrong = new List<string>(); string dir; Random r; byte[] src = new byte[1 << 20];
  public SortedDictionary<string, byte[]> Want = new SortedDictionary<string, byte[]>(StringComparer.Ordinal);
  Starved(string d, int seed) { dir = d; r = new Random(seed); r.NextBytes(src); }
  void Bad(string s) { lock (Wrong) if (Wrong.Count < 8) Wrong.Add(s); }
  // again until there is memory; false: another error
  bool Try(string what, Action a, Func<bool> nothing) {
    for (int i = 0; i < 400; i++) try { a(); return true; } catch (Exception e) { int c = e.HResult & 0xffff;
      if (e is OutOfMemoryException || c == 1450 || c == 8 || c == 14 || c == 1455) { Refusals++; if (nothing != null && !nothing()) { Bad(what + " : refuse, mais fait"); return false; } if (i > 20) Thread.Sleep(5); continue; }
      Bad(what + " : " + c + " " + e.Message); return false; }
    Bad(what + " : refuse 400 fois"); return false; }
  static byte[] Cut(byte[] b, int n) { var c = new byte[n]; Array.Copy(b, c, Math.Min(n, b.Length)); return c; }
  string Any() { int k = r.Next(Want.Count); foreach (var n in Want.Keys) if (k-- == 0) return n; return null; }
  void Put(string n, FileMode mode, int at, int len) { FileStream f = null; string p = Path.Combine(dir, n); int from = r.Next(src.Length - len);
    if (!Try("ouvrir " + n, () => f = new FileStream(p, mode, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete, 1, r.Next(4) == 0 ? FileOptions.WriteThrough : 0), mode == FileMode.CreateNew ? () => !File.Exists(p) : (Func<bool>)null)) return;
    if (mode == FileMode.CreateNew) Want[n] = new byte[0];
    if (Try("ecrire " + n, () => { f.Position = at; f.Write(src, from, len); }, null)) { var b = Want[n]; if (at + len > b.Length) b = Cut(b, at + len); else b = (byte[])b.Clone(); Array.Copy(src, from, b, at, len); Want[n] = b; }
    if (r.Next(5) == 0) Try("vider " + n, () => f.Flush(true), null);
    try { f.Dispose(); } catch (Exception e) { Bad("fermer " + n + " : " + e.Message); } }
  void Work(int count) { int next = 0; Try("dossier", () => Directory.CreateDirectory(dir), null);
    for (int i = 0; i < count && Wrong.Count < 8; i++, Done++) { int what = Want.Count < 20 ? 0 : r.Next(12); string n = what == 0 ? null : Any(), p = n == null ? null : Path.Combine(dir, n);
      if (what <= 2) { n = "f" + next++; Put(n, FileMode.CreateNew, 0, 1 + r.Next(r.Next(3) == 0 ? 300000 : 9000)); }
      else if (what <= 5) Put(n, FileMode.Open, r.Next(Want[n].Length + 1), 1 + r.Next(60000));
      else if (what == 6) { int len = r.Next(200000); if (Try("longueur " + n, () => { using (var f = new FileStream(p, FileMode.Open, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete, 1)) f.SetLength(len); }, null)) Want[n] = Cut(Want[n], len); }
      else if (what == 7) { string m = "r" + next++, q = Path.Combine(dir, m); if (Try("renommer " + n, () => File.Move(p, q), () => !File.Exists(q))) { Want[m] = Want[n]; Want.Remove(n); } }
      else if (what == 8) { if (Try("supprimer " + n, () => File.Delete(p), null)) Want.Remove(n); }
      else if (what == 9) { var a = r.Next(2) == 0 ? FileAttributes.Hidden : FileAttributes.Normal; if (Try("attributs " + n, () => File.SetAttributes(p, a), null)) Try("lire attributs " + n, () => { if (((File.GetAttributes(p) ^ a) & FileAttributes.Hidden) != 0) Bad("attributs de " + n); }, null); }
      else if (what == 10) { byte[] b = null; if (Try("lire " + n, () => b = File.ReadAllBytes(p), null) && !Same(b, Want[n])) Bad("contenu de " + n); }
      else { string[] all = null; if (Try("lister", () => all = Directory.GetFiles(dir), null) && all.Length != Want.Count) Bad("liste : " + all.Length + " noms au lieu de " + Want.Count); } } }
  static bool Same(byte[] a, byte[] b) { if (a.Length != b.Length) return false; for (int i = 0; i < a.Length; i++) if (a[i] != b[i]) return false; return true; }
  public int Check() { int bad = 0; if (Directory.GetFiles(dir).Length != Want.Count) bad++; foreach (var w in Want) try { if (!Same(File.ReadAllBytes(Path.Combine(dir, w.Key)), w.Value)) bad++; } catch (Exception) { bad++; } return bad; }
  public static Starved[] Run(string root, int seed, int threads, int count) { var s = new Starved[threads]; var t = new Thread[threads];
    for (int i = 0; i < threads; i++) { var one = s[i] = new Starved(root + @"\s" + seed + "-" + i, seed * 10 + i); t[i] = new Thread(() => { try { one.Work(count); } catch (Exception e) { one.Bad("arret : " + e.Message); } }); t[i].Start(); }
    foreach (var x in t) x.Join(); return s; }
}
'@
function Faults($chance) { if ($chance) { verifier /volatile /faults $chance | Out-Null } else { verifier /volatile /flags 0x0 | Out-Null }; Start-Sleep 1 }
# an error of the flush means that something is still not on the disk; "ok" means that nothing is left
function Flushed { foreach ($i in 1..200) { try { Write-VolumeCache V -EA Stop; return "ok" } catch { $e = "$_"; Start-Sleep -Milliseconds 20 } }; $e }
function Injected { "$((verifier /query | ? { $_ -match 'xfsfsd|ault|njected' }) -replace '\s+', ' ' -join ' ; ')" }
function Seen { Disk FAIM attach; foreach ($i in 1..25) { if (Test-Path V:\garde) { return $true }; Start-Sleep -Milliseconds 300 }; $false }

Title 'preparation'
"create vdisk file=$Files\FAIM.vhdx maximum=3000 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
Check 'formatage' "$(& $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' FAIM 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 2
[IO.File]::WriteAllText('V:\garde', 'garde'); Check 'vidage' (Flushed) ok
# Verifier refuses nothing in the first 8 minutes of Windows
$up = ((Get-Date) - (Get-CimInstance Win32_OperatingSystem).LastBootUpTime).TotalSeconds; "  Windows demarre depuis $([int]$up) s"; if ($up -lt 510) { Start-Sleep (510 - $up) }
verifier /querysettings | Out-Host; Injected
foreach ($chance in 100, 600, 2500) { Title "refus : $chance sur 10000"
  Faults $chance; $s = [Starved]::Run('V:', $chance, 4, 1500)
  "  $(($s | measure Done -Sum).Sum) operations, $(($s | measure Refusals -Sum).Sum) refus vus par les programmes ; $(Injected)"
  Check 'un refus ne fait rien, tout le reste reussit' "$(@($s | % { $_.Wrong }) -join ' ; ')" ''
  Check 'vidage' (Flushed) ok; Disk FAIM detach; Faults 0
  Check 'remonte' (Seen) True; Check 'fichiers faux apres demontage' ($s | % { $_.Check() } | measure -Sum).Sum 0
  Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *' }
Title 'monter sans memoire, 30 fois'
$n = 0; $files = @(Get-ChildItem V:\ -Recurse -File).Count; Disk FAIM detach
foreach ($i in 1..30) { Faults 2500; if (Seen) { $n++ }; Faults 0; Disk FAIM detach }
"  monte $n fois sur 30 ; $(Injected)"
Check 'remonte' (Seen) True; Check 'fichiers' @(Get-ChildItem V:\ -Recurse -File).Count $files; Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'
Disk FAIM detach; verifier /volatile /removedriver xfsfsd.sys | Out-Null
"echecs : $script:bad"; exit $script:bad
