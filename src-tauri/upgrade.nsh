; Validate the machine registration before the wizard and again before copying.
!define WATCHMAN_OLD_KEY "Software\Noman Dhoni\Watchman"
!define WATCHMAN_LEGACY_KEY "Software\blinkeye\Watchman"
Var WatchmanWait
Var WatchmanPriorVersion
!macro WATCHMAN_INSTALL_GUARD
Function CheckWatchmanTarget
  StrCpy $INSTDIR "$PROGRAMFILES64\Watchman"
  StrCpy $WatchmanWait 0
  StrCpy $WatchmanPriorVersion ""
  ; An updater may still be flushing history just after launching setup.
  ; Wait only on an update. Never kill a monitor to get the files unlocked.
  ${If} $PassiveMode == 1
  ${AndIf} $UpdateMode == 1
    StrCpy $WatchmanWait 40
  ${EndIf}
  ReadRegStr $1 SHCTX "${UNINSTKEY}" "Publisher"
  ReadRegStr $2 SHCTX "${MANUPRODUCTKEY}" ""
  ReadRegStr $5 SHCTX "${WATCHMAN_OLD_KEY}" ""
  ReadRegStr $6 SHCTX "${WATCHMAN_LEGACY_KEY}" ""
  ${If} $1 == ""
    ReadRegStr $3 SHCTX "${UNINSTKEY}" "DisplayVersion"
    StrCmp $3 "" 0 wrong_target
    ReadRegStr $3 SHCTX "${UNINSTKEY}" "UninstallString"
    StrCmp $3 "" 0 wrong_target
    ReadRegStr $3 HKCU "${UNINSTKEY}" "DisplayName"
    StrCmp $3 "" 0 wrong_target
    StrCmp $2 "" +2
    StrCmp $2 "$INSTDIR" 0 wrong_target
    StrCmp $5 "" +2
    StrCmp $5 "$INSTDIR" 0 wrong_target
    StrCmp $6 "" +2
    StrCmp $6 "$INSTDIR" 0 wrong_target
    IfFileExists "$INSTDIR\*.*" wrong_target 0
    StrCpy $UpdateMode 0
    StrCpy $NoShortcutMode 0
    Goto check_running
  ${EndIf}

  ; Ignore /D. Only reuse a registered location when the publisher, ARP
  ; entry, uninstaller and installed binary agree, including custom paths.
  StrCpy $UpdateMode 1
  StrCpy $NoShortcutMode 1
  ${If} $1 == "Noman Dhoni"
    StrCpy $4 $5
  ${ElseIf} $1 == "${MANUFACTURER}"
    StrCpy $4 $2
  ${ElseIf} $1 == "blinkeye"
    StrCpy $4 $6
  ${Else}
    Goto wrong_target
  ${EndIf}
  StrCmp $4 "" wrong_target
  StrCpy $3 $4 2 1
  StrCmp $3 ":\" 0 wrong_target
  StrLen $3 $4
  IntCmp $3 3 wrong_target wrong_target 0
  GetFullPathName $INSTDIR "$4"
  StrCmp $4 "$INSTDIR" 0 wrong_target
  StrCmp $2 "" +2
  StrCmp $2 "$INSTDIR" 0 wrong_target
  StrCmp $5 "" +2
  StrCmp $5 "$INSTDIR" 0 wrong_target
  StrCmp $6 "" +2
  StrCmp $6 "$INSTDIR" 0 wrong_target
  ReadRegStr $3 SHCTX "${UNINSTKEY}" "InstallLocation"
  StrCmp $3 '$\"$INSTDIR$\"' 0 wrong_target
  ReadRegStr $3 SHCTX "${UNINSTKEY}" "UninstallString"
  StrCmp $3 '$\"$INSTDIR\uninstall.exe$\"' 0 wrong_target
  ReadRegStr $3 SHCTX "${UNINSTKEY}" "MainBinaryName"
  StrCmp $3 "${MAINBINARYNAME}.exe" 0 wrong_target
  IfFileExists "$INSTDIR\uninstall.exe" 0 wrong_target
  ReadRegStr $WatchmanPriorVersion SHCTX "${UNINSTKEY}" "DisplayVersion"
  StrCpy $8 0x00020000
  ${If} $WatchmanPriorVersion == "1.0.5"
    StrCmp $1 "blinkeye" 0 wrong_target
    StrCpy $8 0x00010000
    StrCpy $3 0x00050000
  ${ElseIf} $WatchmanPriorVersion == "2.0.0"
    StrCmp $1 "blinkeye" 0 wrong_target
    StrCpy $3 0
  ${ElseIf} $WatchmanPriorVersion == "2.0.1"
    StrCmp $1 "Noman Dhoni" 0 wrong_target
    StrCpy $3 0x00010000
  ${ElseIf} $WatchmanPriorVersion == "2.0.2"
    StrCmp $1 "blinkeye" wrong_target
    StrCpy $3 0x00020000
  ${ElseIf} $WatchmanPriorVersion == "2.0.3-rc.1"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.1"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.2"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.3"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.4"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.5"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.6"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.7"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.8"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.9"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.10"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.11"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.12"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.13"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.14"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.15"
  ${OrIf} $WatchmanPriorVersion == "2.0.3-test.16"
    StrCmp $1 "blinkeye" wrong_target
    StrCpy $3 0x00030000
  ${Else}
    Goto wrong_target
  ${EndIf}
  ClearErrors
  GetDLLVersion "$INSTDIR\watchman.exe" $1 $2
  IfErrors wrong_target
  IntCmp $1 $8 0 wrong_target wrong_target
  IntCmp $2 $3 0 wrong_target wrong_target

check_running:
  FindWindow $1 "WatchmanWindowClass"
  StrCmp $1 0 0 wait_for_exit
  nsis_tauri_utils::FindProcess "watchman.exe"
  Pop $1
  ; The process plugin returns zero when it finds a matching executable.
  StrCmp $1 0 wait_for_exit
  StrCpy $R0 1
  Return

wait_for_exit:
  IntCmp $WatchmanWait 0 still_running still_running 0
  IntOp $WatchmanWait $WatchmanWait - 1
  Sleep 250
  Goto check_running

wrong_target:
  MessageBox MB_OK|MB_ICONSTOP "Watchman found an unsupported version or conflicting installation. Check Installed apps and the installation folder. No files were replaced." /SD IDOK
  SetErrorLevel 10
  Abort
still_running:
  MessageBox MB_OK|MB_ICONINFORMATION "Exit Watchman from its system tray menu. Wait for it to finish saving, then run this update again." /SD IDOK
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
  ; Replace only the known v1 helper files during migration.
  ${If} $WatchmanPriorVersion == "1.0.5"
  Delete "$INSTDIR\scripts\temperature_probe.ps1"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\Aga.Controls.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\BlackSharp.Core.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\DiskInfoToolkit.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\HidSharp.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\LibreHardwareMonitorLib.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\Microsoft.Bcl.AsyncInterfaces.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\Microsoft.Bcl.HashCode.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\Microsoft.Win32.TaskScheduler.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\OxyPlot.WindowsForms.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\OxyPlot.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\RAMSPDToolkit-NDD.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Buffers.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.CodeDom.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Collections.Immutable.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Formats.Nrbf.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.IO.Pipelines.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Memory.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Numerics.Vectors.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Reflection.Metadata.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Resources.Extensions.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Runtime.CompilerServices.Unsafe.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Security.AccessControl.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Security.Principal.Windows.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Text.Encodings.Web.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Text.Json.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Threading.AccessControl.dll"
  Delete "$INSTDIR\vendor\libre-hardware-monitor\System.Threading.Tasks.Extensions.dll"
  RMDir "$INSTDIR\scripts"
  RMDir "$INSTDIR\vendor\libre-hardware-monitor"
  RMDir "$INSTDIR\vendor"
  ${EndIf}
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
