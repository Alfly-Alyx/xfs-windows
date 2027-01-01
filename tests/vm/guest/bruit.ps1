# The end of verrou.ps1 for COUPE=bruit: XFS grows at once, and its new room becomes noise 4 s later, while
# files are written. Errors are expected, a stop or a hang of Windows is not. One disk for each round.
$random = New-Object Random 7; $rounds = 7
if ($step -eq 1) { mkdir C:\t\source | Out-Null; foreach ($i in 1..100) { $b = New-Object byte[] ($random.Next(1, 300000)); $random.NextBytes($b); [IO.File]::WriteAllBytes("C:\t\source\f$i", $b) }
  Get-ChildItem C:\t\source | % { "$((Get-FileHash $_.FullName).Hash)  $($_.Name)" } | Set-Content C:\t\verrou.sum; foreach ($n in 1..$rounds) { Make $n } }
foreach ($n in @($step..$rounds | ? { $_ -ge $step -and $_ -le $rounds })) { Set-Content C:\t\etape ($n + 1); Write-VolumeCache C -EA 0; Find $n; Open-It; $null = [Probe]::Log(); $null = [Probe]::Mode(6)
  "select volume $l", 'extend' | Set-Content C:\t\dp.txt; Start-Process diskpart '/s C:\t\dp.txt' -RedirectStandardOutput C:\t\extend.txt -WindowStyle Hidden; Note "essai $n, lettre $l"; $good = 0; $bad = @{}; $b = New-Object byte[] 3MB; $random.NextBytes($b)
  foreach ($i in 1..120) { try { $null = mkdir "${l}:\d$i" -EA Stop; [IO.File]::WriteAllBytes("${l}:\d$i\plein", $b); if ($i % 10 -eq 0) { Write-VolumeCache $l -EA Stop }; $good++ } catch { $bad["$($_.Exception.Message)".Trim()]++ }; Start-Sleep -Milliseconds 200 }
  Note "essai $n : $good reussis, $(@($bad.Keys | % { "$($bad[$_]) $_" }) -join ' ; '), XFS $(Mib) Mio, signale $(Dirty)"
  $null = [Probe]::Mode(0); $w = Wrong; Note "essai $n : fichiers d'origine abimes $w, $(Checked)"; Lock-BitLocker "${l}:" -ForceDismount -EA Continue | Out-Null; Open-It; Note "essai $n, deverrouille a nouveau : abimes $(Wrong), $(State), $(Checked)" }
$stops = @(Get-ChildItem C:\Windows\Minidump\*.dmp -EA 0).Count; Verdict ($stops -eq 0) "arrets du systeme : $stops"; Note 'FIN'; Stop-Computer -Force
