# Drive letters of XFS partitions of a Linux type, with NTFS beside it: whatever Windows does for NTFS is expected.
# Part court, with the driver of tests/vm/probe.patch: only the letter given again by hand, and what the driver did.
param($Files, $Part, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$linux = @{ MBR = '83'; GPT = '0FC63DAF-8483-4772-8E79-3D69D8477DE4' }
function Parts { $args | Set-Content dp.txt; $o = diskpart.exe /s dp.txt; if ($LASTEXITCODE) { Write-Host "  diskpart : $o" } }
function Attach($name) { Disk $name attach | Out-Host; Start-Sleep 5; Now $name }
function Detach($name) { Disk $name detach | Out-Host; Start-Sleep 3 }
function Now($name) { "$((Get-Partition -DiskNumber (Number $name) -EA 0 | ? DriveLetter | select -First 1).DriveLetter)" }
function Seen($l) { [bool]("$l" -and ((mountvol) -match "^\s+${l}:")) }
# the values of the mount manager: letters, and "#", which means no letter
function Kept { $k = Get-Item HKLM:\SYSTEM\MountedDevices; "$(@($k.Property | ? { $_ -notlike '\??\*' } | % { $_ -replace '\\DosDevices\\' -replace '^(#.{9}).*', '$1' } | sort) -join ' ')" }
# "mountvol /R", then by hand what it keeps for a Linux type: see the limits in README.md
function Forget { mountvol /R; $was = Kept; $k = Get-Item HKLM:\SYSTEM\MountedDevices; $here = @(Get-Volume | ? DriveLetter | % { "\DosDevices\$($_.DriveLetter):" })
  $k.Property | ? { $_ -like '#*' -or ($_ -like '\DosDevices\?:' -and $_ -notin $here) } | % { Remove-ItemProperty -LiteralPath $k.PSPath -Name $_ }; Write-Host "  oubliee : $was ; $(Kept)" }
function Relation($l, $was) { if (!$l) { 'aucune' } elseif ($l -eq $was) { 'la meme' } else { 'une autre' } }

function Make($name, $style, $fs, $type) {
  Parts "create vdisk file=$Files\$name.vhdx maximum=400 type=expandable" 'attach vdisk' "convert $style" 'create partition primary' 'format fs=ntfs quick' 'assign letter=V'; Start-Sleep 2
  if ($fs -eq 'XFS') { Check "$name, formatage" "$(& $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' $name 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 2 }
  [IO.File]::WriteAllText('V:\garde', $name); $p = Get-Partition -DriveLetter V
  if ($type) { Parts "select vdisk file=$Files\$name.vhdx" "select partition $($p.PartitionNumber)" "set id=$type override"; Start-Sleep 2 }
  $q = Get-Partition -DiskNumber (Number $name) | ? PartitionNumber -eq $p.PartitionNumber; "  $name : type $($q.MbrType)$($q.GptType) ; V: $(Seen V), $(Kept)"
  Detach $name; "  retire : V: $(Seen V) $(Test-Path V:\), $(Kept)"; mountvol /R }

# each line: what was done = what became of the letter
function Follow($name) {
  $l = Attach $name; "nouveau disque = $(if ($l) { 'une lettre' } else { 'aucune' }), $(if ($l) { (New-Object IO.DriveInfo $l).DriveFormat -replace 'NTFS|XFS', 'monte' })"
  if (!$l) { return }
  Write-Host "  $name : lettre $l ; $(Kept)"
  Detach $name; "retire = $(if (Seen $l) { 'lettre encore la' } else { 'lettre liberee' })"; Write-Host "  retire : $(Kept)"
  "rebranche = $(Relation (Attach $name) $l)"; "fichier = $(Test-Path "${l}:\garde")"
  Detach $name; $t = Attach PRIS; Parts "select volume $t" "assign letter=$l"; Start-Sleep 2; Write-Host "  $l prise par un autre : $(Now PRIS) ; $(Kept)"
  $n = Attach $name; "sa lettre est prise = $(Relation $n $l)"; Detach $name; Detach PRIS; Write-Host "  apres : $n ; $(Kept)"
  $m = Attach $name; "revenu, l'autre parti = $(if ($m) { 'une lettre' } else { 'aucune' })"; if (!$m) { return }
  mountvol "${m}:" /D; Start-Sleep 1; Update-HostStorageCache; Start-Sleep 4; "lettre retiree = $(Relation (Now $name) $m)"; Write-Host "  sans lettre : $(Kept)"
  Detach $name; "rebranche ensuite = $(Relation (Attach $name) $m)"; Detach $name; "encore = $(Relation (Attach $name) $m)"
  $p = Get-Partition -DiskNumber (Number $name) | ? { $_.Size -gt 100MB } | select -First 1; Add-PartitionAccessPath -InputObject $p -AccessPath "${m}:\" -EA 0 -EV wrong; $k = Kept; Start-Sleep 2; "remise = $(Relation (Now $name) $m)"; Write-Host "  remise : $m, d'apres Windows $(Seen $m) $(Test-Path "${m}:\garde") ; $k ; $(Kept) ; $wrong"
  "retenue = $((Kept) -match "${m}:")"
  if ((Kept) -notmatch "${m}:") { Update-HostStorageCache; Start-Sleep 2; Write-Host "  pas retenue : $(Now $name), $(Seen $m), acces $((Get-Partition -DiskNumber (Number $name) -EA 0).AccessPaths) ; $((mountvol) -match '^ +(\\\\|[A-Z]:|\*)' -replace '\s+', ' ')"
    $v = (Get-Partition -DiskNumber (Number $name) -EA 0).AccessPaths | ? { $_ -like '\\?\*' } | select -First 1; Write-Host "  par mountvol $v : $(mountvol "${m}:" /D) $(mountvol "${m}:" $v) $(Seen $m) ; $(Kept)" }
  Detach $name; "rebranche ensuite = $(Relation (Attach $name) $m)"
  Detach $name; mountvol /N; "mountvol /N, disque connu = $(Relation (Attach $name) $m)"; Detach $name
  Forget; "mountvol /N, disque inconnu = $(Relation (Attach $name) $m)"; Detach $name; mountvol /E
  Forget; $l = Attach $name; "mountvol /E, disque inconnu = $(if ($l) { 'une lettre' } else { 'aucune' })"; Detach $name; mountvol /R }

# Windows Server 2025 does not always keep the letter given again by hand to such a partition.
# What the mount manager itself knows of the volume, and what it answers when it is told again about it.
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text; using Microsoft.Win32.SafeHandles;
public static class Manager {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr x, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int r, IntPtr v);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern uint QueryDosDeviceW(string n, StringBuilder b, uint l);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool DefineDosDeviceW(uint f, string n, string t);
  public static string Target(string n) { var b = new StringBuilder(500); return QueryDosDeviceW(n, b, 500) == 0 ? "rien" : b.ToString(); }
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, EntryPoint = "QueryDosDeviceW")] static extern uint Names(IntPtr n, char[] b, uint l);
  public static string All() { var b = new char[1 << 20]; uint n = Names(IntPtr.Zero, b, (uint)b.Length); var s = new StringBuilder(); foreach (var x in new string(b, 0, (int)n).Split('\0')) if (x.StartsWith("Volume{") || (x.Length == 2 && x[1] == ':')) s.Append(x + "=" + Target(x) + " "); return s.ToString(); }
  public static bool Remove(string n) { return DefineDosDeviceW(2, n, null); }
  static int Ask(string path, uint access, uint code, byte[] i, byte[] o) { int r;
    using (var h = CreateFileW(path, access, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
      if (h.IsInvalid || !DeviceIoControl(h, code, i, i == null ? 0 : i.Length, o, o == null ? 0 : o.Length, out r, IntPtr.Zero)) return -Marshal.GetLastWin32Error(); }
    return r; }
  public static string Device(int disk, int part) { var o = new byte[1000]; int r = Ask(@"\\.\GLOBALROOT\Device\Harddisk" + disk + @"\Partition" + part, 0, 0x4D0008, null, o);
    return r < 0 ? "erreur " + -r : Encoding.Unicode.GetString(o, 2, BitConverter.ToUInt16(o, 0)); }
  public static string Points(string device) { var n = Encoding.Unicode.GetBytes(device); var i = new byte[24 + n.Length]; var o = new byte[65536];
    BitConverter.GetBytes(24).CopyTo(i, 16); BitConverter.GetBytes((ushort)n.Length).CopyTo(i, 20); n.CopyTo(i, 24);
    int r = Ask(@"\\.\MountPointManager", 0, 0x6D0008, i, o); if (r < 0) return "inconnu, erreur " + -r;
    var s = new StringBuilder(); for (int k = 0; k < BitConverter.ToInt32(o, 4); k++) s.Append(Encoding.Unicode.GetString(o, BitConverter.ToInt32(o, 8 + 24 * k), BitConverter.ToUInt16(o, 12 + 24 * k)) + " "); return s.ToString().Trim(); }
  public static int Arrived(string device) { var n = Encoding.Unicode.GetBytes(device); var i = new byte[2 + n.Length]; BitConverter.GetBytes((ushort)n.Length).CopyTo(i, 0); n.CopyTo(i, 2);
    return Ask(@"\\.\MountPointManager", 0x80000000, 0x6D402C, i, null); } }
'@
# what the registry keeps for this volume, where its links lead, and the notes of the test driver
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text; using Microsoft.Win32.SafeHandles;
public static class Notes { [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  public static string Get() { int n; var o = new byte[262144]; using (var h = CreateFileW(@"\\?\GLOBALROOT\Xfs", 0x80, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) return !h.IsInvalid && DeviceIoControl(h, 0x93DC0, null, 0, o, o.Length, out n, IntPtr.Zero) ? Encoding.ASCII.GetString(o, 0, n) : ""; } }
'@
function Links { $k = Get-Item HKLM:\SYSTEM\MountedDevices; $guid = @((Part).AccessPaths | ? { $_ -like '\\?\*' } | % { $_.Trim('\') -replace '^\?\\' })[0]
  "registre : $(@($k.Property | ? { $_ -notmatch 'DosDevices.[CDV]:' } | % { "$($_ -replace '^(.{24}).*', '$1')=$(($k.GetValue($(if ($_ -eq '(default)') { '' } else { $_ }))[0..3] | % { $_.ToString('x2') }) -join '')" }) -join ' ') ; $guid = $([Manager]::Target($guid)) ; driver : $(([Notes]::Get() -split "`n" | ? { $_ -match 'driver' } | % { $_ -replace 'fsctl driver ' -replace ' 0{12}' }) -join ', ')" }
function Part { Get-Partition -DiskNumber (Number $name) | ? { $_.Size -gt 100MB } | select -First 1 }
function Points { $p = Part; $d = [Manager]::Device((Number $name), $p.PartitionNumber); "$d : $([Manager]::Points($d))" }
# every other round waits before the disk is removed
function Given($name, $rounds) { Title "$name : lettre retiree, puis remise a la main"; $lost = 0
  $l = Attach $name; "  au debut : <$l> $(Points)"; if (!$l) { $l = 'R'; Add-PartitionAccessPath -InputObject (Part) -AccessPath "${l}:\" -EA 0 -EV wrong; "  donnee a la main : $(Now $name) $(Seen $l) ; $(Points) ; $wrong" }
  foreach ($i in 1..$rounds) {
    mountvol "${l}:" /D; if ([Manager]::Target("${l}:") -ne 'rien') { "    lien retire : $([Manager]::Remove("${l}:"))" }
    Start-Sleep 1; $a = Points; if ($i % 2) { Update-HostStorageCache; Start-Sleep 5 }; Detach $name; $none = Attach $name
    "  tour $i, sans lettre : $a ; rebranche : <$none> $(Points) ; $(Kept)"
    Add-PartitionAccessPath -InputObject (Part) -AccessPath "${l}:\" -EA 0 -EV wrong; Start-Sleep 1
    "    remise : $(Now $name) $(Seen $l) $(Test-Path "${l}:\garde") ; $(Points) ; $(Kept) ; $wrong"
    Detach $name; $back = Attach $name; "    rebranche : <$back> $(Points) ; $([Manager]::Target("${l}:"))"
    if ($back -ne $l) { $lost++; $d = [Manager]::Device((Number $name), (Part).PartitionNumber); "    annonce a la main : $([Manager]::Arrived($d)) ; $(Points) ; $(Now $name)" } }
  Detach $name; if ($name -like 'NTFS*') { "  NTFS, type Linux : perdue $lost fois sur $rounds" } else { Check "$name, lettre perdue" $lost 0 } }

# The same without a question in between: on Windows Server 2025 the first round lost the letter, and all those after it.
function Plain($name, $rounds) { Title "$name : sans rien demander entre les deux"; $l = Attach $name; $lost = $kept = $shut = 0
  foreach ($i in 1..$rounds) {
    mountvol "${l}:" /D; Start-Sleep 1; Detach $name; $none = Attach $name; $paths = "$((Part).AccessPaths)"
    Add-PartitionAccessPath -InputObject (Part) -AccessPath "${l}:\" -EA 0 -EV wrong; Start-Sleep 1; $seen = "$(Now $name) $(Seen $l)"; Detach $name; $back = Attach $name; $ok = Test-Path "${back}:\garde"; if ($none) { $kept++ }; if (!$ok) { $shut++ }
    "  tour $i, lisible $ok : sans lettre <$none> chemins <$paths>, remise $seen, revenu <$back>, garde $(Kept)"; if ($Part) { "    $(Links)" }
    if ($back -ne $l) { "    liens : $([Manager]::All())" }
    if ($back -ne $l) { $lost++; $d = [Manager]::Device((Number $name), (Part).PartitionNumber); "    connu : $(Points) ; $((mountvol) -match '/E|/N|disabled|enabled' -join ' ')"
      # the driver does not answer any more, or only for this volume?
      $o = Attach XFSGPTLin; "    un autre disque XFS : <$o>"; Detach XFSGPTLin
      "    annonce a la main : $([Manager]::Arrived($d)) ; $(Points) ; $(Now $name)"; $l = Now $name; if (!$l) { break } } }
  Detach $name; Check "$name, lettre perdue sans rien demander" $lost 0; "  limite connue : lettre retiree mais revenue $kept fois sur $rounds"; Check "$name, lettre sans volume" $shut 0 }

$dir = "$env:ProgramFiles\XFS for Windows"
if ($Part) { Title 'preparation'; Make XFSMBRLin MBR XFS 83; mountvol /E; Links; Plain 'XFSMBRLin' 20; Make XFSGPTLin GPT XFS $linux.GPT; mountvol /E; Plain 'XFSMBRLin' 10; Plain XFSGPTLin 5; "echecs : $script:bad"; exit $script:bad }
Title 'preparation'; Make PRIS MBR NTFS; Make NTFSMBRLin MBR NTFS 83; Make XFSMBRLin MBR XFS 83; mountvol /E
Make XFSGPTLin GPT XFS $linux.GPT; mountvol /E; Plain 'XFSMBRLin' 5; Given 'XFSMBRLin' 2; Given 'NTFSMBRLin' 1; foreach ($n in 'XFSGPTLin') { Disk $n detach | Out-Null; Remove-Item $Files\$n.vhdx }; Disk XFSMBRLin detach | Out-Null; Remove-Item $Files\XFSMBRLin.vhdx; Forget
foreach ($style in 'MBR', 'GPT') {
  Title "$style, NTFS"; Make "NTFS$style" $style NTFS; $ntfs = @(Follow "NTFS$style"); $ntfs | % { "  $_" }
  foreach ($type in 'Linux', 'Windows') {
    Title "$style, XFS, partition de type $type"; $name = "XFS$style$($type.Substring(0, 3))"; Make $name $style XFS $(if ($type -eq 'Linux') { $linux[$style] }); $xfs = @(Follow $name)
    for ($i = 0; $i -lt [Math]::Max($ntfs.Count, $xfs.Count); $i++) { $a, $b = "$($xfs[$i])" -split ' = '; Check "$style $type, $a" "$b" (("$($ntfs[$i])" -split ' = ')[1]) } } }
Plain 'XFSMBRLin' 5; Given 'XFSMBRLin' 2
''; "echecs : $script:bad"; exit $script:bad
