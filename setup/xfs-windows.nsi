; SPDX-License-Identifier: GPL-2.0
; XFS for Windows installer: driver, tools, XFS formatting in VolFormat.
; "XFS-for-Windows-setup.exe /S" installs silently; with /VOLFORMAT=0, without VolFormat.
; Its window is the same as the one of ExtFS for Windows, and of the other drivers.
; From the root of the repository: make setup

Unicode true
!include "LogicLib.nsh"
!include "x64.nsh"
!include "FileFunc.nsh"
!include "nsDialogs.nsh"

!define NAME      "XFS for Windows"
!define VERSION   "0.2.0"
!define DRIVER    "System\CurrentControlSet\Services\xfsfsd"
!define UNINSTALL "Software\Microsoft\Windows\CurrentVersion\Uninstall\${NAME}"
!define FORMAT    "Software\VolFormat\FileSystems"
!define CHECK     "Software\VolFormat\Checkers"
!define CLASSES   "Software\Classes"
!define DRIVEMENU "${CLASSES}\Drive\shell"
; classes of win/menu/xfsmenu.c, without their last digit
!define STATE     "{4D1C3A60-7B0E-4E0B-9C55-0E1B7A5F58F"
; "This PC"
!define PCMENU    "Software\Classes\CLSID\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\shell"
!define EVENTS    "System\CurrentControlSet\Services\EventLog\Application\XFS for Windows"
!define DRIVEREVENTS "System\CurrentControlSet\Services\EventLog\System\xfsfsd"

Name "${NAME} ${VERSION}"
Caption "${NAME} ${VERSION}"
OutFile "..\build\XFS-for-Windows-setup.exe"
RequestExecutionLevel admin
InstallDir "$PROGRAMFILES64\${NAME}"
ShowInstDetails show
Icon "xfs.ico"
UninstallIcon "xfs.ico"
Page custom ShowOptions LeaveOptions
Page instfiles
UninstPage uninstConfirm
UninstPage instfiles
LoadLanguageFile "${NSISDIR}\Contrib\Language files\English.nlf"
LoadLanguageFile "${NSISDIR}\Contrib\Language files\French.nlf"

LangString CHOOSE ${LANG_ENGLISH} "Choose what you want to install."
LangString CHOOSE ${LANG_FRENCH} "Choisissez ce que vous voulez installer."
LangString DRIVERBOX ${LANG_ENGLISH} "Driver"
LangString DRIVERBOX ${LANG_FRENCH} "Pilote"
LangString DRIVERDOC ${LANG_ENGLISH} "Driver documentation (GitHub)"
LangString DRIVERDOC ${LANG_FRENCH} "Documentation du pilote (GitHub)"
LangString DRIVERURL ${LANG_ENGLISH} "https://github.com/Alfly-Alyx/xfs-windows/blob/main/README.md"
LangString DRIVERURL ${LANG_FRENCH} "https://github.com/Alfly-Alyx/xfs-windows/blob/main/README.fr.md"
LangString VFBOX ${LANG_ENGLISH} "VolFormat (formatting utility)"
LangString VFBOX ${LANG_FRENCH} "VolFormat (utilitaire de formatage)"
LangString VFTEXT ${LANG_ENGLISH} "VolFormat is a formatting utility. Right-click a drive in the Explorer (in Windows 11, then “Show more options”) and select “Format (more file systems)...”. Formats: XFS, NTFS, exFAT, FAT32 (also above 32 GB) and, depending on the size of the volume or the edition of Windows, FAT, UDF and ReFS.$\nIt also lets chkdsk of Windows check and repair the volumes of other compatible drivers. It is downloaded from GitHub."
LangString VFTEXT ${LANG_FRENCH} "VolFormat est un utilitaire de formatage. Clic droit sur un lecteur dans l’Explorateur (sous Windows 11, « Afficher plus d’options »), puis « Formater (autres systèmes de fichiers)... ». Formats : XFS, NTFS, exFAT, FAT32 (même au-delà de 32 Go) et, selon la taille du volume ou l’édition de Windows, FAT, UDF et ReFS.$\nIl permet aussi au chkdsk de Windows de vérifier et réparer les volumes d’autres pilotes compatibles. Il est téléchargé depuis GitHub."
LangString VFDOC ${LANG_ENGLISH} "VolFormat documentation (GitHub)"
LangString VFDOC ${LANG_FRENCH} "Documentation de VolFormat (GitHub)"
LangString VFURL ${LANG_ENGLISH} "https://github.com/Alfly-Alyx/VolFormat/blob/main/README.md"
LangString VFURL ${LANG_FRENCH} "https://github.com/Alfly-Alyx/VolFormat/blob/main/README.fr.md"
LangString OLD ${LANG_ENGLISH} "Removing the old version (openXFS)..."
LangString OLD ${LANG_FRENCH} "Suppression de l'ancienne version (openXFS)..."
LangString ARCH ${LANG_ENGLISH} "XFS for Windows needs 64-bit Windows (x64)."
LangString ARCH ${LANG_FRENCH} "XFS for Windows demande Windows 64 bits (x64)."
LangString FILES ${LANG_ENGLISH} "The files could not be written."
LangString FILES ${LANG_FRENCH} "Les fichiers n'ont pas pu être écrits."
LangString NOTEST ${LANG_ENGLISH} "Windows is not in test mode: the driver is not installed."
LangString NOTEST ${LANG_FRENCH} "Windows n'est pas en mode test : le driver n'est pas installé."
LangString NOTESTBOX ${LANG_ENGLISH} "The XFS driver was not installed: it has a test signature, and Windows is not in test mode. In an administrator command prompt: bcdedit /set testsigning on, then restart and run this installer again."
LangString NOTESTBOX ${LANG_FRENCH} "Le driver XFS n'a pas été installé : il a une signature d'essai, et Windows n'est pas en mode test. Dans une invite de commandes d'administrateur : bcdedit /set testsigning on, puis redémarrez et relancez cette installation."
LangString OTHERDLL ${LANG_ENGLISH} "Another program already installed $WINDIR\System32\uxfs.dll: it is kept, the repair window of Windows will use it."
LangString OTHERDLL ${LANG_FRENCH} "Un autre programme a déjà installé $WINDIR\System32\uxfs.dll : il est gardé, la fenêtre de réparation de Windows l'utilisera."
LangString NOTASK ${LANG_ENGLISH} "The optimization task was not created (code $0)."
LangString NOTASK ${LANG_FRENCH} "La tâche d'optimisation n'a pas été créée (code $0)."
LangString NOALERT ${LANG_ENGLISH} "The task that reports damaged disks at logon was not created (code $0)."
LangString NOALERT ${LANG_FRENCH} "La tâche qui signale les disques abîmés à l'ouverture de session n'a pas été créée (code $0)."
LangString NOSTART ${LANG_ENGLISH} "The driver did not start (code $0)."
LangString NOSTART ${LANG_FRENCH} "Le driver n'a pas démarré (code $0)."
LangString NOSTARTBOX ${LANG_ENGLISH} "The XFS driver is installed, but did not start (code $0). Restart Windows."
LangString NOSTARTBOX ${LANG_FRENCH} "Le driver XFS est installé, mais n'a pas démarré (code $0). Redémarrez Windows."
LangString LATER ${LANG_ENGLISH} "The previous version of the driver stays in use until Windows restarts."
LangString LATER ${LANG_FRENCH} "La version précédente du driver reste active jusqu'au redémarrage de Windows."
LangString RESTART ${LANG_ENGLISH} "XFS for Windows was just uninstalled: restart Windows, then run this installer again."
LangString RESTART ${LANG_FRENCH} "XFS for Windows vient d'être désinstallé : redémarrez Windows, puis relancez cette installation."
LangString SEARCH ${LANG_ENGLISH} "Looking for VolFormat..."
LangString SEARCH ${LANG_FRENCH} "Recherche de VolFormat..."
LangString NOVF ${LANG_ENGLISH} "VolFormat is not installed (code $0): XFS is not added to it."
LangString NOVF ${LANG_FRENCH} "VolFormat n'est pas installé (code $0) : XFS n'y est pas ajouté."
LangString UNLOCK ${LANG_ENGLISH} "Unlock with XFS"
LangString UNLOCK ${LANG_FRENCH} "Déverrouiller avec XFS"
LangString LOCK ${LANG_ENGLISH} "Lock with XFS"
LangString LOCK ${LANG_FRENCH} "Verrouiller avec XFS"
LangString BITLOCKER ${LANG_ENGLISH} "Turn on BitLocker (XFS)"
LangString BITLOCKER ${LANG_FRENCH} "Activer BitLocker (XFS)"
LangString NOVFBOX ${LANG_ENGLISH} "The driver is installed, but VolFormat could not be installed or updated. Check the Internet connection, then run this program again to install it."
LangString NOVFBOX ${LANG_FRENCH} "Le pilote est installé, mais VolFormat n’a pas pu être installé ou mis à jour. Vérifiez la connexion Internet, puis relancez ce programme pour l’installer."

Var VolFormat                   ; 0: not wanted
Var VolFormatBox
Var PageIcon

Function .onInit
    ${IfNot} ${IsNativeAMD64}
        MessageBox MB_OK|MB_ICONSTOP "$(ARCH)" /SD IDOK
        SetErrorLevel 2
        Quit
    ${EndIf}
    SetRegView 64
    ; the service of a loaded driver is only deleted at the next restart, even if it is created again
    ReadRegDWORD $0 HKLM "${DRIVER}" "DeleteFlag"
    ${If} $0 == 1
        MessageBox MB_OK|MB_ICONEXCLAMATION "$(RESTART)" /SD IDOK
        SetErrorLevel 4
        Quit
    ${EndIf}
    ClearErrors
    StrCpy $INSTDIR "$PROGRAMFILES64\${NAME}"     ; the scheduled task assumes it
    StrCpy $VolFormat 1
    ${GetParameters} $1
    ${GetOptions} $1 "/VOLFORMAT=" $2
    ${IfNot} ${Errors}
    ${AndIf} $2 == 0
        StrCpy $VolFormat 0
    ${EndIf}
    ClearErrors
FunctionEnd

; Not shown with /S. The driver is always installed.
!macro Link y text function
    ${NSD_CreateLink} 12u ${y} 250u 10u "${text}"
    Pop $0
    SendMessage $0 ${WM_SETFONT} $1 0
    SetCtlColors $0 0x0066CC transparent
    ${NSD_OnClick} $0 ${function}
!macroend

Function ShowOptions
    nsDialogs::Create 1018
    Pop $0
    ${If} $0 == error
        Abort
    ${EndIf}
    CreateFont $1 "$(^Font)" "$(^FontSize)" 400 /UNDERLINE
    ${NSD_CreateIcon} 0 0 20u 20u ""
    Pop $0
    ${NSD_SetIconFromInstaller} $0 $PageIcon
    ${NSD_CreateLabel} 25u 4u 240u 16u "$(CHOOSE)"
    Pop $0

    ${NSD_CreateCheckbox} 0 22u 100% 11u "$(DRIVERBOX)"
    Pop $0
    ${NSD_Check} $0
    EnableWindow $0 0
    !insertmacro Link 33u "$(DRIVERDOC)" OpenDriverDoc

    ${NSD_CreateCheckbox} 0 45u 100% 11u "$(VFBOX)"
    Pop $VolFormatBox
    ${If} $VolFormat <> 0
        ${NSD_Check} $VolFormatBox
    ${EndIf}
    ${NSD_CreateLabel} 12u 56u 254u 65u "$(VFTEXT)"
    Pop $0
    !insertmacro Link 121u "$(VFDOC)" OpenVolFormatDoc

    GetDlgItem $0 $HWNDPARENT 1
    SendMessage $0 ${WM_SETTEXT} 0 "STR:$(^InstallBtn)"
    nsDialogs::Show
    ${NSD_FreeIcon} $PageIcon
FunctionEnd

Function LeaveOptions
    ${NSD_GetState} $VolFormatBox $VolFormat        ; BST_CHECKED = 1
FunctionEnd

Function OpenDriverDoc
    Pop $0
    ExecShell "open" "$(DRIVERURL)"
FunctionEnd

Function OpenVolFormatDoc
    Pop $0
    ExecShell "open" "$(VFURL)"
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

; A file in use can be renamed, not deleted: its name is free at once, and nothing that waits
; for the restart can then take away a newer file of this name. $R9: 1 if it was in use.
!macro Remove path directory
    StrCpy $R9 0
    ${If} ${FileExists} "${path}"
        ClearErrors
        Delete "${path}"
        ${If} ${Errors}
            StrCpy $R9 1
            GetTempFileName $R8 "${directory}"
            Delete "$R8"
            ClearErrors
            Rename "${path}" "$R8"
            ${If} ${Errors}
                Delete /REBOOTOK "${path}"
            ${Else}
                Delete /REBOOTOK "$R8"
            ${EndIf}
        ${EndIf}
    ${EndIf}
    ClearErrors
!macroend

; An entry in the context menu of the drives, and the class of xfsmenu.dll that shows or hides it.
!macro Entry verb number text program arguments
    WriteRegStr HKLM "${CLASSES}\CLSID\${STATE}${number}}" "" "${NAME}"
    WriteRegStr HKLM "${CLASSES}\CLSID\${STATE}${number}}\InprocServer32" "" "$INSTDIR\xfsmenu.dll"
    WriteRegStr HKLM "${CLASSES}\CLSID\${STATE}${number}}\InprocServer32" "ThreadingModel" "Both"
    WriteRegStr HKLM "${DRIVEMENU}\${verb}" "" "${text}"
    WriteRegStr HKLM "${DRIVEMENU}\${verb}" "Icon" "$INSTDIR\${program}"
    WriteRegStr HKLM "${DRIVEMENU}\${verb}" "HasLUAShield" ""
    WriteRegStr HKLM "${DRIVEMENU}\${verb}" "CommandStateHandler" "${STATE}${number}}"
    WriteRegStr HKLM "${DRIVEMENU}\${verb}" "CommandStateSync" ""
    WriteRegStr HKLM "${DRIVEMENU}\${verb}\command" "" '"$INSTDIR\${program}" ${arguments}'
!macroend
!macro NoEntry verb number
    DeleteRegKey HKLM "${DRIVEMENU}\${verb}"
    DeleteRegKey HKLM "${CLASSES}\CLSID\${STATE}${number}}"
!macroend

; Before version 0.2, the product was called openXFS.
!macro RemoveOldName
    ReadRegStr $2 HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\openXFS" "UninstallString"
    ${If} $2 != ""
        DetailPrint "$(OLD)"
        StrCpy $3 $2 "" 1               ; without its quotes
        StrCpy $3 $3 -1
        ${GetParent} "$3" $4
        ; _?= : run in place, so that ExecWait really waits; it then can't delete itself
        ExecWait '"$3" /S _?=$4'
        Delete "$3"
        RMDir "$4"
        ClearErrors
    ${EndIf}
    ; what test versions of the driver may have left
    ReadRegStr $2 HKLM "System\CurrentControlSet\Services\openxfs" "ImagePath"
    ${If} $2 != ""
        nsExec::ExecToLog '"$SYSDIR\schtasks.exe" /delete /f /tn "openXFS\Optimisation"'
        Pop $0
        nsExec::ExecToLog '"$SYSDIR\sc.exe" delete openxfs'
        Pop $0
        ${DisableX64FSRedirection}
        Delete /REBOOTOK "$WINDIR\System32\drivers\openxfs.sys"
        ${EnableX64FSRedirection}
        ClearErrors
    ${EndIf}
    DeleteRegKey HKLM "Software\openXFS"
    ClearErrors
!macroend

Section
    ClearErrors
    !insertmacro RemoveOldName
    SetOutPath $INSTDIR
    File "..\build\xfsfmt.dll"
    File "..\build\get_volformat.exe"
    File "..\build\xfsdefrag.exe"
    File "..\build\uxfs.dll"
    File "..\build\signed\xfs_check.exe"
    File "..\build\xfsunlock.exe"
    File "..\build\xfsbitlocker.exe"
    File "..\build\xfsalert.exe"
    File /oname=COPYING.txt "..\third_party\xfsprogs\LICENSES\GPL-2.0"
    File /oname=LICENSE-VolFormat.txt "..\third_party\volformat\LICENSE"
    File /oname=LICENSE-inih.txt "..\third_party\inih\LICENSE.txt"
    ${If} ${Errors}
        SetErrorLevel 3
        Abort "$(FILES)"
    ${EndIf}

    WriteUninstaller "$INSTDIR\Uninstall.exe"
    WriteRegStr HKLM "${UNINSTALL}" "DisplayName" "${NAME}"
    WriteRegStr HKLM "${UNINSTALL}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKLM "${UNINSTALL}" "DisplayIcon" "$INSTDIR\Uninstall.exe"
    WriteRegStr HKLM "${UNINSTALL}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegStr HKLM "${UNINSTALL}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
    WriteRegDWORD HKLM "${UNINSTALL}" "NoModify" 1
    WriteRegDWORD HKLM "${UNINSTALL}" "NoRepair" 1

    ; for the copy of uxfs.dll in System32, and the messages of a repair
    WriteRegStr HKLM "Software\XFS for Windows" "InstallDir" "$INSTDIR"
    WriteRegExpandStr HKLM "${EVENTS}" "EventMessageFile" "%SystemRoot%\System32\EventCreate.exe"
    WriteRegDWORD HKLM "${EVENTS}" "TypesSupported" 7
    WriteRegExpandStr HKLM "${DRIVEREVENTS}" "EventMessageFile" "%SystemRoot%\System32\IoLogMsg.dll"
    WriteRegDWORD HKLM "${DRIVEREVENTS}" "TypesSupported" 7

    !insertmacro TestMode $1
    ${If} $1 == 0
        DetailPrint "$(NOTEST)"
        MessageBox MB_OK|MB_ICONEXCLAMATION "$(NOTESTBOX)" /SD IDOK
    ${Else}
        ${DisableX64FSRedirection}
        SetOutPath "$WINDIR\System32\drivers"
        File /oname=xfsfsd.new "..\build\signed\xfsfsd.sys"
        !insertmacro Remove "$OUTDIR\xfsfsd.sys" "$OUTDIR"
        ${If} $R9 == 1
            DetailPrint "$(LATER)"
        ${EndIf}
        Rename "$OUTDIR\xfsfsd.new" "$OUTDIR\xfsfsd.sys"
        ${If} ${Errors}
            Rename /REBOOTOK "$OUTDIR\xfsfsd.new" "$OUTDIR\xfsfsd.sys"
        ${EndIf}
        ; the repair window of Windows loads "U<filesystem>.dll" from System32
        ReadRegDWORD $3 HKLM "Software\XFS for Windows" "RepairLibrary"
        ClearErrors
        SetOutPath "$WINDIR\System32"
        ${If} $3 != 1
        ${AndIf} ${FileExists} "$OUTDIR\uxfs.dll"
            DetailPrint "$(OTHERDLL)"
        ${Else}
            WriteRegDWORD HKLM "Software\XFS for Windows" "RepairLibrary" 1
            File /oname=uxfs.new "..\build\uxfs.dll"
            !insertmacro Remove "$OUTDIR\uxfs.dll" "$OUTDIR"
            Rename "$OUTDIR\uxfs.new" "$OUTDIR\uxfs.dll"
            ${If} ${Errors}
                Rename /REBOOTOK "$OUTDIR\uxfs.new" "$OUTDIR\uxfs.dll"
            ${EndIf}
        ${EndIf}
        ${EnableX64FSRedirection}
        SetOutPath $INSTDIR
        ReadRegStr $2 HKLM "${DRIVER}" "ImagePath"
        ${If} $2 == ""
            nsExec::ExecToLog '"$SYSDIR\sc.exe" create xfsfsd type= filesys start= system group= "File System" binPath= System32\drivers\xfsfsd.sys DisplayName= "XFS for Windows"'
            Pop $0
        ${EndIf}
        ; TRIM and defragmentation without any user action, as for NTFS
        InitPluginsDir
        File "/oname=$PLUGINSDIR\optimisation.xml" "optimisation.xml"
        nsExec::ExecToLog '"$SYSDIR\schtasks.exe" /create /f /tn "XFS for Windows\Optimisation" /xml "$PLUGINSDIR\optimisation.xml"'
        Pop $0
        ${If} $0 <> 0
            DetailPrint "$(NOTASK)"
        ${EndIf}
        ; at logon, Windows says nothing by itself about a damaged disk that is already there
        File "/oname=$PLUGINSDIR\alert.xml" "alert.xml"
        nsExec::ExecToLog '"$SYSDIR\schtasks.exe" /create /f /tn "XFS for Windows\Alert" /xml "$PLUGINSDIR\alert.xml"'
        Pop $0
        ${If} $0 <> 0
            DetailPrint "$(NOALERT)"
        ${EndIf}
        ; entries of the drives; xfsmenu.dll hides them where they are of no use
        SetOutPath $INSTDIR
        File /oname=xfsmenu.new "..\build\xfsmenu.dll"
        !insertmacro Remove "$INSTDIR\xfsmenu.dll" "$INSTDIR"
        Rename "$INSTDIR\xfsmenu.new" "$INSTDIR\xfsmenu.dll"
        ${If} ${Errors}
            Rename /REBOOTOK "$INSTDIR\xfsmenu.new" "$INSTDIR\xfsmenu.dll"
        ${EndIf}
        !insertmacro Entry "XFSUnlock" 1 "$(UNLOCK)" "xfsunlock.exe" '"%1"'
        !insertmacro Entry "XFSLock" 2 "$(LOCK)" "xfsunlock.exe" '/lock "%1"'
        !insertmacro Entry "XFSBitLocker" 3 "$(BITLOCKER)" "xfsbitlocker.exe" '"%1"'
        nsExec::ExecToLog '"$SYSDIR\sc.exe" start xfsfsd'
        Pop $0
        ${If} $0 <> 0
        ${AndIf} $0 <> 1056      ; already started
            DetailPrint "$(NOSTART)"
            MessageBox MB_OK|MB_ICONEXCLAMATION "$(NOSTARTBOX)" /SD IDOK
        ${EndIf}
        ; the entry of "This PC", that WriteRegStr can't add
        ExecWait '"$INSTDIR\xfsunlock.exe" /menu'
    ${EndIf}

    ; XFS for Windows stays installed if VolFormat can't be, for example offline, but
    ; without the XFS entry: running this program again later is enough
    StrCpy $0 -1
    ${If} $VolFormat <> 0
        DetailPrint "$(SEARCH)"
        nsExec::ExecToLog '"$INSTDIR\get_volformat.exe"'
        Pop $0
    ${EndIf}
    ${If} $0 == 0
        ; blocks of more than 4096 bytes need Linux 6.12: not offered
        WriteRegStr   HKLM "${FORMAT}\XFS" "Library" "$INSTDIR\xfsfmt.dll"
        WriteRegStr   HKLM "${FORMAT}\XFS" "BlockSizes" "1024 2048 4096"
        WriteRegDWORD HKLM "${FORMAT}\XFS" "LabelMax" 12
        ; chkdsk, through the uraw.dll of VolFormat: "XFSB" at the start of the volume
        WriteRegStr   HKLM "${CHECK}\XFS" "Library" "$INSTDIR\uxfs.dll"
        WriteRegStr   HKLM "${CHECK}\XFS" "Signatures" "0:58465342"
        ; "defrag X:", through the defrag.com of VolFormat; no /S: a busy disk is a failure
        WriteRegStr   HKLM "${CHECK}\XFS" "OptimizeProgram" "$INSTDIR\xfsdefrag.exe"
        WriteRegStr   HKLM "${CHECK}\XFS" "OptimizeArguments" "%1 /O"
        WriteRegStr   HKLM "${CHECK}\XFS" "OptimizeAnalyze" "%1 /A"
        WriteRegStr   HKLM "${CHECK}\XFS" "OptimizeDefrag" "%1 /D"
        WriteRegStr   HKLM "${CHECK}\XFS" "OptimizeTrim" "%1 /L"
    ${Else}
        DeleteRegKey HKLM "${FORMAT}\XFS"
        DeleteRegKey HKLM "${CHECK}\XFS"
        DeleteRegKey /ifempty HKLM "${CHECK}"
        DeleteRegKey /ifempty HKLM "${FORMAT}"
        DeleteRegKey /ifempty HKLM "Software\VolFormat"
        ${If} $VolFormat <> 0
            DetailPrint "$(NOVF)"
            MessageBox MB_OK|MB_ICONEXCLAMATION "$(NOVFBOX)" /SD IDOK
        ${EndIf}
    ${EndIf}
SectionEnd

; VolFormat stays: other drivers may use it
; a filesystem can't be removed from a running Windows
Section "Uninstall"
    nsExec::ExecToLog '"$SYSDIR\schtasks.exe" /delete /f /tn "XFS for Windows\Optimisation"'
    Pop $0
    nsExec::ExecToLog '"$SYSDIR\schtasks.exe" /delete /f /tn "XFS for Windows\Alert"'
    Pop $0
    ReadRegStr $2 HKLM "${DRIVER}" "ImagePath"
    ${If} $2 != ""
        nsExec::ExecToLog '"$SYSDIR\sc.exe" delete xfsfsd'
        Pop $0
        ${DisableX64FSRedirection}
        !insertmacro Remove "$WINDIR\System32\drivers\xfsfsd.sys" "$WINDIR\System32\drivers"
        ${EnableX64FSRedirection}
    ${EndIf}
    ReadRegDWORD $3 HKLM "Software\XFS for Windows" "RepairLibrary"
    ${If} $3 == 1
        ${DisableX64FSRedirection}
        !insertmacro Remove "$WINDIR\System32\uxfs.dll" "$WINDIR\System32"
        ${EnableX64FSRedirection}
    ${EndIf}
    !insertmacro NoEntry "XFSUnlock" 1
    !insertmacro NoEntry "XFSLock" 2
    !insertmacro NoEntry "XFSBitLocker" 3
    !insertmacro Remove "$INSTDIR\xfsmenu.dll" "$INSTDIR"
    DeleteRegKey HKLM "${PCMENU}\XFSUnlock"
    DeleteRegKey HKLM "${EVENTS}"
    DeleteRegKey HKLM "${DRIVEREVENTS}"
    DeleteRegKey HKLM "${FORMAT}\XFS"
    DeleteRegKey HKLM "${CHECK}\XFS"
    DeleteRegKey /ifempty HKLM "${CHECK}"
    DeleteRegKey /ifempty HKLM "${FORMAT}"
    DeleteRegKey /ifempty HKLM "Software\VolFormat"
    DeleteRegKey HKLM "${UNINSTALL}"
    DeleteRegKey HKLM "Software\XFS for Windows"
    Delete "$INSTDIR\xfsfmt.dll"
    Delete "$INSTDIR\get_volformat.exe"
    Delete "$INSTDIR\xfsdefrag.exe"
    Delete "$INSTDIR\uxfs.dll"
    Delete "$INSTDIR\xfs_check.exe"
    Delete "$INSTDIR\xfsunlock.exe"
    Delete "$INSTDIR\xfsbitlocker.exe"
    Delete "$INSTDIR\xfsalert.exe"
    Delete "$INSTDIR\COPYING.txt"
    Delete "$INSTDIR\LICENSE-VolFormat.txt"
    Delete "$INSTDIR\LICENSE-inih.txt"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir /REBOOTOK "$INSTDIR"
SectionEnd
