# Study: what Windows accepts to resize with an XFS volume, without the driver, with it, and with
# a driver that says yes without doing anything. Only for a disposable machine in test mode.
#   volume_resize.ps1 -Files directory -Part sans|driver|prototype|chiffre -VeraCrypt msi
param($Files, $Part, $VeraCrypt)
$source = Get-Content -Raw $PSScriptRoot\volume_tools.ps1
. ([scriptblock]::Create($source.Substring(0, $source.IndexOf('$p = Start-Process msiexec'))))
$ErrorActionPreference = 'Continue'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, System.Windows.Forms, System.Drawing
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.IO; using System.Text; using System.Threading; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Probe {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int n, IntPtr v);
  static string Call(string name, uint access, uint code, byte[] i, byte[] o, out int n) {
    n = 0; using (var h = CreateFileW(name, access, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
      if (h.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
      return DeviceIoControl(h, code, i, i == null ? 0 : i.Length, o, o == null ? 0 : o.Length, out n, IntPtr.Zero) ? "0" : "" + Marshal.GetLastWin32Error(); } }
  public static string Mode(int m) { int n; return Call(@"\\?\GLOBALROOT\Xfs", 0x80, 0x93DC4, BitConverter.GetBytes(m), null, out n); }
  public static string Log() { int n; var o = new byte[262144]; var r = Call(@"\\?\GLOBALROOT\Xfs", 0x80, 0x93DC0, null, o, out n); return r == "0" ? Encoding.ASCII.GetString(o, 0, n) : "journal : " + r; }
  // the requests of Windows, sent by a program: extend; prepare then commit; smallest size
  public static string Extend(string v, long bytes) { int n; return Call(v, 0xC0000000, 0x900F0, BitConverter.GetBytes(bytes / 512), null, out n); }
  public static string Shrink(string v, long bytes) { int n; var i = new byte[24]; BitConverter.GetBytes(1).CopyTo(i, 0); BitConverter.GetBytes(bytes / 512).CopyTo(i, 16);
    var r = Call(v, 0xC0000000, 0x901B0, i, null, out n); if (r != "0") return "preparation " + r;
    i = new byte[24]; i[0] = 2; return Call(v, 0xC0000000, 0x901B0, i, null, out n); }
  public static long Least(string v) { int n; var o = new byte[8]; return Call(v, 0x80000000, 0x93DC8, null, o, out n) == "0" ? BitConverter.ToInt64(o, 0) : -1; }
  [StructLayout(LayoutKind.Sequential)] struct Kind { public uint Id; public Guid Vendor; }
  [DllImport("virtdisk.dll", CharSet = CharSet.Unicode)] static extern int OpenVirtualDisk(ref Kind k, string path, uint access, uint flags, IntPtr p, out IntPtr h);
  [DllImport("virtdisk.dll")] static extern int DetachVirtualDisk(IntPtr h, uint flags, uint p);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  // the disk leaves wait microseconds after the start of the request
  public static string Cut(string v, long bytes, bool shrink, string vhdx, int wait) {
    var k = new Kind { Id = 3, Vendor = new Guid("EC984AEC-A0F9-47e9-901F-71415A66345B") }; IntPtr h;
    int r = OpenVirtualDisk(ref k, vhdx, 0x00040000, 0, IntPtr.Zero, out h); if (r != 0) return "disque " + r;
    string answer = "?"; long took = 0; var go = new ManualResetEventSlim(); var w = System.Diagnostics.Stopwatch.StartNew();
    var t = new Thread(() => { go.Set(); long a = w.ElapsedTicks; answer = shrink ? Shrink(v, bytes) : Extend(v, bytes); took = w.ElapsedTicks - a; });
    t.Start(); go.Wait(); long start = w.ElapsedTicks, f = System.Diagnostics.Stopwatch.Frequency; while ((w.ElapsedTicks - start) * 1000000 / f < wait) { }
    r = DetachVirtualDisk(h, 0, 0); CloseHandle(h); t.Join(60000); return "reponse " + answer + " en " + took * 1000 / f + " ms, retrait " + r; }
  // files written while the volume grows in steps; number of files that are wrong afterwards
  public static string Busy(string dir, string v, long from, long to, int steps) {
    bool stop = false; int count = 0; string error = ""; var answers = new List<string>(); Directory.CreateDirectory(dir);
    var t = new Thread(() => { try { while (!Volatile.Read(ref stop) && count < 3000) { var b = new byte[40000]; new Random(count).NextBytes(b); File.WriteAllBytes(Path.Combine(dir, count + ""), b); count++; } } catch (Exception e) { error = e.Message; } });
    t.Start(); for (int i = 1; i <= steps; i++) { answers.Add(Extend(v, from + (to - from) / steps * i)); Thread.Sleep(50); }
    Volatile.Write(ref stop, true); t.Join(); int bad = 0;
    for (int i = 0; i < count; i++) { var b = new byte[40000]; new Random(i).NextBytes(b); var c = File.ReadAllBytes(Path.Combine(dir, i + "")); bool same = b.Length == c.Length; for (int j = 0; same && j < b.Length; j++) same = b[j] == c[j]; if (!same) bad++; }
    return "reponses " + string.Join(" ", answers.ToArray()) + " ; " + count + " fichiers ecrits pendant ce temps, " + bad + " faux " + error; }
  // IOCTL_DISK_GROW_PARTITION, then the length that the volume gives
  public static string Grow(int disk, int part, long bytes) { int n; var i = new byte[16]; BitConverter.GetBytes(part).CopyTo(i, 0); BitConverter.GetBytes(bytes).CopyTo(i, 8);
    return Call(@"\\.\PhysicalDrive" + disk, 0xC0000000, 0x7C0D0, i, null, out n); }
  public static string Length(string volume) { int n; var o = new byte[8]; var r = Call(volume, 0x80000000, 0x7405C, null, o, out n); return r == "0" ? BitConverter.ToInt64(o, 0) / 1048576.0 + " Mio" : "erreur " + r; }
}
'@
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Text; using System.Threading;
public class Seen { List<string> l = new List<string>(); public bool Contains(string s) { return l.Contains(s); } public bool Add(string s) { if (l.Contains(s)) return false; l.Add(s); return true; } }
public static class Expander {
  delegate bool Each(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each e, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr h, Each e, IntPtr p);
  [DllImport("user32.dll")] static extern int GetWindowThreadProcessId(IntPtr h, out int pid);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern bool IsWindowEnabled(IntPtr h);
  [DllImport("user32.dll")] static extern int GetDlgCtrlID(IntPtr h);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder b, int n);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessageTimeoutW(IntPtr h, uint m, IntPtr w, StringBuilder l, uint f, uint t, out IntPtr r);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessageTimeoutW(IntPtr h, uint m, IntPtr w, string l, uint f, uint t, out IntPtr r);
  [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
  static string Text(IntPtr h) { var b = new StringBuilder(2000); IntPtr r; SendMessageTimeoutW(h, 13, (IntPtr)2000, b, 2, 1000, out r); return b.ToString().Replace("&", "").Replace("\r", " ").Replace("\n", " "); }
  static string Class(IntPtr h) { var b = new StringBuilder(100); GetClassNameW(h, b, 100); return b.ToString(); }
  static void Set(IntPtr h, string t) { IntPtr r; SendMessageTimeoutW(h, 12, IntPtr.Zero, t, 2, 1000, out r); }
  static void Click(IntPtr h) { PostMessageW(h, 0xF5, IntPtr.Zero, IntPtr.Zero); }
  public static string Run(int pid, string file, string password, string mib) {
    var log = new List<string>(); var done = new Seen();
    for (int i = 0; i < 400; i++) { Thread.Sleep(500);
      var tops = new List<IntPtr>(); EnumWindows((h, p) => { int o; GetWindowThreadProcessId(h, out o); if (o == pid && IsWindowVisible(h) && IsWindowEnabled(h)) tops.Add(h); return true; }, IntPtr.Zero);
      foreach (var top in tops) {
        var kids = new List<IntPtr>(); EnumChildWindows(top, (h, p) => { if (IsWindowVisible(h)) kids.Add(h); return true; }, IntPtr.Zero);
        Func<string, IntPtr> button = n => kids.Find(k => Class(k) == "Button" && Text(k) == n && IsWindowEnabled(k));
        Func<int, IntPtr> id = n => kids.Find(k => GetDlgCtrlID(k) == n);
        if (kids.Count < 2) continue; string key = top + "";
        if (button("Mount") != IntPtr.Zero && id(1033) != IntPtr.Zero) {
          if (done.Contains("fin")) return string.Join(" | ", log.ToArray());
          if (done.Add(key)) { Set(id(1033), file); Thread.Sleep(300); log.Add("principale : " + Text(id(1033))); var c = (IntPtr)1; PostMessageW(top, 0x111, c, IntPtr.Zero); } }
        else if (id(5132) != IntPtr.Zero || id(5130) != IntPtr.Zero) { if (done.Add(key)) { log.Add("mot de passe"); foreach (var k in kids) if (Class(k) == "Edit") { Set(k, password); break; } Click(id(5132)); }
          else if (id(5130) != IntPtr.Zero && done.Add(key + "p")) { Set(id(5130), "1"); Thread.Sleep(200); Click(button("OK")); } }
        else if (id(1038) != IntPtr.Zero && id(1013) != IntPtr.Zero) { if (done.Add(key)) { Click(id(1013)); Thread.Sleep(300); Set(id(1038), mib); Thread.Sleep(200); log.Add("taille " + Text(id(1038)) + ", " + Text(id(1017))); Click(button("Continue")); } }
        else if (id(1114) != IntPtr.Zero) {
          if (button("Exit") != IntPtr.Zero) { if (done.Add(key + "x")) { done.Add("fin"); log.Add("fin : " + Text(id(1114))); Click(button("Exit")); } }
          else if (button("Continue") != IntPtr.Zero && done.Add(key)) { Thread.Sleep(2000); log.Add("agrandissement"); Click(button("Continue")); } }
        else { var b = kids.Find(k => Class(k) == "Button" && Text(k).Contains("does not contain a hidden")); if (b == IntPtr.Zero) b = button("Yes"); if (b == IntPtr.Zero) b = button("OK"); if (b == IntPtr.Zero) b = button("Continue"); if (b != IntPtr.Zero && done.Add(key)) { var t = new StringBuilder(); foreach (var k in kids) t.Append(Text(k) + " / "); log.Add("message : " + t); Click(b); } else if (b == IntPtr.Zero && done.Add(key + "?")) { var t = new StringBuilder(); foreach (var k in kids) t.Append(Text(k) + " / "); log.Add("inconnu : " + t); } } } }
    return "sans fin : " + string.Join(" | ", log.ToArray()); }
}
'@
# a disk of 1000 MiB with a partition of 500 MiB, NTFS
function New-Ntfs($name, $letter) { "create vdisk file=$Files\$name.vhdx maximum=1000 type=expandable", 'attach vdisk' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 1; $n = Number $name
  Initialize-Disk -Number $n -PartitionStyle GPT; New-Partition -DiskNumber $n -Size 500MB -DriveLetter $letter | Out-Null; Format-Volume -DriveLetter $letter -FileSystem NTFS -NewFileSystemLabel TEMOIN | Out-Null; Start-Sleep 1 }
function New-Copy($name) { Copy-Item $Files\RESIZE.vhdx "$Files\$name.vhdx"; Disk $name attach; Start-Sleep 2; $p = Get-Partition -DiskNumber (Number $name) | ? Size -gt 100MB
  if (!$p.DriveLetter) { Add-PartitionAccessPath -InputObject $p -AssignDriveLetter -EA 0; Start-Sleep 1; $p = Get-Partition -DiskNumber (Number $name) | ? Size -gt 100MB }; $p.DriveLetter }
function Drop($name) { Disk $name detach | Out-Host; Start-Sleep 1; if ((Get-DiskImage "$Files\$name.vhdx").Attached) { Dismount-DiskImage "$Files\$name.vhdx" | Out-Null; Start-Sleep 1; "  detache autrement, encore attache : $((Get-DiskImage "$Files\$name.vhdx").Attached)" | Out-Host } }
function Size($name) { "$((Get-Partition -DiskNumber (Number $name) | ? Size -gt 100MB).Size / 1MB) Mio" }
function Fs($l) { "[$((Get-Volume -DriveLetter $l -EA 0).FileSystem)]" }
function Ask-Diskpart($l, $command) { "select volume $l", $command | Set-Content dp.txt; $o = diskpart /s dp.txt; "$LASTEXITCODE : $(@($o | select -Skip 5 | ? { "$_".Trim() }) -join ' | ')" }
function Files($l) { if (!(Test-Path "${l}:\sums.txt")) { return 'illisible' }; $good = $all = 0
  foreach ($k in Get-Content "${l}:\sums.txt") { $all++; $s, $f = $k -split '\s+'; if ((Get-FileHash "${l}:\$f" -EA 0).Hash -eq $s) { $good++ } }; "$good bons sur $all" }
function Trace($all) { $t = [Probe]::Log() -split "`n" | ? { $_ -and $_ -notmatch '^(powershell|pwsh)' -or $_ -match '900f0|901b0|90064' }
  $t | ? { $all -or $_ -match 'fsctl|ioctl 0007c|ioctl 0056' } | group | select -First 70 | % { "    $($_.Count) x $($_.Name)" } }
function Check-Volume($l) { Uxfs "$env:ProgramFiles\XFS for Windows\uxfs.dll" "${l}:" }

# the context menu of a volume in the Disk Management window itself, read from the window
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Text; using System.Threading;
public static class Manager {
  delegate bool Each(IntPtr h, IntPtr p); [StructLayout(LayoutKind.Sequential)] struct Rect { public int l, t, r, b; } [StructLayout(LayoutKind.Sequential)] struct Pt { public int x, y; }
  [StructLayout(LayoutKind.Sequential)] struct Item { public uint mask; public int i, sub; public uint state, smask; public IntPtr text; public int max, image; public IntPtr param; public int indent, group; public uint cols; public IntPtr pcols, fmt; public int g; }
  [DllImport("user32.dll")] static extern bool EnumWindows(Each e, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr h, Each e, IntPtr p);
  [DllImport("user32.dll")] static extern int GetWindowThreadProcessId(IntPtr h, out int pid);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h, int n);
  [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr h, ref Pt p);
  [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] static extern void mouse_event(uint f, int x, int y, int d, IntPtr e);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder b, int n);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr h, StringBuilder b, int n);
  [DllImport("user32.dll")] static extern IntPtr SendMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] static extern int GetMenuItemCount(IntPtr m);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetMenuStringW(IntPtr m, uint i, StringBuilder b, int n, uint f);
  [DllImport("user32.dll")] static extern uint GetMenuState(IntPtr m, uint i, uint f);
  [DllImport("kernel32.dll")] static extern IntPtr OpenProcess(uint a, bool i, int pid);
  [DllImport("kernel32.dll")] static extern IntPtr VirtualAllocEx(IntPtr p, IntPtr a, IntPtr n, uint t, uint f);
  [DllImport("kernel32.dll")] static extern bool WriteProcessMemory(IntPtr p, IntPtr a, byte[] b, IntPtr n, out IntPtr d);
  [DllImport("kernel32.dll")] static extern bool ReadProcessMemory(IntPtr p, IntPtr a, byte[] b, IntPtr n, out IntPtr d);
  static string Class(IntPtr h) { var b = new StringBuilder(100); GetClassNameW(h, b, 100); return b.ToString(); }
  static string Name(IntPtr h) { var b = new StringBuilder(300); GetWindowTextW(h, b, 300); return b.ToString(); }
  static List<IntPtr> Tops(int pid) { var l = new List<IntPtr>(); EnumWindows((h, p) => { int o; GetWindowThreadProcessId(h, out o); if (IsWindowVisible(h) && (pid == 0 || o == pid)) l.Add(h); return true; }, IntPtr.Zero); return l; }
  static List<IntPtr> Kids(IntPtr w) { var l = new List<IntPtr>(); EnumChildWindows(w, (h, p) => { if (IsWindowVisible(h)) l.Add(h); return true; }, IntPtr.Zero); return l; }
  // the consoles hide the desktop
  public static void Clear() { foreach (var h in Tops(0)) { var c = Class(h); if (c.Contains("Console") || c.Contains("CASCADIA") || c == "PseudoConsoleWindow") ShowWindow(h, 6); } }
  public static string Open(int pid, string label) {
    string seen = ""; for (int turn = 0; turn < 60; turn++) { Thread.Sleep(1000); seen = "";
      foreach (var top in Tops(pid)) foreach (var list in Kids(top)) { if (Class(list) != "SysListView32") continue;
        int n = (int)SendMessageW(list, 0x1004, IntPtr.Zero, IntPtr.Zero); seen += "liste de " + n + " : ";
        IntPtr p = OpenProcess(0x38, false, pid), far = VirtualAllocEx(p, IntPtr.Zero, (IntPtr)4096, 0x3000, 4), d; var raw = new byte[4096];
        for (int i = 0; i < n; i++) { int size = Marshal.SizeOf(typeof(Item)); var it = new Item { mask = 1, i = i, text = (IntPtr)(far.ToInt64() + 1024), max = 500 };
          var m = Marshal.AllocHGlobal(size); Marshal.StructureToPtr(it, m, false); var b = new byte[size]; Marshal.Copy(m, b, 0, size); WriteProcessMemory(p, far, b, (IntPtr)size, out d);
          int len = (int)SendMessageW(list, 0x1073, (IntPtr)i, far); ReadProcessMemory(p, far, raw, (IntPtr)4096, out d); string text = Encoding.Unicode.GetString(raw, 1024, Math.Max(0, Math.Min(len, 500)) * 2); seen += text + ", ";
          if (!text.Contains(label)) continue;
          SendMessageW(list, 0x1013, (IntPtr)i, IntPtr.Zero); WriteProcessMemory(p, far, new byte[16], (IntPtr)16, out d); SendMessageW(list, 0x100E, (IntPtr)i, far); ReadProcessMemory(p, far, raw, (IntPtr)16, out d);
          var at = new Pt { x = BitConverter.ToInt32(raw, 0) + 30, y = (BitConverter.ToInt32(raw, 4) + BitConverter.ToInt32(raw, 12)) / 2 }; ClientToScreen(list, ref at); SetForegroundWindow(top); Thread.Sleep(500);
          SetCursorPos(at.x, at.y); mouse_event(2, 0, 0, 0, IntPtr.Zero); mouse_event(4, 0, 0, 0, IntPtr.Zero); Thread.Sleep(1500); mouse_event(8, 0, 0, 0, IntPtr.Zero); mouse_event(16, 0, 0, 0, IntPtr.Zero); Thread.Sleep(2500);
          foreach (var w in Tops(pid)) if (Class(w) == "#32768") { var menu = SendMessageW(w, 0x1E1, IntPtr.Zero, IntPtr.Zero); var o = new List<string>();
            for (uint k = 0; k < GetMenuItemCount(menu); k++) { var t = new StringBuilder(200); GetMenuStringW(menu, k, t, 200, 0x400); if (t.Length > 0) o.Add(t.ToString().Replace("&", "") + " = " + ((GetMenuState(menu, k, 0x400) & 3) != 0 ? "GRISE" : "actif")); }
            return "menu de " + text + " : " + string.Join(", ", o.ToArray()); }
          return "pas de menu pour " + text; } } }
    return "volume absent ; " + seen; }
  // the wizard of the window, with its own values: its buttons, one page after the other
  public static string Wizard(int pid, string size) { var log = new List<string>(); for (int i = 0; i < 40; i++) { Thread.Sleep(1000);
      foreach (var w in Tops(pid)) { if (Class(w) != "#32770") continue; var kids = Kids(w); var t = new StringBuilder(Name(w) + " : "); IntPtr go = IntPtr.Zero, amount = IntPtr.Zero;
        foreach (var k in kids) { var c = Class(k); var x = Name(k).Replace("&", ""); if (c == "Static" && x.Length > 0) t.Append(x + " / "); if (c == "Edit" && amount == IntPtr.Zero) amount = k; if (c == "Button" && (x.StartsWith("Next") || x == "Finish" || x == "OK" || x == "Shrink" || x == "Yes")) go = k; }
        var s = t.ToString().Replace("\r", " ").Replace("\n", " "); if (log.Contains(s) || go == IntPtr.Zero) continue; log.Add(s); PostMessageW(go, 0xF5, IntPtr.Zero, IntPtr.Zero); break; } }
    return string.Join(" | ", log.ToArray()); }
  [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
}
'@
function Menu($label, $key) {
  [Manager]::Clear(); Start-Process diskmgmt.msc | Out-Null; Start-Sleep 5; $m = Get-Process mmc -EA 0 | select -First 1
  if (!$m) { '  menu : pas de fenetre'; Picture sansfenetre; return }
  $r = [Manager]::Open($m.Id, $label); "  $r"; Picture "menu$((++$script:pictures))"
  if ($key -and $r -match "$key[^,]* = actif") { [Windows.Forms.SendKeys]::SendWait($(if ($key -eq 'Extend') { 'x' } else { 'h{ENTER}' })); "  assistant $key : $([Manager]::Wizard($m.Id, '30'))"; Picture "fin$key$($script:pictures)" }
  else { [Windows.Forms.SendKeys]::SendWait('{ESC}') }
  Get-Process mmc -EA 0 | Stop-Process -Force; Start-Sleep 1 }
function Picture($name) { $s = [Windows.Forms.Screen]::PrimaryScreen.Bounds; $b = New-Object Drawing.Bitmap $s.Width, $s.Height; $g = [Drawing.Graphics]::FromImage($b)
  try { $g.CopyFromScreen(0, 0, 0, 0, $b.Size) } catch { "  image impossible : $_"; return }; $m = New-Object IO.MemoryStream; $b.Save($m, [Drawing.Imaging.ImageFormat]::Jpeg)
  $t = [Convert]::ToBase64String($m.ToArray()); for ($i = 0; $i -lt $t.Length; $i += 4000) { "IMAGE $name $($t.Substring($i, [Math]::Min(4000, $t.Length - $i)))" } }

$actions = [ordered]@{
  'diskpart shrink' = { param($l) Ask-Diskpart $l 'shrink desired=150' }
  'diskpart extend' = { param($l) Ask-Diskpart $l 'extend size=200' }
  'Resize-Partition 350 Mio' = { param($l) try { Resize-Partition -DriveLetter $l -Size 350MB -EA Stop; 'accepte' } catch { "refuse : $_" } }
  'Resize-Partition 700 Mio' = { param($l) try { Resize-Partition -DriveLetter $l -Size 700MB -EA Stop; 'accepte' } catch { "refuse : $_" } } }
function Ask($l) {
  "  diskpart filesystems : $(Ask-Diskpart $l 'filesystems')"
  "  diskpart shrink querymax : $(Ask-Diskpart $l 'shrink querymax')"
  "  Get-PartitionSupportedSize : $(try { $s = Get-PartitionSupportedSize -DriveLetter $l -EA Stop; "$($s.SizeMin / 1MB) a $($s.SizeMax / 1MB) Mio" } catch { "$_" })" }
function Install { . $PSScriptRoot\guest\install.ps1; Check 'installation, commandes du README' (Steps "$Files\XFS for Windows" 0) 0; Check 'driver' (Get-Service xfsfsd).Status Running }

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
  Install; Title 'NTFS, pour comparer'
  foreach ($k in 'extend', 'shrink') { New-Ntfs "NTFS$k" N; if ($k -eq 'extend') { Ask N; Menu '(N:)' }; "  $k : $(Ask-Diskpart N $(if ($k -eq 'extend') { 'extend size=200' } else { 'shrink desired=150' })), $(Size "NTFS$k")"; Drop "NTFS$k" }
  foreach ($mode in 0, 1, 7, 9, 16, 22) {
    Title "driver, mode $mode (1 : dit oui sans rien faire ; 2 : nom NTFS ; 4 : chiffres de NTFS ; 8 : nom ReFS ; 16 : change vraiment la taille)"
    "  mode : $([Probe]::Mode($mode))"; $l = New-Copy "M$mode"; "  $(Fs $l), $(Files $l)"; [Probe]::Log() | Out-Null
    Ask $l; '  demandes de diskpart et de PowerShell :'; Trace
    if ($mode -in 0, 16, 22) { Menu "(${l}:)"; '  demandes de la fenetre :'; Trace }
    Drop "M$mode"; $n = 0
    foreach ($a in $actions.Keys) { $n++; $k = "M$mode-$n"; $l = New-Copy $k; [Probe]::Log() | Out-Null; "  $a : $(& $actions[$a] $l)"; Start-Sleep 1; Trace
      "    partition $(Size $k), volume $([Probe]::Length("\\.\${l}:")), XFS $((New-Object IO.DriveInfo $l).TotalSize / 1MB) Mio, encore monte : $(Files $l)"
      Drop $k; Disk $k attach; Start-Sleep 3; $l = Letter $k; "    rebranche : $(Size $k), $(Fs $l), XFS $((New-Object IO.DriveInfo $l).TotalSize / 1MB) Mio, $(Files $l), $(State $l)"; "    $(Check-Volume $l)"; Drop $k; Remove-Item "$Files\$k.vhdx" -EA 0 } }
}
function Total($l) { "XFS $([Math]::Round((New-Object IO.DriveInfo $l).TotalSize / 1MB, 1)) Mio, libre $([Math]::Round((New-Object IO.DriveInfo $l).TotalFreeSpace / 1MB, 1))" }
function Part-Of($l) { Get-Partition -DriveLetter $l }
function Again($k) { Drop $k; Disk $k attach | Out-Host; Start-Sleep 3; Letter $k }
if ($Part -eq 'prototype') {
  Install; "  mode : $([Probe]::Mode(16))"
  Title 'agrandir : volume monte, un fichier ouvert'
  $l = New-Copy P1; $v = "\\.\${l}:"; $f = [IO.File]::Create("${l}:\ouvert"); $b = New-Object byte[] 1MB; (New-Object Random 1).NextBytes($b); $f.Write($b, 0, $b.Length)
  "  avant : $(Size P1), $(Total $l)"; "  partition +300 Mio : $([Probe]::Grow((Number P1), (Part-Of $l).PartitionNumber, 300MB))"; $n = (Part-Of $l).Size; "  volume $([Probe]::Length($v))"
  Check 'agrandir XFS' ([Probe]::Extend($v, $n)) 0; "  apres : $(Size P1), $(Total $l)"; $f.Write($b, 0, $b.Length); $f.Flush($true); $f.Close()
  Check 'fichiers' (Files $l) '128 bons sur 128'; Check 'fichier ouvert' (Get-Item "${l}:\ouvert").Length 2097152
  $g = New-Object Random 2; $sums = foreach ($i in 0..149) { $g.NextBytes($b); [IO.File]::WriteAllBytes("${l}:\plus$i", $b + $b); (Get-FileHash "${l}:\plus$i").Hash }
  $l = Again P1; "  rebranche : $(Size P1), $(Total $l)"; Check 'fichiers' (Files $l) '128 bons sur 128'
  Check 'fichiers ecrits dans la nouvelle place' @(0..149 | ? { (Get-FileHash "${l}:\plus$_" -EA 0).Hash -ne $sums[$_] }).Count 0; Check 'etat' (State $l) sain; Check 'verification' (Check-Volume $l) '*ChkdskEx 1 etat 0 *'; Drop P1
  Title 'agrandir un volume plein'
  $l = New-Copy P2; $v = "\\.\${l}:"; $n = 0; try { while ($true) { [IO.File]::WriteAllBytes("${l}:\p$n", $b); $n++ } } catch { "  plein apres $n fichiers : $($_.Exception.InnerException.Message)" }; Remove-Item "${l}:\p$n" -EA 0; try { [IO.File]::WriteAllBytes("${l}:\reste", (New-Object byte[] ((New-Object IO.DriveInfo $l).TotalFreeSpace - 65536))) } catch { "  $_" }
  "  avant : $(Total $l), partition : $([Probe]::Grow((Number P2), (Part-Of $l).PartitionNumber, 300MB))"; Check 'agrandir XFS' ([Probe]::Extend($v, (Part-Of $l).Size)) 0; "  apres : $(Total $l)"
  try { [IO.File]::WriteAllBytes("${l}:\encore", $b); 'OK     ecriture ensuite' } catch { "ECHEC  $_" }; Check 'fichiers' (Files $l) '128 bons sur 128'
  $l = Again P2; Check 'fichiers' (Files $l) '128 bons sur 128'; $h = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b)); Check 'fichiers du remplissage faux' @(0..($n - 1) | ? { (Sha "${l}:\p$_") -ne $h }).Count 0; Check 'verification' (Check-Volume $l) '*ChkdskEx 1 etat 0 *'; Drop P2
  Title 'agrandir par etapes pendant des ecritures'
  $l = New-Copy P3; $v = "\\.\${l}:"; $a = (Part-Of $l).Size; "  partition : $([Probe]::Grow((Number P3), (Part-Of $l).PartitionNumber, 400MB))"
  "  $([Probe]::Busy("${l}:\occupe", $v, $a, (Part-Of $l).Size, 10))"; "  $(Total $l)"; Check 'fichiers' (Files $l) '128 bons sur 128'; $l = Again P3; Check 'fichiers' (Files $l) '128 bons sur 128'; Check 'verification' (Check-Volume $l) '*ChkdskEx 1 etat 0 *'; Drop P3
  Title 'reduire'
  $l = New-Copy P4; $v = "\\.\${l}:"; $least = [Probe]::Least($v); "  avant : $(Total $l), plus petite taille possible : $($least / 1MB) Mio"
  "  demander 300 Mio : $([Probe]::Shrink($v, 300MB))"; Check 'refuse, fichiers' (Files $l) '128 bons sur 128'; "  $(Total $l)"
  $to = $least + 8MB; Check "reduire a $($to / 1MB) Mio" ([Probe]::Shrink($v, $to)) 0; "  $(Total $l)"; $p = Part-Of $l
  "  puis la partition : $([Probe]::Grow((Number P4), $p.PartitionNumber, $to - $p.Size)), $(Size P4)"; Check 'fichiers' (Files $l) '128 bons sur 128'
  $l = Again P4; "  rebranche : $(Size P4), $(Total $l)"; Check 'fichiers' (Files $l) '128 bons sur 128'; Check 'etat' (State $l) sain; Check 'verification' (Check-Volume $l) '*ChkdskEx 1 etat 0 *'; Drop P4
  foreach ($shrink in $false, $true) {
    Title "disque retire pendant l'operation, $(if ($shrink) { 'reduire' } else { 'agrandir' })"
    foreach ($wait in 0, 300, 1000, 2000, 3500, 5000, 8000, 12000, 20000, 40000) { $k = "C$wait$shrink"; $l = New-Copy $k; $v = "\\.\${l}:"
      if ($shrink) { $to = [Probe]::Least($v) + 8MB } else { [Probe]::Grow((Number $k), (Part-Of $l).PartitionNumber, 300MB) | Out-Null; $to = (Part-Of $l).Size }
      $r = [Probe]::Cut($v, $to, $shrink, "$Files\$k.vhdx", $wait); Start-Sleep 1; Disk $k attach; Start-Sleep 3; $l = Letter $k
      "  $wait us : $r ; rebranche : $(Total $l)"; Check '  fichiers' (Files $l) '128 bons sur 128'; Check '  etat' (State $l) sain; Check '  verification' (Check-Volume $l) '*ChkdskEx 1 etat 0 *'; Drop $k; Remove-Item "$Files\$k.vhdx" -EA 0 } }
}
# what the first run left without an answer
if ($Part -eq 'fenetre') {
  $script:pictures = 0; Title 'fenetre, sans driver'
  New-Ntfs NT N; Menu 'TEMOIN' Extend; "  NTFS apres l'assistant : $(Size NT)"; Menu 'TEMOIN' Shrink; "  NTFS apres l'assistant : $(Size NT)"; Drop NT
  $l = New-Copy W0; Menu "(${l}:)" Extend; "  RAW apres l'assistant : $(Size W0)"; Drop W0; Install; $l = Again W0; "  avec le driver : $(Size W0), $(Fs $l), $(Files $l), $(State $l)"; Drop W0
  foreach ($mode in 0, 9, 25, 22) { Title "fenetre, driver, mode $mode"; $k = "W$mode"; "  mode : $([Probe]::Mode($mode))"; $l = New-Copy $k; [Probe]::Log() | Out-Null; "  $(Fs $l)"; Menu "(${l}:)" Extend; Trace; "  apres : $(Size $k), $(Total $l), $(Files $l)"
    if ($mode -eq 22) { Drop $k; $k = 'W22b'; $l = New-Copy $k; Menu "(${l}:)" Shrink; Trace; "  apres : $(Size $k), $(Total $l), $(Files $l)" }
    $l = Again $k; "  rebranche : $(Size $k), $(Total $l), $(Files $l), $(State $l) ; $(Check-Volume $l)"; Drop $k }
  Title 'reduire peu avec les outils de Windows, nom NTFS'; "  mode : $([Probe]::Mode(22))"; $since = Get-Date
  foreach ($a in 'diskpart', 'Resize-Partition') { $k = "R$a"; $l = New-Copy $k; "  possible : $([Probe]::Least("\\.\${l}:") / 1MB) Mio"; [Probe]::Log() | Out-Null
    "  $a : $(if ($a -eq 'diskpart') { Ask-Diskpart $l 'shrink desired=30 minimum=20' } else { try { Resize-Partition -DriveLetter $l -Size 465MB -EA Stop; 'accepte' } catch { "refuse : $_" } })"; Trace; "  apres : $(Size $k), $(Total $l), $(Files $l)"; $l = Again $k; "  rebranche : $(Size $k), $(Total $l), $(Files $l), $(State $l) ; $(Check-Volume $l)"; Drop $k }
  Get-WinEvent -FilterHashtable @{ LogName = 'Application'; StartTime = $since } -EA 0 | ? ProviderName -match 'efrag' | select -First 4 | % { "  journal $($_.Id) : $("$($_.Message)" -replace '\s+', ' ')" }
}
# another name for the service of Disk Management only (64), and shrinking with a bitmap that reaches the end
if ($Part -eq 'nom') {
  $script:pictures = 0; New-Ntfs NT N; Title 'NTFS, pour comparer'; Menu 'TEMOIN' Shrink; "  NTFS apres l'assistant : $(Size NT)"; Drop NT; Install
  function After($k, $l) { Trace; "  apres : $(Size $k), $(Total $l), $(Files $l)"; $l = Again $k; "  rebranche : $(Size $k), $(Total $l), $(Files $l), $(State $l) ; $(Check-Volume $l)"; Drop $k }
  foreach ($c in @(88, 'Extend'), @(86, 'Extend'), @(86, 'Shrink')) { $mode, $what = $c; Title "fenetre, mode $mode, $what"; $k = "Q$mode$what"; "  mode : $([Probe]::Mode($mode))"; $l = New-Copy $k; [Probe]::Log() | Out-Null
    "  nom pour les autres programmes : $((New-Object IO.DriveInfo $l).DriveFormat), Get-Volume $(Fs $l) ; possible : $([Probe]::Least("\\.\${l}:") / 1MB) Mio"; Menu "(${l}:)" $what; After $k $l }
  foreach ($c in @(86, 'diskpart'), @(88, 'diskpart extend'), @(22, 'Resize-Partition')) { $mode, $a = $c; Title "$a, mode $mode"; $k = "R$($a -replace ' ')"; "  mode : $([Probe]::Mode($mode))"; $l = New-Copy $k; [Probe]::Log() | Out-Null
    if ($a -eq 'diskpart') { "  querymax : $(Ask-Diskpart $l 'shrink querymax')" }
    "  $a : $(if ($a -eq 'diskpart') { Ask-Diskpart $l 'shrink desired=30 minimum=20' } elseif ($a -eq 'diskpart extend') { Ask-Diskpart $l 'extend size=200' } else { try { Resize-Partition -DriveLetter $l -Size 465MB -EA Stop; 'accepte' } catch { "refuse : $_" } })"; After $k $l }
  Get-WinEvent -FilterHashtable @{ LogName = 'Application'; StartTime = $begin } -EA 0 | ? ProviderName -match 'efrag' | select -First 8 | % { "  journal $($_.Id) : $("$($_.Message)" -replace '\s+', ' ')" }
}
# shrinking only, on a machine where the services of Windows have not seen the name XFS yet
if ($Part -eq 'reduire22' -or $Part -eq 'reduire214') {
  $mode = [int]($Part -replace '\D'); $script:pictures = 0; Install; "  mode : $([Probe]::Mode($mode))"
  foreach ($a in 'querymax', 'diskpart', 'Resize-Partition', 'fenetre') { Title "$a, mode $mode"; $k = "R$a"; $l = New-Copy $k; [Probe]::Log() | Out-Null; "  possible : $([Probe]::Least("\\.\${l}:") / 1MB) Mio, nom $((New-Object IO.DriveInfo $l).DriveFormat)"
    switch ($a) { 'querymax' { "  $(Ask-Diskpart $l 'shrink querymax')" } 'diskpart' { "  $(Ask-Diskpart $l 'shrink desired=30 minimum=20')" } 'fenetre' { Menu "(${l}:)" Shrink }
      default { "  $(try { Resize-Partition -DriveLetter $l -Size 465MB -EA Stop; 'accepte' } catch { "refuse : $_" })" } }
    Trace; "  apres : $(Size $k), $(Total $l), $(Files $l)"; $l = Again $k; "  rebranche : $(Size $k), $(Total $l), $(Files $l), $(State $l) ; $(Check-Volume $l)"; Drop $k }
  Get-WinEvent -FilterHashtable @{ LogName = 'Application'; StartTime = $begin } -EA 0 | ? ProviderName -match 'efrag' | select -First 8 | % { "  journal $($_.Id) : $("$($_.Message)" -replace '\s+', ' ')" }
}
if ($Part -eq 'coupures') {
  Install; "  mode : $([Probe]::Mode(16))"
  foreach ($t in 1..2) { Title "agrandir un volume plein, puis rebrancher ($t)"; $k = "PL$t"; $b = New-Object byte[] 1MB; (New-Object Random $t).NextBytes($b)
    $l = New-Copy $k; $n = 0; try { while ($true) { [IO.File]::WriteAllBytes("${l}:\p$n", $b); $n++ } } catch { }; Remove-Item "${l}:\p$n" -EA 0; "  $n fichiers, $(Total $l), partition : $([Probe]::Grow((Number $k), (Part-Of $l).PartitionNumber, 300MB))"
    Check 'agrandir XFS' ([Probe]::Extend("\\.\${l}:", (Part-Of $l).Size)) 0; [IO.File]::WriteAllBytes("${l}:\encore", $b); $l = Again $k; "  rebranche en ${l}: : $(Total $l)"; Check 'fichiers' (Files $l) '128 bons sur 128'
    $h = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b)); Check 'fichiers du remplissage faux' @(0..($n - 1) | ? { (Sha "${l}:\p$_") -ne $h }).Count 0; Check 'verification' (Check-Volume $l) '*ChkdskEx 1 etat 0 *'; Drop $k; Remove-Item "$Files\$k.vhdx" -EA 0 }
  Title 'agrandir par etapes pendant des ecritures'
  $l = New-Copy P3; $v = "\\.\${l}:"; $a = (Part-Of $l).Size; "  partition : $([Probe]::Grow((Number P3), (Part-Of $l).PartitionNumber, 400MB))"
  "  $([Probe]::Busy("${l}:\occupe", $v, $a, (Part-Of $l).Size, 10))"; $l = Again P3; "  rebranche en ${l}: : $(Total $l)"; Check 'fichiers' (Files $l) '128 bons sur 128'; Check 'verification' (Check-Volume $l) '*ChkdskEx 1 etat 0 *'; Drop P3
  "  mode : $([Probe]::Mode(48))"
  foreach ($shrink in $false, $true) { $during = $old = $new = 0
    Title "disque retire pendant l'operation ralentie, $(if ($shrink) { 'reduire' } else { 'agrandir' })"; $whole = 0
    foreach ($i in -1..13) { $k = "L$i$shrink"; $l = New-Copy $k; $v = "\\.\${l}:"
      if ($shrink) { $to = [Probe]::Least($v) + 8MB } else { [Probe]::Grow((Number $k), (Part-Of $l).PartitionNumber, 300MB) | Out-Null; $to = (Part-Of $l).Size }
      if ($i -lt 0) { $w = [Diagnostics.Stopwatch]::StartNew(); $r = if ($shrink) { [Probe]::Shrink($v, $to) } else { [Probe]::Extend($v, $to) }; $whole = $w.ElapsedMilliseconds; "  sans retrait : $r en $whole ms"; Drop $k; Remove-Item "$Files\$k.vhdx" -EA 0; continue }
      $wait = [int]($whole * 1000 * $i / 14); $r = [Probe]::Cut($v, $to, $shrink, "$Files\$k.vhdx", $wait); Start-Sleep 1; if ($r -notmatch 'reponse (commit )?0 en') { $during++ }; Disk $k attach | Out-Host; Start-Sleep 3; $l = Letter $k
      $size = (New-Object IO.DriveInfo $l).TotalSize / 1MB; if ([Math]::Abs($size - 436) -lt 1) { $old++ } else { $new++ }
      "  $([int]($wait / 1000)) ms : $r ; rebranche : $(Total $l)"; Check '  fichiers' (Files $l) '128 bons sur 128'; Check '  etat' (State $l) sain; Check '  verification' (Check-Volume $l) '*ChkdskEx 1 etat 0 *'; Drop $k; Remove-Item "$Files\$k.vhdx" -EA 0 }
    "  BILAN $(if ($shrink) { 'reduire' } else { 'agrandir' }) : $during retraits pendant l'operation ; ensuite $old volumes a l'ancienne taille, $new a la nouvelle" }
}
if ($Part -eq 'chiffre') {
  Install; $pass = 'essai-xfs-essai-xfs-essai'; $secret = ConvertTo-SecureString $pass -AsPlainText -Force
  $b = New-Object byte[] 2MB
  function Fill-V { $g = New-Object Random 3; $script:sums = foreach ($i in 0..99) { $g.NextBytes($b); [IO.File]::WriteAllBytes("V:\$i", $b); (Get-FileHash "V:\$i").Hash } }
  function Wrong-V { $n = 0; foreach ($i in 0..99) { if ((Get-FileHash "V:\$i" -EA 0).Hash -ne $script:sums[$i]) { $n++ } }; $n }
  function Format-V { "  formatage : $(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' BIT 4096 1 2>&1)"; Start-Sleep 2 }
  foreach ($how in 'XFS agrandir', 'XFS bitmap agrandir') {
    Title "BitLocker, $how"; $k = "B$($how -replace ' ')"; "  mode : $([Probe]::Mode($(if ($how -like '*nom*') { 22 } elseif ($how -like '*bitmap*') { 20 } else { 16 })))"; New-Ntfs $k V
    Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly -WarningAction SilentlyContinue | Out-Null
    foreach ($i in 1..60) { $s = "$((Get-BitLockerVolume V:).VolumeStatus)"; if ($s -like 'FullyEncrypted*') { break }; Start-Sleep 2 }; "  $s"; if ($s -notlike 'Fully*') { Drop $k; continue }
    if ($how -like 'XFS*') { Format-V }; Fill-V; $v = '\\.\V:'; $p = Part-Of V; $disk = Number $k; "  avant : partition $($p.Size / 1MB) Mio, volume $([Probe]::Length($v)), $(Total V)"; [Probe]::Log() | Out-Null
    switch ($how -replace 'bitmap ') {
      'NTFS shrink' { "  diskpart : $(Ask-Diskpart V 'shrink desired=100')" }
      'XFS agrandir' { "  partition : $([Probe]::Grow($disk, $p.PartitionNumber, 300MB)), volume $([Probe]::Length($v))"; $to = (Part-Of V).Size; $len = [double](([Probe]::Length($v)) -replace ' Mio').Replace(',', '.') * 1MB; Check 'agrandir XFS' ([Probe]::Extend($v, [long]$len)) 0 }
      'XFS reduire' { $to = [Probe]::Least($v) + 8MB; Check "reduire a $($to / 1MB) Mio" ([Probe]::Shrink($v, $to)) 0; "  partition : $([Probe]::Grow($disk, $p.PartitionNumber, $to - $p.Size))" }
      default { "  diskpart : $(Ask-Diskpart V 'extend size=200')" } }
    Trace; "  apres : partition $((Part-Of V).Size / 1MB) Mio, volume $([Probe]::Length($v)), $(Fs V), $(Total V)"; Check 'fichiers abimes' (Wrong-V) 0
    Lock-BitLocker V: -ForceDismount | Out-Null; $u = Unlock-BitLocker V: -Password $secret; Start-Sleep 2
    "  verrouille puis deverrouille : $($u.LockStatus), $($u.VolumeStatus), $(Fs V), $(Total V), $(fsutil fsinfo volumeinfo V: | Select-String 'Read')"; Check 'fichiers abimes' (Wrong-V) 0; if ("$($u.VolumeStatus)" -match 'Suspended') { "  manage-bde -resume : $((manage-bde -resume V: | select -Last 2) -join ' ')"; foreach ($i in 1..60) { $s = Get-BitLockerVolume V:; if ("$($s.VolumeStatus)" -like 'Fully*') { break }; Start-Sleep 2 }; "  ensuite : $($s.VolumeStatus), $($s.EncryptionPercentage) %"; Trace; Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $begin } -EA 0 | ? ProviderName -match 'BitLocker|FVE' | select -First 5 | % { "  journal $($_.Id) : $("$($_.Message)" -replace '\s+', ' ')" }; Check 'fichiers abimes' (Wrong-V) 0 }; if ($how -like 'XFS*') { Check 'verification' (Check-Volume V) '*ChkdskEx 1 etat 0 *' }; Drop $k; Remove-Item "$Files\$k.vhdx" -EA 0 }
  Title 'VeraCrypt'; "  mode : $([Probe]::Mode(16))"
  $p = Start-Process msiexec -ArgumentList "/i `"$VeraCrypt`" /qn /norestart ACCEPTLICENSE=YES" -Wait -PassThru; $vc = "$env:ProgramFiles\VeraCrypt"; "  installe : $($p.ExitCode)"
  function Vc { $p = Start-Process $args[0] $args[1] -PassThru; if (!$p.WaitForExit(90000)) { $p.Kill(); 'sans fin' } else { $p.ExitCode } }
  $open = "/volume `"$Files\coffre.hc`" /letter V /password $pass /hash sha512 /pim 1 /quit /silent"; $close = '/unmount V /quit /silent'
  "  creation : $(Vc "$vc\VeraCrypt Format.exe" "/create $Files\coffre.hc /size 400M /password $pass /encryption AES /hash sha512 /filesystem None /pim 1 /silent")"
  Check 'deverrouille' (Vc "$vc\VeraCrypt.exe" $open) 0; Format-V; Fill-V; $v = '\\.\V:'; "  avant : volume $([Probe]::Length($v)), $(Total V)"; Check 'verrouille' (Vc "$vc\VeraCrypt.exe" $close) 0
  $e = Start-Process "$vc\VeraCryptExpander.exe" -PassThru; "  VeraCryptExpander : $([Expander]::Run($e.Id, "$Files\coffre.hc", $pass, '600'))"; if (!$e.HasExited) { Picture expander; $e.Kill() }; "  fichier : $((Get-Item $Files\coffre.hc).Length / 1MB) Mio"
  Check 'deverrouille' (Vc "$vc\VeraCrypt.exe" $open) 0; Start-Sleep 1; "  volume $([Probe]::Length($v)), $(Total V)"; Check 'fichiers abimes' (Wrong-V) 0
  $len = [long]([double](([Probe]::Length($v)) -replace ' Mio').Replace(',', '.') * 1MB); Check 'agrandir XFS' ([Probe]::Extend($v, $len)) 0; "  apres : $(Total V)"; Check 'fichiers abimes' (Wrong-V) 0
  Check 'verrouille' (Vc "$vc\VeraCrypt.exe" $close) 0; Check 'deverrouille' (Vc "$vc\VeraCrypt.exe" $open) 0; Start-Sleep 1; "  $(Total V)"; Check 'fichiers abimes' (Wrong-V) 0; Check 'verification' (Check-Volume V) '*ChkdskEx 1 etat 0 *'
  Check 'reduire XFS seul' ([Probe]::Shrink($v, [Probe]::Least($v) + 8MB)) 0; "  $(Total V)"; Check 'fichiers abimes' (Wrong-V) 0; Check 'verrouille' (Vc "$vc\VeraCrypt.exe" $close) 0
}
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"; exit 0
