# What still limits XFS on encrypted volumes, and what NTFS does in the same place: BitLocker
# turned on or off with XFS inside, XFS without the reserved parts, TRIM through VeraCrypt,
# encrypted disk unplugged during writes. Same conditions as volumes.ps1.
#   volume_limits.ps1 -Files directory -VeraCrypt VeraCrypt_Setup_x64.msi
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.IO; using System.Runtime.InteropServices; using System.Threading;
public static class Unplug {
  [StructLayout(LayoutKind.Sequential)] struct Kind { public uint Id; public Guid Vendor; }
  [DllImport("virtdisk.dll", CharSet = CharSet.Unicode)] static extern int OpenVirtualDisk(ref Kind k, string path, uint access, uint flags, IntPtr p, out IntPtr h);
  [DllImport("virtdisk.dll")] static extern int DetachVirtualDisk(IntPtr h, uint flags, uint p);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  static byte[] Data(int n) { var b = new byte[65536]; new Random(n).NextBytes(b); return b; }
  static string Name(string dir, int n) { return Path.Combine(dir, n.ToString("d6")); }
  // Writes files while the disk goes away. Result: written and announced good before, and after the
  // disk was gone; first error; and the numbers of the good files.
  public static int Before, After; public static string Error; public static List<int> Good;
  public static int Run(string dir, string vhdx, bool flush, int wait, int more) {
    var k = new Kind { Id = 3, Vendor = new Guid("EC984AEC-A0F9-47e9-901F-71415A66345B") }; IntPtr h;
    int r = OpenVirtualDisk(ref k, vhdx, 0x00040000, 0, IntPtr.Zero, out h); if (r != 0) return r;
    Before = After = 0; Error = ""; Good = new List<int>(); long gone = 0; bool stop = false; int failed = 0;
    var t = new Thread(() => { for (int n = 0; !Volatile.Read(ref stop) && failed < 20; n++) {
      long start = Stopwatch.GetTimestamp();
      try { using (var f = new FileStream(Name(dir, n), FileMode.Create, FileAccess.Write, FileShare.None, 4096)) { f.Write(Data(n), 0, 65536); f.Flush(flush); }
        long g = Interlocked.Read(ref gone);
        if (g != 0 && start > g) After++; else { Before++; Good.Add(n); } }
      catch (Exception e) { failed++; if (Error == "") Error = n + " : " + e.GetType().Name + " " + (e.HResult & 0xffff); } } });
    t.Start(); Thread.Sleep(wait); r = DetachVirtualDisk(h, 0, 0); CloseHandle(h);
    Interlocked.Exchange(ref gone, Stopwatch.GetTimestamp()); Thread.Sleep(more); Volatile.Write(ref stop, true); t.Join(60000); return r; }
  // files announced good, and not found with their content
  public static int Lost(string dir) {
    int lost = 0;
    foreach (int n in Good) { try { var b = File.ReadAllBytes(Name(dir, n)); var d = Data(n); bool same = b.Length == d.Length; for (int i = 0; same && i < d.Length; i++) same = b[i] == d[i]; if (!same) lost++; } catch { lost++; } }
    return lost; }
}
'@
Enable-Feature; $secret = ConvertTo-SecureString $pass -AsPlainText -Force
$uxfs = "$env:ProgramFiles\XFS for Windows\uxfs.dll"
function New-Disk($name, $size, $letter) {
  "create vdisk file=$Files\$name.vhdx maximum=$size type=expandable", 'attach vdisk', 'create partition primary offset=1024', 'format fs=ntfs quick', $(if ($letter) { "assign letter=$letter" }) | Set-Content dp.txt; $o = diskpart /s dp.txt
  if ($LASTEXITCODE) { "  diskpart : $o" }; Start-Sleep 1 }
function New-BitLocker([switch]$used) { Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly:$used -WarningAction SilentlyContinue | Out-Null }
function Wait-BitLocker($state) { foreach ($i in 1..100) { $s = "$((Get-BitLockerVolume V:).VolumeStatus)"; if ($s -like $state) { break }; Start-Sleep 2 }; $s }
function Format-Xfs { Check 'formatage en XFS' "$(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' LIMITES 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 2 }
function Fill { robocopy C:\Windows\System32\drivers V:\copie /E /R:0 /W:0 /NFL /NDL /NP /NJH /NJS | Out-Null; Check 'copie' $LASTEXITCODE '[0-7]' }
$list = @(Get-ChildItem C:\Windows\System32\drivers -Recurse -File -Force -EA 0 | % { $h = (Get-FileHash $_.FullName -EA 0).Hash; if ($h) { [pscustomobject]@{ Path = $_.FullName.Substring('C:\Windows\System32\drivers'.Length); Hash = $h } } })
function Different { @($list | ? { (Get-FileHash "V:\copie$($_.Path)" -EA 0).Hash -ne $_.Hash }).Count }
function Fs { "$((New-Object IO.DriveInfo 'V').DriveFormat)" }

Title 'BitLocker active sur un volume deja en XFS'
New-Disk DEJA 700 V; Format-Xfs; Fill
$e = $null; New-BitLocker -used -EA SilentlyContinue; $e = $Error[0]; Start-Sleep 3
"  reponse de Windows : $e ; etat : $((Get-BitLockerVolume V: -EA 0).VolumeStatus)"
Check 'toujours en XFS' (Fs) XFS; Check 'fichiers differents' (Different) 0; Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'
Disk DEJA detach

Title 'formatage pendant le chiffrement, puis BitLocker desactive'
New-Disk OFF 700 V; New-BitLocker; "  au formatage : $((Get-BitLockerVolume V:).VolumeStatus) $((Get-BitLockerVolume V:).EncryptionPercentage) %"
Format-Xfs; Fill; Check 'chiffre' (Wait-BitLocker 'FullyEncrypted') FullyEncrypted; Check 'fichiers differents' (Different) 0
$bitlocker = $true; Check 'verrouille' (Lock V) 0; Check 'deverrouille' (Unlock bitlocker V) 0; Check 'fichiers differents' (Different) 0; $bitlocker = $false
Disable-BitLocker V: | Out-Null; Check 'dechiffre' (Wait-BitLocker 'FullyDecrypted') FullyDecrypted
Check 'fichiers differents' (Different) 0; Disk OFF detach; Disk OFF attach; Start-Sleep 3
Check 'XFS en clair, rebranche' (Fs) XFS; Check 'fichiers differents' (Different) 0; Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *'
Disk OFF detach

Title 'XFS sans zones reservees dans BitLocker (copie d''une image de Linux)'
New-Disk SANS 700 V; New-BitLocker -used; "  $(Wait-BitLocker 'FullyEncrypted*')"
$e = ''; try { [Raw]::Copy("$Files\linux.img", 0, '\\.\V:', 0, (Get-Item $Files\linux.img).Length) } catch { $e = "$_" }; "  copie : $e"
$bitlocker = $true; $u = Lock V; $t = Get-Date; $u = Unlock bitlocker V; Start-Sleep 2; "  monte : $(Fs)"
foreach ($flush in $true, $false) {
  $h = [Security.Cryptography.SHA256]::Create(); $g = New-Object Random 9; $b = New-Object byte[] 1048576; $n = 0; $why = ''
  try { $f = [IO.File]::Create("V:\plein$flush"); try { while ($n -lt 250) { $g.NextBytes($b); $f.Write($b, 0, $b.Length); if ($flush) { $f.Flush($true) }; $h.TransformBlock($b, 0, $b.Length, $null, 0) | Out-Null; $n++ } } finally { $f.Close() } } catch { $why = "$($_.Exception.InnerException.Message)" }
  $h.TransformFinalBlock($b, 0, 0) | Out-Null; Start-Sleep 10
  "  ecriture, vidage a chaque Mio = $flush : $n Mio, erreur <$why>, etat $(State V)"
  $u = Lock V /force; $u = Unlock bitlocker V; Start-Sleep 2; $s = try { Sha "V:\plein$flush" } catch { 'illisible' }
  "  relu apres verrouillage : $(if ($s -eq [BitConverter]::ToString($h.Hash)) { 'intact' } else { "different, $((Get-Item "V:\plein$flush" -EA 0).Length) octets" })" }
Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $t } -EA 0 | ? { $_.ProviderName -match 'xfsfsd|ntfs|volmgr|disk|bitlocker' } | select -First 12 | % { "  $($_.ProviderName) $($_.Id) $("$($_.Message)" -replace '\s+', ' ')" }
$u = Lock V /force; $bitlocker = $false; Disk SANS detach

$p = Start-Process "$vc\VeraCrypt Format.exe" "/create $Files\petit.hc /size 300M /password $pass /encryption AES /hash sha512 /filesystem None /pim 1 /silent" -PassThru
if (!$p.WaitForExit(120000)) { $p.Kill(); 'sans fin' }; $size = (Get-Item $Files\petit.hc).Length
New-Disk PART 320; $disk = Number PART; $part = Get-Partition -DiskNumber $disk
if ($part.DriveLetter) { Remove-PartitionAccessPath -InputObject $part -AccessPath "$($part.DriveLetter):\" }
Set-Disk $disk -IsOffline $true; Set-Disk $disk -IsReadOnly $false; [Raw]::Copy("$Files\petit.hc", 0, "\\.\PhysicalDrive$disk", $part.Offset, $size); Set-Disk $disk -IsOffline $false; Start-Sleep 3
$device = { "\Device\Harddisk$(Number PART)\Partition$((Get-Partition -DiskNumber (Number PART) | select -First 1).PartitionNumber)" }

Title 'TRIM dans une partition VeraCrypt, option laissee desactivee'
$u = Unlock (& $device) V; Format-Xfs; Fill
$z = [Raw]::Look("\\.\PhysicalDrive$disk", $part.Offset, $size - $size % 65536)[1]; "  xfsdefrag /L : $(Defrag V: /L /V)"; "  fsutil : $(fsutil behavior query disabledeletenotify)"
"  morceaux de 64 Kio a zero sur le disque : $z avant, $([Raw]::Look("\\.\PhysicalDrive$disk", $part.Offset, $size - $size % 65536)[1]) apres"; $u = Lock V
function Ntfs { $o = cmd /c 'format V: /FS:NTFS /Q /Y /V:LIMITES 2>&1'; Start-Sleep 1; "  NTFS : $LASTEXITCODE $(Fs)" }

# the place is prepared once for each file system, then the disk is unplugged several times
function Unplugged($what, $vhdx, $open, $close) {
  foreach ($fs in 'XFS', 'NTFS') {
    Title "disque debranche pendant l'ecriture : $what, $fs"
    & $open; if ($fs -eq 'XFS') { Format-Xfs } else { Ntfs }
    foreach ($round in 1..4) {
      $flush = $round -ne 4; New-Item -ItemType Directory "V:\t$round" -EA 0 | Out-Null
      $r = [Unplug]::Run("V:\t$round", "$Files\$vhdx.vhdx", $flush, 900 + 370 * $round, 4000)
      $s = "  $(if ($flush) { 'vide' } else { 'non vide' }) : retrait $r ; $([Unplug]::Before) ecrits avant, $([Unplug]::After) annonces reussis disque absent ; premiere erreur $([Unplug]::Error)"
      & $close; Disk $vhdx attach; Start-Sleep 3; & $open
      $lost = [Unplug]::Lost("V:\t$round"); "$s ; perdus parmi ceux d'avant : $lost ; etat $(State V)"
      if ($fs -eq 'XFS' -and $flush) { Check 'aucun fichier vide sur le disque n''est perdu' $lost 0; Check 'aucun faux succes, disque absent' ([Unplug]::After) 0 } }
    if ($fs -eq 'XFS') { Check 'verification' (Uxfs $uxfs V:) '*ChkdskEx 1 etat 0 *' } } }
New-Disk CLAIR 320 V; Unplugged 'sans chiffrement' CLAIR { Start-Sleep 1 } { }; Disk CLAIR detach
Unplugged 'partition VeraCrypt' PART { $u = Unlock (& $device) V; if ("$u" -ne '0') { "  deverrouillage $u" }; Start-Sleep 1 } { $u = Lock V /force; "  demontage $u" }
$u = Lock V /force; Disk PART detach
New-Disk HOTE 500 H; Copy-Item $Files\petit.hc H:\petit.hc
Unplugged 'fichier VeraCrypt sur le disque debranche' HOTE { $u = Unlock H:\petit.hc V; if ("$u" -ne '0') { "  deverrouillage $u" }; Start-Sleep 1 } { $u = Lock V /force; "  demontage $u" }
$u = Lock V /force; Disk HOTE detach
New-Disk BITL 500 V; New-BitLocker -used; "  $(Wait-BitLocker 'FullyEncrypted*')"
$bitlocker = $true; Unplugged 'BitLocker' BITL { if ("$((Get-BitLockerVolume V:).LockStatus)" -eq 'Locked') { $u = Unlock bitlocker V; if ("$u" -ne '0') { "  deverrouillage $u" } }; Start-Sleep 1 } { }; $bitlocker = $false; Disk BITL detach
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
