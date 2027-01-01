# Drive letters of XFS partitions of a Linux type, with NTFS beside it: whatever Windows does for NTFS is expected.
param($Files, $VeraCrypt)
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

$dir = "$env:ProgramFiles\XFS for Windows"
Title 'preparation'; Make PRIS MBR NTFS
foreach ($style in 'MBR', 'GPT') {
  Title "$style, NTFS"; Make "NTFS$style" $style NTFS; $ntfs = @(Follow "NTFS$style"); $ntfs | % { "  $_" }
  foreach ($type in 'Linux', 'Windows') {
    Title "$style, XFS, partition de type $type"; $name = "XFS$style$($type.Substring(0, 3))"; Make $name $style XFS $(if ($type -eq 'Linux') { $linux[$style] }); $xfs = @(Follow $name)
    for ($i = 0; $i -lt [Math]::Max($ntfs.Count, $xfs.Count); $i++) { $a, $b = "$($xfs[$i])" -split ' = '; Check "$style $type, $a" "$b" (("$($ntfs[$i])" -split ' = ')[1]) } } }
# Windows Server 2025 did not always keep the letter given again to such a partition: who forgets it?
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class Dos {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern uint QueryDosDeviceW(string n, StringBuilder b, uint l);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool DefineDosDeviceW(uint f, string n, string t);
  public static string Target(string n) { var b = new StringBuilder(500); return QueryDosDeviceW(n, b, 500) == 0 ? "rien" : b.ToString(); }
  public static bool Remove(string n) { return DefineDosDeviceW(2, n, null); } }
'@
function Part { Get-Partition -DiskNumber (Number $name) | ? { $_.Size -gt 100MB } | select -First 1 }
function Guid_ { (Part).AccessPaths | ? { $_ -like '\\?\*' } | select -First 1 }
Title 'MBR, partition de type Linux : lettre remise de quatre facons'
$name = 'XFSMBRLin'; $l = Attach $name; $lost = @{}
foreach ($i in 0..15) { $how = ('cache ancien', 'cache relu', 'mountvol', 'diskpart')[$i % 4]
  mountvol "${l}:" /D; Start-Sleep 1; Detach $name; $none = Attach $name; $wrong = ''; $p = Part; $paths = "$($p.AccessPaths)"
  switch ($how) {
    'cache ancien' { Add-PartitionAccessPath -InputObject $p -AccessPath "${l}:\" -EA 0 -EV wrong }
    'cache relu' { Update-HostStorageCache; Start-Sleep 1; $p = Part; $paths += " puis $($p.AccessPaths)"; Add-PartitionAccessPath -InputObject $p -AccessPath "${l}:\" -EA 0 -EV wrong }
    'mountvol' { Update-HostStorageCache; Start-Sleep 1; $g = Guid_; $wrong = "$(mountvol "${l}:" $g)" }
    'diskpart' { "select disk $(Number $name)", 'select partition 1', "assign letter=$l" | Set-Content dp.txt; $o = diskpart /s dp.txt; if ($LASTEXITCODE) { $wrong = "$($o | select -Last 3)" } } }
  Start-Sleep 1; $k = Kept; $now = "$(Now $name) $(Seen $l) $(Test-Path "${l}:\garde")"; $dos = [Dos]::Target("${l}:"); Detach $name; $left = [Dos]::Target("${l}:"); $back = Attach $name
  "  tour $i, $how : sans lettre <$none> chemins <$paths>, remise $now, $dos, garde <$k>, retire $left, revenu <$back> ; $wrong"
  if ($back -ne $l) { $lost[$how]++
    if ([Dos]::Target("${l}:") -ne 'rien') { "    lien retire : $([Dos]::Remove("${l}:"))" }
    Update-HostStorageCache; Start-Sleep 2; $g = Guid_; "    remise par mountvol, $g : $(mountvol "${l}:" $g) $(Seen $l)" } }
foreach ($how in 'mountvol', 'diskpart', 'cache relu', 'cache ancien') { Check "lettre perdue, $how" ([int]$lost[$how]) 0 }; Detach $name
''; "echecs : $script:bad"; exit $script:bad
