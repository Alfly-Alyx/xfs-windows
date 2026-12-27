; SPDX-License-Identifier: GPL-2.0
; Programme d'installation d'openXFS : formatage XFS dans VolFormat.
; Le driver s'y ajoutera. "openXFS-setup.exe /S" installe sans fenetre.
; Depuis la racine du depot : make setup

Unicode true
!include "LogicLib.nsh"
!include "x64.nsh"

!define NAME      "openXFS"
!define VERSION   "0.1.1"
!define UNINSTALL "Software\Microsoft\Windows\CurrentVersion\Uninstall\${NAME}"
!define FORMAT    "Software\VolFormat\FileSystems"

Name "${NAME} ${VERSION}"
OutFile "..\build\${NAME}-setup.exe"
RequestExecutionLevel admin
InstallDir "$PROGRAMFILES64\${NAME}"
ShowInstDetails show
Page instfiles
UninstPage uninstConfirm
UninstPage instfiles
LoadLanguageFile "${NSISDIR}\Contrib\Language files\French.nlf"

Function .onInit
    ${IfNot} ${IsNativeAMD64}
        MessageBox MB_OK|MB_ICONSTOP "openXFS demande Windows 64 bits (x64)." /SD IDOK
        SetErrorLevel 2
        Quit
    ${EndIf}
    SetRegView 64
FunctionEnd
Function un.onInit
    SetRegView 64
FunctionEnd

Section
    ClearErrors
    SetOutPath $INSTDIR
    File "..\build\xfsfmt.dll"
    File "..\build\get_volformat.exe"
    File /oname=COPYING.txt "..\third_party\xfsprogs\LICENSES\GPL-2.0"
    File /oname=LICENSE-VolFormat.txt "..\third_party\volformat\LICENSE"
    ${If} ${Errors}
        SetErrorLevel 3
        Abort "Les fichiers n'ont pas pu etre ecrits."
    ${EndIf}

    WriteUninstaller "$INSTDIR\Uninstall.exe"
    WriteRegStr HKLM "${UNINSTALL}" "DisplayName" "${NAME}"
    WriteRegStr HKLM "${UNINSTALL}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKLM "${UNINSTALL}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegStr HKLM "${UNINSTALL}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
    WriteRegDWORD HKLM "${UNINSTALL}" "NoModify" 1
    WriteRegDWORD HKLM "${UNINSTALL}" "NoRepair" 1

    ; openXFS reste installe si VolFormat ne peut pas l'etre, par exemple hors
    ; connexion, mais sans entree XFS : relancer ce programme plus tard suffit
    DetailPrint "Recherche de VolFormat..."
    nsExec::ExecToLog '"$INSTDIR\get_volformat.exe"'
    Pop $0
    ${If} $0 == 0
        ; les blocs de plus de 4096 octets demandent Linux 6.12 : non proposes
        WriteRegStr   HKLM "${FORMAT}\XFS" "Library" "$INSTDIR\xfsfmt.dll"
        WriteRegStr   HKLM "${FORMAT}\XFS" "BlockSizes" "1024 2048 4096"
        WriteRegDWORD HKLM "${FORMAT}\XFS" "LabelMax" 12
    ${Else}
        DeleteRegKey HKLM "${FORMAT}\XFS"
        DeleteRegKey /ifempty HKLM "${FORMAT}"
        DeleteRegKey /ifempty HKLM "Software\VolFormat"
        DetailPrint "VolFormat n'est pas installe (code $0) : XFS n'y est pas ajoute."
        MessageBox MB_OK|MB_ICONINFORMATION "openXFS est installe, mais VolFormat n'a pas pu etre telecharge ou installe. Relancez cette installation plus tard pour pouvoir formater en XFS." /SD IDOK
    ${EndIf}
SectionEnd

; VolFormat reste : d'autres drivers peuvent l'utiliser
Section "Uninstall"
    DeleteRegKey HKLM "${FORMAT}\XFS"
    DeleteRegKey /ifempty HKLM "${FORMAT}"
    DeleteRegKey /ifempty HKLM "Software\VolFormat"
    DeleteRegKey HKLM "${UNINSTALL}"
    Delete "$INSTDIR\xfsfmt.dll"
    Delete "$INSTDIR\get_volformat.exe"
    Delete "$INSTDIR\COPYING.txt"
    Delete "$INSTDIR\LICENSE-VolFormat.txt"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir "$INSTDIR"
SectionEnd
