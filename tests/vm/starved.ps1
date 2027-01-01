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
  public int Refusals, Done; public List<string> Wrong = new List<string>(); string dir; Random r; Dictionary<string, string> log = new Dictionary<string, string>(); byte[] src = new byte[1 << 20];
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
  void Log(string n, string s) { string o; log.TryGetValue(n, out o); log[n] = o + s + " "; }
  string Any() { int k = r.Next(Want.Count); foreach (var n in Want.Keys) if (k-- == 0) return n; return null; }
  void Put(string n, FileMode mode, int at, int len) { FileStream f = null; string p = Path.Combine(dir, n); int from = r.Next(src.Length - len);
    if (!Try("ouvrir " + n, () => f = new FileStream(p, mode, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete, 1, r.Next(4) == 0 ? FileOptions.WriteThrough : 0), mode == FileMode.CreateNew ? () => !File.Exists(p) : (Func<bool>)null)) return;
    if (mode == FileMode.CreateNew) Want[n] = new byte[0];
    if (Try("ecrire " + n, () => { f.Position = at; f.Write(src, from, len); }, null)) { var b = Want[n]; if (at + len > b.Length) b = Cut(b, at + len); else b = (byte[])b.Clone(); Array.Copy(src, from, b, at, len); Want[n] = b; Log(n, (mode == FileMode.CreateNew ? "cree" : "") + "@" + at + "+" + len + "r" + Refusals); }
    if (r.Next(5) == 0) { Try("vider " + n, () => f.Flush(true), null); Log(n, "vide"); }
    try { f.Dispose(); } catch (Exception e) { Bad("fermer " + n + " : " + e.Message); } }
  void Work(int count) { int next = 0; Try("dossier", () => Directory.CreateDirectory(dir), null);
    for (int i = 0; i < count && Wrong.Count < 8; i++, Done++) { int what = Want.Count < 20 ? 0 : r.Next(12); string n = what == 0 ? null : Any(), p = n == null ? null : Path.Combine(dir, n);
      if (what <= 2) { n = "f" + next++; Put(n, FileMode.CreateNew, 0, 1 + r.Next(r.Next(3) == 0 ? 300000 : 9000)); }
      else if (what <= 5) Put(n, FileMode.Open, r.Next(Want[n].Length + 1), 1 + r.Next(60000));
      else if (what == 6) { int len = r.Next(200000); if (Try("longueur " + n, () => { using (var f = new FileStream(p, FileMode.Open, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete, 1)) f.SetLength(len); }, null)) { Want[n] = Cut(Want[n], len); Log(n, "=" + len); } }
      else if (what == 7) { string m = "r" + next++, q = Path.Combine(dir, m); if (Try("renommer " + n, () => File.Move(p, q), () => !File.Exists(q))) { Want[m] = Want[n]; Want.Remove(n); Log(m, log.ContainsKey(n) ? log[n] + "renomme" : ""); } }
      else if (what == 8) { if (Try("supprimer " + n, () => File.Delete(p), null)) Want.Remove(n); }
      else if (what == 9) { var a = r.Next(2) == 0 ? FileAttributes.Hidden : FileAttributes.Normal; if (Try("attributs " + n, () => File.SetAttributes(p, a), null)) Try("lire attributs " + n, () => { if (((File.GetAttributes(p) ^ a) & FileAttributes.Hidden) != 0) Bad("attributs de " + n); }, null); }
      else if (what == 10) { byte[] b = null; if (Try("lire " + n, () => b = File.ReadAllBytes(p), null) && !Same(b, Want[n])) Bad("contenu de " + n); }
      else { string[] all = null; if (Try("lister", () => all = Directory.GetFiles(dir), null) && all.Length != Want.Count) Bad("liste : " + all.Length + " noms au lieu de " + Want.Count); } } }
  static bool Same(byte[] a, byte[] b) { if (a.Length != b.Length) return false; for (int i = 0; i < a.Length; i++) if (a[i] != b[i]) return false; return true; }
  static string Differs(byte[] a, byte[] b) { int at = 0, n = Math.Min(a.Length, b.Length), last; while (at < n && a[at] == b[at]) at++; if (at == n) return "longueur " + a.Length + " au lieu de " + b.Length;
    last = n; while (a[last - 1] == b[last - 1]) last--; bool zero = true; for (int i = at; i < last; i++) if (a[i] != 0) zero = false; return "de " + at + " a " + last + (zero ? " zeros" : "") + ", longueur " + a.Length + " au lieu de " + b.Length; }
  public List<string> Check() { var bad = new List<string>(); int n = Directory.GetFiles(dir).Length; if (n != Want.Count) bad.Add(n + " noms au lieu de " + Want.Count);
    foreach (var w in Want) try { byte[] b = File.ReadAllBytes(Path.Combine(dir, w.Key)); if (!Same(b, w.Value)) bad.Add(w.Key + " " + Differs(b, w.Value) + " [" + log[w.Key] + "]"); } catch (Exception e) { bad.Add(w.Key + " " + e.Message); } return bad; }
  public static Starved[] Run(string root, int seed, int threads, int count) { var s = new Starved[threads]; var t = new Thread[threads];
    for (int i = 0; i < threads; i++) { var one = s[i] = new Starved(root + @"\s" + seed + "-" + i, seed * 10 + i); t[i] = new Thread(() => { try { one.Work(count); } catch (Exception e) { one.Bad("arret : " + e.Message); } }); t[i].Start(); }
    foreach (var x in t) x.Join(); return s; }
}
'@
Add-Type -TypeDefinition @'
using System; using System.IO; using System.IO.MemoryMappedFiles; using System.Threading;
public class Tail {
  // files made shorter, then longer in three ways: 0 SetEndOfFile, 1 a write beyond the end, 2 CreateFileMapping
  public static string Run(string dir, int how, int count) { string result = "sans fin"; int done = 0, bad = 0; string first = "";
    var t = new Thread(() => { try { Directory.CreateDirectory(dir); var r = new Random(how); var src = new byte[200000];
      for (int i = 0; i < count; i++, done++) { r.NextBytes(src); string p = Path.Combine(dir, how + "-" + (i % 50)); int len = 5000 + r.Next(190000), cut = 1 + r.Next(len - 1), more = cut + 1 + r.Next(100000);
        using (var f = new FileStream(p, FileMode.Create, FileAccess.Write, FileShare.None, 1)) { f.Write(src, 0, len); if (r.Next(3) == 0) f.Flush(true); }
        if (r.Next(4) == 0) Thread.Sleep(r.Next(30)); if (r.Next(3) == 0) File.ReadAllBytes(p);
        using (var f = new FileStream(p, FileMode.Open, FileAccess.Write, FileShare.ReadWrite, 1)) f.SetLength(cut);
        if (r.Next(4) == 0) Thread.Sleep(r.Next(30));
        if (how == 0) using (var f = new FileStream(p, FileMode.Open, FileAccess.Write, FileShare.ReadWrite, 1)) f.SetLength(more);
        else if (how == 1) using (var f = new FileStream(p, FileMode.Open, FileAccess.Write, FileShare.ReadWrite, 1)) { f.Position = more - 1; f.WriteByte(0); }
        else using (var m = MemoryMappedFile.CreateFromFile(p, FileMode.Open, null, more)) using (var v = m.CreateViewAccessor()) if (v.ReadByte(0) != src[0]) { bad++; first += " debut"; }
        byte[] b = File.ReadAllBytes(p); int at = 0; while (at < b.Length && b[at] == (at < cut ? src[at] : 0)) at++;
        if (b.Length != more || at < b.Length) { bad++; if (first.Length < 300) first += " [" + len + " " + cut + " " + more + " : " + b.Length + " faux a " + at + "]"; } }
      result = bad + " faux sur " + count + first; } catch (Exception e) { result = "arret apres " + done + " : " + e.Message; } });
    t.IsBackground = true; t.Start(); t.Join(300000); return result == "sans fin" ? "fige apres " + done : result; }
}
'@
function Faults($chance) { if (!$script:can) { return }; if ($chance) { $o = verifier /volatile /faults $chance; if (!$script:told) { $script:told = $true; $o | ? { $_ -match '\S' } | Out-Host } } else { verifier /volatile /flags 0x0 | Out-Null }; Start-Sleep 1 }
# an error of the flush means that something is still not on the disk; "ok" means that nothing is left
function Flushed($l = 'V') { foreach ($i in 1..200) { try { Write-VolumeCache $l -EA Stop; return "ok" } catch { $e = "$_"; Start-Sleep -Milliseconds 20 } }; $e }
function Injected { "$((verifier /query | ? { $_ -match 'MODULE|ail|njected|ttempt' -and $_ -notmatch '\[' }) -replace '\s+', ' ' -join ' ; ')" }
function Seen($name = 'FAIM', $l = 'V') { Disk $name attach; foreach ($i in 1..25) { if (Test-Path "${l}:\garde") { return $true }; Start-Sleep -Milliseconds 300 }; $false }

Title 'preparation'
"create vdisk file=$Files\FAIM.vhdx maximum=3000 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
Check 'formatage' "$(& $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' FAIM 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 2
[IO.File]::WriteAllText('V:\garde', 'garde'); Check 'vidage' (Flushed) ok
# Verifier refuses nothing in the first 8 minutes of Windows
$up = ((Get-Date) - (Get-CimInstance Win32_OperatingSystem).LastBootUpTime).TotalSeconds; "  Windows demarre depuis $([int]$up) s"; if ($up -lt 510) { Start-Sleep (510 - $up) }
verifier /querysettings | Out-Host; Injected
Title 'raccourcir puis rallonger'
foreach ($how in 0, 1, 2) { Check "$('longueur', 'ecriture apres la fin', 'fichier projete')[$how]" ([Tail]::Run('V:\fins', $how, 1500)) '0 faux sur 1500' }
# without any refusal: what goes wrong here has another cause. Then NTFS, which judges the test itself.
foreach ($seed in 1..4) { Title "sans refus, $(if ($seed -eq 4) { 'NTFS' } else { "essai $seed" })"
  $disk, $l = if ($seed -eq 4) { 'NTFS', 'N' } else { 'FAIM', 'V' }
  if ($seed -eq 4) { "create vdisk file=$Files\NTFS.vhdx maximum=3000 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=N' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2; [IO.File]::WriteAllText('N:\garde', 'garde') }
  if ($seed -eq 4) { foreach ($how in 0, 1, 2) { "  NTFS, rallonger $how : $([Tail]::Run('N:\fins', $how, 1500))" } }
  $s = [Starved]::Run("${l}:", $seed, 4, 1500); "  $(($s | measure Done -Sum).Sum) operations"
  Check 'operations' "$(@($s | % { $_.Wrong }) -join ' ; ')" ''; Check 'vidage' (Flushed $l) ok
  Check 'fichiers faux avant demontage' "$(@($s | % { $_.Check() }) -join ' ; ')" ''; Disk $disk detach
  Check 'remonte' (Seen $disk $l) True; Check 'fichiers faux apres demontage' "$(@($s | % { $_.Check() }) -join ' ; ')" '' }
Disk NTFS detach
# Windows Server 2025: "not supported in volatile mode", and the new way (/dif 3 /now) needs a restart for this one
$can = "$(verifier /volatile /faults 100)" -notmatch 'not supported'; verifier /volatile /flags 0x0 | Out-Null
if (!$can) { '  ce Windows ne sait refuser la memoire qu''apres un redemarrage : la suite se fait sans refus' }
foreach ($chance in 100, 600, 2500) { Title "refus : $chance sur 10000"
  Faults $chance; $s = [Starved]::Run('V:', $chance, 4, 1500)
  "  $(($s | measure Done -Sum).Sum) operations, $(($s | measure Refusals -Sum).Sum) refus vus par les programmes ; $(Injected)"
  Check 'un refus ne fait rien, tout le reste reussit' "$(@($s | % { $_.Wrong }) -join ' ; ')" ''
  Check 'vidage' (Flushed) ok; Faults 0; Check 'fichiers faux avant demontage' "$(@($s | % { $_.Check() }) -join ' ; ')" ''; Faults $chance; Disk FAIM detach; Faults 0
  Check 'remonte' (Seen) True; Check 'fichiers faux apres demontage' "$(@($s | % { $_.Check() }) -join ' ; ')" ''
  Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *' }
Title 'monter sans memoire, 30 fois'
$n = 0; $count = @(Get-ChildItem V:\ -Recurse -File).Count; Disk FAIM detach
foreach ($i in 1..30) { Faults 2500; if (Seen) { $n++ }; Faults 0; Disk FAIM detach }
"  monte $n fois sur 30 ; $(Injected)"
Check 'remonte' (Seen) True; Check 'fichiers' @(Get-ChildItem V:\ -Recurse -File).Count $count; Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'
Disk FAIM detach; verifier /volatile /removedriver xfsfsd.sys | Out-Null
"echecs : $script:bad"; exit $script:bad
