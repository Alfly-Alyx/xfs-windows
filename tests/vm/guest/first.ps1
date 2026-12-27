# Premier demarrage : autoriser la signature d'essai, surveiller openxfs.sys, redemarrer.
. C:\t\note.ps1
Note "premiere session, $([Environment]::OSVersion.VersionString)"
Note "$(bcdedit /set testsigning on)"
$c = 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'
Set-ItemProperty $c AutoReboot 0; Set-ItemProperty $c CrashDumpEnabled 3
Set-Service wuauserv -StartupType Disabled
Note "$(verifier /standard /driver openxfs.sys)"
Set-Content C:\t\dp.txt 'san policy=OfflineAll'; diskpart /s C:\t\dp.txt | Out-Null
schtasks /create /tn go /sc onstart /ru SYSTEM /rl HIGHEST /tr 'powershell -ExecutionPolicy Bypass -File C:\t\go.ps1' | Out-Null
Restart-Computer -Force
