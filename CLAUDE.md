# CLAUDE.md — working guide for CoreVideo Pro

> Use [AGENTS.md](AGENTS.md) for work rules and [BACKLOG](docs/BACKLOG.md) for order. Check the release tag and acceptance evidence before treating historical instructions as current.

Operational notes for working in this repo. Product/positioning lives in `README.md`
and `COREVIDEO_PRO_PRODUCT_SPEC.md`; this file is the "how to build, run, and not break
it" guide.

## North star (non-negotiable)

Low-latency **and** high-quality A/V is the entire product. It must beat vMix, Ecamm,
and mimoLive. All Zoom is 1080p and up to 60fps — never downgrade quality to dodge a
performance problem; fix the pipeline. CPU per-pixel work does not scale to 10 Zoom + 2
capture @1080p60 — the compositor path must stay on the GPU.

### UI rules

- No explanatory prose in the UI (owner, 2026-12-21): labels and values, buttons and links that name their action, status and errors a person acts on, and confirmations that state their consequence, each as short as it can be.

### Frame-delivery acceptance (user requirement, 2026-09-06)

60 fps is a per-frame output delivery requirement, not an average-FPS target.
The approved Program buffer is selectable at 2 or 3 frames, default 3, applied
after app restart. At 60 Hz this adds 33.333 or 50 ms of buffering, with matching
Program audio delay. Above 1080p the buffer runs at least 3 frames whatever the
setting (#1640, outputs zero-tolerance ruling 2026-12-27: 4K at 2 frames lost a
frame to one slow GPU readback; `modules/ProgramBufferDepth.h`,
`docs/reference/canvas-and-output-sizes.md`). A render overrun absorbed by the buffer is diagnostic, not
an output failure. Any underrun or missed scheduled output deadline fails
performance acceptance for the tested configuration. The PR #407
operator soak passed functional checks, but its reported late intervals and
42 ms worst interval do NOT pass this performance requirement. Never waive a
frame-rate failure because the average or median is 60 fps. Preserve resolution,
quality, audio continuity, and enabled outputs while fixing the pipeline.

Measure render cost, GPU readiness by the scheduled presentation deadline, and each enabled output's
delivery separately. CPU submissions or advancing frame counters alone do not
prove presentation; duplicated/padded output must not conceal missed rendering.
Report missing evidence as unverified, and record exact tested hardware, workload,
duration, and failures. A finite soak cannot establish an unlimited guarantee.

### What the release gate is, and is not (owner ruling, 2026-10-22)

**Outputs are the release gate.** Program recording, every ISO recording, the
registered OS virtual camera, and any live stream must deliver every source
frame exactly once with bounded latency, judged per frame by pixel identity
(`scripts/qa/source-picture-verdict.py`, `iso-pixel-verdict.py`) over the
30-minute full workload. Zero tolerance. These are what a viewer, a file, or a
downstream app can see, and they are what "beat vMix" means.

**Amendment, owner ruling 2026-10-23 23:27 EDT (#1030, #1038):** a held frame passes the per-frame identity gate as a labelled, counted, source-caused repeat. A held frame is the last picture that an ISO writer re-submits while that source's video is stalled. It passes only when all three conditions hold: (1) it repeats the immediately preceding picture; (2) it lies at least 1 s, minus one frame period, after that picture; (3) the number of such repeats in the file equals the writer's `heldFrames` in the finalized recording snapshot. The close-time tail hold is excused the same way, only as the file's last frame when `tailFrames` is 1. Zero tolerance remains for anything the pipeline itself loses or duplicates: a missing arrival, any other repeat, a reorder, an invalid picture, or a hold count that disagrees with the writer still fails. A passing row with holds must read `held=N, source stalled`, so the stall is never a silent pass.

**Browser sources (owner ruling 2026-12-26, #1609):** a browser source's counted hold (`framesHeld`) is only a page that stopped changing. A frame that an animating page missed (the host answered NoChange, then the page painted again within 6 ticks) counts `framesLate` (and `framesMissed`) and fails like any late frame. See `docs/reference/browser-sources.md` **Missed frames**.

**The on-screen Studio cells (Preview, Program monitor, input tiles) are a UX
metric with a tolerance, not a release gate.** They are windowed surfaces
composed by the Desktop Window Manager. On a multi-monitor desk with mixed
refresh rates, which is the common customer rig, Windows skips or repeats a
windowed frame at the beat between monitor clocks for every application; the
2026-10-22 app-less control reproduced a one-frame omission every 19.95 s with
the media core stopped. A zero-omission desktop check therefore cannot pass a
30-minute soak on any Windows machine and must not block a release.
`scripts/qa/desktop-picture-cadence.py` reports the cells against: no hold
longer than 100 ms, omission ratio under 1 %, no torn or reordered pictures.
Qualify on the owner's real mixed-refresh desk; never ask customers to match
refresh rates. Add a high-refresh (120 Hz+) Studio placement as a short UI
check, not a soak.

**Retired lines of investigation (do not pick back up):** elevated PresentMon
or ETW scanout proof, DXGI frame-statistics reconciliation, VBlank phase
fitting, NVIDIA profile audits, and buffer/credit/alpha/Present(0) presenter
experiments driven by smoother counters. The Present(0) candidate shipped to
the installed app and multiplied Studio omissions by 30 while every counter
looked better. Issue #997's original 10 % UI loss was a real bug and was fixed;
the tolerance above still catches a regression of that size.

### Test interaction preference (user instruction, 2026-09-07)

Use the local control API and headless test processes to manipulate CoreVideo
while the user is using the PC. Do not take over the desktop with Computer Use
unless the user explicitly requests it again. Existing authorization for tests,
spikes, and soaks in the designated test meeting remains in effect.
The owner explicitly authorized closing/restarting CoreVideo and repeating tests
in test meetings without renewed approval (2026-09-22).

## What to work on: `docs/BACKLOG.md`

The single ranked list. Pick the top unblocked item there, not the latest incident; a new
defect found mid-task gets a GitHub issue (label `backlog`) and a row in its tier, and the
owner re-ranks. `docs/beta-plan.md` and `docs/FOCUS_PLAN.md` are superseded for ordering
and status. A #419 architecture foundation lands on `main` only together with its first
real consumer, never as an unwired island.

## What this app is

Three processes, not a web app:

- **WinUI 3 (.NET 9) shell** — `native-shell/CoreVideoPro.WinUI/` — the operator console
  (the product). It owns no real-time media; it sends commands and renders shared textures.
- **C++ media core** — `native/` → `corevideo-native.exe` — real-time pixels/PCM:
  D3D11 compositor, audio mixer, recorder, output senders.
- **Zoom engine subprocess** — `native/zoom-engine/` → `corevideo-zoom-engine.exe` —
  speaks the Zoom Meeting SDK, writes raw **I420** frames to shared memory.

IPC: JSON-line commands/snapshots over child stdin/stdout pipes; video as keyed-mutex **DXGI shared
textures** (cross-process) for program/preview, and shared-memory I420 for Zoom frames.

Process boundaries + where spine features (ISO/NDI/SRT/browser) plug in: `docs/architecture-seams.md`.

**Platforms: Windows and macOS only** (owner, 2026-12-11). Linux is not a product platform and is not
wanted. The `ubuntu-latest` CI jobs are build hosts only: Node/JS tests, the control contract, the Mac
design lint, and ThreadSanitizer on the portable stub core (`native-stub-tsan`). The portable stub suite
runs on macOS (`native-stub-macos`) and on Windows (the stub gate inside `native-shell-windows`); there is
no plain Linux stub job (#1403). A failure seen only on a Linux runner is a test or race bug to fix, never
a reason to add Linux support.

## Production endpoints

The shell bakes `https://telemetry.corevideo.io` (telemetry + crash upload) and the OAuth broker
`https://corevideo.iamfatness.us` (owner ruling 2026-10-25: the Zoom app's registered redirect is
`https://corevideo.iamfatness.us/oauth/callback`; never move the broker host without the owner); `COREVIDEO_TELEMETRY_ENDPOINT` / `COREVIDEO_ZOOM_OAUTH_BROKER_START_URL`
override for staging (`scripts/load-staging-env.ps1`). The telemetry API key is never baked.
**Telemetry and ops hostnames do not resolve yet** (owner checklist steps 1 and 5); uploads stay disabled until they do. beta-2026-10-25-ebc974d shipped with a dead `auth.corevideo.io` broker and Sign in with Zoom failed with `No such host is known`; the default is back on the live host. Details and the checklist: `docs/reference/production-endpoints.md`.

## Build & run (Windows)

```powershell
npm run app                       # build best-available native core + build/launch WinUI
npm run app -- -StubOnly          # skip the native core rebuild, just (re)launch the shell
npm run app -- -Rebuild           # force a native rebuild
npm run build:native-dev          # build the dev native core (needs ZOOM_SDK_DIR set)
dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64
```

`ZOOM_SDK_DIR` must point at the staged Zoom SDK x64 dir for the full core: **Meeting
SDK 7.1.5.43953** since Comms (talkback controller), e.g.
`C:\Users\walla\Downloads\zoom-sdk-windows-7.1.5.43953\zoom-sdk-windows-7.1.5.43953\x64`.
`scripts/stage-zoom-sdk.ps1` restages `native-core/zoom-runtime` (a 7.0.5 runtime lacks
the talkback header, so it is replaced; do not copy an old worktree's runtime). `npm run app`
runs `scripts/app.ps1`; the dev launcher is `scripts/run-studio.ps1` (now respects a
pre-set `COREVIDEO_ZOOM_ENGINE_PATH`).

**Run the binary the build just wrote, and ALWAYS pass `--config Release`.**
`native/build-dev/` is a **MULTI-CONFIG** generator (`CMAKE_GENERATOR: Visual
Studio 18 2026`) whose `CMAKE_RUNTIME_OUTPUT_DIRECTORY` is pinned to the binary
dir for EVERY config (`native/CMakeLists.txt:46-48`). So the exes have no
per-config suffix: **Debug and Release write to the exact same path**,
`native/build-dev/corevideo-native.exe`, and `cmake --build native/build-dev
--target …` with no `--config` silently builds DEBUG over your Release core.
This cost a full false regression on 2026-09-12 — a drill reported `coreMutex`
over-budget 1% -> 81% and was reported to the owner as a real regression caused
by the branch. The tell was uniform inflation across trivial stages (emit 32x,
plan 19x) and the binary SIZE: 8,322,560 bytes Debug vs 2,168,832 Release (2026-09 figures; the Release core measured 4,993,024 bytes in 2026-12, `docs/qa/smart-move-ab-2026-12.md`). With
`--config Release` every metric matched baseline and the drill passed. **Check
the size, or `--config`, before believing any native perf number.** (Libraries
DO get a per-config dir — `build-dev/Release/corevideo_native.lib` — so a
`Release/` subdirectory existing proves nothing about the exes.) Separately, a
test run from a STALE `build-dev/Release/*.exe` left by an older layout once
reported a confident "380 tests passed" from a binary a MONTH old, silently
omitting every test file added since. If a newly added test does not appear in
the output, check which binary you ran before suspecting CMake.

Logs: `%LOCALAPPDATA%\CoreVideoPro\launch.log` (WinUI) and `media-core.log` (core). An isolated run (the outputs
drill, `--verify-*` probes) sets `COREVIDEO_APP_DATA_DIR`, which moves the shell's whole app folder, logs included
(`CoreVideoAppData`; `docs/qa/outputs-drill.md` "Owner data"). Every child inherits it: EngineHost (its logs; it
is also handed `COREVIDEO_ENGINE_HOST_LOG_DIR` when the parent has a verification log folder), the core, and the browser
host's profile (`COREVIDEO_APP_DATA_DIR\browser-host`, or `COREVIDEO_BROWSER_PROFILE_DIR` when set). **Tests never touch real data:** each .NET test project
isolates itself before any test runs (MediaCore/WinUI `TestLogIsolation`, Control `TestDataIsolation` module initializers,
`CoreVideoAppData.Isolate` into `%TEMP%\CoreVideoPro-tests\…`), and `TestDataIsolationGuardTests` fail if any store
default, log or recording default resolves under the owner's folder. In an isolated run the default recording folder, the
packaged-app fallbacks (output preferences, Input roster, RTMP ingest) and the browser host's profile also follow the
override. Setting `LOCALAPPDATA` alone does NOT isolate .NET code (Known Folder API).
Support bundle (Settings → Health and support → "Export support bundle"): writes redacted JSON **and a
zip** to `%LOCALAPPDATA%\CoreVideoPro\support-bundles\` — the zip packs ~2MB
secret-filtered tails of launch/media-core/perf/vcam-serve logs + a crash-dump
listing + manifest (the listing covers `%LOCALAPPDATA%\CrashDumps` AND the installer's WER LocalDumps folder, `%LOCALAPPDATA%\CoreVideoPro\crashes`, read from the 64-bit HKLM view via `CrashDumpScanner.ResolveDumpDirectories`, #1039; the shell crash offer scans the same set) (`SupportBundleArchiveBuilder`/`SupportBundleLogRedactor`,
beta spec S2); missing logs become manifest skip notes, never a failed export.

MSIX signing (beta D2, 2026-07-18): `scripts/sign-native-msix.ps1 -Mode dev|production`.
Dev = self-signed, tolerates missing signtool (exit 0 + LOUD unsigned warning).
Production = Azure Trusted Signing (`COREVIDEO_SIGN_DLIB`+`COREVIDEO_SIGN_METADATA`)
or PFX/thumbprint env, RFC3161 timestamp + `verify /pa` + manifest-Publisher match
all REQUIRED — any gap hard-fails (never a silent unsigned artifact). `-DryRun`
prints the resolved plan; tests: `scripts/tests/test-sign-native-msix.ps1`. Full
env contract in the script header and `docs/beta-engineering-spec.md` §D2.

## Testing multi-participant WITHOUT a real meeting (important)

### Current test-meeting authorization (2026-09-06)

The user explicitly authorized any automatic test, spike, or soak in the current
test meeting, including exercising the HTTP control API (`127.0.0.1:8011`), scene
changes, Take, graphics, automation, and restarting/rejoining for validation.
Do not ask again before running these tests. Validate observed running behavior,
not only unit tests, and verify the executable path actually contains the fix.
This permission applies to this test meeting, not unrelated future live shows.

### Synthetic meeting setup

There is a **synthetic Zoom engine**: `native/zoom-engine/fake/fake-engine.cpp` →
`corevideo-zoom-engine-fake.exe`. It emits N participants + animated I420 + roster/
active-speaker churn over the real IPC. Build with `npm run build:native-dev` (or
directly with `cl.exe` via vcvars64 — the CMake VS-generator build can time out).

To drive the full WinUI app headlessly:
1. Stop any instance; copy the fake exe over **all three** `corevideo-zoom-engine.exe`
   paths (`native/build-dev/`, `native/build-dev/Release/`, and the WinUI `…/publish/`).
   **Back each up as `*.realbak` and RESTORE afterward** — the real engine is ~201728
   bytes, the fake ~87040.
2. `npm run app -- -StubOnly`, then drive Join via UI Automation:
   nav Button Name `"Zoom"` → Edit Name `"Zoom meeting URL or ID"` (ValuePattern.SetValue)
   → Button Name `"Join Zoom"`.
Caveat: fake participants populate the roster but only become live GPU tiles when
assigned to Show Inputs — so per-tile crash repros need that assignment.
Join over the control API instead (no UI): launch with `COREVIDEO_ZOOM_ENGINE_PATH` = the fake exe AND
`COREVIDEO_SYNTHETIC_ZOOM_JOIN=1`, then `zoom.join` skips the Zoom sign-in (`SyntheticZoomJoin`; without both, Join
refuses with "Sign in with Zoom before joining a meeting.", which also blocks the UIA flow above; the core also requires the
engine's `auth_ok` to say `"synthetic":true`, which only the fake engine sends). Fake names are fixed
(mv1, mv2, Producer, ...): give them panelist PINs with links, see `docs/reference/panelist-tally.md` "Local end-to-end QA".

## Reference topics — read the one you need, not all of them

Everything that used to live in this file is in `docs/reference/`, one topic per file,
verbatim. Open the file whose trigger matches what you are about to touch. When you learn
something worth keeping, **add it to the topic file (or a new one plus a row here) — do not
grow this file.** `docs/archive/` is history; do not read it unless asked.
Code comments that say "see CLAUDE.md" predate the split: grep `docs/reference/` for the
phrase they quote.

| Read this | Before |
|---|---|
| [`docs/reference/beta-release-runbook.md`](docs/reference/beta-release-runbook.md) | cutting, tagging or publishing a beta or a stable `vX.Y.Z` release |
| [`docs/reference/browser-sources.md`](docs/reference/browser-sources.md) | browser (URL) sources, the CEF host (Windows; WKWebView on Mac), the frame ring, health (snapshot `browserSources[]` counters, perf.log `[browser]` line, Sources row status) |
| [`docs/reference/ograf.md`](docs/reference/ograf.md) | OGraf graphics (Windows): package folders and the revision cache, the 4+4 CEF targets, `ograf-*` commands, status codes, snapshot `ograf` node, recovery |
| [`docs/reference/cef-updates.md`](docs/reference/cef-updates.md) | bumping the pinned CEF / Chromium (14-day security rule, pin + hash + notices, self-test, 60 fps gate), the CEF runtime in the package and installer, the sandbox folder permission, code signing |
| [`docs/reference/comms-talkback.md`](docs/reference/comms-talkback.md) | the **Comms** page (Zoom talkback, the ZComms station): engine `EngineComms` kept byte-identical with CoreVideo Edge, core relay `ZoomCommsRelay` (comms-* answered lock-free, key-ups urgent), `zoom-comms-state` facts, `CommsViewModel` / `CommsPage` / `TalkKey`, leases + release-all, the **Private comms** toggle (OFF default; ON = silent virtual mic via MicGuard, OFF leaves the operator muted), on air = `StudioAirBrush`, `scripts/probe-comms.mjs` |
| [`docs/reference/core-on-air-policy.md`](docs/reference/core-on-air-policy.md) | handshake, Engine on, Record or Join gating; a stub adapter left in a real core |
| [`docs/reference/core-restart-drill.md`](docs/reference/core-restart-drill.md) | core crash recovery, respawn, Zoom rejoin |
| [`docs/reference/d3d-device-loss.md`](docs/reference/d3d-device-loss.md) | D3D devices, shared textures, device-removed handling |
| [`docs/reference/delivery-trace.md`](docs/reference/delivery-trace.md) | explicit bounded core delivery traces, stage identity and loss judgments |
| [`docs/reference/destination-lifecycle.md`](docs/reference/destination-lifecycle.md) | destination start/stop state and what the UI may claim |
| [`docs/reference/canvas-and-output-sizes.md`](docs/reference/canvas-and-output-sizes.md) | the Program canvas vs each output's render size (#1612): `set-output-profile` alone sets the canvas, live, no restart; the stream profile sets only the stream senders' size; every output scales from Program (GPU encoder input follows the Program texture, FFmpeg `scale=`, the sized NV12 tap at the recording's size); Settings shows the running canvas; `EncodedPictureWatch` / `videoPicture` / `operatorAlerts.outputsWithoutPicture` / STREAM "No picture" when the encoder encodes while no Program pictures reach it (flow, never encoded size: a black Program is a picture, #1679); the drill's `-CanvasResolution` / `-StreamRenderResolution` / `-RecordingRenderResolution` |
| [`docs/reference/encoder-capacity-probe.md`](docs/reference/encoder-capacity-probe.md) | encoder session limits, software spill |
| [`docs/reference/engine-teardown-order.md`](docs/reference/engine-teardown-order.md) | stop/teardown/shutdown paths (the ZoomISO deadlock class) |
| [`docs/reference/graphics-playout.md`](docs/reference/graphics-playout.md) | the **Studio graphics rail** (`GraphicsRailControl`, W4 Direction A: ON AIR (key preview, chips with time on air / hides in Ns), FOR THIS SHOT, SHOW picture tiles, BRANDING, DATA, SHOT LAYOUTS, EDIT; the Ctrl+Space step key `graphics.show.next`; 380 px, 300..560, 44 px tally column when collapsed) and the Graphics tab's **Design / Manage**; Cue / Show / Hide / Remove cue / Update vocabulary, red-air / green-cue / amber-update colours, F-key toggles, Ctrl+F cue, Shift+F1..F11 layouts, Ctrl+Shift+F12 Clear all with confirm, Menu-key context menus (Shift+F10 never a menu), per-row Update on air, Web page / Caption / Q&A / Headline rows, Companion per-row presets, **Q&A without a Mukana source** (Task 8.3: the Q&A row's local question queue `GraphicsPlaylistRow.Questions` in the show file, typed or pasted in its DATA card; every Show and Cue (rail, Manage, Ctrl+F, layouts) funnels through the playout service and shows the loaded question, including a repeat after Hide. With no question loaded it takes the first waiting one or refuses if the row has no text. Scene ties can arm an empty row. A queued question is answered only when its own airing reaches Program; Next advances with Update semantics on air and never loops; one branch `GraphicsRailQuestions.UsesLocalQueue`, Mukana connected keeps the approval queue; Manage ＋ Q&A question and ＋ Data crawl…), `graphics.row.toggle/update`, legacy authority and `graphics.studio.assign` retired (#1076, #1072, #1166 pending owner verification), Shot Layouts (scene + graphics on one Take, `graphics.layout.*`); **Scene ties** (P3): `sceneIds`/`exceptSceneIds`/`followScene`, one core funnel (`observeProgramScene` from `loadSceneGraph`), Take riders win, `PlayOutOthers` suppresses ties, Preview projection, purple badges, layout migration offer; Design opens on the template-first builder (`GraphicsBuilder` + `GraphicsBuilderControl`) with Open in Designer and Cues & automation (the old workspace, minus its layer pane and design actions); **Designs** (Graphics Designer slice 1): Your designs (open / duplicate / delete), New design (four blank seeds or from a look), Variables panel, Save design / Save to playlist, one `GraphicsDesignService`, one library-full evictor shared with playout reinstall (`GraphicsDesignEviction`), reinstall on core restart; **The Designer** (slice 2, `GraphicsDesignerControl`): layers panel (rename, hide = hidden on air, lock, drag, group/ungroup, add; `GraphicsTemplateEditor.Structure.cs`, `GraphicsDesignerModel`), canvas snapping (`GraphicsSnap`, Ctrl = free), live private move/resize preview (#1114; newest-wins live canvas cadence, the per-draw-call `PrimitiveRasterCache` and the `--verify-designer-preview` timing probe; handles held until the pixels show the edit (`GraphicsHandleHold`), one undo step per drag, nudge burst or typed word (`GraphicsTypingUndo`), hidden Design surfaces defer refreshes (`GraphicsHiddenRefresh`)), sample buttons (`GraphicsPreviewSamples`), inspector; one Design surface at a time (`GraphicsDesignSurfaces`); a design's row opens in the Designer (`GraphicsDesignWorkflow.DesignForRow`); the rail's EDIT types a row's extra text variables (`GraphicsRowFields`); **Motion** (slice 3): `GraphicsMotion` owns native units, clock and atlas; `GraphicsTemplateEditor.Motion.cs` and `GraphicsMotionModel` own the edits and strip; Play preview uses the private preview lease. **Content** (slice 4): native shape strokes, text effects and measured widths share the graphics renderer. `GraphicsImageImport` stages PNG, JPEG and static SVG for the private draft and saved design revisions. **Sources columns** (slice 5): the graphics document stores slot values, playlist rows own variable mappings, and `GraphicsMappedValues` checks the pinned field types during cue preparation. **Local data** (Phase 3 slice 1, #1096): `GraphicsLocalData` validates staged CSV and JSON. `GraphicsDataTable` materializes bounded rows for the native table component, and the rail publishes an explicit revision. **Crawls** (Phase 3 slice 2, #1098) use `GraphicsCrawlData` for local bindings and the native graphics tick and prepared atlas for playback. Program adopts prepared lists at loop boundaries and a single pass pins its accepted list. **Remote feeds** (Phase 3 slice 3, #1103) use shell-owned `GraphicsFeedPoller` and bounded `GraphicsFeedTransport` for published Sheets CSV, RSS and JSON, then stage and publish through the same graphics data lifecycle. **Data-aware Shot Layouts** (Phase 3 slice 4, #1106) resolve typed row overrides and dataset pins before Cue. The ordinary Take carries a guard for the scene and all cue revisions, and the core records the outcome by operation ID. **Custom APIs** (Phase 3 slice 5, #1110) add JSON Pointer mapping, bounded WebSocket snapshots and endpoint-bound DPAPI bearer credentials. The show dispatcher stages accepted revisions and the existing prepared path publishes them. **Social review** (Phase 3 slice 6, #1113) uses a private session queue, exact per-item approval and a separate native Show for public YouTube and Twitch chat; Twitch uses device authorization, four verified EventSub subscriptions and ordered removal fences; every reconnect clears approvals; **Slots** (P2): core-owned occupancy, `suspended`, replace timing; shell defaults by family; row thumbnails rendered by the core (the snapshot carries only their metadata and `thumbnailsRevision`; pixels come from the lock-free `graphics-template-thumbnail-fetch`, Task 12); the template catalog likewise leaves every reply for the WinUI shell (handshake opt-in `graphicsCatalog: "fetch"`, `templatesRevision` + summary rows, full rows from the lock-free `graphics-template-catalog-fetch` into `GraphicsTemplateCatalogCache`; the Mac shell does not opt in and keeps the full catalog, F.0). **Show palette** (graphics styles slice 1): Graphics → Design → Palette, `palette` on the show document plus an app default, row override → show palette → pack default sent as `palette` on instance commands, Cue recolours at once and Program only on Update on air. **Show graphics file** (P5): `.cvpgraphics` zip (`GraphicsShowPackageWriter`/`Reader`, manifest hashes, references for built-in packs and fonts, never credentials), `GraphicsShowImportPlanner` (New / Same name / Same content, Add / Replace / Skip, scenes by name), backup-first `GraphicsShowFileService`, `graphics.show.export/import` (control API confined to the graphics folder's `exports/`); **Smart tile names** (P4): one plate per named person in multi-up scenes, and the full plate in the frame's lower third for a solo shot (solo names, 2026-11-30; "Name people on screen" per scene, on by default: the row is "All except" and follows every cut; a change for the scene on Program is live via `graphics.group.trigger {action:"follow"}`; the one-time upgrade never turns names off silently and a repair fixes shows it did (owner defect 2026-12-02); every graphics press and Tile names tie change is one launch.log line), core-placed per frame, compact under 180 px or when the full plate does not fit, then the compact shrunk to fit a narrow tile (`compact-scaled`, name text at least 16 px, own raster; round 2), none under 90 px; the look is the row's own, else the show's (the pack most guest / lower third rows use, order-independent), else its customised style's colours, last minimal-line in the show palette; every pack's plate draws a band behind the name and the plate palette keeps it at least 25 % opaque (Task 8.1), Sources, then Mukana registration (#1425), then cleaned Zoom names, renames on air wait for Update, `graphics-group-trigger`, 32-instance cap |
| [`docs/reference/fault-injection-seams.md`](docs/reference/fault-injection-seams.md) | proving stability work; writing a drill or soak |
| [`docs/reference/frame-alloc-failure.md`](docs/reference/frame-alloc-failure.md) | frame allocation, out-of-memory handling, bounded Windows Program buffer startup recovery |
| [`docs/reference/gotchas.md`](docs/reference/gotchas.md) | **before any non-trivial change** — the long list of traps, grep it for your area |
| [`docs/reference/gpu-direct-encode.md`](docs/reference/gpu-direct-encode.md) | streaming encode, MF encoders, HEVC/AV1, bitrate/rate control |
| [`docs/reference/honest-reporting.md`](docs/reference/honest-reporting.md) | **any value, control or diagnostic the operator sees** — measured or removed, never invented |
| [`docs/reference/installer.md`](docs/reference/installer.md) | touching the installer, MSIX, uninstall or first-run; the Frame Server refresh after a camera DLL upgrade (#781) |
| [`docs/reference/iso-recording.md`](docs/reference/iso-recording.md) | ISO recording — video, audio stems, capture sources, dispatch/throttle, pre-flight, departed participants, bounded writer teardown (#1030) |
| [`docs/reference/latency-measurement.md`](docs/reference/latency-measurement.md) | measuring glass-to-glass latency (#1572): `scripts/qa/latency-harness.ps1` (`-DryRunFakeEngine` / `-JoinUrl`), the QA Program counter + delivery trace + `COREVIDEO_QA_VCAM_SHM_ONLY` camera slot, the Zoom feed round trip through the ISO ring, one QPC clock, what each path includes, the fake engine loopback |
| [`docs/reference/live-meeting-qa-2026-08-09.md`](docs/reference/live-meeting-qa-2026-08-09.md) | shell UI defects seen in real meetings (eight worked examples) |
| [`docs/reference/media-no-decoder.md`](docs/reference/media-no-decoder.md) | media decode failures (a clip's silent audio: `persistent-media-source.md`, #1577) |
| [`docs/reference/monitor-input-admission.md`](docs/reference/monitor-input-admission.md) | isolated monitor holds, input identity and bounded cache retirement |
| [`docs/reference/observing-a-running-core.md`](docs/reference/observing-a-running-core.md) | reading live state: `GET /snapshot`, the control API |
| [`docs/reference/remote-control-api.md`](docs/reference/remote-control-api.md) | **CVP Remote** (remote TD/A1 over the control API): the v0 `/invoke` envelope (`requestId`, `client`, `seq`), the shared `ControlSession` (switcher lease: graphics, Q&A and audio are outside it; numbered `/ws` frames), `/ws/meters`, `transport.cut/auto`, `input.preview/program`, `audio.strip.set`, `audio.monitor.source.set`, `qa.*`, `scene.route.framing.set` (`framingGlideMs`), `scene.tiles.crop.set` (a Tiles member's left/right crop on Preview), `state.scenes[].placed` (the boxes the core drew on Preview/Program, from snapshot `previewPlacement`/`programPlacement`), #1469 meter fields |
| [`docs/reference/audio-returns.md`](docs/reference/audio-returns.md) | **audio return buses** `ret-1..ret-4` (#1538): Program-minus (default, mirrors each strip's master send minus the exclude list, same tick) or manual, never bus-to-bus, the master-chain copy (shared settings, own state), aux mirroring rule, level/mute ramp, loudness meters, the `returns` wire and `audioRoutingMatrix.returns` state; the A1 Returns row and `state.audioReturns`; the **device output** (`set-audio-return-output`, `AudioReturnDeviceOutput` thread + wait-free ring, CVP-master adaptive resampler and PI drift control, WASAPI exclusive-then-shared, error + 2 s retry, `returnOutputs[]` counters, perf.log line, Settings > Output > Audio returns) |
| [`docs/reference/zoom-feed.md`](docs/reference/zoom-feed.md) | **the Zoom feed** (#1538 phase 2): the second engine slot (`ZoomFeedController`, `ZoomEngineRole::Feed`, `--feed`, own IPC token/SHM/process, crash isolation), guest join or a second account's ZAK (never the operator's), `zoom-feed-join` / `zoom-feed-leave` (lock-free), the `zoomFeed` state node; the engine's feed mode (`engine/feed/`: 20 ms absolute mic pacer, A/V aligner, send size; `shared/feed-ipc.h` regions; original sound calls; `isMyVoiceInMix` off; its own SDK data path `sdkPathPostfix` "cvpfeed" so both engines can InitSDK; the original sound settings applied pre-join, in meeting and at mic start), the core writer `ZoomFeedOutbound` (Program NV12 tap off the render thread, return delayed like Program recording audio), B's sound as `zoom-feed` and its automatic exclusion from the feeding return; Settings > Output > Zoom feed, Guest / Feed account credentials, `state.zoomFeed`, the "Zoom feed" Show Input and strip; the owner's live checks |
| [`docs/reference/audio-pfl-and-meters.md`](docs/reference/audio-pfl-and-meters.md) | **pre-fader listen** (pre-processing tap; `monitorPflSourceId` local, monitor output only, every bus byte-identical, never Solo), the **remote monitor bus `rmon`** (`remoteMonitor*`, driven only by remote clients, read-only tap for the WebRTC monitor track) and the **fast meters channel** (`audio-meters` event ~26 Hz: per-strip post-fader peak/RMS/LUFS-M/S/true peak + pre-fader `input*`, `AudioStripMeter`, `AudioMeterBoard`, the meter pump, shell `AudioMeterFeed`); tap point, cost |
| [`docs/reference/remote-protocol.md`](docs/reference/remote-protocol.md) | **CVP Remote protocol contract** (browser / gateway / CVP): actions and `args[0]` shapes, ControlState and meters additions, core RPC, the gateway (`services/remote-gateway`, `remote.corevideo.io`: Google sign-in, accounts with one role, invites, `ShowRoom` relay, `Directory`, `/admin`), the v0.1 and hosted-gateway amendments (opaque `requestId`, `client.id` = account or invite id, close codes 4401/4403/4005), and section 8 **browser video** (gateway = WHIP endpoint on Cloudflare Realtime SFU, `{type:"video"}` enable/disable frames to CVP with a rotating publish token, viewer demand + 30 s grace, server-offer playback `/whep` bound to the page socket (ends with it), monitor-audio for a1/a2/producer/eic only; eic = engineer in charge, every role's controls + panel admin); section 9 **CVP side** (gateway `video` frame -> core `set-remote-video-output` via `GatewayVideoLink`, same-host https WHIP only, off whenever the link ends, CVP `video-status` replies) |
| [`docs/reference/operator-stutter-snapshot-apply.md`](docs/reference/operator-stutter-snapshot-apply.md) | shell lag/stutter, snapshot apply cost |
| [`docs/reference/output-colour.md`](docs/reference/output-colour.md) | **any R'G'B' -> Y'CbCr conversion or colour label on an output** (recording, ISO, stream, NDI, virtual camera): BT.709 limited everywhere (#1452), `Bt709Limited.h`, `VideoColourTags.h`, the measured before/after and the unverified webcam consumers |
| [`docs/reference/output-watermark.md`](docs/reference/output-watermark.md) | the **trial output watermark stage** (D3D11, platform phase 2): `D3DOutputWatermark` marks a copy of Program that feeds every output tap (vcam and so Zoom send, encoder texture, Program-buffer NV12, NDI key) while the display texture, multiview, pixel signature and monitors stay clean; the Program-buffer display/output split, fail open (`output-watermark-unavailable`), the WARP goldens and the measured render cost; each ISO feed marked by its encoder at its own writer size (pre-watermark ISO golden); the shell side: `MediaCoreSupervisorOptions.OutputWatermark`, `ClearOutputWatermarkAsync`, a trial handshakes explicitly (ignores the bootstrap line) and respawns keep `trial` until cleared |
| [`docs/reference/output-supervisor.md`](docs/reference/output-supervisor.md) | stream/record destinations, restarts, the output supervisor |
| [`docs/reference/source-fit-modes.md`](docs/reference/source-fit-modes.md) | a layer's content fitting: Fill / Fit / **Fit + blur** (`fit-blur`, #1383) / Stretch, the media default (a clip or image whose aspect differs from its box starts as Fit + blur; `SourceFitDefaults`, `FitModeExplicit`), the Studio Preview monitor's Fit ▸ menu, the three-stage draw on D3D11 / Metal / CPU preview; **framing glide** (`framingGlideMs`: eased zoom/pan on a same-scene reload, `compositor/FramingGlide.h`) |
| [`docs/reference/backdrop-blur.md`](docs/reference/backdrop-blur.md) | glass plates (P9 true backdrop blur): `backdrop: {blur, tint}` on a template rect, the compositor pass on D3D11 and Metal, the shared kernel and CPU reference that judge parity, scratch reservation, the measured GPU cost and what is unverified |
| [`docs/reference/ndi-graphics-key.md`](docs/reference/ndi-graphics-key.md) | the NDI graphics key (fill+key): graphics-only composite, straight alpha, `ndi-graphics` sender, `transport.ndi.graphicsKey.set`; NDI output is its own on/off (`transport.ndi.set`/`toggle`), independent of Streaming; see [`stream-destination-control.md`](docs/reference/stream-destination-control.md) |
| [`docs/reference/ndi-licensing.md`](docs/reference/ndi-licensing.md) | adding or moving any NDI control, changing NDI copy, or bundling anything from the NDI SDK: the standard SDK (royalty-free), runtime never bundled (OD-1), the trademark line in About and the "NDI® — ndi.video" link beside every NDI control on both shells (`NdiAttribution`), HX2/HX3/HDR send needs the paid Advanced SDK |
| [`docs/reference/panelist-tally.md`](docs/reference/panelist-tally.md) | the **panelist tally page** (#1426, `tally.iamfatness.us/<show>/`): core `program-tally-fact` → `ProgramTallyInput` (epoch = `graphics.coreEpoch`) → `PanelistPinDirectory` (live links + PIN in Zoom name) → `PanelistTallyService` → `TallyPublisher`; Settings > Tally (toggle, show name, DPAPI tally key, link, status, matched panelists), the Studio warning after 10 s not sending, `tally.enabled.set` and the `tally` state node; Worker in `services/tally/`; `TallyInternal` binding-only show-wide stream for Connect (#1544) |
| [`docs/reference/performance-profiling.md`](docs/reference/performance-profiling.md) | measuring lag/stutter/crash: PresentMon, perf.log, dumps |
| [`docs/reference/remote-multiview-spike.md`](docs/reference/remote-multiview-spike.md) | the **remote multiview spike** (`set-multiview-output {enabled, url, bitrateKbps, fps}`): a second decoupled export of the multiview for the hardware encoder (`MultiviewEncodeTap`), `MultiviewSrtOutput` (MF H.264 low-latency + FFmpeg SRT muxer), `compositor.multiviewOutput` status, the measured glass-to-glass / GPU / CPU / NVENC-session numbers and the WHIP recommendation |
| [`docs/reference/remote-video-whip.md`](docs/reference/remote-video-whip.md) | the **remote video WHIP publisher** (`set-remote-video-output {enabled, whipUrl, bearerToken?, fps, videoKbps, tracks}`, CVP Remote Phase C step 10): `WhipPublisher` (libdatachannel WebRTC, H.264 multiview + Program/A1-monitor Opus), the shared multiview encode (`MultiviewEncodeHub`, one NVENC session for SRT + WHIP), the remote monitor bus `rmon`, the wait-free audio taps (`RemoteAudioTap`), the one steady-clock media clock and clocked RTCP sender reports (A/V sync), loss-based congestion control, `compositor.remoteVideoOutput` status, pinned deps (`native/cmake/CoreVideoWebRtc.cmake`: Mbed TLS 3.6 LTS, libdatachannel, libopus), the gateway session contract and the measured glass-to-glass / A/V / cost numbers |
| [`docs/reference/redesign-video-delivery-audit.md`](docs/reference/redesign-video-delivery-audit.md) | UI-independent video, blocked-UI probes and combined workload qualification |
| [`docs/reference/persistent-media-source.md`](docs/reference/persistent-media-source.md) | media/clip/still sources, cue/live/pause transport; clip A/V sync and MP4/MOV edit lists on the Windows decoder (#1409); clip audio Media Foundation refuses (float PCM, #1407) played from a cached FFmpeg WAV, and the A1 media strip's audio status (`mediaSources[].audioStatus`, #1577); Windows clips decoded on the GPU (DXVA) into GPU frames, one shared decode device per adapter, 5-slot pools, the CPU fallback and its retry, `mediaSources[].videoDecode`/`videoDecodeReason`, BT.2020 not tone-mapped (#1590); clips the GPU cannot decode (ProRes): the import asks Convert / Keep original, the clip's menu offers Convert, an HEVC (Main 10 from 10-bit) GPU copy in the library's `.gpu` folder played once ready (held while on Program), alpha clips stay on the software path, and the FFmpeg path decodes at the clip's own (display, rotation-aware) size capped at the canvas instead of 1080p, a canvas change reaching a playing clip only at its next open, never a restart on air (#1670) |
| [`docs/reference/cpu-source-preparation.md`](docs/reference/cpu-source-preparation.md) | bounded CPU arrival preparation, optional SHM BGRA GPU uploads on the preparation owner, GPU identity fences, held-frame refresh and qualification limits; pool build failures and `[program-source]` lines; a Program source that cannot draw is never silent and the low commit memory warning (`operatorAlerts`, MEMORY cell, "N not drawing", #1561, #1562, #1564) |
| [`docs/reference/platform-api.md`](docs/reference/platform-api.md) | **CoreVideo platform contract** (`services/platform`, live at `manage.corevideo.io` since 2026-12-20): Google/Microsoft sign-in, organisations, invites and join codes, shows, owner-only licence grants, seats, device sign-in (RFC 8628 + DPoP), refresh rotation, leases (`licensed` / watermarked `trial`, spec 8.6), enrolment tokens, the revocation list over the `PlatformRpc` service binding, CoreVideo Connect show settings and Servers over the `CONNECT` binding (R52-R66, R68 Add crew, C8: caller, crew with open invites fail closed, best-effort crew sync incl. after an invite is accepted), SSO for `connect.corevideo.io` (R67 authorize + PKCE codes redeemed over the `PlatformSso` binding for an SSO grant and per-org person tokens narrowed to `connect`, C9; sign-in limited per person, 300/min per IP), the web pages and consoles (incl. a show's Intercom page and the Connect Servers page); phases 2, 3, 6 and 7 build against it |
| [`docs/reference/cvp-licence.md`](docs/reference/cvp-licence.md) | **CVP sign-in and licence** (platform phase 2, the client of `manage.corevideo.io`): `CoreVideoPro.Licensing` (`LicenceService`, `AccountStore`, `RefreshRotation`), `LicenceComposition`, Settings → Account, the `account` control node and `account.renew`, `COREVIDEO_PLATFORM_URL` / `COREVIDEO_ACCOUNT_DIR`, reason codes, accepted risks; the **launch gate** (`LaunchGate`, `LicenceService.DecideLaunchAsync`, `LaunchLicence`; in the app `AppLaunchSequence` / `AppLaunchHost`: redirect, decide, then the **sign-in window** `SignInWindow` (Checking, device code + QR, trial result, error) or Studio, `COREVIDEO_ENROLMENT_TOKEN` unattended enrolment, enrolment machines sign out at close), the **running licence** (`RunningLicence`: the tier only improves, Trial → Licensed clears the output watermark live; the Studio's `TrialWatermarkBar` and `LicenceWarningBar`; the node's `runningTier` / `watermark` = the core's fact / `enforcement`) and the **build policy** (`npm run app` is the only dev build; the release gate switch `native-shell/LicenceGate.props` (#1573): `off` = licensing **dormant** (no sign-in at launch, nothing watermarked, Settings → Account still signs in; v1.6.0 ships it off, #1576), `on` = enforced; every packaging path (MSIX included) runs `scripts/verify-release-licence.ps1`: `--verify-licence-policy` must match `LicenceGate.props` (`off` → `dormant`, `on` → `enforced`), `check-platform-jwks.mjs` must pass) and the **QA tools** (Task 12: the drill's own account `-SignInCoreVideo` / `-AccountFolder`, `-PlatformOutage` with `scripts/qa/platform-outage-proxy.mjs`, `scripts/qa/watermark-verdict.py`) |
| [`docs/reference/remote-gateway.md`](docs/reference/remote-gateway.md) | CVP Remote's outbound gateway link (`GatewayClient`, contract v0 §5): **Settings > Remote** owner setup (show id + secret from remote.corevideo.io/admin, secret in its own DPAPI file per show, ordered live restart via `RemoteGatewayController`, status line incl. 4001/4000 hold-down, presence list), `COREVIDEO_GATEWAY_URL/SHOW/KEY` precedence (env wins), relayed invokes through the `/invoke` router, state/meters push, backoff, back-pressure, key redaction |
| [`docs/reference/recording-output-location.md`](docs/reference/recording-output-location.md) | recording output paths |
| [`docs/reference/scenes.md`](docs/reference/scenes.md) | the scene rail: catalog vs custom scenes, reorder (drag, Move up / Move down, Alt+Up/Down; `SceneOrder` persistence) and scene-bound Remote TD hotkeys (`SceneHotkeys`, #1610), removal rules (on-air + last-scene guards only, #1070), `RemovedCatalogSceneIds` persistence, New scene starters, Restore starter scenes, `scene.list` / `scene.restoreStarters`, consumers that cue catalog ids (Magic Scene, shot layouts, the outputs drill) |
| [`docs/reference/secrets-and-oauth.md`](docs/reference/secrets-and-oauth.md) | secrets storage, OAuth return URI |
| [`docs/reference/show-input-capacity.md`](docs/reference/show-input-capacity.md) | Show Input / multiview slot counts (16, owner ruling 2026-11-13, #1041), Pro's Zoom video budget (10, 8 of them at 1080P; owner ruling 2026-12-22, #1534), auto-assign, SRT/RTMP ingest counts, wall geometry past 10 sources |
| [`docs/reference/shared-texture-export-cost.md`](docs/reference/shared-texture-export-cost.md) | creating D3D exports / anything new on the render thread |
| [`docs/reference/source-bus.md`](docs/reference/source-bus.md) | the source bus, ingests, bus health, slates, hold/black; the "Zoom screen share" Show Input (`ShowInputKind.ZoomScreenShare`) and its `zoom-share-audio` channel and A1 strip (#1460, #1462) |
| [`docs/reference/status-snapshot-isolation-spec.md`](docs/reference/status-snapshot-isolation-spec.md) | proposed #870 status ownership, off-lock assembly, freshness and delivery acceptance; [implementation sequence](docs/reference/status-snapshot-isolation-plan.md) |
| [`docs/reference/realtime-isolation-audit.md`](docs/reference/realtime-isolation-audit.md) | cross-subsystem evidence, owner/command/observer isolation contract, lock budgets, the engine mutex under coreMutex (#1037/#1048/#1049), reading `[lock-hold-attribution]` phase lines (#1056) and integrated fault qualification under #517/#870 |
| [`docs/reference/source-thumbnail-isolation.md`](docs/reference/source-thumbnail-isolation.md) | Sources input thumbnails, per-source GPU export identity and source-epoch publication |
| [`docs/reference/source-grading-spec.md`](docs/reference/source-grading-spec.md) | per-source grade compatibility, expanded editor, native preview and scopes |
| [`docs/reference/volt-graphics-spec.md`](docs/reference/volt-graphics-spec.md) | approved first graphics milestone; [reconciliation](docs/reference/volt-graphics-reconciliation.md), [implementation dependencies](docs/reference/volt-graphics-implementation-plan.md) and [native compatibility instance API](docs/reference/volt-native-instances.md) |
| [`docs/reference/graphics-packs.md`](docs/reference/graphics-packs.md) | graphics style packs (`native/resources/graphics-packs/`: the seven launch packs plus Studio Hour, the approved rail mockup's look, Task 8.2, and Office Hours (oh2)), the pack motion style (`motion`, roles; templates v2, Talk Studio's hugging v3, Office Hours' authored v1 looks in `metadata.authoredMotion`, the id@version hash file `contracts/graphics-pack-template-hashes.json`), the pack lint, pack install, bundled pack fonts and how graphics text picks a font |
| [`docs/reference/srt-ingest.md`](docs/reference/srt-ingest.md) | SRT contribution feeds in |
| [`docs/reference/stream-failure-reasons.md`](docs/reference/stream-failure-reasons.md) | stream error surfacing |
| [`docs/reference/studio-status-strip.md`](docs/reference/studio-status-strip.md) | the Studio footer's performance strip (RENDER / CPU / GPU / MEMORY cells, thresholds, data sources, `renderTiming`, `state.performance`, placement beside DROPPED or in the action row) and the top bar's REMOTE chip and flyout (presence rows, Release, Revoke over the show-secret invite API, LAST REMOTE ACTIONS, Take back control) |
| [`docs/reference/studioviewmodel-strangler.md`](docs/reference/studioviewmodel-strangler.md) | adding anything to `StudioViewModel.cs` or extracting from it |
| [`docs/reference/take-tracing.md`](docs/reference/take-tracing.md) | Take, Take transitions (incl. Smart move), Program/Preview routing, "what did Program render" |
| [`docs/reference/the-law-slots.md`](docs/reference/the-law-slots.md) | slot/participant assignment writes (THE LAW) |
| [`docs/reference/tiles-composed-source.md`](docs/reference/tiles-composed-source.md) | Tiles, composed sources, source erase vs tombstone; the per-tile name line (#1073, `TilesNameLine.h`; retired by P4: `scene.tiles.names.set` now toggles the Tile names scene tie); the Mukana hands wall (pinned, added, sticky per-question people, reasons, `tiles.hands.*`) |
| [`docs/reference/trustworthy-gates.md`](docs/reference/trustworthy-gates.md) | QA gates you rely on: drill latency budget, GPU-encode path evidence, the meter gate |
| [`docs/reference/virtual-camera.md`](docs/reference/virtual-camera.md) | the virtual camera DLL, vcam SHM, Frame Server; private native-test directory permissions and checked cleanup (#1131) |
| [`docs/reference/winui-crash-class-0xc000027b.md`](docs/reference/winui-crash-class-0xc000027b.md) | **any WinUI/XAML change** — bound collections, selectors, UI-thread callbacks |
| [`docs/reference/context-menus-and-edit-links.md`](docs/reference/context-menus-and-edit-links.md) | context menus, Edit… jumps, `edit://` links, `ui.edit.*` |
| [`docs/reference/studio-layout-fit.md`](docs/reference/studio-layout-fit.md) | full Studio footer geometry, stable production controls, offscreen fit qualification and opaque compiled-control review captures (#1135), including builder inspector scroll/access checks |
| [`docs/reference/zoom-capture-on-off.md`](docs/reference/zoom-capture-on-off.md) | Zoom raw-media start/stop |
| [`docs/reference/zoom-join-prompts.md`](docs/reference/zoom-join-prompts.md) | Zoom join flow and SDK prompts |
| [`docs/reference/webcam-framer.md`](docs/reference/webcam-framer.md) | the virtual camera's **OH Framer** overlay (webcam only, #839) |
| [`docs/reference/sports-scoreboard.md`](docs/reference/sports-scoreboard.md) | Windows countdown and scoreboard designs, game clocks and the rail's Data controls |
| [`docs/reference/roi-drawing-tools.md`](docs/reference/roi-drawing-tools.md) | draw-first scope ROI on the source-grade preview (#853) |
| [`docs/reference/graphics-operator-workflow.md`](docs/reference/graphics-operator-workflow.md) | the #978 graphics operator audit (the Studio-look assignment part is retired history) |
| [`docs/reference/graphics-show-starters.md`](docs/reference/graphics-show-starters.md) | the Graphics tab's four show starters (Interview, Panel, Webinar, Simple branded) |
| [`docs/reference/graphics-styles-color-lower-thirds-spec.md`](docs/reference/graphics-styles-color-lower-thirds-spec.md) | the graphics colour system, lower-third builder and style packs spec (implementation table as of 2026-11-26) |
| [`docs/reference/recording-write-queue-spec.md`](docs/reference/recording-write-queue-spec.md) | the recording write queue (disk stalls become file latency, explicit drops only when full); the buffered 4K Program tap (#1521, #1582) |
| [`docs/reference/render-isolation.md`](docs/reference/render-isolation.md) | the experimental Windows render isolation switches (`COREVIDEO_ISOLATE_MONITORS`, #517) |
| [`docs/reference/mac-frame-pacing-patterns.md`](docs/reference/mac-frame-pacing-patterns.md) | Mac 1.0 frame pacing research: stream sender drops, cadence decimation (Mac lane on hold) |
| [`docs/reference/iso-reader-owner-1189.md`](docs/reference/iso-reader-owner-1189.md) | ISO reader ownership: only the camera UUID schedules its ISO ring (#1189) |
| [`docs/reference/iso-roster-departure-1183.md`](docs/reference/iso-roster-departure-1183.md) | ISO departure when the roster is empty or unknown (#1183) |
| [`docs/reference/recording-source-loss-1188.md`](docs/reference/recording-source-loss-1188.md) | recording identity through source loss: roster loss never restarts a take (#1188) |
| [`docs/reference/program-recording-tail-1186.md`](docs/reference/program-recording-tail-1186.md) | the Program recording's final picture and tail sample (#1186) |
| [`docs/reference/lower-third-authority-1166.md`](docs/reference/lower-third-authority-1166.md) | lower-third authority (#1166; superseded: instances are the only authority) |
| [`docs/reference/first-release-scene-control.md`](docs/reference/first-release-scene-control.md) | first-release scene control: no Set & Forget or Magic Scene automation, manual Take (owner, 2026-11-09) |
| [`docs/reference/camera-reader-contention.md`](docs/reference/camera-reader-contention.md) | the registered camera reader's NV12 slot contention (#517) |
| [`docs/reference/camera-registration-context.md`](docs/reference/camera-registration-context.md) | virtual camera registration seen from packaged QA launchers (#857) |
| [`docs/reference/history-current-state-2026-07.md`](docs/reference/history-current-state-2026-07.md) | history only: the July 2026 state notes (audio war, zero-audio recording bug) |
