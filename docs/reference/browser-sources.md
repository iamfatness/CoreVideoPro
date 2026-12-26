# Browser sources (BR-1, 2026-07-13 — render-only URL sources; Windows host on CEF since OGraf lane 1 Task 4)

> **Current (2026-12-25):** the Windows host is CEF (OGraf lane 1 Task 4, [#1571](https://github.com/iamfatness/CoreVideoPro/issues/1571)). Until Task 5 the core still reads the BGRA
> bridge, not the frame ring, and the installer does not ship the CEF runtime until Task 7.

_Moved from `CLAUDE.md` (#737). Paths are relative to the repo root._

`docs/capture-sources-spec.md` §4 status block has the full shape. The short version:

- **One `corevideo-browser-host.exe` per source** (`native/browser-host/`, the
  zoom-engine isolation pattern — page content never runs in the core).
- **Windows host = CEF off-screen (OGraf lane 1 Task 4, #1571; spec
  `docs/superpowers/specs/2026-12-24-ograf-cef-design.md` §8.1–8.2).** `native/browser-host/main.cpp`
  is the entry, `native/browser-host/cef/` the parts: `HostOptions.h` (the command line, header-only,
  tested in `native/tests/BrowserSourceTest.cpp` `HostOptions.*`), `CefHostApp` (switches and
  settings), `OsrClient` (the windowless browser and its hardening), `FrameRingWriter` (device, ring,
  control block, doorbell, clock, BGRA bridge), `ControlPipe` (stdin). The WebView2 code is gone; the
  vendored SDK in `third_party/webview2/` leaves the repo in Task 7.
  - **Layout and sandbox:** the Chromium sandbox is on. CEF 150 sandboxes Windows apps only through
    its bootstrap: `corevideo-browser-host.exe` is CEF's console bootstrap (`Release/bootstrapc.exe`,
    renamed by the build) and the host code is `corevideo-browser-host.dll`, entered through
    `RunConsoleMain`. Ship and stage BOTH files (`scripts/build-native-dev.ps1`,
    `scripts/package-alpha.ps1`). `-DCOREVIDEO_BROWSER_HOST_SANDBOX=OFF` builds a plain exe with the
    sandbox off, for debugging only. CEF's renderer, GPU and utility subprocesses run from the same exe.
  - **Rendering:** windowless, transparent background, `shared_texture_enabled`,
    `external_begin_frame_enabled`, device scale 1.0, size = the source's size. Switches (and only
    these, `command_line_args_disabled`): `--disable-component-update` (MANDATORY: the component
    updater stalls the UI thread 45–90 ms once, 6–8 min in), `--use-adapter-luid=<high>,<low>` in
    decimal, `--force-device-scale-factor=1`. Never `--disable-frame-rate-limit` (it breaks one paint
    per begin frame). `CefSettings.locale = "en-US"` (owner ruling: en-US locales only).
  - **Adapter:** the host creates its D3D11 device on the adapter the core names
    (`--adapter-luid <high>:<low>`, decimal; without it, the default adapter) and tells Chromium the
    same LUID. Chromium falls back silently on a wrong LUID, so the host verifies it: an
    `OnAcceleratedPaint` texture that will not open on the host's device but opens on another adapter,
    a software adapter, a LUID that is not present, or any software `OnPaint` → exit 7 (adapter
    mismatch, permanent, never a CPU path).
  - **Paint:** `OnAcceleratedPaint`'s NT handle (BGRA, no keyed mutex, valid only in the callback) is
    opened with `OpenSharedResource1` and copied GPU to GPU into ring texture `(k+1)%3` (or `(k+2)%3`),
    never the one last published, under keyed mutex key 0: `AcquireSync(0, 0)` on both candidates,
    then one `AcquireSync(0, 4 ms)`, never longer. Then `publish({slot, Painted, k})`.
    `WAIT_ABANDONED` (the reader ended holding the key) is not success: exit 4, so a fresh ring is
    built under a new generation.
  - **Lost paint:** a paint the host cannot place (keyed mutex contention, wrong size or format, a
    texture that will not open) is published `Outcome::None` (Late), the host calls
    `Invalidate(PET_VIEW)` and keeps calling it each begin frame, and unpainted slots stay `None`
    (never NoChange: the shown frame is stale) until CEF paints again. 120 lost paints in a row (a
    permanent size or format mismatch) end the host with exit 4 rather than repaint forever.
  - **No change:** CEF paints only when the page changes. If no paint arrives within 12 ms of a begin
    frame (`FrameRingWriter::kPaintDeadlineMs`; the core samples slot N at tick N+1, ~16.7 ms after
    the doorbell; spike p99.9 begin → paint ≤ 5.8 ms), the host publishes `{slot, NoChange, last}`.
    A paint that arrives later still publishes Painted and is counted `latePaints`; because the core
    may already have read NoChange for that slot, the next unpainted slot republishes
    `{slot, Painted, last}` (counted `repeats`; safe, the host never overwrites the slot it last
    published), so a page that stops right after a late paint still shows its final frame. A begin
    frame superseded before any outcome (a UI thread stall) is counted `unanswered`. Before the first
    paint nothing is published (the core reads Late while the host starts). Test hook
    `COREVIDEO_BROWSER_TEST_LATE_PAINT=<n>` makes paint n land after the core's read.
  - **Steady:** 3 s after browser creation and at least one paint the host sets `kHostSteady` in the
    control block's `hostFlags` and logs `steady`. The core must not count Late frames before it
    (spike: one frame was always skipped about 4 s in without the settle). The core never sleeps for it.
  - **Frame clock:** the core's doorbell (ring arguments); `--free-run-fps` (self-test only, refused
    without `--dump-bmp`); or `--fps` with `--shm` (the BGRA bridge below).
  - **BGRA bridge (Task 4 only, Task 5 deletes it):** until Task 5 moves the core onto the ring, the
    core still spawns the BR-1 command line (`--url --width --height --fps --shm`) and reads
    `BrowserSourceShm`. The host accepts it, clocks itself at `--fps`, and for every painted frame
    queues a GPU copy into a staging texture on the paint path; a bridge thread maps it (polling
    `DO_NOT_WAIT`) and writes the seqlock segment. Copies it could never map are counted
    `bridgeMapFailures` in the stats and DUMP lines. CEF's BGRA is premultiplied, as the segment says.
  - **Hardening:** popups, downloads, permission prompts, JS dialogs and context menus refused;
    devtools never opened; top-level navigation unrestricted (`file:`, `data:` and cross-origin
    redirects keep working, owner call spec §8.1); network allowed.
  - **Profile:** `COREVIDEO_BROWSER_PROFILE_DIR` when set (the test-isolation override, renamed from
    `WEBVIEW2_USER_DATA_FOLDER`; the drill, the pack reel and `OwnerDataGuard` set it), else
    `COREVIDEO_APP_DATA_DIR\browser-host`, else `%LOCALAPPDATA%\CoreVideoPro\browser-host`; a set but
    relative override exits 5. Each host process takes its own `root_cache_path` (Chromium's process
    singleton refuses a second process on the same one), **keyed by the origin of the source URL**
    (`cef/ProfileKey.h`, tested `ProfileKey.*`; the authority ends at `/ ? # \`, like a browser):
    `<profile>\cef\<host>-<hash8>` (all `file:` / `data:` URLs share `local-<hash8>`), with `-2`..`-8`
    when that origin is already open in another host, held by a named mutex while the host runs. A
    site gets its own cookies and logins back across sources and restarts; one site's state never
    reaches an unrelated page. A ninth concurrent source from one origin is refused (exit 1, "8 browser
    sources from this site are already open"). A page that navigates elsewhere keeps that origin's
    state in the folder it started in. Folders not used for 30 days (a `last-used` file is touched on
    each claim) and not held are deleted at host start, with the folder's own mutex held during the
    delete so a host claiming it at that moment never loses it. Not shared across sites as WebView2's one
    profile was. `cef.log` (warnings) sits in the folder.
  - **Device removed:** the host checks `GetDeviceRemovedReason` on every paint and every 250 ms. On
    removal it prints `browser-host: device removed, new generation <g+1>` and exits 8; the core
    respawns it (the core bumps the generation per spawn), and the new host builds a new ring. Test
    hook `COREVIDEO_BROWSER_TEST_REMOVE_DEVICE_AFTER_MS` simulates the removal reason (no D3D11 call
    removes a device on demand) and drives the same path.
  - **Shutdown:** quit or EOF at any moment, including before the browser exists (it is closed in
    `OnAfterCreated`), waits for the real `OnBeforeClose` (5 s) and then `CefShutdown`; an 8 s
    watchdog ends the process with the decided code if CEF hangs. The stdin reader is detached with
    its own shared state, so nothing it touches is freed under it.
  - **GPU-less machines get no browser sources:** any software `OnPaint` is exit 7 (permanent). A
    machine with no hardware adapter (for example the Azure acceptance VM) shows the adapter-mismatch
    error for every browser source. Loud, by spec §8.1 (never a CPU path).
  - **Exit codes** (`src/modules/BrowserHostExitMessage.h` is where they become words): 0 ok, 1 bad
    arguments / start failure (including `CefInitialize` refusing to start), 2 a renderer process
    ended, 3 CEF runtime missing or another build,
    4 frame output (ring, control block, doorbell or SHM) not created, 5 profile folder refused
    (permanent), 7 adapter mismatch (permanent, `lastError` = `browser texture adapter mismatch`),
    8 device removed. 6 is reserved by the Mac host plan.
- **Mac host:** `native/browser-host/main-macos.mm`, WKWebView offscreen into the same BGRA seqlock
  segment (`BrowserSourceShm.h`). Unchanged by lane 1.
- **Core side:** `BrowserSourceHostAdapter` (owned directly by MediaCore, not in
  ModuleSet) — commands `browser-add {url,width,height,fps}` / `browser-remove` /
  `browser-reload {browserId}`; frames keyed `capture:browser:<n>` merge into the
  capture stream, sources enumerate as capture devices (vendor "browser"), health in the
  snapshot `browserSources` node. Supervision mirrors `CaptureReaderStallPolicy`:
  host death → LOUD stderr + last frame held 2 s → slate, respawn with 5→10→20→40→60 s
  backoff, **give up after 5 consecutive failures** (operator reload resets); a permanent exit
  (5, 7) gives up at once. Spawns run
  on the adapter's supervisor thread, never under `coreMutex`. URLs are validated (no
  quotes/whitespace/control chars; http(s)/file/data only) because they ride a
  CreateProcessA command line. Host stdin is the control pipe: `reload\n`, EOF = quit
  (no orphan hosts). Until Task 5 the core reads the BGRA SHM (the bridge above).
- **Shell:** Sources tab "Add browser source" (URL + preset), Browser group in the
  unified picker (`ShowInputKind.Browser` is capture-class everywhere), control API
  `browser.add` / `browser.remove` / `browser.reload`.
- **CEF is pinned (OGraf lane 1, #1571).**
  `native/cmake/CoreVideoCef.cmake` fetches the CEF 150 Standard Distribution by URL + SHA-256
  (`COREVIDEO_CEF_ARCHIVE` / `FETCHCONTENT_SOURCE_DIR_CVP_CEF` for offline builds; a version check
  guards the override), builds `libcef_dll_wrapper` with the project runtime (`/MD`), delay-loads
  `libcef.dll`, and stages the runtime (en-US locale only) and the bootstrap beside the host DLL and in
  `scripts/build-native-dev.ps1`. `corevideo-browser-host.exe --version` prints `cef <version>` and
  exits 0, or exits 3 when `libcef.dll` is missing or another build. CI caches the archive by
  version + hash. The installer does not ship the CEF runtime yet (Task 7). Plan:
  `docs/superpowers/plans/2026-12-24-cef-browser-host-lane1.md`; spike: `docs/qa/2026-12-cef-osr-spike.md`.
- **Frame ring import (OGraf lane 1, Task 3; not wired yet, Task 5 uses it).**
  `modules/D3DSharedTextureImport.{h,cpp}`: `ImportedBgraTexture::open(device, name, expectedAdapter, error)`
  opens one of the host's named ring textures (BGRA, `SHARED_NTHANDLE | SHARED_KEYEDMUTEX`, exported with
  `IDXGIResource1::CreateSharedHandle`) read-only with `ID3D11Device1::OpenSharedResourceByName` and wraps
  it as a `GpuVideoFrame` (`D3D11Bgra`) with an SRV on the opening device. The D3D11 compositor does not
  sample it yet: it accepts only `D3DVideoImage` / `D3DI420VideoImage`, and Task 5 teaches it this type.
  **Keyed mutex: key 0 on both sides**, plain mutual exclusion; freshness comes from the control block,
  never the key (a 1→0 hand-off would forbid re-sampling a held frame and stall the host on skipped
  slots). `acquire()` uses a 0 ms timeout and returns false while the host is writing (count it Held); it
  never waits. The object is mutable and render-thread-owned (acquire/release there only; the destructor
  logs, never releases). `WAIT_ABANDONED` from `lastAcquireResult()` means reopen the ring.
  A consumer LUID other than the host's fails `open()` with `browser texture adapter mismatch`.
  **Trap:** `OpenSharedResourceByName` returns `E_INVALIDARG` both for a name not created yet and for a
  texture made on another adapter. `open()` never probes and reports
  `browser texture open failed: open 0x80070057`; the supervisor calls
  `existsOnAnotherAdapter(name, luid)` once, when its 2 s retry window ends with that error, to choose
  between the mismatch and open-failed (it creates a D3D11 device per other adapter, so never per retry
  or tick). Tests: `D3DSharedTextureImport.*` (WARP; the cross-adapter case opens a WARP texture on a
  hardware device, passed on the RTX 4090 box 2026-12-25, and prints `[SKIPPED]` with no hardware
  adapter or a driver that opens it).
- **Self-test without the app:** `scripts/qa/browser-host-selftest.ps1` (plain run, `-DeviceRemoved`,
  `-StaticPage`, `-LatePaint`, `-QuitAtStartup`, `-Bridge`) runs the host against
  `scripts/qa/assets/frame-counter.html` with an isolated profile and prints `SELFTEST PASS`/`FAIL`:
  rAF counter decoded from the BMP dump, one paint per begin frame, sandboxed subprocesses with
  `--use-adapter-luid`, the control block read from another process, the steady flag, the script
  playing the core on the doorbell, exit 8 on device removal, NoChange on a static page, the final
  frame shown after a late paint, a clean exit with no orphan subprocess when stdin closes during
  start-up, and the BGRA bridge segment (header, counter pixel, paint rate unchanged). By hand:
  `corevideo-browser-host.exe --url <url> --width 640 --height 360 --free-run-fps 60
  --dump-bmp out.bmp --dump-after-ms 8000 --exit-after-ms 10000` (stdin must stay open: EOF quits)
  prints pixel stats, a `DUMP begins= paints= nochange= dropped=` line and a stats line every 5 s.
- **Known limits:** no page audio (BR-3), no interactivity/zoom/custom CSS (BR-2). Until Task 5
  the core still takes the bridge's CPU copy on the render tick (BR-1's cost).
- **Frame ring contract (OGraf lane 1, #1571; spec `2026-12-24-ograf-cef-design.md`
  §8.2).** `native/src/modules/BrowserFrameRing.h` (header-only, tests
  `native/tests/BrowserFrameRingTest.cpp`) defines what the CEF host and the core
  share. The host writes it since Task 4 (`native/browser-host/cef/FrameRingWriter.cpp`); the core
  adapter reads it from Task 5 and until then still reads the BGRA bridge above.
  - **Names, per host generation:** `Local\CoreVideoPro.browser.<corePid>.<n>.<gen>.tex<k>`
    (k = 0..2, keyed-mutex BGRA textures), `.ctl` (control block mapping), `.bell`
    (begin-frame doorbell event). A respawn or resize gets a new `<gen>`, so a stale or
    old-size ring is never opened. These extend the BR-1 SHM name, so they never equal it.
  - **Control block:** 64 bytes, every offset pinned by `static_assert`
    (magic `CVBR`, version 1, width, height, generation, atomic `requestedSlot` /
    `requestedTime100ns` written by the core, atomic `seq`, atomic `hostFlags` (`kHostSteady`,
    written by the host, Task 4), then `latest = {beginSlot, outcome, ringIndex}`). The atomics are asserted lock-free so they work across two
    mappings. `isCompatible` rejects a wrong magic, version, generation or size.
  - **Seqlock:** the host is the only writer of `latest` (odd `seq` while writing,
    release/acquire ordering, a `seq` left odd by a dead writer is closed out on the next
    publish). `readLatest` never waits; a torn or mid-update read returns false.
  - **Sampling rule (`selectForTick`):** at tick N+1 the core uses only the outcome for
    slot N. Painted k → Fresh, show k. NoChange → Held, keep the shown texture (a static
    page, not a miss). None, an older slot, a newer slot (never shown early), an
    out-of-range index, or tick 0 → Late, keep the shown texture. The ring depth is 3.
  - The header has no Win32 includes and never blocks; only the name helpers allocate,
    and they run when a ring is opened, never on the render tick.
- **Build gotcha honored:** the new exe is in BOTH the cmake `--target` list AND the
  staging list in `scripts/build-native-dev.ps1`. Same-change fix: that script no longer
  aborts after a FRESH zoom-SDK stage (`$LASTEXITCODE` was null → treated as failure).
