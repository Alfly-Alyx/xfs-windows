# batch.ps1 -Files directory -VeraCrypt msi -Tests name, name...: several tests on the same machine, one after
# the other. A failure does not stop the next ones; a test that never ends does, because Windows cannot
# be restarted here. Driver Verifier only takes a driver that is not loaded yet: pair first, then starved.
# luks last: it uninstalls the driver.
param($Files, $VeraCrypt, [string[]]$Tests)
$ProgressPreference = 'SilentlyContinue'; $result = @(); $failed = 0
foreach ($test in $Tests) {
  $name, $option = $test -split ':'; $begin = Get-Date; ''; "=========== $test"
  if ($name -eq 'memory') { verifier /volatile /flags 0x0 | Out-Null }
  $before = @(Get-ChildItem $Files -File | % Name); $more = @(); if ($option) { $more = "-More", $option }
  powershell -NoProfile -ExecutionPolicy Bypass -File $PSScriptRoot\watch.ps1 "$PSScriptRoot\$name.ps1" -Files $Files -VeraCrypt $VeraCrypt @more; $code = $LASTEXITCODE
  $result += "LOT $(if ($code) { 'ECHEC' } else { 'OK   ' }) $test : $code, $([int]((Get-Date) - $begin).TotalMinutes) min"; if ($code) { $failed++ }
  if ($code -eq 99) { $result += 'LOT arrete : le dernier essai ne finit pas'; break }
  # what a test that failed left behind
  Get-SmbShare essai -EA 0 | Remove-SmbShare -Force -EA 0
  Get-Disk | ? { $_.Location -like "$Files\*" } | % { "  encore attache : $($_.Location)"; Dismount-DiskImage $_.Location -EA 0 | Out-Null }
  Get-ChildItem $Files -File -Filter *.vhdx | ? Name -notin $before | Remove-Item -Force -EA 0
  "  libre sur C: $([int]((Get-PSDrive C).Free / 1GB)) Gio" }
''; $result; "arrets du systeme : $(@(Get-ChildItem C:\Windows\Minidump, C:\Windows\MEMORY.DMP -EA 0).Count)"; exit $failed
