; CoreVideo Edge Windows installer (isolated test builds).
; Built by scripts\package-release.ps1, which passes:
;   /DRELEASE_ID=<build-id>  /DAPP_VERSION=<x.y.z>
;   /DSTAGE_DIR=<staged CoreVideoEdge folder>  /DVCREDIST=<vc_redist.x64.exe>
;   /DOUTFILE=<Setup .exe path>  /DICON=<CoreVideoEdge.ico>
;
; Per-user install into %LOCALAPPDATA%\Programs\CoreVideoEdge-builds\<build-id>.
; The only step that can ask for elevation is the Microsoft VC++ runtime, and
; only when this machine does not already have it.

Unicode true
SetCompressor /SOLID lzma
RequestExecutionLevel user

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"

!define PRODUCT     "CoreVideo Edge"
!define UNINST_KEY  "Software\Microsoft\Windows\CurrentVersion\Uninstall\CoreVideoEdge"

Name "${PRODUCT} ${RELEASE_ID}"
OutFile "${OUTFILE}"
InstallDir "$LOCALAPPDATA\Programs\CoreVideoEdge-builds\${RELEASE_ID}"
BrandingText "${PRODUCT} ${BUILD_LABEL}"
!ifdef SIGN_TOOL
  !uninstfinalize '"${SIGN_TOOL}" sign /q /sha1 ${SIGNER} /fd SHA256 /d "CoreVideo Edge self-signed test beta" "%1"' = 0
!endif

VIProductVersion "${APP_VERSION}.0"
VIAddVersionKey "ProductName" "${PRODUCT}"
VIAddVersionKey "ProductVersion" "${RELEASE_ID}"
VIAddVersionKey "FileVersion" "${APP_VERSION}"
VIAddVersionKey "FileDescription" "${PRODUCT} installer"
VIAddVersionKey "LegalCopyright" "iamfatness"

!define MUI_ICON "${ICON}"
!define MUI_UNICON "${ICON}"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\CoreVideoEdge.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Start ${PRODUCT}"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "${PRODUCT} needs 64-bit Windows." /SD IDOK
    Abort
  ${EndIf}
FunctionEnd

!macro CheckExclusive PREFIX
Function ${PREFIX}CheckUnlocked
  Pop $0
  System::Call 'kernel32::CreateFileW(w r0, i 0xC0000000, i 0, p 0, i 3, i 0x80, p 0) p.r1'
  ${If} $1 == -1
    MessageBox MB_ICONSTOP "Close CoreVideo Edge and any open recording helpers before continuing. File in use or access denied at $0" /SD IDOK
    SetErrorLevel 2
    Abort
  ${EndIf}
  System::Call 'kernel32::CloseHandle(p r1)'
FunctionEnd
!macroend
!insertmacro CheckExclusive ""
!insertmacro CheckExclusive "un."

Section "CoreVideo Edge" SecMain
  SectionIn RO

  ; Refuse to overwrite a running copy: its files are locked mid-show.
  FindWindow $0 "" "CoreVideo Edge"
  ${If} $0 <> 0
    MessageBox MB_ICONEXCLAMATION "Close ${PRODUCT} before installing." /SD IDOK
    SetErrorLevel 2
    Abort
  ${EndIf}

  ; Never replace or remove a prior install tree. Refuse a nonempty
  ; destination, including a custom directory or a previous interrupted run.
  ReadRegStr $3 HKCU "${UNINST_KEY}" "InstallLocation"
  ${If} $3 != ""
    ${If} ${FileExists} "$3\CoreVideoEdge.exe"
      Push "$3\CoreVideoEdge.exe"
      Call CheckUnlocked
    ${EndIf}
    ${If} ${FileExists} "$3\corevideo-edge.exe"
      Push "$3\corevideo-edge.exe"
      Call CheckUnlocked
    ${EndIf}
    ${If} ${FileExists} "$3\corevideo-edge-iso.exe"
      Push "$3\corevideo-edge-iso.exe"
      Call CheckUnlocked
    ${EndIf}
    ${If} ${FileExists} "$3\corevideo-zoom-engine.exe"
      Push "$3\corevideo-zoom-engine.exe"
      Call CheckUnlocked
    ${EndIf}
  ${EndIf}
  ${If} ${FileExists} "$INSTDIR\*.*"
    MessageBox MB_ICONSTOP "Choose a new empty install location. Existing files were left in place." /SD IDOK
    SetErrorLevel 3
    Abort
  ${EndIf}

  ClearErrors
  SetOutPath "$INSTDIR"
  SetOverwrite off
  File /r "${STAGE_DIR}\*.*"
  ${If} ${Errors}
    MessageBox MB_ICONSTOP "Could not stage this build. The previous installation remains registered." /SD IDOK
    SetErrorLevel 4
    Abort
  ${EndIf}

  ; Microsoft VC++ 2015-2022 runtime (the node, engine and Zoom SDK need it).
  SetRegView 64
  ReadRegDWORD $1 HKLM "SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64" "Installed"
  SetRegView 32
  ${If} $1 <> 1
    DetailPrint "Installing the Microsoft Visual C++ runtime..."
    SetOutPath "$PLUGINSDIR"
    File "/oname=vc_redist.x64.exe" "${VCREDIST}"
    ClearErrors
    ExecWait '"$PLUGINSDIR\vc_redist.x64.exe" /install /quiet /norestart' $2
    ${If} ${Errors}
      SetErrorLevel 5
      Abort
    ${EndIf}
    ; 0 ok, 1638 newer already present, 3010 ok + reboot later.
    ${If} $2 <> 0
    ${AndIf} $2 <> 1638
    ${AndIf} $2 <> 3010
      MessageBox MB_ICONSTOP "Microsoft Visual C++ runtime failed (code $2). The previous installation remains registered." /SD IDOK
      SetErrorLevel 5
      Abort
    ${EndIf}
    SetOutPath "$INSTDIR"
  ${EndIf}

  ClearErrors
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  ${If} ${Errors}
    SetErrorLevel 6
    Abort
  ${EndIf}
  CreateDirectory "$SMPROGRAMS"
  CreateShortcut "$SMPROGRAMS\${PRODUCT}.lnk" "$INSTDIR\CoreVideoEdge.exe" "" "$INSTDIR\CoreVideoEdge.exe" 0

  WriteRegStr   HKCU "${UNINST_KEY}" "DisplayName" "${PRODUCT}"
  WriteRegStr   HKCU "${UNINST_KEY}" "DisplayVersion" "${RELEASE_ID}"
  WriteRegStr   HKCU "${UNINST_KEY}" "Publisher" "iamfatness"
  WriteRegStr   HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr   HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\CoreVideoEdge.exe"
  WriteRegStr   HKCU "${UNINST_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr   HKCU "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1
  ${If} ${Errors}
    MessageBox MB_ICONSTOP "Could not finish registering CoreVideo Edge. Check the Start menu and installation location." /SD IDOK
    SetErrorLevel 7
    Abort
  ${EndIf}
SectionEnd

Section "Uninstall"
  FindWindow $0 "" "CoreVideo Edge"
  ${If} $0 <> 0
    MessageBox MB_ICONEXCLAMATION "Close ${PRODUCT} before uninstalling." /SD IDOK
    SetErrorLevel 2
    Abort
  ${EndIf}

  ; Do not let an older uninstaller unregister a newer build.
  ReadRegStr $2 HKCU "${UNINST_KEY}" "InstallLocation"
  ${If} $2 != "$INSTDIR"
    MessageBox MB_ICONSTOP "This build is no longer the active installation." /SD IDOK
    SetErrorLevel 3
    Abort
  ${EndIf}
  !include "${LOCK_LIST}"
  Delete "$SMPROGRAMS\${PRODUCT}.lnk"

  ; corevideo:// is shared with CoreVideo Pro: remove it only while it still
  ; points at this install.
  ReadRegStr $1 HKCU "Software\Classes\corevideo\shell\open\command" ""
  StrLen $2 "$INSTDIR\CoreVideoEdge.exe$\""
  StrCpy $3 $1 $2 1
  ${If} $3 == "$INSTDIR\CoreVideoEdge.exe$\""
    DeleteRegKey HKCU "Software\Classes\corevideo"
  ${EndIf}

  DeleteRegKey HKCU "${UNINST_KEY}"
  ; Settings and sign-in (%LOCALAPPDATA%\CoreVideoEdge) and recordings stay.
  !include "${REMOVE_LIST}"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
