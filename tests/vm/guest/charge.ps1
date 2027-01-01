# One of the programs of melange.ps1: reads and writes the folder $root without a pause until C:\t\assez exists.
param($root, $seed, $out)
trap { "ECHEC $_" | Set-Content $out; exit 1 }
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.IO; using System.IO.MemoryMappedFiles; using System.Runtime.InteropServices; using System.Threading; using Microsoft.Win32.SafeHandles;
public class Load {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool CreateHardLinkW(string n, string o, IntPtr p);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool ReadFile(SafeFileHandle h, IntPtr b, int l, out int n, IntPtr o);
  [DllImport("kernel32.dll")] static extern IntPtr VirtualAlloc(IntPtr a, IntPtr s, uint t, uint p);
  long ops, wrong, full; readonly Dictionary<string, int> errors = new Dictionary<string, int>(); volatile bool stop; readonly string root;
  Load(string r) { root = r; }
  static byte[] Content(int seed, int len) { var b = new byte[len]; for (int i = 0; i < len; i++) b[i] = (byte)(seed + i / 509); return b; }
  static bool Same(byte[] a, byte[] b) { if (a.Length != b.Length) return false; for (int i = 0; i < a.Length; i++) if (a[i] != b[i]) return false; return true; }
  void Error(string what, Exception e) { if ((Marshal.GetHRForException(e) & 0xffff) == 112) { Interlocked.Increment(ref full); return; } lock (errors) { var k = what + " " + e.Message.Trim(); if (k.Length > 110) k = k.Substring(0, 110); int n; errors.TryGetValue(k, out n); errors[k] = n + 1; } }
  // its own files: small and large, through the cache, without it, or mapped in memory; always read again
  void Files(int id) { var r = new Random(id); var dir = root + "\\d" + id; Directory.CreateDirectory(dir); var b = VirtualAlloc(IntPtr.Zero, (IntPtr)1048576, 0x3000, 4);
    for (int i = 0; !stop; i++) { var p = dir + "\\" + i % 12; int len = r.Next(4) == 0 ? r.Next(1, 1500000) : r.Next(1, 60000), seed = r.Next(256); var want = Content(seed, len); string what = "";
      try { what = "ecriture"; if (File.Exists(p)) File.SetAttributes(p, FileAttributes.Normal); switch (r.Next(3)) {
          case 0: File.WriteAllBytes(p, want); break;
          case 1: using (var f = new FileStream(p, FileMode.Create, FileAccess.Write, FileShare.None, 4096, FileOptions.WriteThrough)) f.Write(want, 0, len); break;
          default: File.Delete(p); using (var m = MemoryMappedFile.CreateFromFile(p, FileMode.CreateNew, null, len)) using (var v = m.CreateViewAccessor()) v.WriteArray(0, want, 0, len); break; }
        what = "lecture"; if (!Same(File.ReadAllBytes(p), want)) Interlocked.Increment(ref wrong);
        what = "lecture directe"; using (var h = CreateFileW(p, 0x80000000, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero)) { int n; var got = new byte[1048576]; if (!h.IsInvalid && ReadFile(h, b, 1048576, out n, IntPtr.Zero)) { Marshal.Copy(b, got, 0, n); for (int j = 0; j < n && j < len; j++) if (got[j] != want[j]) { Interlocked.Increment(ref wrong); break; } } }
        what = "attributs"; File.SetAttributes(p, r.Next(2) == 0 ? FileAttributes.Hidden : FileAttributes.Normal); File.SetAttributes(p, FileAttributes.Normal);
        if (i % 7 == 0) { what = "renommer"; File.Delete(p + "x"); File.Move(p, p + "x"); what = "lien"; CreateHardLinkW(p, p + "x", IntPtr.Zero); File.Delete(p + "x"); if (!Same(File.ReadAllBytes(p), want)) Interlocked.Increment(ref wrong); }
      } catch (Exception e) { Error(what, e); } Interlocked.Increment(ref ops); } }
  // a file and a directory that stay open all along
  void Held(int id) { var r = new Random(id); var dir = root + "\\tenu" + id; Directory.CreateDirectory(dir); var want = Content(id, 900000); var p = dir + "\\f";
    using (var d = CreateFileW(dir, 0x1, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero)) using (var f = new FileStream(p, FileMode.Create, FileAccess.ReadWrite, FileShare.ReadWrite, 1)) { f.Write(want, 0, want.Length);
      while (!stop) { try { int o = r.Next(want.Length - 70000), n = r.Next(1, 70000), s = r.Next(256); for (int i = 0; i < n; i++) want[o + i] = (byte)(s + i); f.Position = o; f.Write(want, o, n); if (r.Next(3) == 0) f.Flush(true);
          var got = new byte[want.Length]; f.Position = 0; for (int at = 0, k; at < got.Length && (k = f.Read(got, at, got.Length - at)) > 0; at += k) { } if (!Same(got, want)) Interlocked.Increment(ref wrong);
        } catch (Exception e) { Error("fichier tenu", e); } Interlocked.Increment(ref ops); } } }
  void Names(int id) { for (int i = 0; !stop; i++) { var d = root + "\\n" + id + "-" + i % 5; try { Directory.CreateDirectory(d); for (int j = 0; j < 40; j++) File.WriteAllText(d + "\\" + new string('n', 60) + j, "n" + j);
        if (Directory.GetFiles(d).Length != 40) Interlocked.Increment(ref wrong); Directory.GetFileSystemEntries(root, "*", SearchOption.AllDirectories); Directory.Delete(d, true); }
      catch (DirectoryNotFoundException) { } catch (FileNotFoundException) { } catch (Exception e) { Error("noms", e); } Interlocked.Increment(ref ops); } }
  public static string Run(string root, int seed, string end) { var l = new Load(root); Directory.CreateDirectory(root); var t = new List<Thread> { new Thread(() => l.Files(seed)), new Thread(() => l.Files(seed + 1)), new Thread(() => l.Held(seed + 2)), new Thread(() => l.Names(seed + 3)) };
    foreach (var x in t) { x.IsBackground = true; x.Start(); } while (!File.Exists(end)) Thread.Sleep(200); l.stop = true; bool done = true; foreach (var x in t) done &= x.Join(60000);
    var e = new List<string>(); foreach (var k in l.errors) e.Add(k.Value + " " + k.Key); return l.ops + " operations, faux " + l.wrong + ", sans place " + l.full + ", " + (done ? "" : "BLOQUE, ") + "erreurs " + l.errors.Count + " : " + string.Join(" ; ", e.ToArray()); }
}
'@ -ReferencedAssemblies System.Core
"$([Load]::Run($root, $seed, 'C:\t\assez'))" | Set-Content $out
