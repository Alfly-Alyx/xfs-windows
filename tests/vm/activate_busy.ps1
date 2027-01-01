# BitLocker turned on again and again while a program writes and flushes without end: no activation may
# fail, and every file must be read again, at once and once the disk was connected again. The failures
# that sleep.sh saw under QEMU (3 of 33) never came here, with or without what holds the first sectors back.
#   -Rounds: how many
param($Files, $VeraCrypt, $Rounds = 20)
. $PSScriptRoot\volume_tools.ps1
Enable-Feature; $secret = ConvertTo-SecureString $pass -AsPlainText -Force; $bitlocker = $true
$dir = "$env:ProgramFiles\XFS for Windows"
@'
$s = ConvertTo-SecureString 'essai-xfs-essai-xfs-essai' -AsPlainText -Force
try { $r = Enable-BitLocker -MountPoint V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $s -UsedSpaceOnly -WarningAction SilentlyContinue -EA Stop; "accepte : $($r.VolumeStatus)" } catch { "refuse : $_" }
'@ | Set-Content activer.ps1
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.IO; using System.Threading;
public class Busy { public int Count; public string Error = ""; volatile bool stop; Thread t; string dir; int seed; Dictionary<string, int> kept = new Dictionary<string, int>();
  static byte[] Data(int n) { var r = new Random(n); var b = new byte[1 + r.Next(20000)]; r.NextBytes(b); return b; }
  public Busy(string d, int s) { dir = d; seed = s; Directory.CreateDirectory(d); t = new Thread(Run); t.Start(); }
  void Run() { for (int n = 1; !stop; n++) try { string p = dir + "\\" + n % 400; kept.Remove(p); var b = Data(seed * 100000 + n);
      using (var f = new FileStream(p, FileMode.Create, FileAccess.Write, FileShare.Read, 1)) { f.Write(b, 0, b.Length); f.Flush(true); } kept[p] = seed * 100000 + n; Count++; }
    catch (Exception e) { if (Error == "") Error = n + " : " + e.Message.Trim(); Thread.Sleep(20); } }
  public void Stop() { stop = true; t.Join(60000); }
  public string Wrong() { int w = 0; foreach (var x in kept) try { if (Convert.ToBase64String(File.ReadAllBytes(x.Key)) != Convert.ToBase64String(Data(x.Value))) w++; } catch (Exception) { w++; } return w + " faux sur " + kept.Count; } }
'@
$failed = 0; $wrong = 0; Title "$Rounds activations pendant des ecritures"
foreach ($i in 1..$Rounds) { $n = 'OCCUPE'; $since = Get-Date
  "create vdisk file=$Files\$n.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 1
  $f = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' OCCUPE 4096 1 2>&1; if ($LASTEXITCODE) { Check "tour $i, formatage" "$f" 0 }; Start-Sleep 1
  $w = New-Object Busy 'V:\travail', $i; Start-Sleep -Milliseconds (300 + 37 * $i)
  $p = Start-Process "$dir\xfsbitlocker.exe" "V: powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$pwd\activer.ps1`"" -RedirectStandardOutput sortie.txt -PassThru; $h = $p.Handle; $done = $p.WaitForExit(120000)
  Start-Sleep 2; $w.Stop(); $s = "$((Get-BitLockerVolume V: -EA 0).VolumeStatus)"; $now = $w.Wrong()
  Disk $n detach; Start-Sleep 1; Disk $n attach; foreach ($k in 1..20) { $v = Get-BitLockerVolume V: -EA 0; if ($v) { break }; Start-Sleep -Milliseconds 500 }; if ("$($v.LockStatus)" -eq 'Locked') { Unlock bitlocker V | Out-Null; Start-Sleep 1 }
  $after = $w.Wrong(); $e = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $since } -EA 0 | ? { $_.Id -in 24668, 50, 55 -or $_.ProviderName -eq 'disk' } | group { "$($_.ProviderName) $($_.Id)" } | % { "$($_.Name) x$($_.Count)" }) -join ', '
  $ko = !$done -or $p.ExitCode -or $s -notlike '*ncrypt*' -or $w.Error; if ($ko) { $failed++ }; if ($now -notlike '0 faux*' -or $after -notlike '0 faux*') { $wrong++ }
  "  tour $i : code $($p.ExitCode), $s, $($w.Count) fichiers, $now, rebranche $after ; $($w.Error) ; $e"
  Disk $n detach; Start-Sleep 1; Remove-Item $Files\$n.vhdx -Force }
Check 'activations echouees' $failed 0; Check 'tours avec un fichier faux' $wrong 0
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
