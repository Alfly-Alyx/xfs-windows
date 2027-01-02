# With the driver of tests/vm/probe.patch, which can refuse reads and questions to the disk.
#   points.ps1 -Files directory -Part pannes|optimiser -VeraCrypt msi
# pannes: two reads refused in a row, each question of a mount without memory, files mapped while the disk is looked at.
# optimiser: what the Optimize window of Windows and its service do with XFS, under each name.
param($Files, $Part, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$ErrorActionPreference = 'Continue'; $dir = "$env:ProgramFiles\XFS for Windows"; $uxfs = "$dir\uxfs.dll"; $sound = '*ChkdskEx 1 etat 0 *'
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.IO; using System.IO.MemoryMappedFiles; using System.Text; using System.Threading; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Probe {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  static string Call(uint code, byte[] i, byte[] o, out int n) { n = 0; using (var h = CreateFileW(@"\\?\GLOBALROOT\Xfs", 0x80, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error(); return DeviceIoControl(h, code, i, i == null ? 0 : i.Length, o, o == null ? 0 : o.Length, out n, IntPtr.Zero) ? "0" : "" + Marshal.GetLastWin32Error(); } }
  public static string Log() { int n; var o = new byte[262144]; var r = Call(0x93DC0, null, o, out n); return r == "0" ? Encoding.ASCII.GetString(o, 0, n) : "journal : " + r; }
  // reads to refuse, which question to refuse, name for the optimizers, medium that can be replaced; gives what was left
  public static string Set(int reads, int question, int name, int removable) { int n; var i = new byte[16]; var o = new byte[16]; int k = 0; foreach (int v in new[] { reads, question, name, removable }) { BitConverter.GetBytes(v).CopyTo(i, k); k += 4; }
    var r = Call(0x93DC8, i, o, out n); return r == "0" ? BitConverter.ToInt32(o, 0) + " " + BitConverter.ToInt32(o, 4) : "erreur " + r; }
  static byte[] Data(int i, int n) { var b = new byte[n]; new Random(i).NextBytes(b); return b; }
  public static string Put(string p, int i, int n) { try { using (var f = new FileStream(p, FileMode.Create)) { f.Write(Data(i, n), 0, n); f.Flush(true); } return "ok"; } catch (Exception e) { return "erreur " + (e.HResult & 0xffff); } }
  public static bool Good(string p, int i, int n) { try { return Convert.ToBase64String(File.ReadAllBytes(p)) == Convert.ToBase64String(Data(i, n)); } catch { return false; } }
  // files made longer by CreateFileMapping while others write and ask for the volume, for some seconds
  public static string Maps(string d, int seconds) { Directory.CreateDirectory(d); int maps = 0, writes = 0, bad = 0; string error = ""; var end = DateTime.Now.AddSeconds(seconds); var all = new List<Thread>();
    for (int k = 0; k < 8; k++) { int me = k; var t = new Thread(() => { var r = new Random(me); try { while (DateTime.Now < end) { string p = d + "\\" + (me / 2) + "-" + r.Next(6);
        if (me % 2 == 0) { int from = 1 + r.Next(50000), to = from + 1 + r.Next(300000); string q = p + "m"; File.WriteAllBytes(q, Data(from, from)); using (var m = MemoryMappedFile.CreateFromFile(q, FileMode.Open, null, to)) using (var v = m.CreateViewAccessor()) v.Write(to - 1, (byte)7);
            var b = File.ReadAllBytes(q); var w = Data(from, from); bool same = b.Length == to && b[to - 1] == 7; for (int i = 0; same && i < from; i++) same = b[i] == w[i]; if (!same) Interlocked.Increment(ref bad); Interlocked.Increment(ref maps); }
        else { File.WriteAllBytes(p + "w", Data(writes, 1 + r.Next(200000))); new DriveInfo(d.Substring(0, 1)).TotalFreeSpace.ToString(); if (r.Next(4) == 0) using (var f = new FileStream(p + "w", FileMode.Open)) f.Flush(true); Interlocked.Increment(ref writes); } } } catch (Exception e) { error = e.Message; } }); t.IsBackground = true; all.Add(t); t.Start(); }
    foreach (var t in all) if (!t.Join(TimeSpan.FromSeconds(seconds + 60))) return "fige apres " + maps + " projections"; return bad + " faux, " + (error == "" ? "sans erreur" : error) + " ; " + maps + " projections, " + writes + " ecritures"; }
}
'@
function Make-Disk($name, $size) { "create vdisk file=$Files\$name.vhdx maximum=$size type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; $o = diskpart /s dp.txt; if ($LASTEXITCODE) { "  diskpart : $o" }; Start-Sleep 2 }
function Format-Xfs { Check 'formatage' "$(& $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' POINTS 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 2 }
function Seen($path) { foreach ($i in 1..25) { if (Test-Path $path) { return $true }; Start-Sleep -Milliseconds 300 }; $false }
function Trace { [Probe]::Log() -split "`n" | ? { $_ } | group | sort Count -Descending | select -First 60 | % { "    $($_.Count) x $($_.Name)" } }

if ($Part -eq 'pannes') {
  Title 'deux lectures refusees de suite'; Make-Disk LECTURE 400; Format-Xfs
  foreach ($i in 1..12) { New-Item -ItemType Directory "V:\d$i" | Out-Null; foreach ($k in 1..60) { [IO.File]::WriteAllText("V:\d$i\un-nom-assez-long-pour-sortir-de-l-inode-$k", "$k") } }
  foreach ($i in 1..12) { Disk LECTURE detach; Disk LECTURE attach; $null = Seen 'V:\d1'; $null = [Probe]::Set(2, 0, 0, 0); $n = @(Get-ChildItem "V:\d$i").Count; $a = [Probe]::Set(0, 0, 0, 0)
    $null = [Probe]::Set(2, 0, 0, 0); $w = [Probe]::Put("V:\d$i\nouveau", $i, 90000); $b = [Probe]::Set(0, 0, 0, 0); Check "tour $i, lire puis ecrire" "$n $w $([Probe]::Good("V:\d$i\nouveau", $i, 90000))" '60 ok True'; "  lectures pas refusees : $a ; $b" }
  Check 'ecriture ensuite' ([Probe]::Put('V:\fin', 1, 3000000)) ok; Check 'verification' (Uxfs $uxfs V:) $sound

  Title 'disque dont le support peut changer, fichiers projetes pendant que le volume est regarde'
  Disk LECTURE detach; $null = [Probe]::Set(0, 0, 0, 1); Disk LECTURE attach; $null = Seen 'V:\d1'; Check 'projections' ([Probe]::Maps('V:\projete', 90)) '0 faux, sans erreur ; *'
  $null = [Probe]::Set(0, 0, 0, 0); Disk LECTURE detach; Disk LECTURE attach; $null = Seen 'V:\d1'; Check 'verification' (Uxfs $uxfs V:) $sound; Disk LECTURE detach

  Title 'question sans reponse pendant le montage, sous BitLocker'; Enable-Feature; $secret = ConvertTo-SecureString 'essai-xfs-essai-xfs-essai' -AsPlainText -Force; Make-Disk QUESTION 400
  Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly -WarningAction SilentlyContinue | Out-Null; foreach ($i in 1..100) { $s = "$((Get-BitLockerVolume V:).VolumeStatus)"; if ($s -like 'FullyEncrypted*') { break }; Start-Sleep 1 }
  Format-Xfs; foreach ($i in 1..20) { $null = [Probe]::Put("V:\f$i", $i, 400000) }; Write-VolumeCache V; $asked = 0
  foreach ($q in 1..24) { Disk QUESTION detach; Start-Sleep 1; Disk QUESTION attach; foreach ($i in 1..20) { $s = "$((Get-BitLockerVolume V: -EA 0).LockStatus)"; if ($s -eq 'Locked') { break }; Start-Sleep -Milliseconds 500 }
    $null = [Probe]::Set(0, $q, 0, 0); $null = Unlock-BitLocker V: -Password $secret -EA 0; $ok = Seen V:\f1; $left = [Probe]::Set(0, 0, 0, 0); if ($left -eq '0 0') { $asked++ }
    # fills the volume: a part of BitLocker taken for a free place would be written
    $w = [Probe]::Put("V:\g", $q, 5000000); $bad = @(1..20 | ? { ![Probe]::Good("V:\f$_", $_, 400000) }).Count; Check "question $q (reste $left)" "$ok $w $bad" 'True ok 0' }
  Check 'questions refusees' ($asked -ge 8) True; "  $asked sur 24"; fsutil file createnew V:\plein ((Get-PSDrive V).Free - 1MB) | Out-Null
  Disk QUESTION detach; Start-Sleep 1; Disk QUESTION attach; Start-Sleep 2; $null = Unlock-BitLocker V: -Password $secret -EA 0; $null = Seen V:\f1
  Check 'deverrouille, plein' "$((Get-BitLockerVolume V:).LockStatus) $(@(1..20 | ? { ![Probe]::Good("V:\f$_", $_, 400000) }).Count)" 'Unlocked 0'; Check 'verification' (Uxfs $uxfs V:) $sound; Disk QUESTION detach }

if ($Part -eq 'coupure') {
  Add-Type -TypeDefinition ([regex]::Match((Get-Content -Raw $PSScriptRoot\volume_limits.ps1), "(?s)Add-Type -TypeDefinition @'\r?\n(.*?class Unplug.*?)\r?\n'@").Groups[1].Value)
  Title 'disque qui refuse les ecritures, les accepte de nouveau, puis coupure'; Make-Disk REFUSE 500
  foreach ($round in 1..6) { Format-Xfs; 'avant', 'pendant', 'apres' | % { $null = [IO.Directory]::CreateDirectory("V:\$_") }; foreach ($i in 1..30) { $null = [Probe]::Put("V:\avant\$i", $i, 5000 * $i) }; [IO.File]::WriteAllBytes('V:\avant\cache', (New-Object byte[] 3000000))
    $null = [Probe]::Set(0, 0, 128, 0); $said = @(1..(5 * $round) | % { [Probe]::Put("V:\pendant\$_", $_, 30000) }); if ($round % 2) { $p = Get-Process -Id 4; $t = $p.TotalProcessorTime; Start-Sleep 20; $busy = ((Get-Process -Id 4).TotalProcessorTime - $t).TotalSeconds; Check 'processeur pris par Windows en 20 s' ($busy -lt 4) True; "  $busy s" }
    $null = [Probe]::Set(0, 0, 0, 0); $r = [Unplug]::Run('V:\apres', "$Files\REFUSE.vhdx", $true, 300 * $round, 500)
    "  tour $round : pendant $(($said | group | % { "$($_.Count) x $($_.Name)" }) -join ', ') ; ensuite $([Unplug]::Before) acceptes, $([Unplug]::Error) ; retrait $r"; Disk REFUSE attach; $null = Seen V:\avant\1
    Check 'le disque a refuse' ("$said" -like '*erreur*') True; Check "tour $round, ecrits avant, perdus" @(1..30 | ? { ![Probe]::Good("V:\avant\$_", $_, 5000 * $_) }).Count 0; Check 'dits ecrits pendant, perdus' @(1..$said.Count | ? { $said[$_ - 1] -eq 'ok' -and ![Probe]::Good("V:\pendant\$_", $_, 30000) }).Count 0
    if ([Unplug]::Before) { Check 'dits ecrits ensuite, perdus' ([Unplug]::Lost('V:\apres')) 0 }; Check 'de nouveau en ecriture' ([Probe]::Put('V:\neuf', 1, 1000)) ok; Check 'verification' (Uxfs $uxfs V:) $sound }; Disk REFUSE detach }

if ($Part -eq 'optimiser') {
  Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
  function Window { Start-Process dfrgui.exe; Start-Sleep 8; $root = [Windows.Automation.AutomationElement]::RootElement; $p = Get-Process dfrgui -EA 0 | select -First 1; if (!$p) { return '  pas de fenetre' }
    $w = $root.FindFirst('Children', (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ProcessIdProperty), $p.Id)); if (!$w) { return '  fenetre invisible' }
    $all = $w.FindAll('Descendants', [Windows.Automation.Condition]::TrueCondition); "  fenetre : $(@($all | % { "$($_.Current.ControlType.ProgrammaticName -replace 'ControlType.')=$($_.Current.Name)$(if (!$_.Current.IsEnabled) { ' (grise)' })" } | ? { $_ -match '=.' } | select -First 60) -join ' | ')"; $p | Stop-Process -Force }
  # the button of the window, on the line of this volume
  function Press { Start-Process dfrgui.exe; Start-Sleep 8; $p = Get-Process dfrgui -EA 0 | select -First 1; $c = [Windows.Automation.PropertyCondition]; $e = [Windows.Automation.AutomationElement]
    $w = $e::RootElement.FindFirst('Children', (New-Object $c ($e::ProcessIdProperty), $p.Id)); $line = $w.FindAll('Descendants', (New-Object $c ($e::ControlTypeProperty), ([Windows.Automation.ControlType]::DataItem))) | ? { $_.Current.Name -like 'POINTS*' } | select -First 1
    if (!$line) { $p | Stop-Process -Force; return 'volume absent' }
    $line.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select(); Start-Sleep 1
    $b = $w.FindAll('Descendants', (New-Object $c ($e::ControlTypeProperty), ([Windows.Automation.ControlType]::Button))) | ? { $_.Current.Name -like 'Optimize*' } | select -First 1; $was = "$($b.Current.Name), actif $($b.Current.IsEnabled)"
    try { $b.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke() } catch { $was += " ; $_" }; foreach ($i in 1..30) { Start-Sleep 5; $now = @($line.FindAll('Descendants', [Windows.Automation.Condition]::TrueCondition) | % { $_.Current.Name }) -join ', '; if ($now -notmatch 'Running|analyzed|%.*defrag|relocated') { break } }
    "$was ; puis $((@($line.FindAll('Descendants', [Windows.Automation.Condition]::TrueCondition) | % { $_.Current.Name }) -join ', '))"; $p | Stop-Process -Force }
  # pieces of the large files
  function Pieces { $n = 0; foreach ($f in Get-ChildItem V:\gros*) { $n += @((fsutil file queryextents $f.FullName) -match '^VCN').Count }; $n }
  function Broken { @(1..$last | ? { $_ % 2 -and ![Probe]::Good("V:\petits\$_", $_, 65536) }).Count + @(1..8 | ? { ![Probe]::Good("V:\gros$_", $_, 12000000) }).Count }
  function Prepare { Format-Xfs; $null = [IO.Directory]::CreateDirectory('V:\petits'); $script:last = 0; foreach ($i in 1..9000) { $r = [Probe]::Put("V:\petits\$i", $i, 65536); if ($r -ne 'ok') { "  arret a $i : $r"; [IO.File]::Delete("V:\petits\$i"); break }; $script:last = $i }; for ($i = 2; $i -le $last; $i += 2) { [IO.File]::Delete("V:\petits\$i") }; Write-VolumeCache V
    foreach ($i in 1..8) { $r = [Probe]::Put("V:\gros$i", $i, 12000000); if ($r -ne 'ok') { "  gros$i : $r" } }; for ($i = 1 + 2 * [int]($last / 4); $i -le $last; $i += 2) { [IO.File]::Delete("V:\petits\$i") }; $script:last = 2 * [int]($last / 4); cmd /c "mklink /J V:\boucle V:\ & mklink /H V:\petits\lien V:\petits\1 & mklink V:\ailleurs C:\Windows\win.ini" | Out-Null; Write-VolumeCache V }
  function Ask($a) { $null = [Probe]::Log(); $t = Get-Date; $o = defrag.exe V: $a 2>&1; $script:code = $LASTEXITCODE; "  defrag $a : $LASTEXITCODE, $([int]((Get-Date) - $t).TotalSeconds) s, $(@($o | ? { "$_".Trim() } | select -Skip 2 | % { "$_".Trim() }) -join ' | ')"
    $log = [Probe]::Log() -split "`n"; if ($a -eq '/L') { $log | ? { $_ -match '^svchost|driver' } | select -First 70 | % { "    $_" }; return }
    $log | ? { $_ -match '00090074' } | select -First 20 | % { "    $_" }; $log | ? { $_ -match '^(svchost|Defrag).*(fsctl|ioctl 002d[19]4|info|ouvre|ecrit)|trim pour' } | % { ($_ -replace 'svchost.exe ' -replace 'in [0-9a-f]{20,}', 'in' -replace 'pid.*' -replace '(fichier|dossier) [0-9a-f]+', '$1' -replace 'petits.\d+', 'petits\n' -replace 'Windows [0-9a-f]+', 'Windows') } | group | sort Count -Descending | select -First 30 | % { "    $($_.Count) x $($_.Name)" } }
  function Same { Check 'fichiers abimes' (Broken) 0; Check 'liens' "$(Test-Path V:\boucle\gros1) $([Probe]::Good('V:\petits\lien', 1, 65536)) $(Test-Path V:\ailleurs)" 'True True True'; Check 'verification' (Uxfs $uxfs V:) $sound }

  Title 'disque virtuel a taille variable : TRIM'; Make-Disk OPTIM 500; $null = [Probe]::Set(0, 0, 64, 0); Prepare; "  $(Pieces) morceaux, $([int]((Get-Item $Files\OPTIM.vhdx).Length / 1MB)) Mio sur C:"
  (Window) -replace '^.*(Text=POINTS.*?) \| CheckBox.*$', '  fenetre : $1'; foreach ($a in '/A', '/L', '/O') { Ask $a; if ($a -ne '/A') { Check "defrag $a" $script:code 0 } }; "  bouton : $(Press)"; Same
  Disk OPTIM detach; Start-Sleep 2; "  $([int]((Get-Item $Files\OPTIM.vhdx).Length / 1MB)) Mio sur C:"

  Title 'disque dur : defragmentation'; $null = [Probe]::Set(0, 0, 80, 0); "create vdisk file=$Files\DUR.vhd maximum=500 type=fixed", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2; Prepare
  foreach ($way in '/D', '/O', 'bouton') { $n = Pieces; if ($way -eq 'bouton') { Prepare; $n = Pieces; "  bouton : $(Press)" } else { if ($way -eq '/D') { (Window) -replace '^.*(Text=POINTS.*?) \| CheckBox.*$', '  fenetre : $1'; Ask '/A' }; Ask $way; Check "defrag $way" $script:code 0 }
    $m = Pieces; "  $way : $n morceaux, puis $m"; if ($way -ne '/O') { Check "$way, moins de morceaux" ($m -lt $n / 2) True }; Same }
  $null = [Probe]::Set(0, 0, 0, 0); Picture ecran; "select vdisk file=$Files\DUR.vhd", 'detach vdisk' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Remove-Item $Files\DUR.vhd }
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
