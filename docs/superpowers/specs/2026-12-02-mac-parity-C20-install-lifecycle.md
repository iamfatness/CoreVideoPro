# C20 Install lifecycle and first run: design spec

Verified read-only on 2026-12-02 against `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff.
For this cluster the 1.3 branch differs from main only in how the two Mac scripts read the version number;
`installer.nsi`, `make-macos-pkg.sh` and `Package.swift` are identical on both.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `S/` = `scripts/`.

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today |
|---|---|---|---|
| OPS-55 | Uninstall everything the install added, keep user files | `S/alpha/installer.nsi:347,379-432` (manifest-driven runtime removal, vcam unregister before payload delete, refusal says why); gate `S/alpha/Test-AlphaInstaller.ps1` | Missing. No uninstaller. Trashing the app leaves `/Library/Application Support/CoreVideo Pro/corevideo-native`, two pkg receipts (`us.iamfatness.corevideopro.pkg`, `.core.pkg`) and possibly the camera extension. |
| OPS-56 | Virtual camera registered by install, removed by uninstall | `regsvr32 /s` in the installer | os-limited. macOS requires the app to request activation and the user to approve (`M/CameraExtensionActivation.swift:701`). Removal exists only inside the app: Settings "Remove virtual camera" (`M/AppModel.swift:1441`, `deactivationRequest` at `CameraExtensionActivation.swift:720`). |
| OPS-43 | Get camera, microphone and screen capture working on first run | No consent needed | os-limited. Prompts appear one at a time when a feature first touches the device: camera from the core (`native/src/modules/AvfCaptureDeviceAdapter.mm:442-460`), microphone from the Zoom engine (`native/zoom-engine/engine/engine-comms-macos.mm:179-182`), screen recording with a one-line hint (`M/SourcesTable.swift:414`), extension approval with a System Settings link (`CameraExtensionActivation.swift:475-484`). No checklist, no status view. The shell itself never reads a permission status. |
| OPS-54 | One launch entry, never a stale build | Stable shortcut pair | os-limited, have: one non-relocatable `/Applications/CoreVideo Pro.app` (`S/make-macos-pkg.sh` component plist). |
| OPS-53 (context) | Reinstall upgrades in place | NSIS | Have, with gaps: `BundleOverwriteAction upgrade`, not version-checked (a downgrade installs silently), no scripts, nothing stops an install over a running app. |
| Decision 1 | Run on macOS 14.2 or later | n/a | The app declares 13.0. See the finding below. |

**Finding: the declared minimum is not the real one.** The native build sets no deployment target anywhere
(`native/CMakeLists.txt` has none; `S/release-macos.sh:181-191,222-225` pass none), so the core is compiled for
whatever macOS the build Mac runs. Measured on the copy installed on this Mac (version 1.0.0):
`vtool -show-build` reports `minos 26.5` for `Contents/Resources/corevideo-native` and the `/Library` copy,
while the shell, the camera extension and ffmpeg report `minos 13.0`. So "macOS 13+" has been true of the
Swift half only. Raising the minimum must also pin the native half, or 14.2 will be equally untrue.

## 2. Operator jobs

1. A freelancer returns a rented Mac after a show and must leave no camera device or system files behind.
2. A new operator installs the night before a show and needs every permission granted before going on air,
   not discovered when a camera stays black in rehearsal.
3. An operator installs a new version between shows and expects scenes, settings and the virtual camera to
   keep working, and never to have the installer replace files under a running show.
4. Support asks "what is this Mac allowed to do?" and the operator can read the answer from one screen.

## 3. macOS constraints and opportunities

- **No package uninstaller.** macOS has no "remove package" command; `pkgutil --forget` only drops a receipt.
- **Only the containing app can remove its system extension.** `OSSystemExtensionRequest.deactivationRequest`
  needs the `system-extension.install` entitlement (`S/macos-shell-sysext.entitlements`) and is validated
  against the extension embedded in the caller. A separate uninstaller cannot submit it (not verified by
  experiment; Apple's documented model). `systemextensionsctl uninstall` needs SIP off. On macOS 15+ the user
  can also remove it in System Settings, General, Login Items & Extensions.
- **Removal while another app holds the camera** can leave the extension "waiting to uninstall on reboot"
  (`S/camera-extension-version.sh` header). The app already models this (`.needsReboot`).
- **Root-owned payload.** The app and `/Library/Application Support/CoreVideo Pro` are root-owned
  (`make-macos-pkg.sh` pins `root:wheel 755`), so deletion needs one administrator authorization.
- **Permission status APIs.** Camera and microphone: `AVCaptureDevice.authorizationStatus`. Screen recording:
  `CGPreflightScreenCaptureAccess` / `CGRequestScreenCaptureAccess`; a grant usually applies after the app
  reopens, and macOS 15 re-asks periodically. Local network (macOS 15+ only): no status API; the prompt fires
  on first LAN traffic or Bonjour use, and a denial fails silently. System audio (C16b): process taps need
  14.2 and `NSAudioCaptureUsageDescription`; no public status API (C16 spike owns this). System extension:
  `propertiesRequest`, already wrapped as `CameraExtensionState`.
- **Attribution.** Core and engine are children of the shell, so TCC prompts and grants name "CoreVideo Pro".
  The shell can therefore read and request on their behalf (to be confirmed on a signed build).
- **Missing usage strings.** The app Info.plist carries camera, microphone and removable-volume strings only
  (`S/make-macos-shell-bundle.sh:131-133`). There is no `NSLocalNetworkUsageDescription`, although the app
  listens for Companion/HTTP/OSC (`M/ControlHttpServer.swift:371`, `M/ControlOscServer.swift`) and sends NDI.
- **Installer can ask an app to close.** Distribution XML `must-close` lists bundle ids the Installer makes
  the user quit before writing (to be confirmed on a test Mac).
- **Camera extension version gate.** The extension's Info.plist sits inside a `camera-extension-hashed`
  block (`make-macos-shell-bundle.sh:193-215`). Changing its `LSMinimumSystemVersion` forces an extension
  version bump, which replaces the installed extension on every Mac at next launch.

## 4. Proposed Mac workflow

### 4.1 Uninstaller app

`Uninstall CoreVideo Pro.app`, a small signed, notarized AppKit/SwiftUI app shipped as a third pkg component.
Reached from the app menu (CoreVideo Pro, "Uninstall CoreVideo Pro…", which quits through the normal quit
path and opens it), from Settings, and directly in Finder. Location is an owner decision (section 9).

```
+-- Uninstall CoreVideo Pro ---------------------------------+
| This removes from this Mac:                                |
|   CoreVideo Pro (Applications)                             |
|   The media core copy (Library/Application Support)        |
|   The CoreVideo Pro virtual camera                         |
|                                                            |
| [ ] Also remove my shows, settings, media library and logs |
|     Recordings in Movies are never removed.                |
|                                                            |
| CoreVideo Pro is running.   [Quit CoreVideo Pro]           |
|                                  [Cancel]  [Uninstall...]  |
+------------------------------------------------------------+
```

Steps, in order:
1. **Refuse while running.** If the shell, core or Zoom engine is alive, Uninstall is disabled and the reason
   is shown. "Quit CoreVideo Pro" sends an ordinary quit so the app's own guards apply; it never kills.
2. **Camera first, before any file is deleted** (the Windows rule). The uninstaller runs the installed shell
   in a new headless mode, `CoreVideoProShell --remove-camera-extension`, which submits the existing
   deactivation request and prints one result line. macOS shows its own password prompt. Outcomes:
   removed; nothing was installed; "will finish at the next restart" (another app held the camera); refused
   or cancelled, in which case the uninstall stops and nothing has been deleted.
3. **One administrator prompt**, then a fixed privileged step removes `/Applications/CoreVideo Pro.app`,
   `/Library/Application Support/CoreVideo Pro/` and forgets the pkg receipts. Paths are constants, never
   read from a file; each is checked first (not a symlink, app bundle id and team id match ours).
4. **User data only if ticked**, for the current user, without privilege: `~/Library/Application
   Support/CoreVideoPro/` (settings, graphics, media library, grades, support bundles),
   `~/Library/Logs/CoreVideoPro-*.log`, the app's defaults, its Keychain items, and its privacy grants
   (`tccutil reset All us.iamfatness.corevideopro.shell`). The recordings folder is never touched.
5. **Summary** lists every item as removed, kept, or not removed with the reason, and offers Restart when
   the camera needs one. The uninstaller removes itself last.

If the main app is already gone (dragged to Trash), step 2 cannot run: the summary says so and opens the
Camera Extensions pane with one sentence of instruction; steps 3-5 still run.

Differs from Windows: a guided app instead of Apps & Features, because macOS has no uninstall registry; a
fixed path list instead of a manifest, because the Mac payload is two root-owned locations nothing else
writes to; and the camera step needs the user's password and sometimes a restart, which is said plainly.

### 4.2 Permissions checklist

A "Mac permissions" section at the top of the Settings tab, also opened as a sheet on first launch and from
Help, "Permissions…". It never blocks the studio: the sheet has Continue at all times.

```
Mac permissions                                   [Check again]
 Camera            Allowed
 Microphone        Not asked yet                      [Allow]
 Screen recording  Denied              [Open System Settings]
 Local network     Not confirmed (macOS 15+)           [Test]
 Virtual camera    Needs approval      [Open System Settings]
 System audio      Arrives with system audio capture
```

- Status re-reads when the app becomes active, so returning from System Settings updates the row.
- Allow triggers the OS prompt from the shell; after a denial the button becomes the deep link to the exact
  Privacy pane. Virtual camera reuses `CameraExtensionState` and its existing link and wording.
- Screen recording granted mid-session shows "Reopen CoreVideo Pro to apply"; the Reopen button is disabled
  with its reason while recording, streaming or in a meeting.
- Local network has no status API: the row reports the result of a Test (a short Bonjour browse) and says
  "Not confirmed" otherwise; on macOS 14.x it reads "Not required on this macOS".
- A row that is not Allowed also raises one Studio health line ("Screen recording is not allowed"), and the
  Sources hint at `SourcesTable.swift:414` links to the checklist.
- Keyboard: rows are a standard list, buttons reachable by Tab, each with an accessibility label.

### 4.3 Upgrade behaviour

- The Installer asks the operator to quit CoreVideo Pro before it writes (`must-close`); the app's quit guard
  decides whether a show is interrupted.
- An older package over a newer app is refused by the Installer with a message naming both versions
  (proposed; today it silently downgrades).
- Camera extension: unchanged policy. Same extension version submits nothing; a different one waits as
  "update ready" while any app holds the camera.
- Settings and shows: C12's pre-upgrade backup (last 3) applies; nothing here changes file formats.
- First launch after an upgrade shows the checklist only if a required permission is missing.
- A Mac on 13.x or 14.0-14.1: the Installer refuses with the OS requirement (`allowed-os-versions`); docs say
  the last release for those systems is 1.0.x.

### 4.4 Minimum macOS 14.2: every place that encodes it

| Place | Today | Change |
|---|---|---|
| `mac-shell/Package.swift:6` | `.macOS(.v13)` | `.macOS("14.2")` |
| `S/make-macos-shell-bundle.sh:129` app Info.plist | 13.0 | 14.2 |
| `S/make-macos-shell-bundle.sh:206` extension Info.plist (hashed block) | 13.0 | 14.2, with an extension version bump and re-record (`S/camera-extension-version.sh update`) |
| `S/check-macos-camera-extension.sh:142` | `want LSMinimumSystemVersion 13.0` | 14.2 |
| `S/make-macos-engine-bundle.sh:80` engine Info.plist | 12.0 | 14.2 |
| `S/make-macos-pkg.sh:20,58` (comment, `|| echo 13.0` fallback); `:118` derives from the app | 13 | 14.2; remove the fallback (missing key becomes an error) |
| `S/release-macos.sh:435` manifest `runtimeRequirements` | "macOS 13+ on Apple Silicon" | derive from the app plist |
| `S/release-macos.sh:181-191,222-225` core and engine configure | no deployment target | `CMAKE_OSX_DEPLOYMENT_TARGET=14.2`, set once in `native/CMakeLists.txt` under `APPLE` so dev and CI builds match |
| `S/macos-ffmpeg.lock:26` `MACOS_MIN` | 13.0 | 14.2 (changes the cache key; one rebuild) |
| New uninstaller Info.plist | n/a | 14.2 |
| `CHANGELOG.md:10`, `docs/release-guide.md:28`, `docs/reference/virtual-camera.md:443`, `docs/virtual-camera-macos-spec.md:166` | "macOS 13" | 14.2; `docs/mac-port-phase4-swiftui-shell.md:67` is history, leave |
| Code written around 13: `M/AudioInputs.swift:40`, `M/GradeCurveView.swift:3`, `M/StudioFooter.swift:97`, `mac-shell/Sources/VcamProbe/main.swift:103` (`#available(macOS 14.0)`) | workarounds | comments corrected; simplification optional, not part of this work |
| `CameraExtensionPolicy.settingsURL` / `settingsInstruction` (`CameraExtensionActivation.swift:475-484`) | branches for under 15 | keep (14.x still uses the old pane); wording "13/14" becomes "14" |
| `.github/workflows/ci.yml:67,162` | `macos-15` runners | no change |

One number should have one source: add `S/macos-min-version.sh` (prints 14.2) read by the bundle, engine, pkg
and check scripts, and a release gate that runs `vtool -show-build` over every Mach-O we build and fails
unless each says `minos 14.2`. The Zoom SDK's own binaries are reported, not gated.

## 5. Behaviour that must be identical to Windows

- Uninstall removes what install caused and keeps the operator's files unless asked.
- The camera is unregistered before the payload is deleted.
- A refused or partial uninstall says why, per item. Nothing is deleted from a path that was not validated.
- Reinstall upgrades in place and keeps settings, shows and media.
- No remote-control, show-file or on-air behaviour changes in this cluster.

## 6. What must be built, by layer

- **Shared core:** none. `native/CMakeLists.txt` gains an Apple-only deployment target; Windows is unaffected
  but the file is shared, so the Windows configure must be shown unchanged.
- **Metal, Zoom engine:** none (engine Info.plist value only).
- **Mac shell:** `PermissionStatus` model with injectable probes (the `CameraDeviceProbing` pattern);
  checklist view in `M/SettingsPane.swift`; first-launch flag in `M/ShellPrefs.swift`; health line in
  `M/StudioHealth.swift`; `--remove-camera-extension` headless mode beside the existing activation code;
  app-menu item in `M/ShellApp.swift`. New target `CoreVideoProUninstaller` in `mac-shell/Package.swift`
  (outside the hashed block) with a pure `UninstallPlan` (what to remove, in what order, what each failure
  means).
- **Packaging:** uninstaller bundle and signing in `S/make-macos-shell-bundle.sh` / `S/macos-sign-lib.sh`;
  third component, `must-close` and the downgrade check in `S/make-macos-pkg.sh`; notarization and manifest
  entry in `S/release-macos.sh`; usage strings `NSLocalNetworkUsageDescription` now and
  `NSAudioCaptureUsageDescription` with C16b; the section 4.4 edits.
- **Remote control, contracts:** none.

## 7. How it is verified

- **Unit (ShellTests):** `UninstallPlan` ordering and every refusal (running app, camera refused, path is a
  symlink, wrong bundle id); permission row state for each probe result, including "no API" rows; the
  headless mode's result line for each `CameraExtensionState`.
- **Script gates:** `minos` gate above; pkg payload lists the uninstaller; extension version check passes
  after the bump; `S/tests/test-macos-install-lifecycle.sh` (the `Test-AlphaInstaller.ps1` counterpart): on a
  test Mac, install, assert files and receipts, seed a user file, uninstall, assert the app, `/Library`
  folder and receipts are gone and the user file remains; repeat with the box ticked.
- **Needs a person at a real Mac (cannot be automated without MDM):** extension approval and removal
  prompts; removal while Zoom holds the camera (restart path); each TCC prompt on a clean user account,
  including denial and re-grant; local network prompt on macOS 15+; install over a running app; install on
  14.1 (refused) and 14.2 (runs, core launches). A 14.2 machine or VM is required to prove the minimum.

## 8. Size, dependencies, order

**M overall.** Minimum-OS raise S (many small edits, one extension version bump, one new gate). Uninstaller M
(new target, privileged step, packaging, notarization). Checklist M (six rows, three with awkward APIs).
Upgrade guards S.

Order: minimum-OS raise first (it unblocks C16 system audio and is needed before any new target is stamped),
then uninstaller plus packaging, then checklist. Waits for nothing. The System audio row waits for C16b; the
user-data list must be re-checked against C12 (backups), C19 (log retention, crash zips) and C04 (Keychain
passphrases) when those land.

## 9. Decisions for the owner

1. **Where the uninstaller lives.** (a) `/Library/Application Support/CoreVideo Pro/`, reached from the app
   menu and Settings; (b) `/Applications`, next to the app; (c) `/Applications/Utilities`. Recommend (a):
   one entry in Applications and Launchpad (OPS-54), nothing an operator can open by mistake before a show.
2. **How it gets administrator rights.** (a) one standard password prompt running a fixed, signed step, no
   helper left installed; (b) a privileged helper service. Recommend (a): an uninstaller should not install
   a service.
3. **Privacy grants on uninstall.** Reset always, or only when "also remove my shows, settings…" is ticked.
   Recommend only when ticked, so a reinstall does not re-prompt.
4. **Camera extension version bump for 14.2.** Bump now (every Mac replaces its camera extension once at next
   launch, waiting if the camera is in use), or leave the extension's own plist at 13.0 until the extension
   next changes. Recommend bump now: one honest number everywhere, done in a release that is already a
   visible change.
5. **Checklist on first launch.** Sheet shown once automatically, or Settings only with a health line.
   Recommend the one-time sheet, skippable.
6. **Downgrades.** Refuse an older package over a newer app, or allow as today. Recommend refuse, with the
   uninstaller as the stated way to go back.
7. **macOS 13 users.** Confirm 1.0.x is the last release for 13.0-14.1 and that the release notes say so.

## 10. Routing

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| Minimum-OS edits in scripts, plists, docs; single version source | packaging, docs | sonnet | sonnet | mechanical, many files, exact list given |
| Native deployment target and the `minos` release gate | shared `native/` build | opus | opus | shared build file; changes which availability checks compile |
| Camera extension version bump and re-record | packaging, signing | opus | opus | wrong handling strands installed cameras |
| `UninstallPlan` and uninstaller UI | Mac shell | sonnet | opus | Swift from a precise plan; reviewer up a tier because it decides deletions |
| Privileged removal step and path validation | Mac shell, security | opus | opus, plus fable before release | runs as root and deletes |
| `--remove-camera-extension` headless mode, menu item | Mac shell | sonnet | opus | reuses existing code; touches the entitlement-bearing path |
| Pkg third component, `must-close`, downgrade check, signing, notarization | packaging, signing | opus | opus, plus fable before release | signing and installer behaviour |
| Permission model, probes, checklist view, health line | Mac shell | sonnet | sonnet | views and models with tests specified |
| Usage strings; install-lifecycle test script; release guide | packaging, docs | haiku or sonnet | sonnet | mechanical |
| Clean-Mac verification run (section 7 live list) | measurement | opus | none (controller) | judgement on OS behaviour, no code |
| Whole-branch review | all | n/a | fable | rule |

## 11. Not verified

- That a separate app cannot submit the deactivation request (Apple's model; not tried).
- That Finder-trashing the app removes the camera extension, and on which macOS versions.
- `must-close` behaviour and the wording of the Installer's OS-version and downgrade refusals.
- That TCC status read in the shell matches what the core and engine children get; that a screen recording
  grant applies to a restarted core without reopening the app.
- Local network prompting for this app on macOS 15+ (which of HTTP/OSC listeners, NDI, SRT/RTMP to LAN hosts
  triggers it); whether `NSBonjourServices` is needed.
- System audio permission status and prompt (owned by the C16b spike).
- Whether the Mac shell has a quit guard while recording or streaming (not read for this spec).
- Whether the installed 1.0.0 measured here is byte-identical to the published release; the `minos 26.5`
  reading comes from this Mac's `/Applications` copy.
- Minimum OS of the Zoom SDK binaries and of NDI; that the core builds and passes ctest at a 14.2 target
  (`native/src/modules/GpuWebcamFramerMetal.mm:53` already guards a 15.0 API; others may be unguarded).
- The complete list of per-user files (Keychain service names, defaults keys) was sampled, not exhausted.
- Any website or download page stating "macOS 13" (outside this repo).
