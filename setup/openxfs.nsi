; SPDX-License-Identifier: GPL-2.0
; Programme d'installation d'openXFS : driver, outils, formatage XFS dans VolFormat.
; "openXFS-setup.exe /S" installe sans fenetre.
; Depuis la racine du depot : make setup

Unicode true
!include "LogicLib.nsh"
!include "x64.nsh"

!define NAME      "openXFS"
!define VERSION   "0.2.0"
!define DRIVER    "System\CurrentControlSet\Services\openxfs"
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
    StrCpy $INSTDIR "$PROGRAMFILES64\${NAME}"     ; la tache planifiee le suppose
FunctionEnd
Function un.onInit
    SetRegView 64
FunctionEnd

; Le driver a une signature d'essai : hors du mode test, Windows le refuserait.
!macro TestMode result
    System::Alloc 8
    Pop $R0
    System::Call "*$R0(i 8, i 0)"
    System::Call "ntdll::NtQuerySystemInformation(i 103, p R0, i 8, p 0) i .R1"
    System::Call "*$R0(i, i .R2)"
    System::Free $R0
    IntOp $R2 $R2 & 2
    StrCpy ${result} $R2
!macroend

Section
    ClearErrors
    SetOutPath $INSTDIR
    File "..\build\xfsfmt.dll"
    File "..\build\get_volformat.exe"
    File "..\build\xfsdefrag.exe"
    File "..\build\uxfs.dll"
    File "..\build\signed\xfs_check.exe"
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

    !insertmacro TestMode $1
    ${If} $1 == 0
        DetailPrint "Windows n'est pas en mode test : le driver n'est pas installe."
        MessageBox MB_OK|MB_ICONEXCLAMATION "Le driver XFS n'a pas ete installe : il a une signature d'essai, et Windows n'est pas en mode test. Dans une invite de commandes d'administrateur : bcdedit /set testsigning on, puis redemarrez et relancez cette installation." /SD IDOK
    ${Else}
        ; un driver deja charge garde son fichier ouvert : remplacement au redemarrage
        ${DisableX64FSRedirection}
        SetOutPath "$WINDIR\System32\drivers"
        File /oname=openxfs.new "..\build\signed\openxfs.sys"
        ClearErrors
        Delete "$OUTDIR\openxfs.sys"
        Rename "$OUTDIR\openxfs.new" "$OUTDIR\openxfs.sys"
        ${If} ${Errors}
            ClearErrors
            Delete /REBOOTOK "$OUTDIR\openxfs.sys"
            Rename /REBOOTOK "$OUTDIR\openxfs.new" "$OUTDIR\openxfs.sys"
        ${EndIf}
        ${EnableX64FSRedirection}
        SetOutPath $INSTDIR
        ReadRegStr $2 HKLM "${DRIVER}" "ImagePath"
        ${If} $2 == ""
            nsExec::ExecToLog '"$SYSDIR\sc.exe" create openxfs type= filesys start= system group= "File System" binPath= System32\drivers\openxfs.sys DisplayName= "openXFS"'
            Pop $0
        ${EndIf}
        ; TRIM et defragmentation sans action de l'utilisateur, comme pour NTFS
        InitPluginsDir
        File "/oname=$PLUGINSDIR\optimisation.xml" "optimisation.xml"
        nsExec::ExecToLog '"$SYSDIR\schtasks.exe" /create /f /tn "openXFS\Optimisation" /xml "$PLUGINSDIR\optimisation.xml"'
        Pop $0
        ${If} $0 <> 0
            DetailPrint "La tache d'optimisation n'a pas ete creee (code $0)."
        ${EndIf}
        nsExec::ExecToLog '"$SYSDIR\sc.exe" start openxfs'
        Pop $0
        ${If} $0 <> 0
        ${AndIf} $0 <> 1056      ; deja demarre
            DetailPrint "Le driver n'a pas demarre (code $0)."
            MessageBox MB_OK|MB_ICONEXCLAMATION "Le driver XFS est installe, mais n'a pas demarre (code $0). Redemarrez Windows." /SD IDOK
        ${EndIf}
    ${EndIf}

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
; un systeme de fichiers ne peut pas etre retire d'un Windows en marche
Section "Uninstall"
    nsExec::ExecToLog '"$SYSDIR\schtasks.exe" /delete /f /tn "openXFS\Optimisation"'
    Pop $0
    ReadRegStr $2 HKLM "${DRIVER}" "ImagePath"
    ${If} $2 != ""
        nsExec::ExecToLog '"$SYSDIR\sc.exe" delete openxfs'
        Pop $0
        ${DisableX64FSRedirection}
        Delete /REBOOTOK "$WINDIR\System32\drivers\openxfs.sys"
        ${EnableX64FSRedirection}
    ${EndIf}
    DeleteRegKey HKLM "${FORMAT}\XFS"
    DeleteRegKey /ifempty HKLM "${FORMAT}"
    DeleteRegKey /ifempty HKLM "Software\VolFormat"
    DeleteRegKey HKLM "${UNINSTALL}"
    DeleteRegKey HKLM "Software\openXFS"
    Delete "$INSTDIR\xfsfmt.dll"
    Delete "$INSTDIR\get_volformat.exe"
    Delete "$INSTDIR\xfsdefrag.exe"
    Delete "$INSTDIR\uxfs.dll"
    Delete "$INSTDIR\xfs_check.exe"
    Delete "$INSTDIR\COPYING.txt"
    Delete "$INSTDIR\LICENSE-VolFormat.txt"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir "$INSTDIR"
SectionEnd
