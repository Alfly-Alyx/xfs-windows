# The commands of the README, exactly as a person would type them, from the folder made by "make files".
# Which: 0 installation, 1 XFS in VolFormat, 2 uninstallation, 3 what remains after the restart.
# Gives 0, or what the commands said if one of them failed.
function Steps($from, $which) {
  $text = [IO.File]::ReadAllText("$from\README.md") -split '(?m)^## ' | ? { $_ -like 'Installation*' }
  $lines = [regex]::Matches($text, '(?m)(?:^    \S.*\n)+')[$which].Value -split '\r?\n' | ? { $_ } | % { $_.Trim() }
  if (!$lines) { return "aucune commande dans $from" }
  $file = "$env:SystemRoot\Temp\etapes"
  @('@echo off', "cd /d `"$from`"", 'set bad=0') + @($lines | % { $_; 'if errorlevel 1 echo code %errorlevel%& set bad=1' }) + 'exit /b %bad%' | Set-Content "$file.cmd" -Encoding ASCII
  cmd /c "$file.cmd <nul >$file.txt 2>&1"
  if (!$LASTEXITCODE) { return 0 }; "code $LASTEXITCODE : $((Get-Content "$file.txt" | ? { $_.Trim() }) -join ' ; ')" }
