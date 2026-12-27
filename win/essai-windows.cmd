@echo off
rem Essai sur Windows : cree une image XFS de 1 Gio dans %TEMP%, puis la verifie.
rem Aucun disque n est touche, aucun driver n est installe.
cd /d "%~dp0"
set IMG=%TEMP%\openxfs-essai.img
if exist "%IMG%" (echo %IMG% existe deja, rien n a ete fait.& pause & exit /b 1)
mkfs.xfs.exe -d "file,name=%IMG%,size=1g"
if errorlevel 1 goto echec
xfs_repair.exe -n "%IMG%"
if errorlevel 1 goto echec
echo.
echo REUSSI. Image : %IMG%
pause
exit /b 0
:echec
echo.
echo ECHEC, code %errorlevel%
pause
exit /b 1
