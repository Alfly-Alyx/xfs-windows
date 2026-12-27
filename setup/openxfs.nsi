; SPDX-License-Identifier: GPL-2.0
; openXFS installer: driver, tools, XFS formatting in VolFormat.
; "openXFS-setup.exe /S" installs silently.
; From the root of the repository: make setup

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
LoadLanguageFile "${NSISDIR}\Contrib\Language files\English.nlf"
LoadLanguageFile "${NSISDIR}\Contrib\Language files\French.nlf"

LangString ARCH ${LANG_ENGLISH} "openXFS needs 64-bit Windows (x64)."
LangString ARCH ${LANG_FRENCH} "openXFS demande Windows 64 bits (x64)."
LangString FILES ${LANG_ENGLISH} "The files could not be written."
LangString FILES ${LANG_FRENCH} "Les fichiers n'ont pas pu être écrits."
LangString NOTEST ${LANG_ENGLISH} "Windows is not in test mode: the driver is not installed."
LangString NOTEST ${LANG_FRENCH} "Windows n'est pas en mode test : le driver n'est pas installé."
LangString NOTESTBOX ${LANG_ENGLISH} "The XFS driver was not installed: it has a test signature, and Windows is not in test mode. In an administrator command prompt: bcdedit /set testsigning on, then restart and run this installer again."
LangString NOTESTBOX ${LANG_FRENCH} "Le driver XFS n'a pas été installé : il a une signature d'essai, et Windows n'est pas en mode test. Dans une invite de commandes d'administrateur : bcdedit /set testsigning on, puis redémarrez et relancez cette installation."
LangString NOTASK ${LANG_ENGLISH} "The optimization task was not created (code $0)."
LangString NOTASK ${LANG_FRENCH} "La tâche d'optimisation n'a pas été créée (code $0)."
LangString NOSTART ${LANG_ENGLISH} "The driver did not start (code $0)."
LangString NOSTART ${LANG_FRENCH} "Le driver n'a pas démarré (code $0)."
LangString NOSTARTBOX ${LANG_ENGLISH} "The XFS driver is installed, but did not start (code $0). Restart Windows."
LangString NOSTARTBOX ${LANG_FRENCH} "Le driver XFS est installé, mais n'a pas démarré (code $0). Redémarrez Windows."
LangString SEARCH ${LANG_ENGLISH} "Looking for VolFormat..."
LangString SEARCH ${LANG_FRENCH} "Recherche de VolFormat..."
LangString NOVF ${LANG_ENGLISH} "VolFormat is not installed (code $0): XFS is not added to it."
LangString NOVF ${LANG_FRENCH} "VolFormat n'est pas installé (code $0) : XFS n'y est pas ajouté."
LangString NOVFBOX ${LANG_ENGLISH} "openXFS is installed, but VolFormat could not be downloaded or installed. Run this installer again later to be able to format as XFS."
LangString NOVFBOX ${LANG_FRENCH} "openXFS est installé, mais VolFormat n'a pas pu être téléchargé ou installé. Relancez cette installation plus tard pour pouvoir formater en XFS."

Function .onInit
    ${IfNot} ${IsNativeAMD64}
        MessageBox MB_OK|MB_ICONSTOP "$(ARCH)" /SD IDOK
        SetErrorLevel 2
        Quit
    ${EndIf}
    SetRegView 64
    StrCpy $INSTDIR "$PROGRAMFILES64\${NAME}"     ; the scheduled task assumes it
FunctionEnd
Function un.onInit
    SetRegView 64
FunctionEnd

; The driver has a test signature: outside test mode, Windows would refuse it.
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
        Abort "$(FILES)"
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
        DetailPrint "$(NOTEST)"
        MessageBox MB_OK|MB_ICONEXCLAMATION "$(NOTESTBOX)" /SD IDOK
    ${Else}
        ; a loaded driver keeps its file open: replaced at the next restart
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
        ; TRIM and defragmentation without any user action, as for NTFS
        InitPluginsDir
        File "/oname=$PLUGINSDIR\optimisation.xml" "optimisation.xml"
        nsExec::ExecToLog '"$SYSDIR\schtasks.exe" /create /f /tn "openXFS\Optimisation" /xml "$PLUGINSDIR\optimisation.xml"'
        Pop $0
        ${If} $0 <> 0
            DetailPrint "$(NOTASK)"
        ${EndIf}
        nsExec::ExecToLog '"$SYSDIR\sc.exe" start openxfs'
        Pop $0
        ${If} $0 <> 0
        ${AndIf} $0 <> 1056      ; already started
            DetailPrint "$(NOSTART)"
            MessageBox MB_OK|MB_ICONEXCLAMATION "$(NOSTARTBOX)" /SD IDOK
        ${EndIf}
    ${EndIf}

    ; openXFS stays installed if VolFormat can't be, for example offline, but
    ; without the XFS entry: running this program again later is enough
    DetailPrint "$(SEARCH)"
    nsExec::ExecToLog '"$INSTDIR\get_volformat.exe"'
    Pop $0
    ${If} $0 == 0
        ; blocks of more than 4096 bytes need Linux 6.12: not offered
        WriteRegStr   HKLM "${FORMAT}\XFS" "Library" "$INSTDIR\xfsfmt.dll"
        WriteRegStr   HKLM "${FORMAT}\XFS" "BlockSizes" "1024 2048 4096"
        WriteRegDWORD HKLM "${FORMAT}\XFS" "LabelMax" 12
    ${Else}
        DeleteRegKey HKLM "${FORMAT}\XFS"
        DeleteRegKey /ifempty HKLM "${FORMAT}"
        DeleteRegKey /ifempty HKLM "Software\VolFormat"
        DetailPrint "$(NOVF)"
        MessageBox MB_OK|MB_ICONINFORMATION "$(NOVFBOX)" /SD IDOK
    ${EndIf}
SectionEnd

; VolFormat stays: other drivers may use it
; a filesystem can't be removed from a running Windows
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
