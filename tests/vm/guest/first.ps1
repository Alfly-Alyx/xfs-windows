# First start: allow the test signature, watch xfsfsd.sys, restart.
. C:\t\note.ps1
Note "premiere session, $([Environment]::OSVersion.VersionString)"
Note "$(bcdedit /set testsigning on)"
$c = 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'
Set-ItemProperty $c AutoReboot 1; Set-ItemProperty $c CrashDumpEnabled 3
Set-Service wuauserv -StartupType Disabled
Note "$(verifier /standard /driver xfsfsd.sys)"
Set-ItemProperty $c AlwaysKeepMemoryDump 1 -ErrorAction SilentlyContinue
Set-Content C:\t\dp.txt 'san policy=OfflineAll'; diskpart /s C:\t\dp.txt | Out-Null
schtasks /create /tn go /sc onstart /ru SYSTEM /rl HIGHEST /tr 'powershell -ExecutionPolicy Bypass -File C:\t\go.ps1' | Out-Null
Restart-Computer -Force
