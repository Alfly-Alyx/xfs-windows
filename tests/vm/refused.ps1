# The disk refuses some writes: is the program or the user told? The virtual disk grows in a volume
# that is full. NTFS is the reference. Nothing may be lost in silence.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"
function Diskpart { $args | Set-Content dp.txt; diskpart.exe /s dp.txt | Out-Null }
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Refused {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  public static string Quick(int number, bool hot) { int n; var b = new byte[8]; using (var d = CreateFileW(@"\\.\PhysicalDrive" + number, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
    if (!DeviceIoControl(d, 0x2D0C14, null, 0, b, 8, out n, IntPtr.Zero)) return "erreur " + Marshal.GetLastWin32Error(); b[0] = 8; b[6] = (byte)(hot ? 1 : 0); b[7] = 0; return DeviceIoControl(d, 0x2D0C18, b, 8, null, 0, out n, IntPtr.Zero) ? "ok" : "erreur " + Marshal.GetLastWin32Error(); } }
  public static byte[] Data(int i) { var b = new byte[8 << 20]; new Random(100 + i).NextBytes(b); return b; }
  // as an ordinary copy does: small writes, then the close
  public static string Copy(string path, int i, bool flush) { try { var b = Data(i); using (var f = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None, 1)) { for (int o = 0; o < b.Length; o += 65536 - 512) f.Write(b, o, Math.Min(65536 - 512, b.Length - o)); if (flush) f.Flush(true); } return "ok"; } catch (Exception e) { return "erreur " + (Marshal.GetHRForException(e) & 0xffff); } }
  public static bool Good(string path, int i) { try { var a = File.ReadAllBytes(path); var b = Data(i); if (a.Length != b.Length) return false; for (int k = 0; k < a.Length; k++) if (a[k] != b[k]) return false; return true; } catch { return false; } } }
'@
foreach ($hot in $true, $false) { foreach ($fs in 'NTFS', 'exFAT', 'XFS') { Title "$fs, $(if ($hot) { 'suppression rapide' } else { 'disque interne' })"
  Diskpart "create vdisk file=$Files\PLEIN.vhdx maximum=500 type=fixed" 'attach vdisk' 'create partition primary' 'format fs=ntfs quick' 'assign letter=W'
  Diskpart 'create vdisk file=W:\petit.vhdx maximum=2000 type=expandable' 'attach vdisk' 'create partition primary' 'format fs=ntfs quick' 'assign letter=V'; Start-Sleep 2
  "  disque : $([Refused]::Quick((Get-Partition -DriveLetter V).DiskNumber, $hot))"
  if ($fs -eq 'XFS') { $o = & $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' REFUS 4096 1 2>&1 } else { $o = cmd /c "format V: /FS:$fs /Q /Y /X /V:REFUS 2>&1" }; Start-Sleep 2
  if ((New-Object IO.DriveInfo V).DriveFormat -ne $fs) { Check 'formatage' "$o" $fs; continue }
  Write-VolumeCache V; $free = (Get-PSDrive W).Free - 70MB; fsutil file createnew W:\plein $free | Out-Null; "  reste $([int]((Get-PSDrive W).Free / 1MB)) Mio pour le disque virtuel"
  $begin2 = Get-Date; $said = foreach ($i in 1..13) { [Refused]::Copy("V:\f$i", $i, $false) }; $flush = [Refused]::Copy('V:\force', 14, $true); Start-Sleep 12
  $log = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $begin2.AddSeconds(-1) } -EA 0 | ? { $_.Id -in 26, 50, 55, 57, 98, 137, 140, 153 })
  "  copies : $($said -join ', ')"; "  copie avec FlushFileBuffers : $flush"
  $log | select -First 14 | % { "  evenement $($_.Id) $($_.ProviderName) : $((($_.Message -split "`n")[0..2] -join ' ').Trim())" }
  # room again, and what is really on the disk
  Remove-Item W:\plein; Diskpart 'select vdisk file=W:\petit.vhdx' 'detach vdisk'; Start-Sleep 2; Diskpart 'select vdisk file=W:\petit.vhdx' 'attach vdisk'; Start-Sleep 5
  $wrong = @(1..13 | ? { $said[$_ - 1] -eq 'ok' -and ![Refused]::Good("V:\f$_", $_) }); $told = @($log | ? Id -in 26, 50, 57, 140).Count
  $kept = $flush -ne 'ok' -or [Refused]::Good('V:\force', 14)      # an error, or the file is really there
  "REFUS $fs, $(if ($hot) { 'suppression rapide' } else { 'disque interne' }) : $($wrong.Count) fichiers abimes sans erreur a la copie ; $told messages ou evenements ; FlushFileBuffers $flush, dit vrai : $kept"
  if ($fs -eq 'XFS') { Check 'aucune perte silencieuse' (!$wrong.Count -or $told -gt 0) True; Check 'FlushFileBuffers dit vrai' $kept True }
  Diskpart 'select vdisk file=W:\petit.vhdx' 'detach vdisk'; Diskpart "select vdisk file=$Files\PLEIN.vhdx" 'detach vdisk'; Remove-Item $Files\PLEIN.vhdx } }
"echecs : $script:bad"; exit $script:bad
