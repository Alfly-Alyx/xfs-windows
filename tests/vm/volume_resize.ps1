# Study: what Windows accepts to resize with an XFS volume, without the driver, with it, and with
# a driver that says yes without doing anything. Only for a disposable machine in test mode.
#   volume_resize.ps1 -Files directory -Part sans|driver|chiffre
param($Files, $Part)
$source = Get-Content -Raw $PSScriptRoot\volume_tools.ps1
. ([scriptblock]::Create($source.Substring(0, $source.IndexOf('$p = Start-Process msiexec'))))
$ErrorActionPreference = 'Continue'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, System.Windows.Forms, System.Drawing
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Text; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Probe {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  static string Call(string name, uint access, uint code, byte[] i, byte[] o, out int n) {
    n = 0; using (var h = CreateFileW(name, access, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
      if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
      return DeviceIoControl(h, code, i, i == null ? 0 : i.Length, o, o == null ? 0 : o.Length, out n, IntPtr.Zero) ? "0" : "" + Marshal.GetLastWin32Error(); } }
  public static string Mode(int m) { int n; return Call(@"\\?\GLOBALROOT\Xfs", 0x80, 0x93DC4, BitConverter.GetBytes(m), null, out n); }
  public static string Log() { int n; var o = new byte[262144]; var r = Call(@"\\?\GLOBALROOT\Xfs", 0x80, 0x93DC0, null, o, out n); return r == "0" ? Encoding.ASCII.GetString(o, 0, n) : "journal : " + r; }
  // IOCTL_DISK_GROW_PARTITION, then the length that the volume gives
  public static string Grow(int disk, int part, long bytes) { int n; var i = new byte[16]; BitConverter.GetBytes(part).CopyTo(i, 0); BitConverter.GetBytes(bytes).CopyTo(i, 8);
    return Call(@"\\.\PhysicalDrive" + disk, 0xC0000000, 0x7C0D0, i, null, out n); }
  public static string Length(string volume) { int n; var o = new byte[8]; var r = Call(volume, 0x80000000, 0x7405C, null, o, out n); return r == "0" ? BitConverter.ToInt64(o, 0) / 1048576.0 + " Mio" : "erreur " + r; }
}
'@
function New-Copy($name) { Copy-Item $Files\RESIZE.vhdx "$Files\$name.vhdx"; Disk $name attach; Start-Sleep 2; $p = Get-Partition -DiskNumber (Number $name) | ? Size -gt 100MB
  if (!$p.DriveLetter) { Add-PartitionAccessPath -InputObject $p -AssignDriveLetter -EA 0; Start-Sleep 1; $p = Get-Partition -DiskNumber (Number $name) | ? Size -gt 100MB }; $p.DriveLetter }
function Drop($name) { Disk $name detach; Start-Sleep 1 }
function Size($name) { "$((Get-Partition -DiskNumber (Number $name) | ? Size -gt 100MB).Size / 1MB) Mio" }
function Fs($l) { "[$((Get-Volume -DriveLetter $l -EA 0).FileSystem)]" }
function Diskpart($l, $command) { "select volume $l", $command | Set-Content dp.txt; $o = diskpart /s dp.txt; "$LASTEXITCODE : $(@($o | select -Skip 5 | ? { "$_".Trim() }) -join ' | ')" }
function Files($l) { if (!(Test-Path "${l}:\sums.txt")) { return 'illisible' }; $good = $all = 0
  foreach ($k in Get-Content "${l}:\sums.txt") { $all++; $s, $f = $k -split '\s+'; if ((Get-FileHash "${l}:\$f" -EA 0).Hash -eq $s) { $good++ } }; "$good bons sur $all" }
function Trace($all) { $t = [Probe]::Log() -split "`n" | ? { $_ -and $_ -notmatch '^(powershell|pwsh)' -or $_ -match '900f0|901b0|90064' }
  $t | ? { $all -or $_ -match 'fsctl|ioctl 0007c|ioctl 0056' } | group | select -First 70 | % { "    $($_.Count) x $($_.Name)" } }
function Check-Volume($l) { Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" "${l}:" }

# the context menu of a volume in the Disk Management window itself
$ui = [Windows.Automation.AutomationElement]
function Menu($label) {
  $p = Start-Process diskmgmt.msc -PassThru; Start-Sleep 12
  $root = $ui::RootElement; $windows = $root.FindAll('Children', [Windows.Automation.Condition]::TrueCondition)
  $w = $windows | ? { $_.Current.Name -match 'Disk Management' } | select -First 1
  if (!$w) { "  menu : fenetre absente ; fenetres : $(($windows | % { $_.Current.Name }) -join ', ')"; Picture sansfenetre; return }
  $c = New-Object Windows.Automation.PropertyCondition $ui::NameProperty, $label
  $items = $w.FindAll('Descendants', [Windows.Automation.Condition]::TrueCondition)
  $item = $items | ? { $_.Current.Name -match [regex]::Escape($label) } | select -First 1
  if (!$item) { "  menu : volume $label absent ; $(($items | % { $_.Current.Name } | ? { $_ } | select -First 40) -join ', ')" }
  else {
    try { $item.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select() } catch { "  selection : $_" }
    try { $w.SetFocus(); $item.SetFocus() } catch {}; Start-Sleep 1; [Windows.Forms.SendKeys]::SendWait('+{F10}'); Start-Sleep 2
    $m = New-Object Windows.Automation.PropertyCondition $ui::ControlTypeProperty, ([Windows.Automation.ControlType]::MenuItem)
    $found = @($root.FindAll('Descendants', $m) | ? { $_.Current.Name -match 'Extend|Shrink|Format|Delete|Explore|Mirror' })
    "  menu de $label : $(($found | % { "$($_.Current.Name) = $(if ($_.Current.IsEnabled) { 'actif' } else { 'GRISE' })" }) -join ', ')"
    if (!$found) { Picture sansmenu }
    [Windows.Forms.SendKeys]::SendWait('{ESC}') }
  Get-Process mmc -EA 0 | Stop-Process -Force }
function Picture($name) { $s = [Windows.Forms.Screen]::PrimaryScreen.Bounds; $b = New-Object Drawing.Bitmap $s.Width, $s.Height; $g = [Drawing.Graphics]::FromImage($b)
  try { $g.CopyFromScreen(0, 0, 0, 0, $b.Size) } catch { "  image impossible : $_"; return }; $m = New-Object IO.MemoryStream; $b.Save($m, [Drawing.Imaging.ImageFormat]::Jpeg)
  $t = [Convert]::ToBase64String($m.ToArray()); for ($i = 0; $i -lt $t.Length; $i += 4000) { "IMAGE $name $($t.Substring($i, [Math]::Min(4000, $t.Length - $i)))" } }

$actions = [ordered]@{
  'diskpart shrink' = { param($l) Diskpart $l 'shrink desired=150' }
  'diskpart extend' = { param($l) Diskpart $l 'extend size=200' }
  'Resize-Partition 350 Mio' = { param($l) try { Resize-Partition -DriveLetter $l -Size 350MB -EA Stop; 'accepte' } catch { "refuse : $_" } }
  'Resize-Partition 700 Mio' = { param($l) try { Resize-Partition -DriveLetter $l -Size 700MB -EA Stop; 'accepte' } catch { "refuse : $_" } } }
function Ask($l) {
  "  diskpart filesystems : $(Diskpart $l 'filesystems')"
  "  diskpart shrink querymax : $(Diskpart $l 'shrink querymax')"
  "  Get-PartitionSupportedSize : $(try { $s = Get-PartitionSupportedSize -DriveLetter $l -EA Stop; "$($s.SizeMin / 1MB) a $($s.SizeMax / 1MB) Mio" } catch { "$_" })" }
function Install { Check 'XFS for Windows' (Start-Process $Files\XFS-for-Windows-setup.exe /S -Wait -PassThru).ExitCode 0; Check 'driver' (Get-Service xfsfsd).Status Running }

if ($Part -eq 'sans') {
  Title 'sans driver'
  $l = New-Copy MENU; "  lettre $l, $(Size MENU), systeme $(Fs $l)"; Ask $l; if ($l) { Menu "(${l}:)" }; Drop MENU
  $n = 0; foreach ($a in $actions.Keys) { $n++; $l = New-Copy "SANS$n"; "  $a : $(& $actions[$a] $l)"; "    partition $(Size "SANS$n")"; Drop "SANS$n" }
  Title 'les memes disques, driver installe ensuite'; Install
  foreach ($i in 1..4) { $k = "SANS$i"; Disk $k attach; Start-Sleep 3; $l = Letter $k; "  $(@($actions.Keys)[$i - 1]) : $(Size $k), $(Fs $l), $(Files $l), $(State $l)"; "    $(Check-Volume $l)"
    # does the content come back when the partition gets its size back?
    if ($i -in 1, 3) { "    rendu a la partition : $([Probe]::Grow((Number $k), (Get-Partition -DriveLetter $l).PartitionNumber, 500MB - (Get-Partition -DriveLetter $l).Size))"; Drop $k; Disk $k attach; Start-Sleep 3; $l = Letter $k; "    puis $(Size $k), $(Fs $l), $(Files $l), $(State $l)"; "    $(Check-Volume $l)" }
    Drop $k }
}
if ($Part -eq 'driver') {
  Install
  Title 'NTFS, pour comparer'
  "create vdisk file=$Files\NTFS.vhdx maximum=1000 type=expandable", 'attach vdisk', 'convert gpt', 'create partition primary size=500', 'format fs=ntfs quick label=TEMOIN', 'assign letter=N' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
  Ask N; Menu '(N:)'; "  extend : $(Diskpart N 'extend size=200')"; "  shrink : $(Diskpart N 'shrink desired=150')"; Drop NTFS
  foreach ($mode in 0, 1, 3, 7, 9) {
    Title "driver, mode $mode (1 : dit oui sans rien faire ; 2 : nom NTFS ; 4 : chiffres de NTFS ; 8 : nom ReFS)"
    "  mode : $([Probe]::Mode($mode))"; $l = New-Copy "M$mode"; "  $(Fs $l), $(Files $l)"; [Probe]::Log() | Out-Null
    Ask $l; '  demandes de diskpart et de PowerShell :'; Trace
    if ($mode -in 0, 1, 7) { Menu "(${l}:)"; '  demandes de la fenetre :'; Trace }
    Drop "M$mode"; $n = 0
    foreach ($a in $actions.Keys) { $n++; $k = "M$mode-$n"; $l = New-Copy $k; [Probe]::Log() | Out-Null; "  $a : $(& $actions[$a] $l)"; Start-Sleep 1; Trace
      "    partition $(Size $k), volume $([Probe]::Length("\\.\${l}:")), encore monte : $(Files $l)"
      Drop $k; Disk $k attach; Start-Sleep 3; $l = Letter $k; "    rebranche : $(Size $k), $(Fs $l), $(Files $l), $(State $l)"; Drop $k; Remove-Item "$Files\$k.vhdx" -EA 0 } }
  "  mode : $([Probe]::Mode(0))"
  Title 'agrandir la partition sans passer par l''outil de Windows, volume monte et fichier ouvert'
  $l = New-Copy DIRECT; $f = [IO.File]::Create("${l}:\ouvert"); $b = New-Object byte[] 1MB; $f.Write($b, 0, $b.Length); $f.Flush($true)
  "  avant : $(Size DIRECT), volume $([Probe]::Length("\\.\${l}:"))"
  "  IOCTL_DISK_GROW_PARTITION +200 Mio : $([Probe]::Grow((Number DIRECT), (Get-Partition -DriveLetter $l).PartitionNumber, 200MB))"
  Start-Sleep 1; $f.Write($b, 0, $b.Length); $f.Flush($true); $f.Close()
  "  apres : $(Size DIRECT), volume $([Probe]::Length("\\.\${l}:")), $(Files $l), fichier ouvert $((Get-Item "${l}:\ouvert").Length)"; Trace
  Drop DIRECT; Disk DIRECT attach; Start-Sleep 3; $l = Letter DIRECT; "  rebranche : $(Size DIRECT), $(Fs $l), $(Files $l), $(State $l)"; "  $(Check-Volume $l)"; Drop DIRECT
}
if ($Part -eq 'chiffre') {
  Install; Enable-Feature; $pass = 'essai-xfs-essai-xfs-essai'; $secret = ConvertTo-SecureString $pass -AsPlainText -Force
  foreach ($fs in 'NTFS', 'XFS') { foreach ($how in 'extend', 'direct', 'shrink') {
    Title "BitLocker, $fs, $how"; $k = "B$fs$how"; [Probe]::Mode($(if ($how -eq 'direct') { 0 } else { 1 })) | Out-Null
    "create vdisk file=$Files\$k.vhdx maximum=1000 type=expandable", 'attach vdisk', 'convert gpt', 'create partition primary size=500', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 1
    Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly -WarningAction SilentlyContinue | Out-Null
    foreach ($i in 1..100) { $s = "$((Get-BitLockerVolume V:).VolumeStatus)"; if ($s -like 'FullyEncrypted*') { break }; Start-Sleep 2 }; "  $s"
    if ($fs -eq 'XFS') { "  formatage : $(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' BIT 4096 1 2>&1)"; Start-Sleep 2 }
    $g = New-Object Random 3; $b = New-Object byte[] 2MB; $sums = foreach ($i in 0..99) { $g.NextBytes($b); [IO.File]::WriteAllBytes("V:\$i", $b); (Get-FileHash "V:\$i").Hash }
    $wrong = { $n = 0; foreach ($i in 0..99) { if ((Get-FileHash "V:\$i" -EA 0).Hash -ne $sums[$i]) { $n++ } }; $n }
    $disk = Number $k; $p = Get-Partition -DriveLetter V; "  avant : $($p.Size / 1MB) Mio, volume $([Probe]::Length('\\.\V:'))"; [Probe]::Log() | Out-Null
    switch ($how) { extend { Diskpart V 'extend size=200' } shrink { Diskpart V 'shrink desired=100' } direct { "  IOCTL_DISK_GROW_PARTITION : $([Probe]::Grow($disk, $p.PartitionNumber, 200MB))" } }
    Trace; "  apres : $((Get-Partition -DriveLetter V).Size / 1MB) Mio, volume $([Probe]::Length('\\.\V:')), $(Fs V), $(& $wrong) fichiers abimes"
    Lock-BitLocker V: -ForceDismount | Out-Null; $u = Unlock-BitLocker V: -Password $secret; Start-Sleep 2
    "  verrouille puis deverrouille : $($u.LockStatus), $($u.VolumeStatus), volume $([Probe]::Length('\\.\V:')), $(Fs V), $(& $wrong) fichiers abimes"; Drop $k; Remove-Item "$Files\$k.vhdx" -EA 0 } }
}
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"; exit 0
