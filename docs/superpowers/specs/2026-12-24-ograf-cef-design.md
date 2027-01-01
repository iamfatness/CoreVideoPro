# OGraf graphics on a Program-clocked Chromium host: design

Date: 2026-12-24. Status: approved by the owner, 2026-12-24.

## 1. Intent

A customer wants to run [EBU OGraf](https://ograf.ebu.io/) graphics in CoreVideo Pro. Owner ruling
(2026-12-24): *"customers will manage the OGraf graphics outside our platform; we just need to support
displaying them and controlling."* Authoring and management stay outside CVP. CVP displays the graphics
and controls their playback.

60 fps is CVP's video plane. CVP already plays HTML graphics through browser sources (Web page rows), but
the WebView2 host captures its own window and reaches only ~28 fps (`docs/reference/browser-sources.md`).
An OGraf lower third at 28 fps over a 60 fps Program fails the north star. The owner chose **embedded
Chromium (CEF), rendered off-screen and driven frame by frame by CVP's Program clock**, over fixing the
WebView2 host (2026-12-24). Every HTML frame then sits on the same clock as Program, and its delivery can be
judged like any other output.

## 2. Goals

1. **One Chromium host for all HTML in CVP.** It replaces the WebView2 host for browser sources and Web
   page rows, and it is the OGraf renderer.
2. **Frames follow the Program clock.** Each Program tick asks the host for one frame. The frame
   comes back as a GPU texture and is composited with no CPU copy. A page animating at 60 fps shows a new
   picture on every Program frame at 1080p60.
3. **An OGraf v1 renderer, real time.** It loads `*.ograf.json` packages and runs each graphic's Web
   Component lifecycle: `load`, `playAction` (goto / delta steps), `stopAction`, `updateAction`,
   `customAction`, `dispose`. It honours `skipAnimation` and reports each action's `statusCode` /
   `statusMessage` / `currentStep`.
4. **One core command set** for OGraf control. Every control surface (CVP's own controls, OGraf's REST
   Server API, Companion, the control API) is a thin layer over it, so the open choice of surface (§6)
   adds a layer and reworks nothing.
5. **Loud failure.** A package that fails validation, a graphic whose `load()` rejects, a host crash or a
   late frame is visible in state with its reason. It is never a silent blank.

## 3. Non-goals

- Authoring, editing or managing OGraf graphics in CVP. No OGraf output from the Designer.
- Non-real-time rendering (`goToTime`, `setActionsSchedule`). A graphic with `supportsRealTime: false` is
  refused with a reason. The spec allows a renderer to support only real time.
- Graphics audio. HTML audio stays unsupported (BR-3).
- The Mac. Its browser sources keep the WKWebView host. Mac OGraf waits behind the Mac programme (on hold,
  owner 2026-12-23).
- Proprietary codecs inside pages. Standard CEF builds have no H.264/AAC, so a graphic embedding MP4 video
  will not play it. WebM/VP9 and images work. Shipping proprietary codecs needs a licensed custom
  Chromium build and is out of scope.

## 4. Anti-goals (a failure even if it works)

- Any HTML frame that reaches Program through the CPU on the render tick.
- Frame timing that follows the monitor or Windows compositor instead of the Program clock.
- A second browser engine left in the Windows app (WebView2 beside CEF).
- A page or graphic that can stall, block or crash the core. Page content never runs in the core process,
  the same rule the Zoom engine and today's browser host follow.
- A graphic that fails and leaves no trace in state (no explanatory UI copy either; status and errors only).

## 5. Approaches considered

| | Approach | Trade-off | Outcome |
|---|---|---|---|
| A | Keep the WebView2 host, reach 60 fps and hand frames over as a shared texture (BR-1.5) | Smallest change; Microsoft updates the engine. Frames stay paced by the Windows compositor and the monitor, not the Program clock, so they drift against Program and per-frame delivery cannot be proven. | Rejected |
| B | **CEF off-screen rendering, external begin-frame per Program tick, D3D11 shared texture** | The only way to put HTML on the Program clock. Costs installer size and makes CVP responsible for Chromium security updates. CasparCG and OBS render HTML this way. | **Chosen by the owner, 2026-12-24** |
| C | WebView2 composition hosting (draw into a DirectComposition visual) | Still paced by the Windows compositor; A's main problem with more work. | Rejected |

## 6. Owner rulings, 2026-12-24

- **Control interface: both.** CVP's operator controls (§8.6) and the OGraf REST Server API (§8.7) are
  both built, each as a layer over the core command set (§8.4).
- **Where packages come from: not known yet.** A package source interface (§8.3) ships with one
  implementation, a folder on disk or a network share. Other sources are added when the customer says.
- **Crash recovery: graphics come back by themselves** (§8.4).
- **Layering: OGraf draws above CVP's own graphics** (§8.3).
- **Chromium security fixes ship within 14 days** (§8.8).
- **Installer growth of about 90–120 MB is accepted.** The spike measures it, and each release records it.
- **Release order:** the next release qualifies what is already on `main` and carries the Chromium host
  (lane 1). OGraf (lanes 2 to 4) leads the release after.
- **The customer's own packages are the acceptance set**, alongside EBU's samples. The owner is obtaining
  them (§9.2).

## 7. Constraints

- Windows 10/11 x64, D3D11, the existing render thread (`JsonRpcServer.cpp:934`, 16 666 µs anchored
  cadence) and tick phases (`core/RenderTickPhases.h`).
- Program buffer and frame-delivery rules in `CLAUDE.md` apply unchanged. Program stays 60 fps at its
  resolution.
- Merge as we go: each lane lands on `main` before the next starts. No stacked PRs.
- CEF follows Chromium's release train. A pinned CEF version and a written update policy are part of the
  feature (§8.8).
- OGraf v1: Graphics spec (stable 2025-09-17) and Server API 1.0.0 (stable 2026-08-13).

## 8. Design

### 8.1 The CEF host (Windows `corevideo-browser-host.exe`, rewritten on CEF)

The executable keeps its name, so the shell, crash-dump scanning, app-data rules and the Mac host (which
keeps WKWebView) need no rename. Only the Windows implementation changes. CEF's helper subprocesses run
from the same executable.

- **Process model:** the core spawns and supervises it the way it supervises `corevideo-browser-host.exe`
  today: `BrowserSourceHostAdapter`, `BrowserHostRestartPolicy` backoff 5→10→20→40→60 s, give up after 5,
  last frame held 2 s then slate, operator reload resets. CEF's own renderer and GPU subprocesses sit
  under it. **One host per render target**: a browser source is one target, and each OGraf layer is one
  target that can hold several graphic instances (§8.3). The builder may merge targets into one host
  process if the spike measures heavy per-host memory, provided a crash still takes out only that host's
  targets and is reported for each one.
- **Off-screen rendering:** windowless, transparent background, `shared_texture_enabled`,
  `external_begin_frame_enabled`, device scale 1.0, size = the target's pixel size (Program resolution for
  OGraf layers; the source's size for browser sources).
- **Adapter:** the core passes its render adapter LUID, and the host makes Chromium's GPU process use that
  adapter. A mismatch is a loud start failure, never a silent CPU fallback.
- **Hardening:**
  - Navigation: an OGraf target never leaves the harness page (§8.3). Browser sources keep today's
    unrestricted top-level navigation, including `file:` / `data:` URLs and cross-origin redirects
    (logins, CDNs, hosted graphics platforms), so no existing Web page row regresses (my call).
  - Popups, downloads, permission prompts and devtools are blocked.
  - The Chromium sandbox is on.
  - Network access is allowed, because graphics fetch fonts and data.
  - Disk cache and profile live under `%LOCALAPPDATA%\CoreVideoPro\cef-host`. Test isolation follows the
    current `WEBVIEW2_USER_DATA_FOLDER` / `LOCALAPPDATA` redirection rules (`graphics-playout.md` §2418,
    §2470).
- **Control channel:** replaces today's stdin `reload` / `quit` lines with a framed duplex channel. It
  carries commands, OGraf action results, per-frame outcomes and logs. Its exact transport is left to the
  builder; a named pipe owned by the core is the expected fit. EOF from the core still means quit, so no
  orphan hosts.

### 8.2 Frame path and Program clock

1. **Begin frame.** In a new tick phase before `CapturePoll`, the core signals each live host:
   *begin frame for slot N, presentation time T*. The signal must not wait on `coreMutex` and must not
   block the tick. A shared-memory doorbell plus an event is the expected fit. The host calls
   `SendExternalBeginFrame`.
2. **Paint.** `OnAcceleratedPaint` gives the host CEF's shared texture. The host copies it, GPU to GPU,
   into the next slot of its own ring of keyed-mutex shared textures (ring depth 3, the same pattern as
   `D3DDecoupledExport`). It then publishes *slot N → ring index k*. CEF's texture is valid only inside the
   callback, so the copy is required.
3. **Import.** The core opens each ring texture once on its render device. This is the first
   cross-process import into the core: NT handles are duplicated into the core at host start and opened
   with `OpenSharedResource1`. The consumer pattern is `MonitorPresenter.cpp:182-205`. The core wraps the
   texture as `frame.gpuPixels` (`Interfaces.h:90`), so `acquireSourceTex` samples it with no upload.
4. **Sample.** At tick N+1 the core takes the newest published frame for slot ≤ N. Graphics therefore run
   one frame behind Program's own sources: 16.7 ms, the same cushion as the Zoom frame sync, so a late
   paint has a reserve.
5. **No change.** CEF paints only when the page changes. The host reports one outcome for each begin
   frame: *painted k*, *no change* or *late*. *No change* re-serves the held texture and is counted as
   held, not missed. *Late* (no outcome by the deadline) is counted and logged per target. This keeps
   "static page" apart from "missed frame" in delivery evidence.
6. **Device loss** in either process follows `docs/reference/d3d-device-loss.md`: the host rebuilds its
   ring, the core reopens the handles, and the gap is counted.
7. **Alpha and colour:** CEF delivers premultiplied BGRA in sRGB. It enters the compositor exactly as
   today's browser BGRA does, with keying and output colour unchanged (`output-colour.md`).

### 8.3 OGraf renderer

- **Package source** (interface; one implementation in this design): a folder path the operator adds
  (local disk or a network share). CVP scans it for `*.ograf.json` and watches it for changes. A changed
  package is re-read, and instances already loaded keep the revision they loaded. CVP never writes to the
  folder.
- **Validation:** each manifest is checked against the pinned v1 graphics JSON Schema. A package that
  fails is listed with its error and cannot be loaded. `renderRequirements` is checked against the target
  (resolution, frame rate). A failed requirement refuses the load with the requirement named. Unknown
  `v_` vendor fields are ignored.
- **Harness page:** each OGraf target loads one CVP-owned page, served from a custom scheme (for example
  `cvp-ograf://`) that maps to the package source and to nothing else. The harness:
  - imports a graphic's `main` module and defines its custom element under a unique tag;
  - stacks instances in z-order;
  - calls `load({data, renderType: "realtime", renderCharacteristics})` and waits for it before any
    action, as the spec requires;
  - forwards each action and returns the resolved `ReturnPayload` (or the thrown error as status 550);
  - calls `dispose()` on removal, with a timeout. A graphic that never resolves `dispose` is removed
    anyway, and the timeout is reported.
  - It never ignores an action, but a graphic may queue or skip ahead (spec concurrency rule).
- **Targets (layers)** are a new core compositor stage (my call). Today's DSK is not this: it is shell
  code (`BrowserOverlayProgramService.ApplyKeyState`) that appends a capture route to the scene. A core
  stage is needed because a scene route carries no begin-frame clock or per-frame outcome. Existing Web
  page rows keep their DSK route unchanged.
  - **Order, bottom to top:** the scene (with its routed browser sources), Tile names and CVP Designer
    graphics, then the OGraf targets in their z-order, then the trial watermark, then Fade to black. The
    watermark is never removable (owner 2026-12-20), and FTB is over everything (owner 2026-11-30).
    OGraf above CVP's own graphics is the owner's ruling (2026-12-24).
  - **Outputs that carry them:** everything that carries Program carries the Program targets. That
    includes the recording, the stream, the virtual camera, the Zoom feed, NDI Program, multiview
    Program, and the NDI graphics key and the rail's key preview (OGraf is graphics). ISO recordings stay
    clean per-source and never carry them.
  - **Preview targets** feed Preview and multiview Preview, so a graphic can be checked before air. They
    behave like a DSK: a Take never moves, reloads or clears them.
  - **Preview / Program parity** (owner rule 2026-12-24: nothing may show in Preview that Program cannot
    render; no placeholders; warn instead). A CEF instance cannot move between targets. So a Preview
    load also loads the same graphic, data and revision on a Program target, where the compositor holds
    it invisible until it is played. The Preview picture appears only after **both** `load()` calls
    resolve. If the Program load fails, or no Program target or memory is free, the Preview load is
    refused and the operator sees a warning with the reason (Program health, memory). It is refused
    before air, never failed after the Take. Going on air is then a `playAction` on an instance that is
    already loaded.
  - **Starting limit** (my call): 4 Program and 4 Preview targets. The spike's memory and GPU figures set
    the final number.
- **Resolution:** targets render at the Program canvas size, so a 4K canvas renders 4K HTML. Acceptance
  is required at 1080p60 (§9.1). The spike also measures 4K60, and the 4K target limit is whatever that
  measurement sustains, published like the source capacity numbers (my call).
- **Data:** `updateAction` data and `load` data are validated against the graphic's `schema` before they
  are sent. An invalid payload is refused with the failing path, and the graphic is never called.

### 8.4 Core command set and state

JSON-RPC commands (names are the builder's within this shape):

| Command | Effect |
|---|---|
| `ograf-source-add {path}` / `ograf-source-remove {sourceId}` | add or remove a package folder |
| `ograf-load {target, graphicId, data?}` → `{instanceId}` | load an instance; resolves when `load()` resolves |
| `ograf-play {instanceId, goto? \| delta?, skipAnimation?}` → `{currentStep?}` | |
| `ograf-stop {instanceId, skipAnimation?}` | |
| `ograf-update {instanceId, data, skipAnimation?}` | partial data allowed |
| `ograf-custom {instanceId, actionId, payload?, skipAnimation?}` | `actionId` must be a manifest `customActions[].id` |
| `ograf-dispose {instanceId}` / `ograf-clear {target?}` | remove one, or every instance on a target or all |

Every result carries the graphic's `statusCode` and `statusMessage`.

The snapshot gains an `ograf` node. It lists:

- **sources**, with each one's packages: id, name, version, revision, thumbnail, validation errors,
  `stepCount`, `customActions` and `actionDurations`;
- **targets**: kind, z-order, host health, and the per-frame counters *painted / held / late*;
- **instances**: graphic and revision, target, state (`loading`, `ready`, `playing` with step, `stopped`,
  `error`), the last action and its outcome, and the time on air.

Browser sources keep their existing commands (`browser-add/remove/reload`) and snapshot node, now
backed by the CEF host.

**State across restarts** (my call, following how Designer graphics reinstall on core restart): package
folders are saved in app settings, and the shell re-adds them when a core starts. The shell keeps the
desired instances (target, graphic, revision, data, step) and re-sends them after a core respawn. The core
holds live state only.

**Crash recovery** (owner 2026-12-24: graphics come back by themselves):
- When a host dies, its targets hold the last frame for 2 s and then show the slate (the dropout ruling).
- The host restarts with the usual backoff. The core then reloads each instance on its targets with its
  last data and revision, and an instance that was on air returns to its step with `skipAnimation: true`.
  To do that, the core keeps each instance's last data, revision and step.
- A Program instance is shown again only when its `load()` and step have resolved. One that fails stays
  off in `error` with its reason.
- Each recovery is logged and counted per instance. A graphic with its own hidden state (a running clock,
  a count) comes back from its data and step only. That limit is stated, not hidden.
- After a core respawn the shell re-sends the desired instances (above), and the same rules apply.

### 8.5 Control API ids

`ograf.*` ids are registered once in `ControlActionRegistry.cs`, handled in `StudioControlSurface.cs`, and
exported to `contracts/control.manifest.json` / `control.platforms.json` (Windows only). Each id maps one
to one onto §8.4. This is what Companion, OSC and the HTTP control API invoke, whatever the operator UI
becomes.

### 8.6 Surface 1: CVP operator controls

- An **OGraf** row kind on the graphics rail. Its DATA card is generated from the graphic's `schema`. It
  has a step control and buttons for its `customActions`.
- The existing vocabulary maps onto it:
  - Cue = the paired Preview + Program load (§8.3 parity), with Preview played with `skipAnimation`;
  - Show = `playAction` on the Program instance that is already loaded (loading first if it was never
    cued);
  - Ctrl+Space = `playAction {delta: 1}`;
  - Update on air = `updateAction`;
  - Hide = `stopAction`, then dispose.
- Rail chips use the graphic's `actionDurations` when present.

### 8.7 Surface 2: OGraf Server API

An instance loaded through either surface is visible and controllable from the other. The snapshot is the
single truth (§8.4).

- New routes on the existing `HttpControlServer` under `/ograf/v1/` follow the OGraf OpenAPI 1.0.0
  document: `GET /`, `/graphics`, `/graphics/{id}`, `/renderers`, `/renderers/{id}`, `target`,
  `graphicInstance/{load,playAction,stopAction,updateAction,clear}`, `customActions`, and RFC 7807 errors.
- Each route calls the §8.4 commands. Renderers are the CVP machine; render targets are
  `{"layer": "program-1".."program-4" | "preview-1".."preview-4"}`, declared in `renderTargetSchema`.
- Binding and auth follow the control server: loopback by default, and LAN only with
  `COREVIDEO_CONTROL_TOKEN`. `DELETE /graphics/{id}` is refused because CVP does not manage packages.

### 8.8 Packaging and Chromium maintenance

- **Build:**
  - CEF's binary distribution is pinned by version and checksum in a CMake fetch, the same pattern as
    `native/cmake/CoreVideoWebRtc.cmake`, under `COREVIDEO_WITH_CEF_HOST`.
  - `corevideo-cef-host.exe` and the CEF runtime files are staged in `build-native-dev.ps1` and in
    `package-alpha.ps1`'s native list.
  - `corevideo-browser-host.exe`, the WebView2 SDK in `third_party/webview2/`, its notices and its
    inventory row are removed in the same change that moves browser sources over.
- **Size:** recorded per release. The spike measures CEF's added installed and installer size, and a
  packaging gate fails a release whose growth beyond that baseline is unexplained. My estimate before the
  spike: about 90–120 MB more in the installer and about 250–350 MB more installed.
- **Notices:** the CEF licence and Chromium's generated credits are added under
  `docs/alpha-third-party-inputs/`, and a CEF/Chromium row in `docs/alpha-third-party-inventory.md`.
- **Update policy** (new runbook `docs/reference/cef-updates.md`):
  - Follow CEF's stable branch.
  - Ship a CEF update in a patch release within 14 days of a Chrome stable release that fixes a Critical
    or High security bug (owner 2026-12-24).
  - Every update reruns the HTML 60 fps delivery gate (§9.1) and the OGraf conformance set (§9.2) before
    release.

## 9. Acceptance

1. **HTML on the Program clock.** A browser source plays a CVP test page that draws its begin-frame
   counter as pixels at 1920x1080. Program recording over 30 minutes at 60 fps shows the counter advancing
   by exactly one per frame.
   - Zero late, zero missed and zero reordered, judged by pixel identity like the outputs gate.
   - Held frames only where the page reported *no change*.
   - Render-tick CPU time for the source is no worse than an imported GPU source; there is no BGRA upload.
   - Repeat with 4 OGraf targets and 8 Zoom feeds live, and with the Program buffer at 2 and 3.
  - At a 4K canvas, the same check at the measured 4K target limit.
2. **OGraf conformance.** The customer's packages, EBU's sample graphics, and graphics made in SuperFly's
   `ograf-devtool` load and run every action through the §8.4 commands, through the rail and through the
   Server API. Each documented status code appears as written. A thrown
   `load()` is reported as 550. A `supportsRealTime: false` graphic and a failed `renderRequirements` are
   refused with their reason.
3. **Isolation.** Killing the host, its renderer or its GPU process mid-show:
   - holds the last frame 2 s, then shows the slate;
   - restarts with backoff;
   - reports each affected target and instance;
   - brings each on-air graphic back at its data and step without its entrance;
   - never stalls a Program tick (render-tick p99 unchanged).
4. **Browser sources keep working.** Every existing Web page row, `browser.*` control id and browser
   source test passes on the CEF host. WebView2 is gone from the package.
5. **Packaging.** Installer and installed sizes are recorded, notices are present, and the update runbook
   is merged.

## 10. Left to the builder

- The control channel and begin-frame doorbell transports (§8.1, §8.2), within the stated limits.
- Exact command and snapshot field names (§8.4).
- The harness page's tag naming, module loading and error mapping (§8.3).
- Whether targets share host processes (§8.1), from the spike's memory figures.

## 11. Order of work

0. **Spike (throwaway):**
   - current CEF stable on the owner's RTX 4090 box: off-screen shared texture plus external begin frame
     at 1080p60, and the number of targets 4K60 sustains;
   - adapter LUID selection;
   - a cross-process NT-handle import into a test D3D11 device;
   - per-host memory, and installer / installed size.
   - Stop and report to the owner if Program-clocked 60 fps does not hold.
1. **CEF host for browser sources.** §8.1, §8.2 and §8.8 build/notices. WebView2 removed. Acceptance §9.1,
   §9.3, §9.4.
2. **OGraf renderer and core commands.** §8.3 to §8.5. Acceptance §9.2.
3. **Both control surfaces.** §8.6 rail rows and §8.7 Server API.
4. **Release packaging.** Size gate, update runbook. Acceptance §9.5.

## Addendum: owner rulings, 2027-01-01

From the lanes 2–4 plan's questions (`docs/superpowers/plans/2027-01-01-ograf-lanes-2-4.md`):
- **Package sources:** a folder or a network share only (§6, §8.3).
- **Acceptance (§9.2):** EBU's samples, `ograf-devtool` graphics and CVP's test graphics gate the lane
  PRs. The customer's packages gate the 1.7.0 release.
- **Targets:** 4 Program + 4 Preview stays (§8.3).
- **Server API on the LAN:** needs `COREVIDEO_CONTROL_TOKEN`, like the rest of the control API (§8.7).
- **MP4 inside graphics is required.** This replaces two §3 non-goals for OGraf targets: proprietary
  codecs and graphics audio. The path is chosen by the plan's spike (Task 7a). Graphics audio reaches
  Program through one A1 strip per Program target. Browser sources keep BR-3.
- **Licence:** OGraf is in every tier and in the trial, with no gate. The trial watermark stays on every
  output.
