# After the restart that follows an uninstallation. Called by go.ps1.
Note 'redemarre apres la desinstallation'
$r = Steps $xfs 3; Verdict ($r -eq 0) "desinstallation, fin : $r"
Verdict (!(Test-Path 'C:\Program Files\XFS for Windows') -and !(Test-Path C:\Windows\System32\drivers\xfsfsd.sys) -and !(Test-Path C:\Windows\System32\uxfs.dll) -and !(Get-Service xfsfsd -EA 0)) 'desinstalle : ni fichiers, ni service'
$k = @('SOFTWARE\XFS for Windows', 'SYSTEM\CurrentControlSet\Services\EventLog\Application\XFS for Windows', 'SYSTEM\CurrentControlSet\Services\EventLog\System\xfsfsd', 'SOFTWARE\Classes\Drive\shell\XFSUnlock', 'SOFTWARE\Classes\CLSID\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\shell\XFSUnlock' | ? { Test-Path -LiteralPath "HKLM:\$_" })
Verdict (!$k) "desinstalle : registre $($k -join ' ')"
$r = Steps $xfs 0; Verdict ($r -eq 0 -and (Get-Service xfsfsd).Status -eq 'Running') "installe a nouveau : $r"
