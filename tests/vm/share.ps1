# A file written through a network share, closed and opened again at once: is it what was written?
# NTFS does the same work for comparison. Read through the share, then in the volume itself.
param($Files, $VeraCrypt)
. $PSScriptRoot\volume_tools.ps1
$dir = "$env:ProgramFiles\XFS for Windows"
Add-Type -TypeDefinition @'
using System; using System.IO;
public static class Shared {
  static string Compare(string where, string path, byte[] want) { var got = File.ReadAllBytes(path);
    if (got.Length != want.Length) return where + " : " + got.Length + " octets au lieu de " + want.Length + " ; ";
    long first = -1, bad = 0, zero = 0, last = 0; for (int i = 0; i < want.Length; i++) if (got[i] != want[i]) { if (first < 0) first = i; last = i; bad++; if (got[i] == 0) zero++; }
    return first < 0 ? "" : where + " : " + bad + " octets faux de " + first + " a " + last + ", dont " + zero + " nuls ; "; }
  // writes of this size, 0: of any size; the number of wrong files, then what was wrong in the first ones
  public static string Run(string share, string local, int size, int rounds, bool again, bool async) {
    var r = new Random(size + rounds); int wrong = 0; string said = "";
    for (int i = 0; i < rounds; i++) { var b = new byte[(15 << 20) + (i % 3 == 0 ? 0 : r.Next(70000))]; r.NextBytes(b); string name = "f" + (again ? 0 : i % 8), s = ""; 
      if (!again) File.Delete(local + name);
      try { using (var f = new FileStream(share + name, FileMode.Create, FileAccess.Write, FileShare.None, 1, async ? FileOptions.Asynchronous : 0)) {
          var all = new System.Collections.Generic.List<IAsyncResult>();
          for (int at = 0; at < b.Length; ) { int n = Math.Min(b.Length - at, size > 0 ? size : 1 + r.Next(300000)); if (async) { f.Position = at; all.Add(f.BeginWrite(b, at, n, null, null)); } else f.Write(b, at, n); at += n; }
          foreach (var a in all) f.EndWrite(a); }
        s = Compare("partage", share + name, b) + Compare("volume", local + name, b); } catch (Exception e) { s = e.Message.Trim(); }
      if (s != "") { wrong++; if (wrong < 4) said += " [tour " + i + "] " + s; } }
    return wrong + " faux sur " + rounds + said; }
}
'@
foreach ($fs in 'NTFS', 'XFS') {
  Title "$fs, partage reseau"
  "create vdisk file=$Files\PARTAGE.vhdx maximum=700 type=expandable", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick', 'assign letter=V' | Set-Content dp.txt; diskpart /s dp.txt | Out-Null; Start-Sleep 2
  if ($fs -eq 'XFS') { Check 'formatage' "$(& $Files\volfmt_test.exe "$dir\xfsfmt.dll" '\??\V:' PARTAGE 4096 1 2>&1) / $LASTEXITCODE" '* / 0'; Start-Sleep 2 }
  Check 'monte' (New-Object IO.DriveInfo V).DriveFormat $fs
  New-Item V:\dossier -ItemType Directory | Out-Null; New-SmbShare -Name essai -Path V:\dossier -FullAccess ([Security.Principal.WindowsIdentity]::GetCurrent().Name) | Out-Null
  foreach ($size in 4096, 65536, 1048576, 0) { foreach ($again in $false, $true) { foreach ($async in $false, $true) {
    Check "$fs, ecritures de $size, $(if ($again) { 'meme fichier' } else { 'fichier neuf' })$(if ($async) { ', simultanees' })" ([Shared]::Run('\\localhost\essai\', 'V:\dossier\', $size, 12, $again, $async)) '0 faux sur 12' } } }
  $n = 0; foreach ($i in 1..12) { $b = New-Object byte[] (15MB + $i * 1111); (New-Object Random $i).NextBytes($b); [IO.File]::WriteAllBytes("$Files\source", $b); cmd /c "copy /y $Files\source \\localhost\essai\copie >nul"
    if ((Get-FileHash \\localhost\essai\copie).Hash -ne (Get-FileHash $Files\source).Hash) { $n++ } }; Check "$fs, copie ordinaire, fichiers faux sur 12" $n 0
  Remove-SmbShare essai -Force; $sums = @(Get-ChildItem V:\dossier | % { (Get-FileHash $_.FullName).Hash }) -join ' '
  Write-VolumeCache V; Disk PARTAGE detach; Start-Sleep 2; Disk PARTAGE attach; foreach ($k in 1..40) { if (Test-Path V:\dossier) { break }; Start-Sleep -Milliseconds 250 }
  Check "$fs, memes fichiers, disque rebranche" (@(Get-ChildItem V:\dossier | % { (Get-FileHash $_.FullName).Hash }) -join ' ') $sums
  if ($fs -eq 'XFS') { Check 'verification' (Uxfs "$dir\uxfs.dll" V:) '*ChkdskEx 1 etat 0 *' }
  Disk PARTAGE detach; Remove-Item $Files\PARTAGE.vhdx }
Title 'fin'
"arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"
"echecs : $script:bad"; exit $script:bad
