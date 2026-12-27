function Note($m) { $l = "$(Get-Date -Format HH:mm:ss) $m"; Add-Content C:\t\log.txt $l -Encoding UTF8
  for ($i = 0; $i -lt 20; $i++) { try { $p = New-Object IO.Ports.SerialPort COM1, 115200; $p.Encoding = [Text.Encoding]::UTF8; $p.Open(); $p.WriteLine($l); $p.Close(); return } catch { Start-Sleep -Milliseconds 200 } } }
