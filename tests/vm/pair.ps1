# Two XFS volumes written at the same time, and one disk of the two is unplugged again and again: the
# other volume loses nothing, and Windows goes on. Driver Verifier puts the memory of the driver in its
# special pool: a use of memory already freed stops Windows at once (see tests/two_volumes.c).
param($Files, $VeraCrypt)
$o = verifier /volatile /flags 0x9 /adddriver xfsfsd.sys; $o | Out-Host
if ("$o" -match 'not supported') { verifier /dif 1 4 /now /driver xfsfsd.sys | Out-Host }	# Windows Server 2025
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.IO; using System.Threading;
public class Writer {
  public int Good, Errors; public string First = ""; readonly string root; readonly int seed; readonly bool stays; volatile bool stop; readonly Thread t;
  readonly Dictionary<string, int> kept = new Dictionary<string, int>();
  static byte[] Data(int n) { var r = new Random(n); var b = new byte[r.Next(r.Next(3) == 0 ? 300000 : 9000)]; r.NextBytes(b); return b; }
  public Writer(string root, int seed, bool stays) { this.root = root; this.seed = seed; this.stays = stays; t = new Thread(Run); t.Start(); }
  void Run() { var r = new Random(seed); var names = new List<string>();
    for (int n = 1; !stop; n++) { try {
      string d = root + (stays ? "garde" : "va") + n / 200 % 8; Directory.CreateDirectory(d);
      if (names.Count > 1500 || (names.Count > 20 && r.Next(4) == 0)) { int k = r.Next(names.Count); string old = names[k]; names.RemoveAt(k); kept.Remove(old); File.Delete(old); continue; }
      string p = d + "\\" + n; using (var f = new FileStream(p, FileMode.Create, FileAccess.Write, FileShare.None)) { var b = Data(seed + n); f.Write(b, 0, b.Length); if (r.Next(20) == 0) f.Flush(true); }
      names.Add(p); kept[p] = seed + n; Good++; }
      catch (Exception e) { Errors++; if (First == "") First = n + " : " + e.GetType().Name + " " + (e.HResult & 0xffff); if (!stays) { names.Clear(); kept.Clear(); Thread.Sleep(50); } } } }
  public bool Stop() { stop = true; return t.Join(60000); }
  public string Wrong() { int wrong = 0; foreach (var x in kept) { try { var a = File.ReadAllBytes(x.Key); var b = Data(x.Value); bool same = a.Length == b.Length; for (int i = 0; same && i < a.Length; i++) same = a[i] == b[i]; if (!same) wrong++; } catch { wrong++; } }
    return wrong + " faux sur " + kept.Count; } }
'@
function Make($name, $letter) {
  "create vdisk file=$Files\$name.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', "assign letter=$letter" | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
  Check "$name, formatage" "$(& $Files\volfmt_test.exe "$dir\xfsfmt.dll" "\??\${letter}:" $name 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 2 }
Make RESTE V; Make PART W
verifier /querysettings | Out-Host
Title 'deux volumes, un disque retire'
$stays = New-Object Writer 'V:\', 1000000, $true; $goes = New-Object Writer 'W:\', 5000000, $false; $chance = New-Object Random 7; $back = 0
foreach ($i in 1..40) {
  Start-Sleep -Milliseconds (300 + $chance.Next(2500)); Disk PART detach
  Start-Sleep -Milliseconds (200 + $chance.Next(1500)); Disk PART attach
  foreach ($k in 1..40) { if (Test-Path W:\) { $back++; break }; Start-Sleep -Milliseconds 250 }
  if ($i % 10 -eq 0) { "  retrait $i : $($stays.Good) fichiers ecrits sur le disque qui reste, $($goes.Good) sur l'autre" } }
Check 'ecritures terminees' "$($stays.Stop()) $($goes.Stop())" 'True True'
"  autre disque : $($goes.Errors) erreurs, la premiere $($goes.First)"
Check 'disque revenu' $back 40; Check 'erreurs sur le disque qui reste' "$($stays.Errors) $($stays.First)" '0 '
Check 'fichiers du disque qui reste' ($stays.Wrong()) '0 faux sur *'
Write-VolumeCache V; Disk RESTE detach; Start-Sleep 2; Disk RESTE attach; foreach ($k in 1..40) { if (Test-Path V:\) { break }; Start-Sleep -Milliseconds 250 }
Check 'fichiers, disque rebranche' ($stays.Wrong()) '0 faux sur *'
foreach ($l in 'V', 'W') { Check "${l}:, etat" (State $l) sain; Check "${l}:, verification" (Uxfs "$dir\uxfs.dll" "${l}:") '*ChkdskEx 1 etat 0 *' }
Disk RESTE detach; Disk PART detach
"echecs : $script:bad"; exit $script:bad
