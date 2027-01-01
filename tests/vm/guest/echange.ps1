# Another disk appears in the reader while three programs write. Called as go.ps1 by swap.sh, which checks the disks.
. C:\t\note.ps1
. C:\t\install.ps1; $xfs = 'C:\t\XFS for Windows'
trap { Note "ECHEC $_"; continue }
if (Test-Path C:\Windows\Minidump\*.dmp) { Note 'ECHEC ecran bleu'; Note 'FIN'; Stop-Computer -Force; exit }
Set-Content C:\t\dp.txt 'san policy=OnlineAll'; diskpart /s C:\t\dp.txt | Out-Null
$r = Steps $xfs 0; Note "installation : $r"
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Text; using System.Threading;
public class Load {
  public int Good, Errors; public string First = ""; volatile bool stop; readonly Thread[] all = new Thread[3];
  // the second disk does not have these directories: the programs can't write to it by themselves
  public Load(string root) { for (int i = 0; i < 3; i++) { int me = i; Directory.CreateDirectory(root + "p" + i); all[i] = new Thread(() => Run(root + "p" + me, me)); all[i].Start(); } }
  void Run(string dir, int me) { var r = new Random(me + 1); var mark = Encoding.ASCII.GetBytes("CHARGE-DU-PREMIER");
    for (int n = 0; !stop; n++) { try {
      var b = new byte[r.Next(200000)]; for (int i = 0; i + mark.Length < b.Length; i += 512) mark.CopyTo(b, i);
      string p = dir + "\\" + n % 300; using (var f = new FileStream(p, FileMode.Create)) { f.Write(b, 0, b.Length); if (n % 8 == 0) f.Flush(true); }
      File.Delete(p + "x"); File.Move(p, p + "x"); Interlocked.Increment(ref Good); }
      catch (Exception e) { Interlocked.Increment(ref Errors); if (First == "") First = e.GetType().Name + " " + (e.HResult & 0xffff); Thread.Sleep(2); } } }
  public void Stop() { stop = true; foreach (var t in all) t.Join(60000); } }
'@
function Lettre($nom) { foreach ($i in 1..60) { foreach ($d in [IO.DriveInfo]::GetDrives()) { try { if ($d.IsReady -and $d.VolumeLabel -eq $nom) { return $d.Name.Substring(0, 1) } } catch {} }; Start-Sleep 1 } }
$i = 0
foreach ($w in (Get-Content C:\t\tours.txt).ToCharArray()) { $i++
  Note "HOTE mettre $i"; $x = Lettre "A$i"; if (!$x) { Note "ECHEC tour $i : premier disque pas monte ; $((Get-Volume | % { "$($_.DriveLetter) $($_.FileSystemLabel) $($_.FileSystem)" }) -join ' ; ')"; continue }
  $fs = (New-Object IO.DriveInfo $x).DriveFormat; $l = New-Object Load "${x}:\"; Start-Sleep 5; $before = $l.Good
  # the programs stop soon after: what was waiting for the first disk is enough
  Note "HOTE changer $i"; $errors = $l.Errors; foreach ($k in 1..600) { if ($l.Errors -gt $errors) { break }; Start-Sleep -Milliseconds 10 }; $l.Stop()
  $y = Lettre "B$i"; Note "tour $i ($w, $fs) : $before fichiers ecrits avant, $($l.Errors) erreurs, la premiere $($l.First) ; second disque, lettre $y"
  if (!$y) { Note "ECHEC tour $i : second disque pas monte" }
  Start-Sleep 3; Note "HOTE retirer $i"; Start-Sleep 3 }
Note "fin des tours"; Note 'FIN'; Stop-Computer -Force
