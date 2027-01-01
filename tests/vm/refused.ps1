# The disk refuses some writes: is the program or the user told? The virtual disk grows in a volume
# that is full. NTFS is the reference. Nothing may be lost in silence, also after an ordinary copy: told
# at the latest when the volume is flushed, locked or dismounted. Windows can tell it too, as for NTFS.
# 'attente': Windows tries, is refused and forgets long before the program asks for its file to be written.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"
function Diskpart { $args | Set-Content dp.txt; diskpart.exe /s dp.txt | Out-Null }
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Refused {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool FlushFileBuffers(SafeFileHandle h);
  public static string Moment(string what) { int n; using (var v = CreateFileW(@"\\.\V:", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (v.IsInvalid) return "erreur " + Marshal.GetLastWin32Error();
    return (what == "vidage" ? FlushFileBuffers(v) : DeviceIoControl(v, what == "verrouillage" ? 0x90018u : 0x90020u, null, 0, null, 0, out n, IntPtr.Zero)) ? "ok" : "erreur " + Marshal.GetLastWin32Error(); } }
  public static byte[] Data(int i) { var b = new byte[8 << 20]; new Random(100 + i).NextBytes(b); return b; }
  // as an ordinary copy does: small writes, then the close
  public static string Copy(string path, int i, bool flush, int wait) { try { var b = Data(i); using (var f = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None, 1)) { for (int o = 0; o < b.Length; o += 65536 - 512) f.Write(b, o, Math.Min(65536 - 512, b.Length - o)); if (wait > 0) { f.Flush(); System.Threading.Thread.Sleep(wait); } if (flush) f.Flush(true); } return "ok"; } catch (Exception e) { return "erreur " + (Marshal.GetHRForException(e) & 0xffff); } }
  public static bool Good(string path, int i) { try { var a = File.ReadAllBytes(path); var b = Data(i); if (a.Length != b.Length) return false; for (int k = 0; k < a.Length; k++) if (a[k] != b[k]) return false; return true; } catch { return false; } } }
'@
foreach ($what in 'fichier', 'attente', 'vidage', 'verrouillage', 'demontage') { foreach ($fs in 'NTFS', 'XFS') { Title "$fs, $what"
  Diskpart "create vdisk file=$Files\PLEIN.vhdx maximum=500 type=fixed" 'attach vdisk' 'create partition primary' 'format fs=ntfs quick' 'assign letter=W'
  Diskpart 'create vdisk file=W:\petit.vhdx maximum=2000 type=expandable' 'attach vdisk' 'create partition primary' 'format fs=ntfs quick' 'assign letter=V'; Start-Sleep 2
  if ($fs -eq 'XFS') { $o = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' REFUS 4096 1 2>&1 } else { $o = cmd /c "format V: /FS:$fs /Q /Y /X /V:REFUS 2>&1" }; Start-Sleep 2
  if ((New-Object IO.DriveInfo V).DriveFormat -ne $fs) { Check 'formatage' "$o" $fs; continue }
  Write-VolumeCache V; $free = (Get-PSDrive W).Free - 70MB; fsutil file createnew W:\plein $free | Out-Null; "  reste $([int]((Get-PSDrive W).Free / 1MB)) Mio pour le disque virtuel"
  $begin2 = Get-Date; $said = foreach ($i in 1..13) { [Refused]::Copy("V:\f$i", $i, $false, 0) }; $t = Get-Date; Start-Sleep -Milliseconds 100
  $flush = $(if ($what -in 'fichier', 'attente') { [Refused]::Copy('V:\force', 14, $true, $(if ($what -eq 'attente') { 15000 } else { 0 })) } else { [Refused]::Moment($what) }); Start-Sleep 12
  $log = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $begin2.AddSeconds(-1) } -EA 0 | ? { $_.Id -in 26, 50, 55, 57, 98, 137, 140, 141, 153 })
  $named = @($log | ? { $_.Id -in 50, 141 -and $_.Message -match '\\(f\d+|force)\b' } | % { $Matches[1] } | group | % { "$($_.Name) x$($_.Count)" })
  "  copies : $($said -join ', ')"; "  $what : $flush ; messages avant $(@($log | ? TimeCreated -lt $t).Count), apres $(@($log | ? TimeCreated -ge $t).Count) ; fichiers nommes : $($named -join ' ')"
  $log | select -First 14 | % { "  evenement $($_.Id) $($_.ProviderName) : $((($_.Message -split "`n")[0..2] -join ' ').Trim())" }
  # room again, and what is really on the disk
  Remove-Item W:\plein; Diskpart 'select vdisk file=W:\petit.vhdx' 'detach vdisk'; Start-Sleep 2; Diskpart 'select vdisk file=W:\petit.vhdx' 'attach vdisk'; Start-Sleep 5
  $wrong = @(1..13 | ? { $said[$_ - 1] -eq 'ok' -and ![Refused]::Good("V:\f$_", $_) }); $told = @($log | ? Id -in 26, 50, 57, 140, 141).Count
  $kept = $what -notin 'fichier', 'attente' -or $flush -ne 'ok' -or [Refused]::Good('V:\force', 14)      # an error, or the file is really there
  "REFUS $fs, $what : $($wrong.Count) fichiers abimes sans erreur a la copie ; $told messages ou evenements ; $what $flush"
  if ($fs -eq 'XFS') { Check 'aucune perte silencieuse' (!$wrong.Count -or $told -gt 0) True; Check 'FlushFileBuffers dit vrai' $kept True; Check 'au plus deux fois par fichier, comme NTFS' @($named | ? { $_ -notmatch ' x[12]$' }).Count 0 }
  Diskpart 'select vdisk file=W:\petit.vhdx' 'detach vdisk'; Diskpart "select vdisk file=$Files\PLEIN.vhdx" 'detach vdisk'; Remove-Item $Files\PLEIN.vhdx } }
"echecs : $script:bad"; exit $script:bad
