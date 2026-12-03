# 05 — Control and operations (prefix OPS)

Baseline: Windows 1.3 = `origin/feat/graphics-operate` (PR #1285, unmerged); Windows 1.2 and Mac = `origin/main`
(as fetched 2026-12-02). Read with `git show` / `git grep` only; nothing was built or run.
Path shorthand: `W/` = `native-shell/CoreVideoPro.WinUI/`, `MC/` = `native-shell/CoreVideoPro.MediaCore/`,
`CT/` = `native-shell/CoreVideoPro.Control/`, `M/` = `mac-shell/Sources/CoreVideoProShell/`.

Out of scope by owner decision (not inventoried): Auto director / Set & Forget, OHG show engine
(`showEngine.restart`, `ohg/*` feedback, "Enable OHG Show workspace" setting), EngineHost, VST3 plug-in
hosting, Zoom ISO feed, WebM fallback.

## How Mac remote-control availability is decided (read first)

- `contracts/control.manifest.json` (Windows registry export) and `contracts/control.platforms.json` (per-action
  `mac: supported | blocked(blockedOn) | notApplicable`) are compiled by `contracts/generate.mjs` into
  `M/ControlManifest.generated.swift`. On `origin/main` the generated file matches the JSON exactly
  (110 entries: 50 `.supported`, 58 `.blocked`, 2 `.notApplicable`).
- `M/ControlApi.swift` `ControlCatalog.bind`: a blocked/notApplicable id answers **HTTP 422** with
  "'<id>' is not available on macOS yet (<workstream>)" and never reaches the surface; `GET /manifest` lists only
  supported actions and supported feedback fields.
- All 50 supported ids have a `case` in the Mac dispatcher (`M/ControlSurface*.swift`; checked by diffing the
  supported list against every `case "<id>"` label — no supported id lacks a handler).
- The 1.3 branch's manifest/platforms (129 actions) add 19 rows, all `blocked` (16 GFX, 3 STU). The Mac generated
  file on `origin/main` does not contain them yet, so today those 19 ids answer Windows' 400 "Unknown action" on the
  Mac rather than 422; once regenerated they become 422.
- Blocking reason codes (`control.platforms.json` "workstreams"): **GFX** graphics engine, **TIL** CoreVideo Tiles,
  **STU** Studio/Settings follow-ons, **OUT** SRT/NDI output, **BRW** browser sources.
- **Important finding:** several blocked groups are blocked only at the remote-control layer. The Mac app has local
  NDI output (`M/NdiOutput.swift`; `scripts/release-macos.sh:191` builds `-DCOREVIDEO_WITH_NDI_OUTPUT=ON`), local
  Tiles (`M/AppModel+Tiles.swift`, `M/TilesInspector.swift`) and local graphics playout/shot layouts
  (`M/GraphicsPlayout.swift`, `M/GraphicsLayouts.swift`, `M/GraphicsOperatePane.swift`), but
  `control.platforms.json` still marks their remote actions blocked. The platforms file is therefore not evidence
  that the *local* feature is missing. Whether each local feature works is another area's inventory.

### Action counts by capability group (Windows 1.3: 129 actions; Mac = `origin/main`)

| Group | Actions | Mac supported | Blocked (code) | Not applicable |
|---|---|---|---|---|
| Zoom join/leave | 2 | 2 | 0 | 0 |
| Transport (FTB, Take, transition, record, stream, RTMP/SRT configure, engine, virtual camera) | 16 | 16 | 0 | 0 |
| NDI output | 3 | 0 | 2 (OUT) | 1 (`transport.ndi.graphicsKey.set`, "out of scope for macOS 1.0") |
| Scenes (select, cueWithRoutes, route.set, list, restoreStarters) | 5 | 5 | 0 | 0 |
| Tiles (`scene.dynamicGallery.create`, `scene.tiles.*`) | 8 | 0 | 8 (TIL) | 0 |
| View mode (`view.setMode`) | 1 | 0 | 1 (STU) | 0 |
| Media rundown (load/preview/take) | 3 | 3 | 0 | 0 |
| Inputs and sources (`input.*` 4, `source.*` 2) | 6 | 6 | 0 | 0 |
| Lower third (toggle/set) | 2 | 2 | 0 | 0 |
| Graphics playout / on-air | 15 | 0 | 15 (GFX) | 0 |
| Graphics playlist editing | 8 | 0 | 8 (GFX) | 0 |
| Shot layouts | 6 | 0 | 6 (GFX) | 0 |
| Graphics templates and assets | 6 | 0 | 6 (GFX) | 0 |
| Legacy graphics cue workspace | 6 | 0 | 6 (GFX) | 0 |
| Native graphic instances and clock | 6 | 0 | 6 (GFX) | 0 |
| Graphics rules / automation / authority (+ `automation.lowerThirds.set`) | 4 | 0 | 4 (GFX) | 0 |
| Graphics slots, tile names, captions, data | 6 | 0 | 6 (GFX) | 0 |
| Show graphics export/import | 2 | 0 | 2 (GFX) | 0 |
| Audio (zoomMode, monitor, monitor volume, route, limiter, mastering x2, VST scan) | 8 | 8 | 0 | 0 |
| Multiview (layout, tile count, labels, tally, meters, clock) | 6 | 6 | 0 | 0 |
| Automation toggles (autoAssignInputs, captions) | 2 | 2 | 0 | 0 |
| Program buffer (`settings.programBuffer.set`) | 1 | 0 | 1 (STU) | 0 |
| Jump-to-edit (`ui.edit.open`, `ui.edit.back`, `ui.graphics.tileNames.design`) | 3 | 0 | 3 (STU) | 0 |
| Browser sources (add/remove/reload) | 3 | 0 | 3 (BRW) | 0 |
| Show engine (`showEngine.restart`, out of scope) | 1 | 0 | 0 | 1 |
| **Total** | **129** | **50** | **77** (GFX 59, TIL 8, STU 5, BRW 3, OUT 2) | **2** |

Windows 1.2 (`origin/main`, 110 actions): 50 supported / 58 blocked (GFX 43, TIL 8, STU 2, BRW 3, OUT 2) /
2 notApplicable. The 19 rows 1.3 adds are all blocked: GFX `graphics.slots.configure`, `graphics.cut.ties`,
`graphics.group.trigger`, `graphics.playlist.slot.set`, `graphics.playlist.ties.set`, `graphics.slots.settings.set`,
`graphics.show.export`, `graphics.show.import`, `graphics.row.toggle`, `graphics.row.update`, `graphics.show.next`,
`graphics.tileNames.fixName`, `graphics.tileNames.person.set`, `graphics.palette.updateOnAir`,
`graphics.layout.cancel`, `graphics.data.publish`; STU `ui.edit.open`, `ui.edit.back`, `ui.graphics.tileNames.design`.

Graphics cluster membership (so the counts can be checked):
- Playout/on-air (15): graphic.toggle, row.toggle, row.update, show.next, playIn, toPreview, playOut, preview.remove,
  playOutAll, preview.clear, strip, palette.updateOnAir, group.trigger, program.clear, cut.ties.
- Playlist editing (8): playlist.list, playlist.row.set, playlist.row.remove, playlist.hotkey.set, playlist.slot.set,
  playlist.ties.set, playlist.clock, playlist.default.
- Shot layouts (6): layout.list, layout.set, layout.remove, layout.cue, layout.take, layout.cancel.
- Templates/assets (6): template.install, template.remove, template.list, template.select, image.import, logo.import.
- Legacy cue workspace (6): cue.create, cue.select, cue.action, cue.save, saved.restore, studio.assign.
- Native instances/clock (6): instance.create, instance.update, instance.cue, instance.trigger, instance.remove,
  clock.control.
- Rules/automation/authority (4): automation.configure, automation.control, authority.set, `automation.lowerThirds.set`.
- Slots/tile names/captions/data (6): slots.configure, slots.settings.set, tileNames.fixName, tileNames.person.set,
  caption.set, data.publish.
- Show export/import (2): show.export, show.import.

### Feedback fields (manifest `FeedbackFields`, identical 29 on 1.2 and 1.3)

Mac supported 23; blocked 4: `ndi` (OUT), `previewTilesNamesOn` (TIL), `viewMode` (STU), `autoLowerThirds` (GFX);
notApplicable 2: `ohg/health/engine`, `ohg/shadow/lastCommand` (out of scope).

## 1. Inventory

| ID | Capability (what the operator can do) | Since | Windows evidence | Mac status | Mac evidence / what is missing | macOS limits or differences |
|---|---|---|---|---|---|---|
| OPS-01 | Drive the app from scripts over a local HTTP API (`GET /manifest`, `/state`, `/snapshot` redacted core snapshot, `POST /invoke`) | 1.0 | `CT/Http/HttpControlRouter.cs:49-64`; `CT/Http/HttpControlServer.cs` | have | `M/ControlApi.swift:335-359` (same four routes, Windows status codes); `ControlSnapshotRedactor` in the same file; server started `M/ControlSurface.swift:487` | Unsupported ids answer 422 with a reason (see Mac-only) |
| OPS-02 | Get live state pushed to a control client over WebSocket `/ws` | 1.0 | `CT/Http/HttpControlServer.cs:127,172` | have | `M/ControlHttpServer.swift:530,559` (RFC 6455 framing at `:273`) | — |
| OPS-03 | Control and receive feedback over OSC (UDP, `/cvp/<action>`) | 1.0 | `CT/Osc/OscControlServer.cs`, `CT/Osc/OscFeedback.cs`; started `W/MainWindow.xaml.cs:169` | have | `M/ControlOscServer.swift` (header: Windows gating, replies/feedback from bound port); started `M/ControlSurface.swift:505` | Mac caps feedback targets at 16 (Windows unbounded) |
| OPS-04 | Allow LAN control safely (token required off loopback; OSC needs two trust flags) | 1.0 | `CT/Http/HttpControlServer.cs:34` (LAN refuses without `COREVIDEO_CONTROL_TOKEN`); companion README table | have | `M/ControlHttpServer.swift:7-24,72,82-85` (same env vars, same refusal, constant-time token compare) | Env vars must be set with `launchctl setenv` for a Finder launch (companion README "On macOS"); Mac listens IPv4 only and enforces a loopback `Host` header, so `localhost` resolving to `::1` can fail |
| OPS-05 | Use the Bitfocus Companion module (actions from manifest, feedbacks/variables over `/ws`, 7 presets) | 1.0 | `companion-module-corevideopro/src/main.ts`, `presets.ts`, `feedbacks.ts` | have | `companion-module-corevideopro/src/mac.test.ts` against recorded Mac fixture `src/fixtures/mac-control.json` (50 actions, all 7 presets resolve) | README "On macOS" table still says 42 actions; the fixture and test say 50 |
| OPS-06 | Remote: join / leave Zoom | 1.0 | `W/Services/StudioControlSurface.cs`; manifest `zoom.*` | have | 2/2 supported; dispatched in `M/ControlSurface+Session.swift` | — |
| OPS-07 | Remote: Take, FTB, transition, record, stream, RTMP/SRT configure, engine, virtual camera | 1.0-1.2 | `W/Services/StudioControlSurface.cs`; manifest `transport.*` | have | 16/16 supported; `M/ControlSurface.swift:79-125` (FTB, Take, record/stream set with inversion guards, vcam) | — |
| OPS-08 | Remote: NDI output on/off (and NDI graphics key) | 1.1 | manifest `transport.ndi.toggle/set/graphicsKey.set`; CHANGELOG 1.0 "NDI output independent of streaming" | missing | 0/3: `transport.ndi.toggle`, `.set` blocked **OUT**; `.graphicsKey.set` notApplicable. Local NDI exists (`M/NdiOutput.swift`), remote is not wired | — |
| OPS-09 | Remote: select/cue scenes, set routes, list scenes, restore starters | 1.0 | manifest `scene.*` | have | 5/5 supported; `M/ControlSurface.swift:126-`, `M/ControlSurface+Scenes.swift:317` | — |
| OPS-10 | Remote: create and drive CoreVideo Tiles (autofill, slot, exclusion, background, override, names) | 1.0-1.2 | manifest `scene.dynamicGallery.create`, `scene.tiles.*` | missing | 0/8, all blocked **TIL**. Local Tiles exists (`M/AppModel+Tiles.swift`) | — |
| OPS-11 | Remote: switch view mode | 1.1 | manifest `view.setMode`; feedback `viewMode`; `CT/ViewModeContract.cs` | missing | 0/1 blocked **STU**; `viewMode` feedback blocked. `companion-module-corevideopro/src/mac.test.ts` cites "owner decision 3" | — |
| OPS-12 | Remote: media rundown load / preview / take | 1.2 | manifest `media.rundown.*`; `W/Services/StudioControlSurface.cs:361-369` (per Mac comment) | have | 3/3 supported; `M/ControlSurface.swift:85-93` | — |
| OPS-13 | Remote: assign/unassign/name inputs, in-show, capture online, dropout policy | 1.0-1.2 | manifest `input.*`, `source.*` | have | 6/6 supported; `M/ControlSurface+Inputs.swift` | — |
| OPS-14 | Remote: lower third toggle / set | 1.0 | manifest `graphics.lowerThird.*` | have | 2/2 supported | — |
| OPS-15 | Remote: operate graphics on air (show/hide/cue/update rows, show next, clear, group trigger, scene-tie cut, strip readout, palette update on air) | 1.0-1.3 | manifest graphics playout cluster (15); 1.3 CHANGELOG "Companion gets a toggle, Cue and Update preset per graphic" | missing | 0/15 blocked **GFX** (6 of them new in 1.3 and not yet in the Mac generated catalog) | — |
| OPS-16 | Remote: edit the graphics playlist (rows, hotkeys, slot, ties, clock, default) | 1.0-1.3 | manifest playlist cluster (8) | missing | 0/8 blocked **GFX** | — |
| OPS-17 | Remote: shot layouts (list, save, remove, cue, take, cancel) | 1.2-1.3 | manifest `graphics.layout.*` (6) | missing | 0/6 blocked **GFX**. Local shot layouts exist (`M/GraphicsLayouts.swift`) | — |
| OPS-18 | Remote: install/remove/list/select templates, import images/logos | 1.0 | manifest templates cluster (6) | missing | 0/6 blocked **GFX** | — |
| OPS-19 | Remote: legacy graphics cue workspace (create/select/action/save/restore cue, assign lower third to Studio) | 1.0 | manifest cue cluster (6) | missing | 0/6 blocked **GFX** | — |
| OPS-20 | Remote: native graphic instances and graphics clock | 1.0 | manifest `graphics.instance.*`, `graphics.clock.control` | missing | 0/6 blocked **GFX** | — |
| OPS-21 | Remote: graphics rules, automation control, authority, auto lower-thirds | 1.0 | manifest `graphics.automation.*`, `graphics.authority.set`, `automation.lowerThirds.set`; feedback `autoLowerThirds` | missing | 0/4 blocked **GFX**; `autoLowerThirds` feedback blocked | — |
| OPS-22 | Remote: graphics slots and slot settings, smart tile names, caption text, data publish | 1.0-1.3 | manifest `graphics.slots.*`, `graphics.tileNames.*`, `graphics.caption.set`, `graphics.data.publish` | missing | 0/6 blocked **GFX** | — |
| OPS-23 | Remote: export / import show graphics | 1.3 | manifest `graphics.show.export/import` | missing | 0/2 blocked **GFX** | — |
| OPS-24 | Remote: audio (Zoom audio mode, monitor + volume, routes, master limiter, mastering + target, VST scan) | 1.0-1.2 | manifest `audio.*` | have | 8/8 supported; `M/ControlSurface+Production.swift` | — |
| OPS-25 | Remote: multiview layout, tile count, labels, tally, meters, clock | 1.0 | manifest `multiview.*` | have | 6/6 supported | — |
| OPS-26 | Remote: auto-assign inputs and auto captions toggles | 1.0 | manifest `automation.autoAssignInputs.set`, `automation.captions.set` | have | 2/2 supported | — |
| OPS-27 | Remote: set Program buffer depth | 1.0 | manifest `settings.programBuffer.set` | missing | 0/1 blocked **STU** (no local setting either, see OPS-40) | — |
| OPS-28 | Remote: jump the operator UI to an editor and back | 1.3 | 1.3 `CT/ControlActionRegistry.cs:351-353`; `W/Services/StudioControlSurface.cs:375-379` | missing | 0/3 blocked **STU**; ids absent from Mac generated catalog | CHANGELOG 1.3 says "(Windows only)" |
| OPS-29 | Remote: add / remove / reload browser sources | 1.0 | manifest `browser.*` | missing | 0/3 blocked **BRW** | — |
| OPS-30 | Light Companion/OSC feedback from advertised state fields | 1.0 | manifest `FeedbackFields` (29) | partial | 23/29 supported. Missing: `ndi` (OUT), `previewTilesNamesOn` (TIL), `viewMode` (STU), `autoLowerThirds` (GFX); 2 OHG fields out of scope | — |
| OPS-31 | Read the full control state (`GET /state` / `/ws` payload) incl. evidence fields | 1.0-1.2 | `CT/ControlState.cs:50-186` (72 properties) | partial | Mac `/state` has 35 keys (`M/ControlSurface.swift` `state`; same list in the Mac fixture). Not published: `native*` render evidence (9), `programBuffer*` (3), `viewMode`, `previewTilesNamesOn`, `autoLowerThirds`, `automationDiagnostic`, `controlRecoverySummary`, `zoomRosterEpoch/Revision`, `programTruePeakDbfs`, `programLoudnessLufs`, `audioValidationSummary`, `vstHost*`/`vstPluginCount`, `ndi*` (4), `virtualCameraStatus`/`RawStatus`, `graphicsStrip`/`Playlist`/`Layouts` | — |
| OPS-32 | Operator setup survives a relaunch (scenes, show inputs, outputs, audio, multiview, recording folder, recent meetings, monitor device) | 1.0 | `W/Services/ProductionOutputPreferencesStore.cs` (`production-output-preferences.json`, scenes via `W/Services/ScenePersistenceService.cs`), `W/Services/ShowInputRosterStore.cs:180`, `MC/Services/RecentZoomMeetingStore.cs:47`, `W/Services/SourcesWorkspacePreferenceStore.cs` | have | `M/ShellPrefs.swift` (`~/Library/Application Support/CoreVideoPro/shell-preferences.json`, fields listed `:118-180`); slots `M/ShowInputPersistence.swift`; grades `M/SourceGrade.swift:125` | — |
| OPS-33 | A corrupt settings file recovers from its backup and the operator is told at startup | 1.0 | `W/Services/ProductionOutputPreferencesStore.cs:476-570` (`Recovered` from `BackupPath`, launch-log line); `W/Services/ProductionPreferencesNotice.cs` | missing | `M/ShellPrefs.swift:406-410` `load()`: any decode failure returns `ShellPrefs()` defaults silently; `save()` writes atomically with no backup copy; no startup notice | — |
| OPS-34 | Graphics show document protected: `.bak` fallback, `.v2.bak` on upgrade, newer schema opened read-only, change-on-disk refusal | 1.0 | `MC/Services/GraphicsDocumentStore.cs` (per Mac port comment) | have | `M/GraphicsDocument.swift:1-25` (same semantics, `contracts/graphics-shell/document.vectors.json`) | — |
| OPS-35 | First launch of a new version backs up files the old version needs, so rollback is possible | 1.3 | 1.3 `MC/Services/PreUpgradeBackup.cs` (`<name>.pre-1.3.0-<ts>.bak`, one-time flag); CHANGELOG 1.3 Upgrade notes | missing | No pre-upgrade backup in `M/` (`git grep pre-upgrade\|backups` empty) | — |
| OPS-36 | Move a show between Windows and Mac | 1.0 | Windows show = `production-output-preferences.json` + `show-input-roster.json` + graphics `default.json` | partial | Graphics document is format-compatible and keeps Windows-only sections verbatim (`M/GraphicsDocument.swift:6-9`), but only by copying the file by hand. Scenes/inputs/outputs live in a different file and schema (`M/ShellPrefs.swift`); no importer for Windows preferences (`git grep production-output-preferences M/` only finds comments) | — |
| OPS-37 | Export / import a show's graphics as one file with per-item review and automatic backup | 1.3 | CHANGELOG 1.3 "Show graphics export and import" (`.cvpgraphics`, `backups\before-import-*`) | missing | No `cvpgraphics` or graphics export/import in `M/` | — |
| OPS-38 | Set production settings: canvas size/fps, recording format/bitrate/folder/prefix, stream encoder, multiview layout, monitor device | 1.0 | `W/Views/ProductionSettingsWindow.xaml` | have | `M/SettingsPane.swift` (canvas, fps, multiview, encoder, recording, Keychain); `M/ProductionSettings.swift` | Different layout (one Settings pane) |
| OPS-39 | Choose Program buffer depth (2 or 3 frames, applied after restart) | 1.0 | `W/Views/ProductionSettingsWindow.xaml` "Program buffer (frames)"; `W/Services/ProgramBufferPreferencePersistence.cs` | missing | No program-buffer setting in `M/` (only the vcam extension's unrelated `programBuffer(...)`); roadmap `docs/superpowers/plans/2026-12-02-mac-finish-roadmap.md:27` "Absent on Metal" | — |
| OPS-40 | Settings above the GPU's recommended limits are refused unless the operator allows them | 1.1 | `W/Views/ProductionSettingsWindow.xaml:158` "Allow settings above this GPU's recommended limits" | missing | No GPU-tier guard in `M/` (GPU tier appears only in telemetry, `M/TelemetryPayload.swift:96`) | Apple-Silicon-only line |
| OPS-41 | Sign in to a Zoom account and pick recent meetings | 1.0 | `W/Views/SettingsPage.xaml` ("Sign in with Zoom", "Recent meetings"); `MC/Services/RecentZoomMeetingStore.cs` | have | `M/ShellApp.swift:1522-1577` (recent meetings, Sign in/out, Join, Open in Zoom app); `M/ZoomOAuth.swift`, `M/ZoomOAuthLoopback.swift` | OAuth callback via `corevideo://` URL scheme (`scripts/make-macos-shell-bundle.sh:124-127`) |
| OPS-42 | A fresh profile starts with usable starter scenes, and removed starters can be restored | 1.0 | `W/Services/SceneCatalogPolicy.cs`; manifest `scene.restoreStarters` | have | `M/AppModel.swift:597` starter catalog; `M/ControlSurface+Scenes.swift:317` `restoreStarterScenes`; `M/SceneCanvas.swift:48` | Mac catalog is fullscreen/two-up/pip |
| OPS-43 | Get camera, microphone and screen capture working on first run | 1.0 | No OS consent needed on Windows desktop | os-limited | Mac must pass TCC: usage strings `scripts/make-macos-shell-bundle.sh:131-133`; "allow Screen Recording" hint `M/SourcesTable.swift:414`; camera-extension approval with System Settings deep link `M/CameraExtensionActivation.swift:477-484` | No guided permissions checklist; the operator meets each OS prompt when a feature first needs it |
| OPS-44 | FFmpeg (needed for RTMP/SRT/HLS) is available without manual setup | 1.0 | `scripts/alpha/Install-MediaRuntime.ps1` (app-local, opt-in acquisition); `scripts/alpha/installer.nsi` | have | LGPL ffmpeg built from pinned sources and bundled at `Contents/Resources/ffmpeg` with `corevideo-child-guard` (`scripts/release-macos.sh:59-64,194-197,282-299`) | macOS CHANGELOG section still says "FFmpeg is not bundled" (stale) |
| OPS-45 | Open a diagnostics view of core, Program frame, encoder, recording, streaming, Zoom, capture, vcam, audio, warnings | 1.0 | `W/Views/DiagnosticsWindow.xaml`, `W/Views/DiagnosticsView.xaml` | have | `M/Diagnostics.swift:1110-1122` (sections), unmeasured fields render "—" | — |
| OPS-46 | Export a redacted support bundle (JSON + zip + log tails + crash listing) with a triage summary | 1.0 | `MC/Services/SupportBundleBuilder.cs:126-139,475` (triage lines), `SupportBundleArchiveBuilder.cs`, `SupportBundleLogRedactor.cs` | partial | `M/Diagnostics.swift:546-647` writes redacted core/zoom/shell JSON, warnings, shell+core log tails, crash-report listing, manifest, zip via `ditto`; re-reads output to verify redaction. **Missing:** the triage summary (no `triage` lines in the Mac bundle) | Crash listing reads `~/Library/Logs/DiagnosticReports` |
| OPS-47 | Logs survive a restart and stay bounded | 1.0 | `MC/Services/BoundedLogFile.cs`; `launch.log`, `media-core.log` | partial | `M/AppModel.swift:7229-7262`: `CoreLog` recreates `~/Library/Logs/CoreVideoPro-core.log` empty on every launch (previous session's core log is lost after a crash-relaunch); `ShellLog` appends with no size cap | — |
| OPS-48 | See a health line naming stalled feeds and stream degradation | 1.2 | `MC/Services/StalledFeedsReadout.cs`, `StreamDegradationReadout.cs` | have | `M/StudioHealth.swift` (rule-for-rule port) | — |
| OPS-49 | See system CPU, memory and disk use | 1.0 | `W/Services/SystemResourceMonitorService.cs` ("Polls Windows system CPU, memory, and disk utilization for transport readouts") | missing | No system resource polling in `M/` (only `processorCount` in bundle/telemetry text) | — |
| OPS-50 | Opt in to anonymous health telemetry (heartbeat, session end, crash count, preview what is sent) | 1.0 | `MC/Services/TelemetryConsentStore.cs`, `TelemetryEventClient.cs`, `W/Services/TelemetryEventService.cs`; `W/Views/SettingsPage.xaml` "Share anonymous health data" | partial | Ported: `M/TelemetryConsent.swift`, `M/TelemetryService.swift`, `M/TelemetryPayload.swift`, `M/TelemetryCard.swift`. **Missing:** crash count is always 0 (`M/AppModel.swift:6578` `crashReports: { [] }`); roadmap `:92` "a Finder launch sends nothing today" | API key only from `COREVIDEO_TELEMETRY_API_KEY` on both; a Finder-launched Mac app does not see shell env |
| OPS-51 | After a crash, be offered to send a crash report (consent per dump, zip kept on disk) | 1.0 | `W/Services/CrashReportCoordinator.cs`, `MC/Services/CrashReportUploader.cs`, `CrashDumpScanner.cs`, `CrashReportWatermarkStore.cs` | missing | No crash-report scan/offer/upload in `M/` (`Diagnostics.swift:21` refers to `CrashReport*.swift`, which does not exist); roadmap `:14,:93` crash upload #1254 deferred | macOS writes `.ips` reports itself |
| OPS-52 | Be told when a newer version is available (one non-blocking check per launch, dismissible) | 1.0 | `W/Services/UpdateNotificationService.cs`, `MC/Services/UpdateCheckService.cs` (feed `COREVIDEO_UPDATE_FEED_URL`, empty = disabled) | missing | No update check in `M/` or `scripts/release-macos.sh` (no feed, no Sparkle) | Windows check is disabled by default until a feed URL is set |
| OPS-53 | Install from a signed installer to the standard location; reinstall upgrades in place | 1.0 | `scripts/alpha/installer.nsi`; `scripts/sign-native-msix.ps1`; `scripts/alpha/Test-AlphaInstaller.ps1` | have | `scripts/make-macos-pkg.sh` (Developer ID Installer signed, notarized, `/Applications`, non-relocatable, `BundleOverwriteAction upgrade`) | Admin auth required (system domain) |
| OPS-54 | One stable launch entry, never a stale build | 1.0 | `installer.nsi` stable `CoreVideo Pro` shortcut (CLAUDE.md T2.7) | os-limited | Single `/Applications/CoreVideo Pro.app`, relocation disabled (`make-macos-pkg.sh` component plist) | No shortcuts on macOS; Dock/Launchpad point at the one bundle |
| OPS-55 | Uninstall removes everything the install added (media runtime, vcam registration, shortcuts), keeping user files | 1.0 | `scripts/alpha/installer.nsi:347,379-432` (`un.RemoveMediaRuntime`, vcam unregister) | missing | No Mac uninstaller. Dragging the app to Trash leaves `/Library/Application Support/CoreVideo Pro/corevideo-native` (installed by `make-macos-pkg.sh`) and the camera system extension; only the vcam extension can be removed from inside the app (`M/AppModel.swift:1441`) | macOS has no standard pkg uninstaller |
| OPS-56 | The virtual camera is registered by install and removed by uninstall | 1.0 | `installer.nsi` `regsvr32 /s` (CLAUDE.md "Installer") | os-limited | System extension activated from the app with user approval (`M/CameraExtensionActivation.swift`), removable from the app (`M/AppModel.swift:1441`) | OS requires user approval in System Settings |
| OPS-57 | Only one console runs; relaunching brings it forward | 1.0 | `W/Services/AppActivationCoordinator.cs:15,49` (`FindOrRegisterForKey`, redirect) | have | `M/ShellApp.swift:94-116` (New Window removed, external events routed, Dock reopen in delegate `:41`) | Process-level uniqueness relies on LaunchServices (not checked against `open -n`) |
| OPS-58 | Pop out Multiviewer, Program/Preview, Audio Mixer and grade editor onto another display | 1.0 | `W/Views/MultiviewPopoutWindow.xaml`, `ProgramPreviewPopoutWindow.xaml`, `AudioMixerWindow.xaml`, `ColorGradeEditorWindow.xaml` | have | `M/ShellApp.swift:131-172` (single-instance `Window` pop-outs: Multiviewer, Program / Preview, Program Look, Color grade, Audio Mixer); chips `:827-830` | macOS native full screen per window |
| OPS-59 | Resize the Program/Preview vs multiview split and have it remembered | 1.0 | `W/Services/StudioLayoutPreferenceService.cs` (`PreviewProgramSplitRatio`, `ProgramPreviewHeightRatio`, `studio-layout.json`) | missing | No split view or ratio preference in `M/` | — |
| OPS-60 | Right-click (or Menu key) any object — source row, multiview tile, scene, graphic row/chip, shot layout, monitor, audio strip — for its actions, with Program-affecting items labelled and disabled items explained | 1.3 | 1.3 `W/Views/ContextMenuDispatcher.cs`, `SourceMenuBuilder.cs`, `MultiviewTileMenuBuilder.cs`, `SceneMenuBuilder.cs`, `GraphicsRowMenuBuilder.cs`, `ShotLayoutMenuBuilder.cs`, `MonitorMenuBuilder.cs`, `AudioStripMenuBuilder.cs` | partial | Only one context menu in `M/`: scene button Rename/Remove (`M/ShellApp.swift:1265-1268`). None on sources, tiles, graphics, layouts, monitors, audio strips | — |
| OPS-61 | Edit… jumps to where an object is edited; Back (Alt+Left) restores Studio as it was, incl. Preview scene | 1.3 | 1.3 `W/Services/EditNavigationService.cs`, `EditTargetResolver.cs`, `W/ViewModels/StudioViewModel.EditNavigation.cs`, `CT/EditLink.cs` | missing | No edit-navigation in `M/` | — |
| OPS-62 | Screen readers / UI automation can find and name controls | 1.0 | `AutomationProperties.Name` across `W/` (120 uses); CLAUDE.md transport naming rule | have | `.accessibilityLabel` across `M/` (143 uses, e.g. `M/ShellApp.swift:1649-1807`) | VoiceOver coverage not audited (see Could not verify) |
| OPS-63 | Take / FTB from the keyboard without stealing text entry | 1.0 | `W/Views/StudioWorkspace.TransportHotkeys.cs` | have | `M/TransportKeys.swift` (Space, Cmd+Return, Cmd+Shift+B; Studio tab only; NSEvent local monitor) | Cmd for Ctrl |
| OPS-64 | Reach app commands from the menu bar | — | WinUI has no menu bar | os-limited | Only default macOS menus; the app removes New Window (`M/ShellApp.swift:115`) and adds no Transport/Show menus | Not a Windows capability; macOS convention only |
| OPS-65 | Quitting while recording or streaming asks first and finishes the files | 1.0 | `W/Services/CloseGuardFlow.cs`, `OutputShutdownCoordinator.cs`; `W/MainWindow.xaml.cs:50,760-776` | have | `M/QuitGuard.swift` (policy, single-prompt gate, bounded finish wait, fallback panel when main window closed); `M/ShellApp.swift:31,445-449` | Closing the main window does not quit on Mac (WindowGroup) |

Licensing / access gates: neither platform has licensing, trial or activation (`git grep` for license/activation/
trial/entitlement finds none in `W/`, `MC/` or `M/`). The only access gate is Zoom sign-in (OPS-41). No row counted.

## 2. Mac-only capabilities

- Settings "Remote control" row showing what the control servers are doing and the last refused `/invoke`
  (`M/RemoteControlStatus.swift`); Windows only writes this to `launch.log`.
- Unsupported remote actions answer **422 with a reason** ("not available on macOS yet (<workstream>)"), and
  `GET /manifest` advertises only what works (`M/ControlApi.swift` `ControlCatalog.bind`).
- Loopback `Host`-header check against DNS rebinding and refusal of browser-origin WebSocket upgrades in open mode
  (`M/ControlHttpServer.swift:20-24,139-146`).
- OSC feedback target cap of 16 (`M/ControlOscServer.swift` header).
- Support bundle writer re-reads every byte it produced and re-checks redaction, with a known-literal secret layer
  (`M/Diagnostics.swift` header, `M/SupportBundleSecrets.swift`).
- In-app removal of the virtual camera system extension (`M/AppModel.swift:1441`).

## 3. Could not verify

- **Runtime behaviour of any row.** Nothing was built or run (brief); statuses rest on code and tests on
  `origin/main` / `origin/feat/graphics-operate`.
- **Whether local NDI, Tiles and graphics playout work on the Mac.** Code exists (see "Important finding"); their
  inventory belongs to other areas. This file only records that remote control of them is blocked.
- **VoiceOver/UIA coverage depth (OPS-62).** Only label counts were taken; no audit of unlabeled controls.
- **Process-level single instance on Mac (OPS-57)** with `open -n` or a second copy of the app; only window-level
  handling and the "port in use" error path (`M/ControlHttpServer.swift:94-101`) were read.
- **Mac LAN control end to end (OPS-04)** — `docs/owner-acceptance/mac-remote-control-phase1.md` is cited by the
  README but no run was observed.
- **Telemetry on a real Mac release (OPS-50)** — roadmap says a Finder launch sends nothing; whether a key is ever
  delivered is an open owner decision (roadmap `:92`).
- **Windows update check in practice (OPS-52)** — disabled unless `COREVIDEO_UPDATE_FEED_URL` is set; no evidence a
  feed is hosted.
- **Stale documents noticed:** companion README says 42 Mac actions (code/test: 50); CHANGELOG "macOS 1.0.0" says
  FFmpeg not bundled and virtual camera/Tiles/graphics not on the Mac, which code on `origin/main` contradicts.

## 4. Counts

65 rows: **have 28 / partial 7 / missing 26 / os-limited 4 / unverified 0**.

- have (28): OPS-01, 02, 03, 04, 05, 06, 07, 09, 12, 13, 14, 24, 25, 26, 32, 34, 38, 41, 42, 44, 45, 48, 53, 57, 58,
  62, 63, 65
- partial (7): OPS-30, 31, 36, 46, 47, 50, 60
- missing (26): OPS-08, 10, 11, 15, 16, 17, 18, 19, 20, 21, 22, 23, 27, 28, 29, 33, 35, 37, 39, 40, 49, 51, 52, 55,
  59, 61
- os-limited (4): OPS-43, 54, 56, 64

Remote-control action totals (Windows 1.3, 129 ids): Mac supported 50, blocked 77 (GFX 59, TIL 8, STU 5, BRW 3,
OUT 2), notApplicable 2. Feedback fields: 23 of 29 supported.
