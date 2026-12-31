; SPDX-License-Identifier: GPL-3.0-or-later
; The Windows installer; build.sh runs this. For the user alone, which needs no
; administrator, or for everyone. A newer one finds what is installed and replaces
; it. Never ends Trophy by force: it may be writing a clip.
;
;   trophy-clips-setup-X.exe [/S] [/allusers] [/start=tray|window] [/D=C:\folder]      /S: no questions
;
; /start is how Trophy updates itself (src/gui/update.cpp), with /S: it has ended by then, and is started afterwards, also if
; that did not work. While something is recorded, or clips are being finished, such an update gives up.
;
; Defined by build.sh: VERSION, FROM (the folder with the programs), OUT, ICON,
; SIDE (the picture on the last page) and LISTS, where remove.nsh has a line for each file, so that nothing else goes.

Unicode true
SetCompressor /SOLID lzma
ManifestDPIAware true
RequestExecutionLevel user ; it starts itself again as administrator if need be

!include MUI2.nsh
!include LogicLib.nsh
!include WinVer.nsh
!include x64.nsh
!include FileFunc.nsh
!include nsDialogs.nsh

!define KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\trophy-clips"
!define RUN "Software\Microsoft\Windows\CurrentVersion\Run"

Name "Trophy"
OutFile "${OUT}"
BrandingText "Trophy ${VERSION}"

VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "Trophy"
VIAddVersionKey "FileDescription" "Trophy Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "SoWhatsGit, GPL-3.0-or-later"

Var Everyone ; 1: for all users
Var Old      ; the version that is there; empty: none
Var Busy
Var Radio
Var Start    ; tray, window or empty

!define MUI_ICON "${ICON}"
!define MUI_UNICON "${ICON}"
!define MUI_WELCOMEFINISHPAGE_BITMAP "${SIDE}"
!define MUI_COMPONENTSPAGE_NODESC
; Above the list, as a line in it would be cut off
!define MUI_COMPONENTSPAGE_TEXT_TOP "Check what you want. If Trophy starts with Windows, make sure ShadowPlay or other instant replay software is turned off."
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_FUNCTION StartTrophy
!define MUI_FINISHPAGE_RUN_TEXT "Start Trophy"
!define MUI_UNCONFIRMPAGE_TEXT_TOP "Your clips and your settings stay where they are."

Page custom ForWhom ForWhomLeave
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipIfUpdate
!insertmacro MUI_PAGE_COMPONENTS
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipIfUpdate
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

; ---- closing Trophy

; Sets $Busy to 1 if one of the programs runs: Windows does not let anybody
; write to them then. Only for who may write there at all: in Program Files that
; is an administrator.
!macro CheckFile name
  ${If} ${FileExists} "$INSTDIR\${name}"
    ClearErrors
    FileOpen $0 "$INSTDIR\${name}" a
    ${If} ${Errors}
      StrCpy $Busy 1
    ${Else}
      FileClose $0
    ${EndIf}
  ${EndIf}
!macroend
!macro CheckBusy
  StrCpy $Busy 0
  !insertmacro CheckFile "trophy-clips.exe"
  !insertmacro CheckFile "trophy-clips-gui.exe"
  !insertmacro CheckFile "trophy-clips-share.exe"
!macroend

!macro LeaveTrophy un
Function ${un}LeaveTrophy
  !insertmacro CheckBusy
  ${If} $Start != "" ; nobody is asked to stop
    ExecWait '"$INSTDIR\trophy-clips-gui.exe" --idle' $0
    ${If} $0 != 0
      SetErrorLevel 2
      Abort
    ${EndIf}
  ${EndIf}
  ${If} $Busy = 0
    Return
  ${EndIf}
  ${If} $Start == ""
    ExecWait '"$INSTDIR\trophy-clips-gui.exe" --quit'
  ${EndIf}
again:
  StrCpy $1 0
wait:
  !insertmacro CheckBusy
  ${If} $Busy = 0
    Return
  ${EndIf}
  IntOp $1 $1 + 1
  ${If} $1 < 20
  ${OrIf} $Start != ""
  ${AndIf} $1 < 80
    Sleep 250
    Goto wait
  ${EndIf}
  MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Trophy is still at work. It may be finishing a clip, which can take some minutes, a $\"Trim and share$\" window may be open, or somebody else may be using it.$\r$\n$\r$\nTry again once that is done." /SD IDCANCEL IDRETRY again
  SetErrorLevel 2
  Abort
FunctionEnd
!macroend
!insertmacro LeaveTrophy ""
!insertmacro LeaveTrophy "un."

; ---- for whom

; Goes on as administrator, if it is not one yet. $R9: 1 if it is.
!macro IsAdmin
  UserInfo::GetAccountType
  Pop $R9
  ${If} $R9 == "Admin"
    StrCpy $R9 1
  ${Else}
    StrCpy $R9 0
  ${EndIf}
!macroend

Function Elevate
  !insertmacro IsAdmin
  ${If} $R9 = 1
    Return
  ${EndIf}
  ; Now, as the administrator may be somebody else, whose Trophy is another one
  ${If} $Old != ""
  ${AndIf} $Start == ""
  ${AndIf} ${FileExists} "$INSTDIR\trophy-clips-gui.exe"
    ExecWait '"$INSTDIR\trophy-clips-gui.exe" --quit'
  ${EndIf}
  ${GetParameters} $R8
  ClearErrors
  ExecShell "runas" "$EXEPATH" "/allusers $R8"
  ${If} ${Errors}
    MessageBox MB_OK|MB_ICONEXCLAMATION "Installing for everyone needs an administrator's permission." /SD IDOK
    Call StartAgain
    SetErrorLevel 2
    Abort
  ${EndIf}
  Quit
FunctionEnd

Function UseEveryone
  StrCpy $Everyone 1
  SetShellVarContext all
FunctionEnd

Function .onInit
  ${IfNot} ${RunningX64}
  ${OrIfNot} ${AtLeastWin10}
  ${OrIfNot} ${AtLeastBuild} 19041
    MessageBox MB_OK|MB_ICONSTOP "Trophy needs 64-bit Windows 10, version 2004, or later." /SD IDOK
    SetErrorLevel 2
    Abort
  ${EndIf}
  SetRegView 64
  SetShellVarContext current
  StrCpy $Everyone 0

  ReadRegStr $R0 HKLM "${KEY}" "InstallLocation"
  ReadRegStr $R1 HKCU "${KEY}" "InstallLocation"
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/start=" $Start
  ClearErrors
  ${GetOptions} $0 "/allusers" $1
  ${IfNot} ${Errors}
    Call UseEveryone
  ${EndIf}
  ${If} $R0 != "" ; what is there decides
    Call UseEveryone
    ReadRegStr $Old HKLM "${KEY}" "DisplayVersion"
    StrCpy $INSTDIR $R0
  ${ElseIf} $R1 != ""
    ${If} $Everyone = 1
      MessageBox MB_OK|MB_ICONSTOP "Trophy is installed for one user already. Uninstall that first." /SD IDOK
      SetErrorLevel 2
      Abort
    ${EndIf}
    ReadRegStr $Old HKCU "${KEY}" "DisplayVersion"
    StrCpy $INSTDIR $R1
  ${EndIf}
  ${If} $Everyone = 1
  ${AndIf} ${Silent}
    Call Elevate
  ${EndIf}
  ${If} $INSTDIR == ""
    Call UsualFolder
  ${EndIf}
FunctionEnd

Function UsualFolder
  ${If} $Everyone = 1
    StrCpy $INSTDIR "$PROGRAMFILES64\trophy-clips"
  ${Else}
    StrCpy $INSTDIR "$LOCALAPPDATA\Programs\trophy-clips"
  ${EndIf}
FunctionEnd

Function ForWhom
  !insertmacro IsAdmin
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/allusers" $1
  ${IfNot} ${Errors}
  ${AndIf} $R9 = 1
    Abort ; answered before it started again
  ${EndIf}
  ${If} $Old != ""
    !insertmacro MUI_HEADER_TEXT "Update Trophy" "Your settings and your clips stay as they are."
  ${Else}
    !insertmacro MUI_HEADER_TEXT "Install Trophy" "Who is going to use it on this computer?"
  ${EndIf}
  nsDialogs::Create 1018
  Pop $0
  ${If} $Old != ""
    ${If} $Old == "${VERSION}"
      StrCpy $1 "Version ${VERSION} is installed already. This installs it again."
    ${Else}
      StrCpy $1 "This replaces version $Old with version ${VERSION}."
    ${EndIf}
    ${NSD_CreateLabel} 0 0 100% 12u "$1"
    Pop $0
    ${NSD_CreateLabel} 0 18u 100% 24u "$INSTDIR"
    Pop $0
    ${NSD_CreateLabel} 0 48u 100% 24u "If Trophy is running it will be closed. Whatever it has in memory that you have not saved is discarded."
    Pop $0
    GetDlgItem $0 $HWNDPARENT 1
    SendMessage $0 ${WM_SETTEXT} 0 "STR:&Update"
  ${Else}
    ${NSD_CreateRadioButton} 0 0 100% 12u "Just &me"
    Pop $0
    ${NSD_Check} $0
    ${NSD_CreateRadioButton} 0 18u 100% 12u "&Everyone (needs an administrator)"
    Pop $Radio
    ${If} $Everyone = 1
      ${NSD_Uncheck} $0
      ${NSD_Check} $Radio
    ${EndIf}
    ${NSD_CreateLabel} 0 40u 100% 24u "Everybody has settings and clips of their own either way."
    Pop $0
  ${EndIf}
  nsDialogs::Show
FunctionEnd

Function ForWhomLeave
  ${If} $Old == ""
    ${NSD_GetState} $Radio $0
    ${If} $0 = ${BST_CHECKED}
      Call UseEveryone
    ${Else}
      StrCpy $Everyone 0
      SetShellVarContext current
    ${EndIf}
    Call UsualFolder
  ${EndIf}
  ${If} $Everyone = 1
    Call Elevate
  ${EndIf}
FunctionEnd

Function SkipIfUpdate
  ${If} $Old != ""
    Abort
  ${EndIf}
FunctionEnd

; The desktop starts it, so that it does not run as administrator: it could not
; be reached by the user's other programs then, nor save where they expect.
Function StartTrophy
  Exec '"$WINDIR\explorer.exe" "$INSTDIR\trophy-clips-gui.exe"'
FunctionEnd

; After an update, whether it worked or not
Function StartAgain
  ${If} $Start == ""
    Return
  ${EndIf}
  ClearErrors
  InitPluginsDir
  ${If} $Start == "tray"
    CreateShortcut "$PLUGINSDIR\start.lnk" "$INSTDIR\trophy-clips-gui.exe" "--background"
  ${Else}
    CreateShortcut "$PLUGINSDIR\start.lnk" "$INSTDIR\trophy-clips-gui.exe"
  ${EndIf}
  !insertmacro IsAdmin
  ${If} $R9 = 1 ; through the desktop, as above, which takes a moment to read that file
    Exec '"$WINDIR\explorer.exe" "$PLUGINSDIR\start.lnk"'
    Sleep 5000
  ${ElseIf} $Start == "tray"
    Exec '"$INSTDIR\trophy-clips-gui.exe" --background'
  ${Else}
    Exec '"$INSTDIR\trophy-clips-gui.exe"'
  ${EndIf}
FunctionEnd

Function .onInstSuccess
  Call StartAgain
FunctionEnd

Function .onInstFailed
  Call StartAgain
FunctionEnd

; ---- installing

Section "Trophy" Main
  SectionIn RO
  Call LeaveTrophy
  ; What the older version had and this one has not
  ${If} ${FileExists} "$INSTDIR\uninstall.exe"
    ExecWait '"$INSTDIR\uninstall.exe" /S /files _?=$INSTDIR'
  ${EndIf}
  SetOutPath "$INSTDIR"
  SetOverwrite try
  ClearErrors
  File /r "${FROM}\*.*"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  ${If} ${Errors}
    MessageBox MB_OK|MB_ICONSTOP "Not all files could be written to $INSTDIR." /SD IDOK
    SetErrorLevel 2
    Abort
  ${EndIf}
  CreateShortcut "$SMPROGRAMS\Trophy.lnk" "$INSTDIR\trophy-clips-gui.exe"
  CreateShortcut "$SMPROGRAMS\Trophy - Trim and share.lnk" "$INSTDIR\trophy-clips-share.exe"

  ; An update leaves it as it is in the settings; otherwise the section below decides
  ReadRegStr $0 HKCU "${RUN}" "Trophy"
  ${If} $Old == ""
    DeleteRegValue HKCU "${RUN}" "Trophy"
  ${ElseIf} $0 != ""
    WriteRegStr HKCU "${RUN}" "Trophy" '"$INSTDIR\trophy-clips-gui.exe" --background'
  ${EndIf}

  SectionGetSize ${Main} $0
  WriteRegStr SHCTX "${KEY}" "DisplayName" "Trophy"
  WriteRegStr SHCTX "${KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr SHCTX "${KEY}" "DisplayIcon" "$INSTDIR\trophy-clips-gui.exe"
  WriteRegStr SHCTX "${KEY}" "Publisher" "SoWhatsGit"
  WriteRegStr SHCTX "${KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr SHCTX "${KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr SHCTX "${KEY}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegDWORD SHCTX "${KEY}" "EstimatedSize" $0
  WriteRegDWORD SHCTX "${KEY}" "NoModify" 1
  WriteRegDWORD SHCTX "${KEY}" "NoRepair" 1
SectionEnd

; The same as "Start recording when I log in" in the settings, which can undo it.
Section "Start with Windows, already recording" Login
  ${If} $Old == "" ; later it is up to the settings
    WriteRegStr HKCU "${RUN}" "Trophy" '"$INSTDIR\trophy-clips-gui.exe" --background'
  ${EndIf}
SectionEnd

Section /o "Shortcut on the desktop" Desktop
  CreateShortcut "$DESKTOP\Trophy.lnk" "$INSTDIR\trophy-clips-gui.exe"
SectionEnd

; ---- uninstalling

Function un.onInit
  SetRegView 64
  SetShellVarContext current
  ReadRegStr $R0 HKLM "${KEY}" "InstallLocation"
  ${If} $R0 == $INSTDIR
    SetShellVarContext all
    !insertmacro IsAdmin
    ${If} $R9 = 0
      ${GetParameters} $R8
      ExecShell "runas" "$INSTDIR\uninstall.exe" "$R8"
      Quit
    ${EndIf}
  ${EndIf}
FunctionEnd

Section "Uninstall"
  ${GetParameters} $R8
  ClearErrors
  ${GetOptions} $R8 "/files" $1
  StrCpy $R7 1
  ${If} ${Errors}
    StrCpy $R7 0
  ${EndIf}
  Call un.LeaveTrophy
  !include "${LISTS}\remove.nsh"
  ${If} $R7 = 1 ; only making room for a newer version
    Return
  ${EndIf}
  Delete "$INSTDIR\uninstall.exe"
  SetOutPath "$TEMP"
  RMDir "$INSTDIR" ; if nothing else is in there
  Delete "$SMPROGRAMS\Trophy.lnk"
  Delete "$SMPROGRAMS\Trophy - Trim and share.lnk"
  Delete "$DESKTOP\Trophy.lnk"
  ReadRegStr $0 HKCU "${RUN}" "Trophy"
  ${If} $0 == '"$INSTDIR\trophy-clips-gui.exe" --background'
    DeleteRegValue HKCU "${RUN}" "Trophy"
  ${EndIf}
  DeleteRegKey SHCTX "${KEY}"
SectionEnd
