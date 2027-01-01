# The size of an XFS volume changed by the tools of Windows, by VeraCrypt, and under BitLocker, on a
# disposable machine in test mode, with the driver of tests/vm/probe.patch.
#   volume_resize.ps1 -Files directory -Part outils|chiffre|veracrypt|suite|memoire|refus -VeraCrypt msi
param($Files, $Part, $VeraCrypt)
$source = Get-Content -Raw $PSScriptRoot\volume_tools.ps1
. ([scriptblock]::Create($source.Substring(0, $source.IndexOf('. $PSScriptRoot\guest\install.ps1'))))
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
  // hides XFS from BitLocker as xfsbitlocker.exe does, for as long as the handle is open
  static SafeFileHandle hidden;
  public static string Hide(string v) { int n; hidden = CreateFileW(v, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); if (hidden.IsInvalid) return "ouverture " + Marshal.GetLastWin32Error();
    return DeviceIoControl(hidden, 0x9FD70, BitConverter.GetBytes(1), 4, new byte[4], 4, out n, IntPtr.Zero) ? "0" : "" + Marshal.GetLastWin32Error(); }
  public static void Show() { hidden.Close(); }
  // pages of 4 KiB of the disk that contain a text in clear
  public static string Clear(string disk, long from, long to, string text) { long pages = 0, first = -1; int n; var want = Encoding.ASCII.GetBytes(text); var b = new byte[1 << 20];
    using (var h = CreateFileW(disk, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) using (var f = new FileStream(h, FileAccess.Read, 1)) { f.Position = from;
      for (; from < to; from += n) { n = f.Read(b, 0, (int)Math.Min(b.Length, to - from)); if (n <= 0) break; for (int i = 0; i + 4096 <= n; i += 4096) { int j = 0; while (j < want.Length && b[i + j] == want[j]) j++; if (j == want.Length) { pages++; if (first < 0) first = from + i; } } } }
    return pages + " pages en clair" + (first < 0 ? "" : ", la premiere a " + first); }
  // a file whose pages all start with this text
  public static void Mark(string file, long bytes, string text) { var p = new byte[1 << 20]; var t = Encoding.ASCII.GetBytes(text); for (int i = 0; i < p.Length; i += 4096) t.CopyTo(p, i); using (var f = File.Create(file)) { for (long d = 0; d < bytes; d += p.Length) f.Write(p, 0, p.Length); f.Flush(true); } }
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
# the name given to each service: only defragsvc and vds get NTFS
function Names($text) { $names = @{}; foreach ($m in [regex]::Matches($text, '(?m)^(\S+) info 05 (\w+) pid (\w+)')) { $id = [Convert]::ToInt32($m.Groups[3].Value, 16)
    $s = @(Get-CimInstance Win32_Service -Filter "ProcessId=$id" -EA 0 | % Name) -join '+'; $names["$($m.Groups[1].Value) [$s] = $($m.Groups[2].Value)"]++ }
  foreach ($k in $names.Keys) { "    nom : $k x$($names[$k])"; if ($k -match '\[(.+)\] = NTFS' -and $Matches[1] -notin 'vds', 'defragsvc') { Check '  service qui voit NTFS' $Matches[1] 'vds ou defragsvc' } } }
function Trace($all) { $text = [Probe]::Log(); Names $text; $o = @($text -split "`n" | ? { $_ -match '^ fsctl' }); if ($o) { "    noyau, dans l'ordre : $(($o | select -Last 25 | % { $_.Trim() -replace 'fsctl 000|noyau ' }) -join ' ; ')" }; $t = $text -split "`n" | ? { $_ -and $_ -notmatch '^(powershell|pwsh)' -or $_ -match '900f0|901b0|90064' }
  $t | ? { ($all -or $_ -match 'fsctl|ioctl 0007c|ioctl 0056') -and $_ -notmatch '^xfsdefrag' } | group | select -First 70 | % { "    $($_.Count) x $($_.Name)" } }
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

function Ask($l) {
  "  diskpart filesystems : $(Ask-Diskpart $l 'filesystems')"
  "  diskpart shrink querymax : $(Ask-Diskpart $l 'shrink querymax')"
  "  Get-PartitionSupportedSize : $(try { $s = Get-PartitionSupportedSize -DriveLetter $l -EA Stop; "$($s.SizeMin / 1MB) a $($s.SizeMax / 1MB) Mio" } catch { "$_" })" }
function Install { if ((Get-Service xfsfsd -EA 0).Status -eq 'Running') { return }; . $PSScriptRoot\guest\install.ps1; Check 'installation, commandes du README' (Steps "$Files\XFS for Windows" 0) 0; Check 'driver' (Get-Service xfsfsd).Status Running }


function Total($l) { "XFS $([Math]::Round((New-Object IO.DriveInfo $l).TotalSize / 1MB, 1)) Mio, libre $([Math]::Round((New-Object IO.DriveInfo $l).TotalFreeSpace / 1MB, 1))" }
function Part-Of($l) { Get-Partition -DriveLetter $l }
function Again($k) { Drop $k; Disk $k attach | Out-Host; Start-Sleep 3; Letter $k }
$good = '128 bons sur 128'; $sound = '*ChkdskEx 1 etat 0 *'
# after an operation: the files, then again once the disk was connected again
function After($k, $l, $from, $to) { Start-Sleep 1; Trace; $size = (Part-Of $l).Size / 1MB; "  apres : $(Size $k), $(Total $l)"; Check 'taille' ($size -ge $from -and $size -le $to) True
  Check 'XFS suit la partition' ([Math]::Abs((New-Object IO.DriveInfo $l).TotalSize / 1MB - $size) -lt 80) True; Check 'fichiers' (Files $l) $good; try { [IO.File]::WriteAllBytes("${l}:\apres", (New-Object byte[] 5MB)) } catch { Check 'ecriture' "$_" non }
  $l = Again $k; "  rebranche : $(Size $k), $(Total $l)"; Check 'fichiers' (Files $l) $good; Check 'etat' (State $l) sain; Check 'verification' (Check-Volume $l) $sound }
function Resize($l, $size) { try { Resize-Partition -DriveLetter $l -Size $size -EA Stop; 'accepte' } catch { "refuse : $_" } }
function Least($l) { try { (Get-PartitionSupportedSize -DriveLetter $l -EA Stop).SizeMin } catch { "$_" } }

if ($Part -eq 'outils') {
  $script:pictures = 0; Install; [Probe]::Log() | Out-Null
  $l = New-Copy A0; "  lettre $l, nom pour les programmes : $((New-Object IO.DriveInfo $l).DriveFormat)"; Ask $l; Trace; Drop A0
  $tests = [ordered]@{
    'diskpart extend' = @({ param($l) Ask-Diskpart $l 'extend size=200' }, 699, 701)
    'diskpart shrink' = @({ param($l) Ask-Diskpart $l 'shrink desired=80' }, 419, 421)
    'diskpart, le plus possible' = @({ param($l) Ask-Diskpart $l 'shrink' }, 250, 450)
    'agrandir puis reduire' = @({ param($l) "$(Ask-Diskpart $l 'extend') ; $(Ask-Diskpart $l 'shrink desired=400')" }, 595, 601)
    'fenetre, agrandir' = @({ param($l) Menu "(${l}:)" Extend }, 501, 1000)
    'fenetre, reduire' = @({ param($l) Menu "(${l}:)" Shrink }, 250, 499) }
  $keep = New-Item -ItemType Directory -Force "$Files\relire"
  foreach ($t in $tests.Keys) { Title $t; $n++; $k = "T$n"; $l = New-Copy $k; [Probe]::Log() | Out-Null; & $tests[$t][0] $l | % { "  $_" }; After $k $l $tests[$t][1] $tests[$t][2]; Drop $k
    if ($n -in 2, 4) { Move-Item "$Files\$k.vhdx" $keep } else { Remove-Item "$Files\$k.vhdx" -EA 0 } }
  Title 'refus : plus petit que les donnees'; $l = New-Copy N1; "  diskpart : $(Ask-Diskpart $l 'shrink desired=400 minimum=400')"; "  PowerShell, nom XFS : $(Resize $l 700MB)"; "  le driver seul : $([Probe]::Shrink("\\.\${l}:", 100MB))"
  Check 'taille inchangee' (Size N1) '500 Mio'; Check 'fichiers' (Files $l) $good; Drop N1
  Title 'reduire et agrandir pendant des ecritures'; $l = New-Copy E1
  $job = Start-Job { param($d) mkdir $d | Out-Null; $i = 0; $r = New-Object Random 5; $end = (Get-Date).AddSeconds(60); while ((Get-Date) -lt $end) { $b = New-Object byte[] ($r.Next(1, 300000)); $r.NextBytes($b); $f = "$d\$($i % 150)"; [IO.File]::WriteAllBytes($f, $b); $s = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b)); if ($i % 3 -eq 0) { Remove-Item $f; $s = '' }; "$f $s"; $i++ } } -ArgumentList "${l}:\occupe"
  Start-Sleep 5; foreach ($s in 'shrink desired=60', 'extend', 'shrink desired=450', 'extend size=200', 'shrink desired=250') { "  $s : $(Ask-Diskpart $l $s), $(Total $l)" }
  $o = @($job | Wait-Job | Receive-Job); $last = @{}; foreach ($x in $o) { $f, $s = $x -split ' '; $last[$f] = $s }; "  $($o.Count) ecritures"
  function Bad { @($last.Keys | ? { if ($last[$_]) { !(Test-Path $_) -or (Sha $_) -ne $last[$_] } else { Test-Path $_ } }).Count }
  Check 'fichiers ecrits pendant, faux' (Bad) 0; Check 'fichiers' (Files $l) $good; $l2 = Again E1; if ($l2 -ne $l) { "  lettre $l2" } else { Check 'faux apres rebranchement' (Bad) 0 }; Check 'fichiers' (Files $l2) $good; Check 'verification' (Check-Volume $l2) $sound; Drop E1
  Title 'optimisation demandee a Windows'; $l = New-Copy O1; Start-Sleep 130; [Probe]::Log() | Out-Null
  foreach ($a in '/L', '/O', '/D', '/X', '/A') { $o = defrag.exe "${l}:" $a 2>&1; "  defrag $a : $LASTEXITCODE, $(@($o | ? { "$_".Trim() } | select -Last 4) -join ' | ')"; Check '  fichiers' (Files $l) $good }
  "  Optimize-Volume : $(try { Optimize-Volume -DriveLetter $l -ReTrim -EA Stop; 'accepte' } catch { "$_" })"; Trace $true; $l = Again O1; Check 'fichiers' (Files $l) $good; Check 'verification' (Check-Volume $l) $sound; Drop O1
  Get-WinEvent -FilterHashtable @{ LogName = 'Application', 'System'; StartTime = $begin } -EA 0 | ? { $_.ProviderName -match 'efrag|Virtual Disk|xfs' } | select -First 12 | % { "  journal $($_.ProviderName) $($_.Id) : $("$($_.Message)" -replace '\s+', ' ')" }
}
$pass = 'essai-xfs-essai-xfs-essai'; $secret = ConvertTo-SecureString $pass -AsPlainText -Force; $v = '\\.\V:'; $b = New-Object byte[] 2MB
function Fill-V { $g = New-Object Random 3; $script:sums = foreach ($i in 0..99) { $g.NextBytes($b); [IO.File]::WriteAllBytes("V:\$i", $b); (Get-FileHash "V:\$i").Hash } }
function Wrong-V { $n = 0; foreach ($i in 0..99) { if ((Get-FileHash "V:\$i" -EA 0).Hash -ne $script:sums[$i]) { $n++ } }; $n }
function Format-V { "  formatage : $(& $Files\volfmt_test.exe "$env:ProgramFiles\XFS for Windows\xfsfmt.dll" '\??\V:' BIT 4096 1 2>&1)"; Start-Sleep 2 }
if ($Part -eq 'chiffre') {
  Install
  function Status { $s = Get-BitLockerVolume V: -EA 0; "$($s.VolumeStatus) $($s.ProtectionStatus) $($s.EncryptionPercentage) %" }
  function Zones { [Raw]::Places("\\.\PhysicalDrive$(Number $k)", (Part-Of V).Offset) }
  function Wait-Full { foreach ($i in 1..60) { $s = Status; if ($s -like 'FullyEncrypted*') { break }; if ($s -like '*Suspended*' -or $s -like '*Paused*') { Start-Sleep 3; $s = Status; if ($i -gt 5) { break } }; Start-Sleep 1 }; $s }
  function In-Clear($what) { $p = Part-Of V; [Probe]::Mark("V:\$what", [Math]::Max(1MB, (New-Object IO.DriveInfo V).TotalFreeSpace - 10MB), "CLAIR-$what"); Write-VolumeCache V; $d = "\\.\PhysicalDrive$(Number $k)"
    Check "$what, sur le disque physique" ([Probe]::Clear($d, $p.Offset, $p.Offset + $p.Size, "CLAIR-$what")) '0 pages en clair'; Check "$what, dans le volume" ([Probe]::Clear($v, 0, $p.Size, "CLAIR-$what")) '[1-9]*'; Remove-Item "V:\$what" }
  function Unlocks { Lock-BitLocker V: -ForceDismount | Out-Null; $u = Unlock-BitLocker V: -Password $secret; Start-Sleep 2; Check 'mot de passe' "$($u.LockStatus), abimes $(Wrong-V)" 'Unlocked, abimes 0'
    Lock-BitLocker V: -ForceDismount | Out-Null; $u = Unlock-BitLocker V: -RecoveryPassword $script:key; Start-Sleep 2; Check 'cle de recuperation' "$($u.LockStatus), abimes $(Wrong-V)" 'Unlocked, abimes 0'
    Drop $k; Disk $k attach | Out-Host; Start-Sleep 3; $u = Unlock-BitLocker V: -RecoveryPassword $script:key; Start-Sleep 2; Check 'rebranche, cle de recuperation' "$($u.LockStatus), abimes $(Wrong-V)" 'Unlocked, abimes 0'; "  $(Status), $(Fs V), $(Total V)"; Check 'verification' (Check-Volume V) $sound }
  # until not one more byte is accepted
  function Fill-Up { $z = New-Object byte[] 1MB; $f = [IO.File]::Create('V:\plein'); foreach ($size in 1MB, 64KB, 4KB) { try { while ($f.Length -lt 2GB) { $f.Write($z, 0, $size); $f.Flush($true) } } catch { } }; try { $f.Dispose() } catch { }; $n = 0; try { while ($n -lt 3000) { [IO.File]::WriteAllBytes("V:\petit$n", (New-Object byte[] 4096)); $n++ } } catch { }; Write-VolumeCache V -EA 0
    "  rempli : $((Get-Item V:\plein).Length / 1MB) Mio, $n petits fichiers, $(Total V)"; $t = Get-Date; Lock-BitLocker V: -ForceDismount | Out-Null; $a = (Get-Date) - $t; $null = Unlock-BitLocker V: -Password $secret; "  plein : verrouille en $([Math]::Round($a.TotalSeconds, 1)) s, les deux en $([Math]::Round(((Get-Date) - $t).TotalSeconds, 1)) s"; Trace $true }
  foreach ($how in 'agrandir', 'agrandir, plein', 'agrandir deux fois', 'agrandir, tout chiffre', 'reduire', 'reduire puis agrandir') {
    Title "BitLocker, $how"; $k = "B$($how -replace '[ ,]')"; New-Ntfs $k V
    Enable-BitLocker V: -EncryptionMethod XtsAes128 -PasswordProtector -Password $secret -UsedSpaceOnly:($how -notlike '*tout*') -WarningAction SilentlyContinue | Out-Null
    $script:key = (Add-BitLockerKeyProtector V: -RecoveryPasswordProtector -WarningAction SilentlyContinue).KeyProtector | ? RecoveryPassword | select -First 1 -Expand RecoveryPassword
    Check 'chiffre' (Wait-Full) 'FullyEncrypted On*'; Format-V; Fill-V; "  avant : $(Size $k), $(Total V), zones $(Zones)"; if ($how -like '*plein') { Fill-Up } else { In-Clear AVANT }; $zones = Zones; [Probe]::Log() | Out-Null
    if ($how -like 'reduire*') { "  possible : $(Least V)"; "  diskpart : $(Ask-Diskpart V 'shrink desired=150 minimum=50')" }
    if ($how -like '*deux fois') { "  diskpart : $(Ask-Diskpart V 'extend size=100')" }
    if ($how -like '*agrandir*') { "  diskpart : $(Ask-Diskpart V 'extend size=300')"; $w = 0; while ($w -lt 140 -and (New-Object IO.DriveInfo V).TotalSize -lt (Part-Of V).Size - 80MB) { Start-Sleep 1; $w++ }; Check 'XFS suit la partition' ($w -lt 140) True; "  apres $w s" }
    Trace $true; "  apres : $(Size $k), volume $([Probe]::Length($v)), $(Fs V), $(Total V), $(Status)"; $s = Wait-Full; "  $s"
    if ($s -notlike 'Fully*') { "  manage-bde -resume : $((manage-bde -resume V: | select -Last 2) -join ' ')"; $s = Wait-Full; "  $s"; Trace $true
      Get-WinEvent -FilterHashtable @{ LogName = 'System', 'Microsoft-Windows-BitLocker/BitLocker Management'; StartTime = $begin } -EA 0 | ? ProviderName -match 'BitLocker|FVE' | select -First 5 | % { "  journal $($_.Id) : $("$($_.Message)" -replace '\s+', ' ')" } }
    Check 'protection' $s 'FullyEncrypted On*'; Check 'fichiers abimes' (Wrong-V) 0; "  zones $(Zones)"; if ($how -eq 'reduire') { Check 'zones' (Zones) $zones }; In-Clear APRES; Unlocks; Check 'protection' (Status) 'FullyEncrypted On*'; In-Clear ENSUITE; Drop $k }
}
if ($Part -eq 'veracrypt') {
  Install; $p = Start-Process msiexec -ArgumentList "/i `"$VeraCrypt`" /qn /norestart ACCEPTLICENSE=YES" -Wait -PassThru; $vc = "$env:ProgramFiles\VeraCrypt"; "  installe : $($p.ExitCode)"
  function Vc { $p = Start-Process $args[0] $args[1] -PassThru; if (!$p.WaitForExit(90000)) { $p.Kill(); 'sans fin' } else { $p.ExitCode } }
  $open = "/volume `"$Files\coffre.hc`" /letter V /password $pass /hash sha512 /pim 1 /quit /silent"; $close = '/unmount V /quit /silent'
  "  creation : $(Vc "$vc\VeraCrypt Format.exe" "/create $Files\coffre.hc /size 400M /password $pass /encryption AES /hash sha512 /filesystem None /pim 1 /silent")"
  Check 'deverrouille' (Vc "$vc\VeraCrypt.exe" $open) 0; Format-V; Fill-V; "  avant : volume $([Probe]::Length($v)), $(Total V)"; Check 'verrouille' (Vc "$vc\VeraCrypt.exe" $close) 0
  [Probe]::Log() | Out-Null; $e = Start-Process "$vc\VeraCryptExpander.exe" -PassThru; $r = [Expander]::Run($e.Id, "$Files\coffre.hc", $pass, '600'); Check 'VeraCryptExpander' $r '*fin :*'; if (!$e.HasExited) { Picture expander; $e.Kill() }; Trace $true; "  fichier : $((Get-Item $Files\coffre.hc).Length / 1MB) Mio"
  Check 'deverrouille' (Vc "$vc\VeraCrypt.exe" $open) 0; Start-Sleep 1; "  volume $([Probe]::Length($v)), $(Total V)"; Check 'XFS agrandi par VeraCrypt' ((New-Object IO.DriveInfo V).TotalSize -gt 500MB) True; Check 'fichiers abimes' (Wrong-V) 0
  Check 'verrouille' (Vc "$vc\VeraCrypt.exe" $close) 0; Check 'deverrouille' (Vc "$vc\VeraCrypt.exe" $open) 0; Start-Sleep 1; Check 'fichiers abimes' (Wrong-V) 0; Check 'verification' (Check-Volume V) $sound; Check 'verrouille' (Vc "$vc\VeraCrypt.exe" $close) 0
}
# two volumes made smaller one right after the other, XFS then NTFS: does Windows itself refuse the second one?
if ($Part -eq 'suite') {
  Install; $a = New-Copy SA; $c = New-Copy SB; New-Ntfs SC V; New-Ntfs SD W; $tally = @{}
  foreach ($pair in @("$a", "$c", 'XFS'), @('V', 'W', 'NTFS'), @("$a", 'V', 'XFS puis NTFS'), @('V', "$a", 'NTFS puis XFS')) { foreach ($wait in 0, 2, 10, 60) { foreach ($i in 1..3) {
    if ($wait -eq 60 -and $i -gt 1) { continue }
    Title "$($pair[2]), $wait s entre les deux, tour $i"; [Probe]::Log() | Out-Null
    foreach ($j in 0, 1) { if ($j) { Start-Sleep $wait }; $t = Get-Date; $r = Ask-Diskpart $pair[$j] 'shrink desired=60'; "  $($pair[$j]) : $r ; $([Math]::Round(((Get-Date) - $t).TotalSeconds, 1)) s ; defragsvc $((Get-Service defragsvc).Status), vds $((Get-Service vds).Status)"
      $tally["$($pair[2]), $wait s, volume $($j + 1), code $(($r -split ' ')[0])"]++; if ($r -notlike '0 :*') { Trace $true; Get-WinEvent -FilterHashtable @{ LogName = 'Application', 'System'; StartTime = $t } -EA 0 | select -First 6 | % { "    journal $($_.ProviderName) $($_.Id) : $("$($_.Message)" -replace '\s+', ' ')" } } }
    Start-Sleep 15; foreach ($l in $pair[0], $pair[1]) { "  extend $l : $(Ask-Diskpart $l 'extend')"; Start-Sleep 5 } } } }
  Title 'bilan'; $tally.Keys | sort | % { "  $($tally[$_]) x $_" }; foreach ($l in $a, $c) { Check 'fichiers' (Files $l) $good; Check 'verification' (Check-Volume $l) $sound }
}
# Driver Verifier refuses memory at random while the size changes: refused, or done, but nothing lost (Windows Server 2022 only, see starved.ps1)
if ($Part -eq 'memoire') {
  verifier /volatile /flags 0x0 /adddriver xfsfsd.sys | Out-Host; Install; $l = New-Copy M0; $v = "\\.\${l}:"; $r = New-Object Random 7
  $up = ((Get-Date) - (Get-CimInstance Win32_OperatingSystem).LastBootUpTime).TotalSeconds; if ($up -lt 510) { Start-Sleep (510 - $up) }	# nothing is refused before
  $can = "$(verifier /volatile /faults 100)" -notmatch 'not supported'; verifier /volatile /flags 0x0 | Out-Null; if (!$can) { '  ce Windows ne sait pas refuser la memoire sans redemarrage : suite sans refus' }
  foreach ($chance in 0, 100, 600, 2500) { Title "changer la taille, refus : $chance sur 10000"; $tally = @{}; $odd = @()
    if ($can -and $chance) { verifier /volatile /faults $chance | Out-Null; Start-Sleep 1 }
    foreach ($i in 1..40) { $b = New-Object byte[] ($r.Next(1, 3000000)); $r.NextBytes($b); try { [IO.File]::WriteAllBytes("${l}:\m$($i % 12)", $b) } catch { $tally['ecriture refusee']++ }
      foreach ($try in @('reduire', [Probe]::Shrink($v, $r.Next(300, 480) * 1MB)), @('agrandir', [Probe]::Extend($v, 500MB))) { $tally["$($try[0]) $($try[1])"]++; if (($try[1] -split ' ')[-1] -notin '0', '8', '14', '87', '112', '1450', '1455') { $odd += "$i $($try -join ' ')" } } }
    $seen = "$((verifier /query | ? { $_ -match 'njected' }) -replace '\s+', ' ')"; verifier /volatile /flags 0x0 | Out-Null; Start-Sleep 1
    "  $(@($tally.Keys | sort | % { "$($tally[$_]) x $_" }) -join ' ; ') ; $seen"; Check 'autres erreurs' ($odd -join ' ; ') ''; Check 'agrandir, sans refus' ([Probe]::Extend($v, 500MB)) 0; "  $(Total $l)"
    Check 'fichiers' (Files $l) $good; $l = Again M0; $v = "\\.\${l}:"; Check 'fichiers apres rebranchement' (Files $l) $good; Check 'verification' (Check-Volume $l) $sound }
  Drop M0; verifier /volatile /removedriver xfsfsd.sys | Out-Null
}
# refused at the last moment, when a group has already left: XFS has its whole size again
if ($Part -eq 'refus') {
  Install; Copy-Item $Files\LAST.vhdx $Files\R0.vhdx; Disk R0 attach; Start-Sleep 2; $p = Get-Partition -DiskNumber (Number R0) | ? Size -gt 100MB; if (!$p.DriveLetter) { Add-PartitionAccessPath -InputObject $p -AssignDriveLetter -EA 0; Start-Sleep 2 }; $l = Letter R0; $v = "\\.\${l}:"
  $before = (New-Object IO.DriveInfo $l).TotalSize; "  avant : $(Total $l)"; [Probe]::Log() | Out-Null
  foreach ($i in 1..5) { Title "reduire a 683 Mio, tour $i"; Check 'refuse au dernier moment' ([Probe]::Shrink($v, 683MB)) 112; Check 'taille gardee' ((New-Object IO.DriveInfo $l).TotalSize -eq $before) True; "  $(Total $l)"
    $b = New-Object byte[] 40MB; (New-Object Random $i).NextBytes($b); try { [IO.File]::WriteAllBytes("${l}:\apres$i", $b); Check 'relu' ((Get-FileHash "${l}:\apres$i").Hash -eq ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b)) -replace '-')) True } catch { Check 'ecriture' "$_" non }; Check 'fichiers' (Files $l) $good }
  Title 'puis une taille possible'; "  diskpart : $(Ask-Diskpart $l 'shrink desired=100')"; "  $(Total $l)"; Check 'fichiers' (Files $l) $good
  $l = Again R0; Check 'fichiers apres rebranchement' (Files $l) $good; Check 'verification' (Check-Volume $l) $sound; Trace; Drop R0
}
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"; "echecs : $script:bad"; exit $script:bad
