@echo off
rem Test on Windows: creates and checks an XFS image, then replays the journal of
rem an image cut off suddenly on Linux. Everything happens in %%TEMP%%.
rem No disk is touched, no driver is installed.
cd /d "%~dp0"
set IMG=%TEMP%\openxfs-essai.img
set JRN=%TEMP%\openxfs-journal.img
if exist "%IMG%" (echo %IMG% already exists, nothing was done. / existe deja, rien n a ete fait.& pause & exit /b 1)
if exist "%JRN%" (echo %JRN% already exists, nothing was done. / existe deja, rien n a ete fait.& pause & exit /b 1)
echo === 1. Format and check / Formatage et verification
mkfs.xfs.exe -d "file,name=%IMG%,size=1g"
if errorlevel 1 goto failed
xfs_repair.exe -n "%IMG%"
if errorlevel 1 goto failed
echo === 2. Journal replay after a sudden stop / Rejeu du journal apres un arret brutal
copy journal-a-rejouer.img "%JRN%" > nul
if errorlevel 1 goto failed
xfs_replay.exe "%JRN%"
if errorlevel 1 goto failed
xfs_repair.exe -n "%JRN%"
if errorlevel 1 goto failed
echo.
echo SUCCESS / REUSSI. Images : %IMG%, %JRN%
pause
exit /b 0
:failed
echo.
echo FAILED / ECHEC, code %errorlevel%
pause
exit /b 1
