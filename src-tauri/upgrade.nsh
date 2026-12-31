; Private upgrade for the existing machine-wide native installation only.
; Called before showing the wizard and again immediately before copying.
!define WATCHMAN_OLD_KEY "Software\Noman Dhoni\Watchman"
!macro WATCHMAN_TEST_GUARD
Function CheckWatchmanTarget
  StrCpy $INSTDIR "$PROGRAMFILES64\Watchman"
  StrCpy $UpdateMode 1
  StrCpy $NoShortcutMode 1
  ; The existing publisher must match its own install key. Never take
  ; over a conflicting path registered under the new publisher.
  ReadRegStr $1 SHCTX "${UNINSTKEY}" "Publisher"
  ReadRegStr $2 SHCTX "${MANUPRODUCTKEY}" ""
!ifdef WATCHMAN_ACTIVATION_SETUP
  ; Permit a new install only if there is no installed app or competing location.
  ; A leftover publisher path is harmless when it matches the fixed target.
  ${If} $1 == ""
    ${If} $2 != ""
      StrCmp $2 "$INSTDIR" 0 wrong_target
    ${EndIf}
    ReadRegStr $3 SHCTX "${UNINSTKEY}" "DisplayVersion"
    StrCmp $3 "" 0 wrong_target
    ReadRegStr $3 SHCTX "${UNINSTKEY}" "UninstallString"
    StrCmp $3 "" 0 wrong_target
    ReadRegStr $3 SHCTX "${WATCHMAN_OLD_KEY}" ""
    ${If} $3 != ""
      StrCmp $3 "$INSTDIR" 0 wrong_target
    ${EndIf}
    ReadRegStr $3 SHCTX "Software\blinkeye\Watchman" ""
    ${If} $3 != ""
      StrCmp $3 "$INSTDIR" 0 wrong_target
    ${EndIf}
    ReadRegStr $3 HKCU "${UNINSTKEY}" "DisplayName"
    StrCmp $3 "" 0 wrong_target
    IfFileExists "$INSTDIR\*.*" wrong_target 0
    StrCpy $UpdateMode 0
    StrCpy $NoShortcutMode 0
    Goto check_running
  ${EndIf}
!endif
  ${If} $1 == "Noman Dhoni"
    ReadRegStr $1 SHCTX "${WATCHMAN_OLD_KEY}" ""
    StrCmp $1 "$INSTDIR" 0 wrong_target
    ${If} $2 != ""
      StrCmp $2 "$INSTDIR" 0 wrong_target
    ${EndIf}
  ${ElseIf} $1 == "${MANUFACTURER}"
    StrCmp $2 "$INSTDIR" 0 wrong_target
  ${Else}
    Goto wrong_target
  ${EndIf}
  ReadRegStr $1 SHCTX "${UNINSTKEY}" "InstallLocation"
  StrCmp $1 '$\"$INSTDIR$\"' 0 wrong_target
  ReadRegStr $1 SHCTX "${UNINSTKEY}" "UninstallString"
  StrCmp $1 '$\"$INSTDIR\uninstall.exe$\"' 0 wrong_target
  ReadRegStr $1 SHCTX "${UNINSTKEY}" "DisplayVersion"
  ; Check the exact prerelease suffix too. These test releases share the same
  ; Windows file numbers, as will the eventual final 2.0.3.
  ${If} $1 == "2.0.2"
    StrCpy $3 0x00020000
  ${ElseIf} $1 == "2.0.3-test.1"
  ${OrIf} $1 == "2.0.3-test.2"
  ${OrIf} $1 == "2.0.3-test.3"
  ${OrIf} $1 == "2.0.3-test.4"
  ${OrIf} $1 == "2.0.3-test.5"
  ${OrIf} $1 == "2.0.3-test.6"
  ${OrIf} $1 == "2.0.3-test.7"
  ${OrIf} $1 == "2.0.3-test.8"
!ifdef WATCHMAN_ACTIVATION_SETUP
  ${OrIf} $1 == "2.0.3-test.9"
  ${OrIf} $1 == "2.0.3-test.10"
  ${OrIf} $1 == "2.0.3-test.11"
  ${OrIf} $1 == "2.0.3-test.12"
  ${OrIf} $1 == "2.0.3-test.13"
  ${OrIf} $1 == "2.0.3-test.14"
  ${OrIf} $1 == "2.0.3-test.15"
  ${OrIf} $1 == "2.0.3-test.16"
!endif
    StrCpy $3 0x00030000
  ${Else}
    Goto wrong_target
  ${EndIf}
  ReadRegStr $1 SHCTX "${UNINSTKEY}" "MainBinaryName"
  StrCmp $1 "${MAINBINARYNAME}.exe" 0 wrong_target
  IfFileExists "$INSTDIR\uninstall.exe" 0 wrong_target
  ClearErrors
  GetDLLVersion "$INSTDIR\watchman.exe" $1 $2
  IfErrors wrong_target
  IntCmp $1 0x00020000 0 wrong_target wrong_target
  IntCmp $2 $3 0 wrong_target wrong_target

  ; A portable copy shares the same window class and profile. Do not kill
  ; either process or write files while its engine could be flushing history.
check_running:
  FindWindow $1 "WatchmanWindowClass"
  StrCmp $1 0 0 still_running
  nsis_tauri_utils::FindProcess "watchman.exe"
  Pop $1
  StrCmp $1 0 still_running
  StrCpy $R0 1
  Return

wrong_target:
!ifdef WATCHMAN_ACTIVATION_SETUP
  MessageBox MB_OK|MB_ICONSTOP "Watchman found a conflicting installation. Check the installation folder and Installed apps. No files were replaced." /SD IDOK
!else
  MessageBox MB_OK|MB_ICONSTOP "This test requires Watchman 2.0.2 or 2.0.3-test.1 through 2.0.3-test.8 in $PROGRAMFILES64\Watchman. Setup stopped without installing another copy." /SD IDOK
!endif
  SetErrorLevel 10
  Abort
still_running:
  MessageBox MB_OK|MB_ICONINFORMATION "Exit Watchman from its system tray menu, including any portable test build. Wait for it to finish saving, then run this update again." /SD IDOK
  SetErrorLevel 11
  Abort
FunctionEnd
!macroend

!macro NSIS_HOOK_PREINSTALL
  Call CheckWatchmanTarget
!macroend

; Remove only the matching legacy path after both replacement entries
; have been written. Retain all other values and other products.
!macro NSIS_HOOK_POSTINSTALL
  ReadRegStr $1 SHCTX "${MANUPRODUCTKEY}" ""
  ReadRegStr $2 SHCTX "${UNINSTKEY}" "Publisher"
  ReadRegStr $3 SHCTX "${WATCHMAN_OLD_KEY}" ""
  ${If} $1 == "$INSTDIR"
  ${AndIf} $2 == "${MANUFACTURER}"
  ${AndIf} $3 == "$INSTDIR"
    DeleteRegValue SHCTX "${WATCHMAN_OLD_KEY}" ""
    DeleteRegKey /ifempty SHCTX "${WATCHMAN_OLD_KEY}"
  ${EndIf}
!macroend

; The native binary performs the same current-user startup cleanup as v2.0.2.
!macro NSIS_HOOK_PREUNINSTALL
  IfFileExists "$INSTDIR\watchman.exe" 0 done_cleanup
  ExecWait '"$INSTDIR\watchman.exe" --uninstall-cleanup' $0
  ${If} $0 != 0
    DetailPrint "Startup registration cleanup returned $0."
  ${EndIf}
done_cleanup:
!macroend
