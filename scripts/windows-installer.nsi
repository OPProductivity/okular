; SPDX-License-Identifier: GPL-2.0-or-later
Unicode true
!include "MUI2.nsh"
!include "FileFunc.nsh"

!define APP "Okular (OPProductivity Fork)"
!define APP_KEY "Software\OPProductivity\OkularInstaller"
!define APPS "Software\RegisteredApplications"
!define UNINSTALL "Software\Microsoft\Windows\CurrentVersion\Uninstall\OPProductivity.Okular"
!define PROG_ID "OPProductivity.OkularInstaller.PDF"
!define LINK "$SMPROGRAMS\Okular (OPProductivity Fork)\Okular.lnk"

Name "${APP}"
OutFile "${OUTPUT}"
InstallDir "$LOCALAPPDATA\Programs\OPProductivity\Okular"
RequestExecutionLevel user
SetCompressor /SOLID lzma
XPStyle on

Var NoRegister

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_SHOWREADME
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Open Windows Default Apps"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION OpenDefaults
!define MUI_FINISHPAGE_SHOWREADME_NOTCHECKED
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/NoRegister" $1
  ${IfNot} ${Errors}
    StrCpy $NoRegister "1"
  ${EndIf}
FunctionEnd

Function OpenDefaults
  ${If} $NoRegister != "1"
    ExecShell "open" "ms-settings:defaultapps?registeredAppUser=Okular%20%28OPProductivity%20Fork%29"
  ${EndIf}
FunctionEnd

Section
  SetShellVarContext current
  ; A new package must never overwrite a Craft prefix or an unrelated directory.
  FindFirst $0 $1 "$INSTDIR\*"
  ${DoWhile} $1 != ""
    ${If} $1 != "."
    ${AndIf} $1 != ".."
      FindClose $0
      MessageBox MB_OK|MB_ICONSTOP "Choose an empty directory. To replace a packaged installation, uninstall it first." /SD IDOK
      SetErrorLevel 1
      Quit
    ${EndIf}
    FindNext $0 $1
  ${Loop}
  FindClose $0

  SetOutPath "$INSTDIR"
  ClearErrors
  File /r "${PAYLOAD}\*"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  ${If} ${Errors}
    SetErrorLevel 1
    Quit
  ${EndIf}

  ${If} $NoRegister != "1"
    CreateDirectory "$SMPROGRAMS\Okular (OPProductivity Fork)"
    CreateShortCut "${LINK}" "$INSTDIR\bin\okular.exe"
    WriteRegStr HKCU "${APP_KEY}" "InstallDir" "$INSTDIR"
    WriteRegStr HKCU "${APP_KEY}\Capabilities" "ApplicationName" "${APP}"
    WriteRegStr HKCU "${APP_KEY}\Capabilities" "ApplicationDescription" "View and annotate PDF documents."
    WriteRegStr HKCU "${APP_KEY}\Capabilities\FileAssociations" ".pdf" "${PROG_ID}"
    WriteRegStr HKCU "${APPS}" "${APP}" "${APP_KEY}\Capabilities"
    WriteRegStr HKCU "Software\Classes\${PROG_ID}" "" "PDF document"
    WriteRegStr HKCU "Software\Classes\${PROG_ID}\DefaultIcon" "" "$INSTDIR\bin\okular.exe,0"
    WriteRegStr HKCU "Software\Classes\${PROG_ID}\shell\open\command" "" '$\"$INSTDIR\bin\okular.exe$\" $\"%1$\"'
    WriteRegNone HKCU "Software\Classes\.pdf\OpenWithProgids" "${PROG_ID}"
    WriteRegStr HKCU "${UNINSTALL}" "DisplayName" "${APP}"
    WriteRegStr HKCU "${UNINSTALL}" "DisplayIcon" "$INSTDIR\bin\okular.exe"
    WriteRegStr HKCU "${UNINSTALL}" "DisplayVersion" "${REVISION}"
    WriteRegStr HKCU "${UNINSTALL}" "UninstallString" '$\"$INSTDIR\Uninstall.exe$\"'
    WriteRegDWORD HKCU "${UNINSTALL}" "NoModify" 1
    WriteRegDWORD HKCU "${UNINSTALL}" "NoRepair" 1
    System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  ${EndIf}
SectionEnd

Section "Uninstall"
  SetShellVarContext current
  ReadRegStr $0 HKCU "${APP_KEY}" "InstallDir"
  ${If} $0 == $INSTDIR
    Delete "${LINK}"
    RMDir "$SMPROGRAMS\Okular (OPProductivity Fork)"
    DeleteRegValue HKCU "${APPS}" "${APP}"
    DeleteRegValue HKCU "Software\Classes\.pdf\OpenWithProgids" "${PROG_ID}"
    DeleteRegKey HKCU "Software\Classes\${PROG_ID}"
    DeleteRegKey HKCU "${APP_KEY}"
    DeleteRegKey HKCU "${UNINSTALL}"
    System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  ${EndIf}
  !include "${REMOVE_LIST}"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
