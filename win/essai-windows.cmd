@echo off
rem Essai sur Windows : cree et verifie une image XFS, puis rejoue le journal
rem d une image coupee brutalement sous Linux. Tout se passe dans %TEMP%.
rem Aucun disque n est touche, aucun driver n est installe.
cd /d "%~dp0"
set IMG=%TEMP%\openxfs-essai.img
set JRN=%TEMP%\openxfs-journal.img
if exist "%IMG%" (echo %IMG% existe deja, rien n a ete fait.& pause & exit /b 1)
if exist "%JRN%" (echo %JRN% existe deja, rien n a ete fait.& pause & exit /b 1)
echo === 1. Formatage et verification
mkfs.xfs.exe -d "file,name=%IMG%,size=1g"
if errorlevel 1 goto echec
xfs_repair.exe -n "%IMG%"
if errorlevel 1 goto echec
echo === 2. Rejeu du journal apres un arret brutal
copy journal-a-rejouer.img "%JRN%" > nul
if errorlevel 1 goto echec
xfs_replay.exe "%JRN%"
if errorlevel 1 goto echec
xfs_repair.exe -n "%JRN%"
if errorlevel 1 goto echec
echo.
echo REUSSI. Images : %IMG% et %JRN%
pause
exit /b 0
:echec
echo.
echo ECHEC, code %errorlevel%
pause
exit /b 1
