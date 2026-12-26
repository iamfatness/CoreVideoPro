Unicode True
!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"
!include "WinVer.nsh"
!include "WordFunc.nsh"
!include "TextFunc.nsh"
; Uninstaller-side copies of the macros un.RemoveMediaRuntime uses.
!insertmacro un.TrimNewLines
!insertmacro un.WordFind
!include "generated.nsh"
Name "CoreVideo Pro ${RELEASE_ID}"
OutFile "${OUTPUT}"
InstallDir "$LOCALAPPDATA\Programs\CoreVideoPro\${RELEASE_ID}"
RequestExecutionLevel user
SetCompressor /SOLID lzma
SetCompressorDictSize 64
Icon "${PAYLOAD}\Assets\AppIcon.ico"
UninstallIcon "${PAYLOAD}\Assets\AppIcon.ico"
VIProductVersion "${PRODUCT_VERSION}"
VIAddVersionKey /LANG=1033 "ProductName" "${PRODUCT_NAME}"
VIAddVersionKey /LANG=1033 "ProductVersion" "${PRODUCT_VERSION}"
VIAddVersionKey /LANG=1033 "FileDescription" "CoreVideo Pro ${RELEASE_ID} Setup"
VIAddVersionKey /LANG=1033 "FileVersion" "${RELEASE_ID}"
VIAddVersionKey /LANG=1033 "LegalCopyright" "CoreVideo Pro"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\CoreVideoPro-${RELEASE_ID}"
!define SHORTCUT_NAME "CoreVideo Pro ${RELEASE_ID}"
; T2.7 / #474. ONE entry point that always opens the newest install. The owner
; accumulated five version-named desktop shortcuts, launched a build from three
; days earlier by mistake, and reported a defect against code that predated its
; fix. Beta testers will do exactly the same. The version-named shortcut stays,
; but only in the Start menu.
!define STABLE_SHORTCUT_NAME "CoreVideo Pro"
!if "${CHANNEL}" == "release"
!define WELCOME_INTRO "Install CoreVideo Pro ${RELEASE_ID} for your account.$\r$\n$\r$\nThis release is not yet code-signed, so Windows may show an unknown-publisher warning.$\r$\n$\r$\n"
!define FINISH_CHANNEL_NOTE ""
!else
!define WELCOME_INTRO "Install this Windows ${CHANNEL} for your account.$\r$\n$\r$\nThe app is unsigned. Use it for rehearsals and testing before an irreplaceable production.$\r$\n$\r$\n"
!define FINISH_CHANNEL_NOTE " This ${CHANNEL} is for testing and feedback."
!endif
!define MUI_WELCOMEPAGE_TEXT "${WELCOME_INTRO}Setup requests administrator approval for the virtual camera, for Windows crash-dump settings (so crashes can be diagnosed) and, if needed, Microsoft's VC runtime. You may be asked more than once. To load the new camera, Setup may restart the Windows camera service: close apps that use a camera first. First app launch downloads its verified media runtime. Close this version before uninstalling."
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TEXT "CoreVideo Pro is installed. Open its desktop or Start menu shortcut to begin.$\r$\n$\r$\nFirst launch requires internet access to download the verified media runtime.${FINISH_CHANNEL_NOTE}$\r$\n$\r$\nUninstall removes delivered files and shortcuts, while preserving settings, recordings, and downloaded media."
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
Var RuntimeReady
Var DeleteFailed
Var CameraChanged
Var FailureReason

!macro DeleteOwned relative
    ${If} ${FileExists} "$INSTDIR\${relative}"
        ClearErrors
        Delete "$INSTDIR\${relative}"
        ${If} ${Errors}
            StrCpy $DeleteFailed 1
        ${EndIf}
    ${EndIf}
!macroend

Function .onInit
    SetShellVarContext current
    SetRegView 64
    ReadRegStr $0 HKCU "${UNINSTALL_KEY}" "InstallLocation"
    ${If} $0 != ""
        MessageBox MB_OK|MB_ICONSTOP "This ${CHANNEL} version is already registered. Uninstall it before installing again." /SD IDOK
        SetErrorLevel 1638
        Quit
    ${EndIf}
    ${IfNot} ${RunningX64}
        MessageBox MB_OK|MB_ICONSTOP "This ${CHANNEL} requires Windows x64." /SD IDOK
        SetErrorLevel 1633
        Quit
    ${EndIf}
    ${IfNot} ${AtLeastWin10}
        MessageBox MB_OK|MB_ICONSTOP "This ${CHANNEL} requires Windows 10 or later." /SD IDOK
        SetErrorLevel 1633
        Quit
    ${EndIf}
    IfFileExists "$INSTDIR\*.*" 0 empty_destination
        MessageBox MB_OK|MB_ICONSTOP "This version's destination already contains files. Uninstall it first, or use a new destination. Setup will not overwrite an existing installation." /SD IDOK
        SetErrorLevel 1638
        Quit
    empty_destination:
FunctionEnd

Function CheckRuntime
    StrCpy $RuntimeReady 0
    ; VC registration can be in either registry view depending on redist version.
    SetRegView 64
    ReadRegDWORD $0 HKLM "SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64" "Installed"
    ReadRegStr $1 HKLM "SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64" "Version"
    Call CompareRuntime
    ${If} $RuntimeReady == 0
        SetRegView 32
        ReadRegDWORD $0 HKLM "SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64" "Installed"
        ReadRegStr $1 HKLM "SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64" "Version"
        Call CompareRuntime
    ${EndIf}
    SetRegView 64
FunctionEnd

Function CompareRuntime
    ${If} $0 == 1
        StrCpy $2 $1 1
        ${If} $2 == "v"
            StrCpy $1 $1 "" 1
        ${EndIf}
        ${VersionCompare} $1 "${VC_MINIMUM}" $2
        ${If} $2 != 2
            StrCpy $RuntimeReady 1
        ${EndIf}
    ${EndIf}
FunctionEnd

Section "CoreVideo Pro" SEC_APP
    StrCpy $FailureReason "Check free disk space and folder permissions before trying again."
    StrCpy $CameraChanged 0
    Call CheckRuntime
    ${If} $RuntimeReady == 0
        IfSilent prerequisite_failed
        InitPluginsDir
        SetOutPath "$PLUGINSDIR"
        File /oname=vc_redist.x64.exe "${VC_REDIST}"
        ClearErrors
        ExecShellWait "runas" "$PLUGINSDIR\vc_redist.x64.exe" "/install /passive /norestart" SW_SHOWNORMAL
        IfErrors prerequisite_failed
        ; Waiting is not proof of success. Require a sufficient installed runtime.
        Call CheckRuntime
        ${If} $RuntimeReady == 0
            Goto prerequisite_failed
        ${EndIf}
    ${EndIf}
    SetOverwrite off
    ClearErrors
    !include "install-files.nsh"
    SetOutPath "$INSTDIR"
    WriteUninstaller "$INSTDIR\Uninstall.exe"
    IfErrors install_failed
    FileOpen $0 "$INSTDIR\.corevideo-prerelease-install" w
    IfErrors install_failed
    FileWrite $0 "${RELEASE_ID}"
    FileClose $0
    IfErrors install_failed
    ; CEF's Windows sandbox: processes in a less-privileged AppContainer (LPAC) read the browser
    ; host's runtime only where ALL RESTRICTED APPLICATION PACKAGES may (CEF cmake SET_LPAC_ACLS,
    ; Chrome's own installer does the same). Program Files grants it; this per-user folder does not.
    ; CEF 150 runs no LPAC process yet (docs/reference/cef-updates.md), so a failure is a warning.
    nsExec::ExecToStack '"$SYSDIR\icacls.exe" "$INSTDIR" /grant *S-1-15-2-2:(OI)(CI)(RX) /Q'
    Pop $1
    Pop $2
    ${If} $1 != 0
        DetailPrint "WARNING: the browser host sandbox folder permission was not set (icacls exit $1): $2"
    ${EndIf}
    ClearErrors
    ; The Windows Frame Server loads the machine runtime as LocalService.
    ; Silent setup must already be elevated; never prompt from /S.
    IfSilent camera_silent
    nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Install-VirtualCamera.ps1" -Action Install -AppDirectory "$INSTDIR" -AllowElevation -Quiet'
    Pop $1
    Pop $2
    DetailPrint "$2"
    Goto camera_result
    camera_silent:
    nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Install-VirtualCamera.ps1" -Action Install -AppDirectory "$INSTDIR" -Quiet'
    Pop $1
    Pop $2
    DetailPrint "$2"
    camera_result:
    IfErrors camera_failed
    ${If} $1 == 3
        ; #781: registered and verified, but a Frame Server instance still
        ; serving another CoreVideo camera DLL could not be refreshed. Keep the
        ; correct registration (no rollback) and warn loudly.
        DetailPrint "WARNING: the camera is registered, but the Windows Frame Server could not be refreshed. Close camera apps or restart Windows before using the camera. Details: $LOCALAPPDATA\CoreVideoPro\installer-logs\${RELEASE_ID}-frameserver.log"
        CreateDirectory "$LOCALAPPDATA\CoreVideoPro\installer-logs"
        FileOpen $R8 "$LOCALAPPDATA\CoreVideoPro\installer-logs\${RELEASE_ID}-setup.log" a
        FileSeek $R8 0 END
        FileWrite $R8 "Camera installed; Frame Server refresh failed (exit 3). Camera apps may still load the previous camera DLL until they close or Windows restarts.$\r$\n$2$\r$\n"
        FileClose $R8
        ; A failed log write must not fail a verified install: the error flag set by
        ; CreateDirectory/FileOpen/FileWrite above would otherwise reach the later
        ; "IfErrors install_failed" and roll back a correctly registered camera.
        ClearErrors
        MessageBox MB_OK|MB_ICONEXCLAMATION "CoreVideo Pro is installed, but Windows is still running the previous virtual camera. Close every app that uses a camera (Zoom, Teams, the Camera app), or restart Windows, before using or testing the CoreVideo camera.$\r$\n$\r$\nDetails: $LOCALAPPDATA\CoreVideoPro\installer-logs\${RELEASE_ID}-frameserver.log" /SD IDOK
    ${ElseIf} $1 != 0
        Goto camera_failed
    ${EndIf}
    StrCpy $CameraChanged 1
    ; T2.1: create the recording folder so the first Record has somewhere to go.
    ; Must match RecordingFolderPolicy.Resolve's default: the user's Videos known
    ; folder (which may be redirected) + "CoreVideo Pro", or, with no Videos
    ; folder, %LOCALAPPDATA%\CoreVideo Pro. CreateDirectory never clobbers.
    ${If} $VIDEOS != ""
        CreateDirectory "$VIDEOS\${STABLE_SHORTCUT_NAME}"
    ${Else}
        CreateDirectory "$LOCALAPPDATA\${STABLE_SHORTCUT_NAME}"
    ${EndIf}
    StrCpy $FailureReason "Writing application uninstall registration failed."
    ClearErrors
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "CoreVideo Pro ${RELEASE_ID}"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${RELEASE_ID}"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "Publisher" "CoreVideo Pro"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '$\"$INSTDIR\Uninstall.exe$\"'
    WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '$\"$INSTDIR\Uninstall.exe$\" /S'
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\CoreVideoPro.WinUI.exe"
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "EstimatedSize" ${INSTALL_KB}
    IfErrors install_failed
    CreateDirectory "$SMPROGRAMS\${SHORTCUT_NAME}"
    CreateShortcut "$SMPROGRAMS\${SHORTCUT_NAME}\CoreVideo Pro.lnk" "$INSTDIR\StartCoreVideo.cmd" "" "$INSTDIR\Assets\AppIcon.ico"
    CreateShortcut "$SMPROGRAMS\${SHORTCUT_NAME}\Uninstall.lnk" "$INSTDIR\Uninstall.exe"
    ; T2.7: the stable pair, repointed at THIS install because it is the newest.
    CreateShortcut "$DESKTOP\${STABLE_SHORTCUT_NAME}.lnk" "$INSTDIR\StartCoreVideo.cmd" "" "$INSTDIR\Assets\AppIcon.ico"
    CreateShortcut "$SMPROGRAMS\${STABLE_SHORTCUT_NAME}.lnk" "$INSTDIR\StartCoreVideo.cmd" "" "$INSTDIR\Assets\AppIcon.ico"
    ; Retire the version-named DESKTOP shortcuts this installer created in the
    ; past. Matched on our own exact naming ("CoreVideo Pro alpha-*" /
    ; "CoreVideo Pro beta-*"), never a broad "CoreVideo Pro *" glob, which would
    ; sweep up a file the operator made and named themselves.
    Delete "$DESKTOP\CoreVideo Pro alpha-*.lnk"
    Delete "$DESKTOP\CoreVideo Pro beta-*.lnk"
    Goto installed
    camera_failed:
        StrCpy $FailureReason "Virtual-camera installation failed (exit $1). See $LOCALAPPDATA\CoreVideoPro\installer-logs for the retained error. Unknown camera registrations are preserved."
        DetailPrint "Virtual-camera installation failed. Administrator approval is required; unknown registrations are preserved."
    install_failed:
        ; Record before rollback removes the destination and helper. This is
        ; already a failure branch; logging cannot turn failure into success.
        CreateDirectory "$LOCALAPPDATA\CoreVideoPro\installer-logs"
        FileOpen $R8 "$LOCALAPPDATA\CoreVideoPro\installer-logs\${RELEASE_ID}-setup.log" w
        FileWrite $R8 "$FailureReason$\r$\nCameraChanged=$CameraChanged ChildExit=$1$\r$\n$2$\r$\n"
        FileClose $R8
        ${If} $CameraChanged == 1
            IfSilent rollback_silent
            nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Install-VirtualCamera.ps1" -Action Rollback -AppDirectory "$INSTDIR" -AllowElevation'
            Pop $1
            Pop $2
            DetailPrint "$2"
            Goto rollback_result
            rollback_silent:
            nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Install-VirtualCamera.ps1" -Action Rollback -AppDirectory "$INSTDIR"'
            Pop $1
            Pop $2
            DetailPrint "$2"
            rollback_result:
            ; Exit 3 (#781): registration restored, Frame Server refresh failed. Not a rollback failure.
            ${If} $1 != 0
            ${AndIf} $1 != 3
                MessageBox MB_OK|MB_ICONSTOP "Setup failed and camera rollback could not complete. Files are retained in $INSTDIR. Run Install-VirtualCamera.ps1 -Action Rollback before removing this folder." /SD IDOK
                SetErrorLevel 1603
                Abort
            ${EndIf}
        ${EndIf}
        ; This was an empty, unregistered destination. Roll back only our exact
        ; payload/metadata, never recursively remove files created by the user.
        ; SetOutPath also changes Setup's working directory. Windows cannot
        ; remove that directory while Setup itself still holds it as its cwd.
        SetOutPath "$TEMP"
        !include "uninstall-files.nsh"
        Delete "$SMPROGRAMS\${SHORTCUT_NAME}\CoreVideo Pro.lnk"
        Delete "$SMPROGRAMS\${SHORTCUT_NAME}\Uninstall.lnk"
        RMDir "$SMPROGRAMS\${SHORTCUT_NAME}"
        Delete "$DESKTOP\${SHORTCUT_NAME}.lnk"

        DeleteRegKey HKCU "${UNINSTALL_KEY}"
        Delete "$INSTDIR\.camera-registration-before.json"
        Delete "$INSTDIR\.camera-desktop-registration-before.json"
        Delete "$INSTDIR\.camera-frameserver-refresh.json"
        Delete "$INSTDIR\.corevideo-prerelease-install"
        Delete "$INSTDIR\Uninstall.exe"
        RMDir "$INSTDIR"
        MessageBox MB_OK|MB_ICONSTOP "Setup could not complete. $FailureReason Any files that could not be removed remain in $INSTDIR." /SD IDOK
        SetErrorLevel 1603
        Abort
    prerequisite_failed:
        MessageBox MB_OK|MB_ICONSTOP "Microsoft Visual C++ x64 runtime ${VC_MINIMUM} or newer is required. Install it with administrator approval, then run Setup again. Silent installation requires the runtime to be installed beforehand." /SD IDOK
        SetErrorLevel 1603
        Abort
    installed:
        ; T2.1 / #433: full WER crash dumps. HKLM-only, so this is the elevated
        ; step. A refusal must NEVER fail setup: it is logged loudly and we go on.
        ; Interactive setup requests elevation; silent setup must already be elevated.
        CreateDirectory "$LOCALAPPDATA\CoreVideoPro\crashes"
        CreateDirectory "$LOCALAPPDATA\CoreVideoPro\installer-logs"
        IfSilent dumps_silent
        nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Install-CrashDumps.ps1" -Action Install -ReleaseId "${RELEASE_ID}" -AllowElevation -LogPath "$LOCALAPPDATA\CoreVideoPro\installer-logs\${RELEASE_ID}-crashdumps.log"'
        Goto dumps_result
        dumps_silent:
        nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Install-CrashDumps.ps1" -Action Install -ReleaseId "${RELEASE_ID}" -LogPath "$LOCALAPPDATA\CoreVideoPro\installer-logs\${RELEASE_ID}-crashdumps.log"'
        dumps_result:
        Pop $1
        Pop $2
        DetailPrint "$2"
        ${If} $1 != 0
            DetailPrint "WARNING: crash dumps were NOT enabled (exit $1). Setup continues. Details: $LOCALAPPDATA\CoreVideoPro\installer-logs\${RELEASE_ID}-crashdumps.log"
            MessageBox MB_OK|MB_ICONEXCLAMATION "CoreVideo Pro is installed, but Windows crash dumps could not be enabled (administrator approval is needed). Crashes will be harder to diagnose. Details: $LOCALAPPDATA\CoreVideoPro\installer-logs\${RELEASE_ID}-crashdumps.log" /SD IDOK
        ${EndIf}
        ; New payload, camera and shortcuts are committed before retirement.
        ; Never run old uninstallers: legacy camera removal can undo the new owner.
        nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Remove-PreviousInstallations.ps1" -AppDirectory "$INSTDIR" -ReleaseId "${RELEASE_ID}"'
        Pop $1
        Pop $2
        DetailPrint "$2"
        ; #883: exit 0 = clean, 2 = clean but operator files (e.g. Recordings) were MOVED to a
        ; dated backup folder (owner ruling D4: say where, loudly), anything else = some old
        ; version folders were retained. $2 holds the helper's summary, which counts folders
        ; (not uninstall entries) and names the backup folder.
        ${If} $1 == 2
            MessageBox MB_OK|MB_ICONINFORMATION "The new version is installed and older versions were retired. Files you had stored inside old version folders were moved, not deleted:$\r$\n$\r$\n$2$\r$\nDetails: $INSTDIR\previous-installations-cleanup.json" /SD IDOK
        ${ElseIf} $1 != 0
            MessageBox MB_OK|MB_ICONEXCLAMATION "The new version is installed, but some older version folders could not be retired:$\r$\n$\r$\n$2$\r$\nClose any older CoreVideo sessions and run Remove-PreviousInstallations.ps1 from the new installation. Details: $INSTDIR\previous-installations-cleanup.json and $LOCALAPPDATA\CoreVideoPro\installer-logs\${RELEASE_ID}-retire.log" /SD IDOK
        ${EndIf}
SectionEnd

Function un.onInit
    SetShellVarContext current
    SetRegView 64
    ReadRegStr $0 HKCU "${UNINSTALL_KEY}" "InstallLocation"
    ${If} $0 != $INSTDIR
        ; #474 item 3. Refusing is correct — we will not delete a folder we
        ; cannot prove we installed — but refusing SILENTLY left an operator
        ; with no Apps & Features entry and an uninstaller that appeared to do
        ; nothing. Say what is wrong and what to do about it.
        MessageBox MB_OK|MB_ICONSTOP "This folder is not registered as a CoreVideo Pro installation, so Setup will not delete it.$\r$\n$\r$\nExpected registration: $0$\r$\nThis folder: $INSTDIR$\r$\n$\r$\nIf this install is not listed in Apps & Features, close CoreVideo Pro and delete the folder by hand. Your settings and recordings are stored elsewhere." /SD IDOK
        SetErrorLevel 1603
        Abort "Installation registration does not match this folder."
    ${EndIf}
    ClearErrors
    FileOpen $0 "$INSTDIR\.corevideo-prerelease-install" r
    IfErrors invalid_install
    FileRead $0 $1
    FileClose $0
    ${If} $1 == "${RELEASE_ID}"
        Return
    ${EndIf}
    invalid_install:
        MessageBox MB_OK|MB_ICONSTOP "This folder does not carry a CoreVideo Pro ${RELEASE_ID} install marker, so Setup will not delete it.$\r$\n$\r$\nFolder: $INSTDIR$\r$\n$\r$\nIf this install is not listed in Apps & Features, close CoreVideo Pro and delete the folder by hand. Your settings and recordings are stored elsewhere." /SD IDOK
        SetErrorLevel 1603
        Abort "Installation marker is missing or incorrect."
FunctionEnd

; T2.7 / #474 item 2. First launch downloads ~195 MB of FFmpeg runtime into
; $INSTDIR, and none of it was in uninstall-files.nsh. RMDir below is
; non-recursive, so it silently failed and the whole runtime stayed behind:
; measured on the owner's machine 2026-09-12, TWO uninstalled versions were
; still holding 10 files and 195 MB each.
;
; Install-MediaRuntime.ps1 records exactly what it wrote to
; notices\ffmpeg\installed-files.txt, one relative path per line, and this
; deletes that set and nothing else. A manifest rather than a hard-coded list
; because the file set follows the pinned upstream build; a manifest rather
; than RMDir /r because $INSTDIR is an app folder that an operator's files can
; end up in, and a recursive delete there is how a show gets destroyed.
Function un.RemoveMediaRuntime
    ClearErrors
    FileOpen $0 "$INSTDIR\notices\ffmpeg\installed-files.txt" r
    IfErrors done   ; never installed, or already removed
    next:
        ClearErrors
        FileRead $0 $1
        IfErrors close
        ; Trim the trailing newline NSIS hands back with each line.
        ${un.TrimNewLines} $1 $1
        StrCmp $1 "" next
        ; Refuse anything that is not a plain relative path under $INSTDIR. The
        ; manifest is ours, but it is a FILE on disk, and a file that decides
        ; what an uninstaller deletes is worth validating.
        StrCpy $2 $1 1
        StrCmp $2 "\" next
        StrCmp $2 "/" next
        StrCpy $2 $1 2 1
        StrCmp $2 ":\" next
        ${un.WordFind} $1 ".." "E+1{" $2
        IfErrors 0 next
        Delete "$INSTDIR\$1"
        Goto next
    close:
        FileClose $0
        Delete "$INSTDIR\notices\ffmpeg\installed-files.txt"
        RMDir "$INSTDIR\notices\ffmpeg"
        RMDir "$INSTDIR\notices"
    done:
        ClearErrors
FunctionEnd

Section "Uninstall"
    ; Remove only this installation's keys; an older uninstaller preserves a
    ; newer owner. If removal fails, retain payload and uninstall metadata.
    ClearErrors
    IfSilent un.camera_silent
    nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Install-VirtualCamera.ps1" -Action Uninstall -AppDirectory "$INSTDIR" -AllowElevation'
    Pop $1
    Pop $2
    DetailPrint "$2"
    Goto un.camera_result
    un.camera_silent:
    nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Install-VirtualCamera.ps1" -Action Uninstall -AppDirectory "$INSTDIR"'
    Pop $1
    Pop $2
    DetailPrint "$2"
    un.camera_result:
    IfErrors un.camera_failed
    ${If} $1 == 3
        ; #781: keys removed; a Frame Server instance still holding this
        ; version's camera DLL could not be refreshed, so the protected runtime
        ; copy may be retained until camera apps close or Windows restarts.
        DetailPrint "WARNING: camera keys were removed, but the Windows Frame Server could not be refreshed; the old camera DLL may stay loaded and its files retained until camera apps close or Windows restarts."
    ${ElseIf} $1 != 0
        Goto un.camera_failed
    ${EndIf}
    Goto un.camera_removed
    un.camera_failed:
        MessageBox MB_OK|MB_ICONSTOP "Camera removal did not complete. Close CoreVideo Pro and retry with administrator approval. This installation's files and registration have been retained." /SD IDOK
        SetErrorLevel 1603
        Abort
    un.camera_removed:
    ; #433: remove the LocalDumps keys this installer wrote (kept while another
    ; CoreVideo Pro version is still installed). Never blocks uninstall.
    IfSilent un.dumps_silent
    nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Install-CrashDumps.ps1" -Action Uninstall -ReleaseId "${RELEASE_ID}" -AllowElevation'
    Goto un.dumps_result
    un.dumps_silent:
    nsExec::ExecToStack '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Install-CrashDumps.ps1" -Action Uninstall -ReleaseId "${RELEASE_ID}"'
    un.dumps_result:
    Pop $1
    Pop $2
    DetailPrint "$2"
    ${If} $1 != 0
        DetailPrint "WARNING: crash dump registry keys were not removed (exit $1). They are harmless and can be deleted by hand."
    ${EndIf}
    ExecWait '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\Remove-OwnedShortcuts.ps1" -AppDirectory "$INSTDIR"' $1
    StrCpy $DeleteFailed 0
    !include "uninstall-files.nsh"
    ${If} $DeleteFailed == 1
        MessageBox MB_OK|MB_ICONSTOP "Some files are in use. Close CoreVideo Pro and run this uninstaller again. Uninstall metadata and remaining files have been retained; camera keys were already removed if this version owned them." /SD IDOK
        SetErrorLevel 1603
        Abort
    ${EndIf}
    Call un.RemoveMediaRuntime
    Delete "$SMPROGRAMS\${SHORTCUT_NAME}\CoreVideo Pro.lnk"
    Delete "$SMPROGRAMS\${SHORTCUT_NAME}\Uninstall.lnk"
    RMDir "$SMPROGRAMS\${SHORTCUT_NAME}"
    Delete "$DESKTOP\${SHORTCUT_NAME}.lnk"
    DeleteRegKey HKCU "${UNINSTALL_KEY}"
    Delete "$INSTDIR\.camera-registration-before.json"
    Delete "$INSTDIR\.camera-desktop-registration-before.json"
    Delete "$INSTDIR\previous-installations-cleanup.json"
    Delete "$INSTDIR\.camera-frameserver-refresh.json"
    Delete "$INSTDIR\.corevideo-prerelease-install"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir "$INSTDIR"
SectionEnd
