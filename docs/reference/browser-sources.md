# Browser sources (BR-1, 2026-07-13 — render-only URL sources; Windows on CEF and the Program-clocked frame ring since OGraf lane 1)

> **Current (2026-12-26):** the Windows host is CEF (OGraf lane 1 Task 4, [#1571](https://github.com/iamfatness/CoreVideoPro/issues/1571)) and the core samples its
> frame ring on the Program clock as a GPU frame (Task 5). The Task 4 BGRA bridge is gone. The package and installer ship the
> CEF runtime and the WebView2 SDK is out of the repo (Task 7; [cef-updates.md](cef-updates.md)).

_Moved from `CLAUDE.md` (#737). Paths are relative to the repo root._

> **OGraf targets (OGraf lane 2, #1571):** the same host, ring, supervision and wedge rules also run the 4
> Program + 4 Preview OGraf targets ([ograf.md](ograf.md)). A target is launched in harness mode
> (`--ograf-harness --control-pipe --ograf-cache --profile-key ograf-<target>`, no `--url`): its profile
> folder is keyed by the target, not by an origin (every target shares one origin, which the 8-slot origin
> cap would otherwise limit). Its frames are keyed `ograf:<target>`; it is never a capture device and never
> in `browserSources[]`. Exit 10 = the OGraf control pipe was lost; restarted with the normal backoff.

`docs/capture-sources-spec.md` §4 status block has the full shape. The short version:

- **One `corevideo-browser-host.exe` per source** (`native/browser-host/`, the
  zoom-engine isolation pattern — page content never runs in the core).
- **Windows host = CEF off-screen (OGraf lane 1 Task 4, #1571; spec
  `docs/superpowers/specs/2026-12-24-ograf-cef-design.md` §8.1–8.2).** `native/browser-host/main.cpp`
  is the entry, `native/browser-host/cef/` the parts: `HostOptions.h` (the command line, header-only,
  tested in `native/tests/BrowserSourceTest.cpp` `HostOptions.*`), `CefHostApp` (switches and
  settings), `OsrClient` (the windowless browser and its hardening), `FrameRingWriter` (device, ring,
  control block, doorbell, clock), `ControlPipe` (stdin). The WebView2 code and its vendored
  SDK are gone (Task 7); the CEF update policy and the packaged runtime are in `cef-updates.md`.
  - **Layout and sandbox:** the Chromium sandbox is on. CEF sandboxes Windows apps only through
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
  - **Missed frames (#1609):** "no paint by the deadline" is also what the host sees when Chromium skips a
    frame of a page that IS animating (a PC stall: #1609's four repeats fell in a Windows maintenance
    window). The host still answers NoChange, because at the deadline a skipped frame and the first frame
    after an animation ends look the same; the ticks after the gap tell them apart.
    `native/src/modules/BrowserMissedFrames.h` (pure, tested `BrowserMissedFrames.*`) decides when the gap
    closes: the page is **animating** when it painted on each of the last 8 ticks
    (`MissedFrames::kAnimatingTicks`); a gap (NoChange or no answer) that starts on an animating page is
    held back, uncounted, for up to 6 ticks (`kMaxGapTicks`); a paint within them makes every NoChange in
    the gap a **missed** frame, counted Late; a longer gap means the animation ended and its NoChange ticks
    count Held, so an animation that ends counts no false Late. NoChange on a page that is not animating
    is Held at once; a no-answer tick is Late at once, as before, and extends a gap (so #1609's
    machine-wide "one NoChange plus one unanswered begin frame" counts both Late). A page that paints every
    other tick (30 fps on a 60 fps Program) or 5 of 6 (a 50 fps video) is never animating, so its own
    cadence stays Held. Known limits, pinned by tests: a rest of at most 6 ticks between two animations
    counts Late (it is indistinguishable from skipped frames); a page that paints 8+ ticks in a row and
    then repeats one (a 59.94 fps video on a 60 fps Program) counts the repeat Late (Program did repeat a
    frame of a moving picture); after a miss the page must paint 8 ticks again before the next gap counts,
    so a burst of misses closer together counts its first Late and the rest Held; a miss run longer than 6
    ticks counts Held; counting lags by at most 6 ticks, and a host that restarts or leaves steady mid-gap
    counts the pending ticks Held. The core runs it on its samples (once steady; `framesMissed`, see
    **Counters**). The host runs it on what it published for each begin frame: counter `missed` (and
    `missedAtSteady`) in the stats, `DUMP` and `final counters` lines, the first 20 misses (and every
    100th) logged as `missed frame #n: k NoChange slot(s) before slot s`, and a miss holds back the steady
    flag like a late paint. Test hook `COREVIDEO_BROWSER_TEST_SKIP_PAINT_AFTER_MS=<ms>` ignores the first
    paint at or after that time (once), as if Chromium never painted that frame.
  - **Paint liveness (#1607):** "no paint" is also what a lost Chromium GPU process looks like. Killing
    the GPU process makes Chromium relaunch it and the page keeps compositing, but CEF's shared-texture
    paints come from a frame capturer that lived in the old GPU process and is never reattached, so
    `OnAcceleratedPaint` never fires again (and CEF has no GPU-crash callback; `OnRenderProcessTerminated`
    covers renderers only). So the host asks: `cef/PaintLiveness.h` (pure, tested `BrowserPaintLiveness.*`),
    driven from every begin frame and armed by the first paint, calls `Invalidate(PET_VIEW)` after 1.5 s
    without a paint and every 300 ms after that while unanswered. A healthy page, static or not, answers
    with a repaint of its current frame. Measured on the RTX 4090, 2026-12-26: a static page answered 15 of
    15 probes in 25 s, the slowest within 1 ms; a page whose main thread is blocked by a 5 s synchronous
    loop answered too (3 of 3 probes, within the frame: viz re-delivers the last frame without the
    renderer); killing the GPU process ended the host with exit 9 2.1 s after the kill on an animating and a
    static page. No paint within 2 s of the first probe → exit 9 (`kExitGpuLost`). A gap of more than 500 ms
    between begin frames (a UI-thread stall, or the core's render loop pausing its doorbell) restarts the
    timers and is counted `stalls`, so a doorbell too slow for liveness to work shows in the logs.
    `CefBrowserProcessHandler::OnBeforeChildProcessLaunch` logs every child process launch with its time; a
    second `--type=gpu-process` (a relaunch) probes at the next begin frame, so a lost GPU process is found
    in about 2 s (3.5 s without the hint). Once a probe has waited 500 ms, unpainted slots are published
    `None` (Late) instead of NoChange (counted `stale`). A paint answering a probe is not counted
    `latePaints`. Counters `probes`, `probesAnswered`, `probeTimeouts` (repeat probes), `slowestProbeMs`,
    `stale`, `stalls` are in the stats line, the `DUMP` line and the `final counters` line printed when the
    host loop ends. Test hook `COREVIDEO_BROWSER_TEST_DROP_PAINTS_AFTER_MS=<ms>` ignores every paint from
    then on.
  - **Steady (#1608):** the host sets `kHostSteady` in the control block's `hostFlags` and logs `steady`
    once it has painted, 7 s have passed since browser creation (`FrameRingWriter::kSettleMs`), and 3 s have
    passed with no late paint and no unanswered begin frame (`kSteadyQuietMs`); after 15 s (`kSteadyCapMs`)
    it is set anyway and the log says late paints are still arriving, so a page that is always late still
    goes live and its late frames count. Every host start has one paint that misses its deadline about 4.5-5
    s after browser creation (the spike's "one frame skipped about 4 s in"; rig acceptance D1); the old 3 s
    settle counted it as a hold. The core counts neither Late nor Held frames before steady, unless the source is on Program and the generation has shown a picture (see **Counters**). The host logs
    the first 20 late paints (and every 100th) with their begin → paint delay and time since creation. The
    core never sleeps for it.
  - **Frame clock:** the core's doorbell (ring arguments), or `--free-run-fps` (self-test only,
    refused without `--dump-bmp`; with the ring arguments it free-runs into the named ring, which the
    self-test reads). The Task 4 BGRA bridge (`--fps`, `--shm`, one CPU copy per paint into
    `BrowserSourceShm`) was deleted in Task 5: those arguments are refused (`unknown argument`, exit 1).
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
    watchdog ends the process with the decided code if CEF hangs. After exit 9 (a lost GPU process)
    the wait is 1.5 s and the watchdog 2.5 s, so the host is gone within 3 s. The stdin reader is detached with
    its own shared state, so nothing it touches is freed under it.
  - **GPU-less machines get no browser sources:** any software `OnPaint` is exit 7 (permanent). A
    machine with no hardware adapter (for example the Azure acceptance VM) shows the adapter-mismatch
    error for every browser source. Loud, by spec §8.1 (never a CPU path).
  - **Exit codes** (`src/modules/BrowserHostExitMessage.h` is where they become words): 0 ok, 1 bad
    arguments / start failure (including `CefInitialize` refusing to start), 2 a renderer process
    ended, 3 CEF runtime missing or another build,
    4 frame output (ring, control block or doorbell) not created, 5 profile folder refused
    (permanent), 7 adapter mismatch (permanent, `lastError` = `browser texture adapter mismatch`),
    8 device removed (the core restarts it at once), 9 CEF stopped painting: no answer to a repaint
    request for 2 s, in practice a lost Chromium GPU process (**Paint liveness** above; the normal
    backoff restart, `lastError` = `Browser stopped painting: Chromium's GPU process was lost;
    restarting.`). 6 is reserved by the Mac host plan.
- **Mac host:** `native/browser-host/main-macos.mm`, WKWebView offscreen into the same BGRA seqlock
  segment (`BrowserSourceShm.h`). Unchanged by lane 1.
- **Core side:** `BrowserSourceHostAdapter` (owned directly by MediaCore, not in ModuleSet) — commands
  `browser-add {url,width,height,fps}` / `browser-remove` / `browser-reload {browserId}`; frames keyed
  `capture:browser:<n>` merge into the capture stream, sources enumerate as capture devices (vendor
  "browser"), health in the snapshot `browserSources` node. Supervision mirrors `CaptureReaderStallPolicy`:
  host death → LOUD stderr + last frame held 2 s → slate, respawn with 5→10→20→40→60 s backoff, **give up
  after 5 consecutive failures** (operator reload resets). The streak is forgotten only after the host has
  delivered steady frames for 60 s with no failure (`BrowserHostRestartPolicy::kHealthyResetMs`), not at its
  first frame, so a host that paints and then dies again within the minute (a GPU process that keeps getting
  lost: exit 9; a device that keeps disappearing: exit 8) reaches give-up and shows `failed` instead of
  restarting every 15 s forever (`BrowserRing.RepeatedGpuLossGivesUpAfterFive`); a permanent exit (5, 7)
  gives up at once; exit 8 (device removed) restarts at once but still counts toward the 5
  (`BrowserHostRestartPolicy::onFailureRetryNow`); exit 9 (a lost GPU process) takes the normal backoff.
  Spawns run on the adapter's supervisor thread, never under `coreMutex`. URLs are validated (no
  quotes/whitespace/control chars; http(s)/file/data only) because they ride a CreateProcessA command line.
  Host stdin is the control pipe: `reload\n`, EOF = quit (no orphan hosts). The Mac reads the BGRA SHM (with
  the CPU reader when preparation is on).
- **Windows core on the frame ring (OGraf lane 1 Task 5, #1571).** `MediaCore` hands the adapter the
  compositor's own device (`ICompositor::programVideoConsumer()`, the D3D11 compositor's
  `gpuConsumer_`; null without GPU ingress, and then every browser source fails loudly: "Browser sources
  need the D3D11 compositor's GPU device"). The rest, in `BrowserSourceHostAdapter.cpp` and
  `modules/BrowserFrameRingReader.{h,cpp}`:
  - **Spawn:** `--url --width --height --core-pid <core pid> --ordinal <source n> --generation <g>
    --adapter-luid <high>:<low>` (the compositor's adapter, decimal). Every launch takes a new generation
    (per source, from 1), so a respawn never opens the ring an earlier host left behind.
  - **Open:** on the supervisor thread, never the render thread: the control block (magic, version,
    generation and size checked), the doorbell, then the 3 textures with `ImportedBgraTexture::open` on
    the compositor's device. Retried every 20 ms for at most 2 s per spawn. If the window ends with a
    texture open failing `E_INVALIDARG`, `existsOnAnotherAdapter` runs ONCE: true → `browser texture
    adapter mismatch`, permanent; otherwise the open error, and the host is killed and restarted with
    backoff.
  - **Tick (render thread, CapturePoll):** `pollVideoFrames(t, slot)` samples the outcome for `slot - 1`
    FIRST, then `beginFrame(slot, presentationTime)` writes `requestedSlot` / `requestedTime100ns` and
    signals the doorbell. Ringing first would let a fast host overwrite slot N-1 with N and the tick read
    Late (tests `MediaCoreBrowser.SamplesBeforeRingingSoAFastHostNeverStealsTheTick`,
    `BrowserRing.SamplesBeforeRingingSoAFastHostNeverStealsTheTick`). The slot is the Program content
    slot + 1 (the host ignores 0), strictly increasing across cadence re-anchors and slot-less direct
    ticks (`MediaCore::nextBrowserProgramSlot`). Neither call waits on a host.
  - **Sample = copy, never upload:** Fresh → `acquire()` (0 ms) the ring texture, `CopyResource` it on
    the compositor's immediate context into one of 4 core-owned BGRA textures, `release()` at once. The
    frame is `VideoFrame::gpuPixels` = that copy as a `D3DVideoImage` with a view for the compositor's
    consumer, so Program admission and `acquireSourceTex` take it unchanged: no CPU pixels, no upload
    (`sourceTexStats` uploads 0). Why not sample the ring texture in place: admission keeps the last
    image per source across ticks and read leases keep it until the GPU finishes; holding the host's key
    that long starves its writes, releasing early lets it overwrite a frame being read. The keyed mutex
    is therefore held only around one copy, acquired and released on the render thread, so
    `ImportedBgraTexture` is never held when its last reference drops. A copy target is reused only when
    nothing else holds it (`use_count() == 1`; 6 targets). A fresh frame the core cannot place (no free
    target, the host is writing that slot, an abandoned key) counts **Dropped** (`framesDropped`), never
    Held: a counted hold passes the release gate, a drop must not. `WAIT_ABANDONED` → the ring is reopened
    at once (the supervisor is woken, no 250 ms wait), **once per generation**; the reopened reader starts
    from the picture shown before, so monitor and ISO copies of a static page keep working. A second
    abandon kills the host and restarts it under a new generation (`browser ring texture abandoned
    again`).
  - **Monitors:** the isolated monitor renderer has its own device; the reader copies the shown picture
    into a `D3DVideoFramePool(monitor)` and publishes it as `monitorGpuPixels` when that GPU copy
    completes (a tick later; monitors are a tolerance metric). The supervisor builds the pool when
    `D3DVideoConsumers::revision()` changes (texture creation and `OpenSharedResource` off the render
    tick; once per consumer change, a failure such as the 256 MiB monitor residency budget is logged);
    the render thread swaps it in and re-copies the shown picture even on Held ticks, so a static page
    reaches a monitor renderer that started late. A swap drops the old pool's image (in the reader and
    the adapter), so the retired pool always drains and a later pool can swap in, including after a
    change that left no monitor renderer at all.
  - **ISO (#1600):** MediaCore passes the tick's consumer demand (`setVideoConsumerDemand`) and appends
    `takeCpuVideoFrames()` to the ISO CPU arrivals. Each reader gets a `D3DCaptureCpuBranch` (its own
    device and workers, the WGC pattern) from the supervisor on the FIRST ISO demand for that source, so
    a source no ISO records never pays for it. A branch that cannot be made fails only the ISO, loudly
    (telemetry `isoError`, `isoReady`), never the source. While an ISO demands
    `capture:browser:<n>`, each fresh copy (and, when the demand starts, the shown picture, for a static
    page) is copied on the render thread without waiting and converted on the branch's device; the CPU
    frame keeps the GPU frame's id, epoch (generation) and observation time. One non-blocking `Flush`
    follows each queued ISO copy (the branch polls completion without flushing). Real host: the first ISO
    frame 4 ticks after demand; an ISO of the animating page lost 0 of 599 painted frames.
  - **Counters** (`BrowserSourceTelemetry`): `framesPainted` (Fresh), `framesHeld` (NoChange on a page
    that stopped changing), `framesDropped` (above), `framesLate` (no outcome for the previous slot, a
    torn read, None, and since #1609 a NoChange that was a frame an animating page missed: see **Missed
    frames**), `framesMissed` (the part of `framesLate` that was such a missed frame; diagnostic, already
    in `framesLate`). **Release gate:** a counted hold passes (#1038) only because the page did not
    change; a missed frame of a moving page is a repeat Program should not have shown, so it is Late and
    fails like any late frame. Held and Late are decided up to 6 ticks after the tick (a gap on an
    animating page); a tick counted Painted or Dropped never waits;
    **When they count:** `framesHeld`, `framesLate` and `framesMissed` count once the host set `kHostSteady`
    (#1608: a counted hold passes the release gate, so a start-up stall must not hide in it). **Before steady**
    they also count once this host generation has shown a picture (its first Fresh copy) **and** Program shows
    the source (#1609 ruling 2026-12-26). Program shows a new host from its first paint, and every host start
    has one start-up stall about 4 s in. After a restart, a failure event, rig run C saw that repeat reach
    Program uncounted. The same applies to a first start whose source is already routed on Program.
    - **On Program** means a `capture-input` browser route (no media asset) of the scene **really on air**:
      a cold Take's held outgoing scene while it holds, otherwise the loaded scene
      (`MediaCore::browserProgramDemands(onAirRoutes())`, one mark per source). The incoming scene of a
      cold Take is not on Program until it airs, and neither is a scene only loaded into Preview or a source
      that only appears on the multiview wall: a frame that never aired is never counted. A Web page graphic
      keyed on air is a `capture-input` route too (the shell's `BrowserOverlayProgramService`), so it counts.
      MediaCore passes the marks each tick as a `SourceVideoDemand` with consumer `Program`
      (`sourceOnProgram`).
    - A source that is not on Program keeps #1608: nothing counts before steady.
    - Ticks before the generation's first picture (the slate) are never counted.
    - A source that leaves Program mid-gap has its pending hold counted once, as Held.
    - A `WAIT_ABANDONED` reopen keeps the same host generation and its picture, so counting continues. Only a
      new generation (a respawn) starts again from "nothing shown".
    - Tests: `MediaCoreCommand.BrowserProgramMarksFollowTheSceneReallyOnAir`;
      `BrowserRing.RestartedHostPreSteadyMissOnProgramCountsLate`, `FirstStartOnProgramPreSteadyMissCountsLate`,
      `PreSteadyMissOffProgramIsNotCounted`, `PreSteadySlateBeforeTheFirstPictureIsNotCounted`,
      `PreSteadyOffProgramMidGapFlushesOnce`, `PreSteadyCountingSurvivesAnAbandonReopenOfTheSameGeneration`.

    Also: `generation`, `adapterLuid`. Health stays `starting` until
    steady. They reach the snapshot, perf.log and the shell (see **Health** below).
  - **Wedge:** judged on the render thread, only on ticks that sample: a host that has answered at least
    once and then leaves a doorbell unanswered for 2 s is treated as dead (`browser host stopped producing
    frames`), killed by the supervisor, restarted with backoff. **Hold after any host death:** the last
    frame holds 2 s from when it was last proven right (`pictureProvenAtMs`), then the slate. A Fresh
    sample proves it. A Held sample proves it only once 2.5 s have passed since the last Fresh one
    (`kHeldProvesStaticAfterMs`: longer than the host's paint-liveness path to None). So the slate shows
    2 s after the picture froze, however long detection takes. A host that lost its GPU process answers
    NoChange for about 0.5 s before it exits 9, and rig run C measured a 2.53 s hold from that before
    this rule; a static page still holds 2 s from its last Held tick. A render loop that pauses after ringing never trips it (the next
    sampling tick sees the answer first). **First paint:** no answer at all within 30 s of the first
    doorbell (and at least 120 sampling ticks) → `browser host never painted`, restarted with backoff.
    So a page whose first paint takes longer than 30 s (a slow or unreachable server that keeps CEF from
    painting at all) restarts the host, and after 5 such failures in a row the source gives up until an
    operator reload.
  - **Respawn:** a new host starts from nothing: the shown picture, its monitor copy and the steady flag
    are cleared at spawn commit, so the slate shows and health is `starting` until it paints and settles.
  - **Ring readers are destroyed off the adapter mutex** (`retiredRings_`): a reader's CPU branch joins
    its workers, and nothing in its destructor touches the compositor's immediate context. Readers a
    supervisor job still holds when it relocks (a stale open, a copy of a ring retired meanwhile, a
    branch made for a retired ring) go there too.
  - **Tests:** `native/tests/BrowserRingAdapterTest.cpp` runs an in-process fake host (control block,
    doorbell and WARP ring textures under the expected names; `setLaunchHookForTest`, a suspended
    cmd.exe as the "process", an injected clock): `BrowserRing.AdapterEmitsGpuFrameForPreviousSlot`,
    `BeginFrameNeverBlocks`, `WedgedHostIsTreatedAsDeadAfterTwoSeconds`,
    `RespawnOpensOnlyTheNewGeneration`, `CountersSplitPaintedHeldLate`,
    `SamplesBeforeRingingSoAFastHostNeverStealsTheTick`, `PausedRenderLoopNeverKillsTheHost`,
    `AliveButNeverPaintingHostIsRestarted`, `NoFreeCopyTargetCountsDroppedNotHeld`,
    `StaticPageReachesALateRegisteredMonitor`, `SecondAbandonRestartsUnderANewGeneration`,
    `ExitSevenGivesUpWithTheAdapterMismatchError`, `ExitNineRestartsWithBackoffAndNamesTheGpu`,
    `RepeatedGpuLossGivesUpAfterFive`,
    `OpenWindowExpiresWithASingleDiagnosis`,
    `StaticPageReachesAMonitorRendererThatComesBack`,
    `IsoDemandGetsCpuFramesForShownAndFreshPictures`, `AnimatingPageMissedFrameCountsLateNotHeld` (#1609), `DeathHoldStartsAtTheLastFreshFrameOfAMovingPage`,
    `DeathHoldOfAStaticPageStartsAtItsLastHeldTick`, and
    `MediaCoreBrowser.BeginFrameCalledOncePerDisplayTickWithIncreasingSlot`. The real host end to end:
    `BrowserSourceRing.OptInRealHostReachesTheCompositorAsAGpuFrameWithNoUpload`
    (`native/tests/I420SourcePreparationTest.cpp`, `COREVIDEO_CAPTURE_TESTS=1`, hardware adapter): a
    `data:` page's colour read back from the production D3D11 compositor's Program with the source
    admitted `ready` and zero uploads, its ISO CPU frame, then the frame-counter page for 600 ticks
    after steady with an ISO recording it (painted 599, late 0, 0 frames missing from the ISO).
- **Health (OGraf lane 1, Task 6, #1571).** One serializer, `native/src/core/BrowserSourceState.h`
  (`browserSourcesJson`), writes the snapshot's `browserSources[]` and the `browser-add` / `browser-remove`
  / `browser-reload` reply, so the two never disagree. Each source carries `id`, `url`, `width`,
  `height`, `fps`, `measuredFps`, `running`, `gaveUp`, `restartCount`, `consecutiveFailures`, `health`
  (`starting` | `live` | `failed`), `lastError`, `framesReceived`, and since Task 6: `framesPainted`,
  `framesHeld`, `framesLate`, `framesDropped`, `framesMissed` (since #1609; cumulative per source, one
  per Program tick: see **Counters**), `steady` (the host set `kHostSteady`; Mac/POSIX: running with a fresh frame),
  `generation`, `adapterLuid` (`"<high>:<low>"`, empty before the first launch), `isoReady`, `isoError`,
  and `engine` (`BrowserSourceHostAdapter::engineName()`: `cef <pinned version>` on the Windows ring
  build, `wkwebview` on the Mac, `none` in a build without browser sources). The CEF version is read at
  configure time from the `set(COREVIDEO_CEF_VERSION ...)` pin line in `native/cmake/CoreVideoCef.cmake`
  (the same line CI reads) and compiled into the core as `COREVIDEO_CEF_VERSION_STRING`; the core build
  never fetches CEF for it. The shell reads the node row by row, outside the typed snapshot bind, like
  `captureDevices`: `CoreProtocolParser.ParseBrowserSources` sets `NativeMediaCoreStateSnapshot.BrowserSources`
  and `NativeMediaCoreWireState.BrowserSources` (both `[JsonIgnore]`; `contracts/observation.schema.json` keeps
  `browserSources.typed: omit`). **A malformed node never drops the media-core sync:** a non-array node reads as
  no sources, and a null / non-object row, a row without an `id` or a row with a wrong-typed field is skipped
  (each distinct problem logged once to `media-core.log`); the rest of the snapshot and the good rows map.
  - **Shell status** (`Services/BrowserSourceHealthTracker.cs`, applied per snapshot by
    `StudioViewModel.BrowserSourceHealth.cs`): the counters are cumulative, so the tracker keeps each
    source's samples for the last 10 s (monotonic `Stopwatch` time, never wall time) and warns on what rose
    in that window. Labels are lowercase like the row's other states. `failed` → the core's `lastError`
    (one line, capped at 60 characters on the row; perf.log keeps the full text) or `failed`, `VideoOff`.
    `starting` → `starting`, or `restarting · <restartCount>`, `Recovering`. `live` → `dropped frames <n>`
    and/or `late frames <n>` (joined with ` · `), else `live`, with `isoError` (capped) appended when set;
    any of those is `Recovering`, otherwise `Live` (late includes missed frames, #1609). **Held
    never warns:** a counted hold passes the release gate (#1038); a drop does not, so it is its own
    label. The label replaces the connection word on the browser source's Sources row
    (`CaptureDevice.HealthLabel` → `ConnectionLabel`) and `CaptureDevice.SourceHealth` sets its
    multiview tile's `FeedHealth` (`ShowInputRosterService`). A counter that goes backwards or a new
    host `generation` restarts the window. Labels and values only, no explanatory copy.
  - **perf.log**, every 10 s, one line per browser source the core reports:
    `[browser] <id> health=<h> steady=<0|1> painted=<n> held=<n> late=<n> missed=<n> dropped=<n> gen=<g>
    restarts=<n> iso=<0|1>`, plus ` error='<lastError>'` and ` isoError='<isoError>'` when set (CR/LF
    replaced by spaces, so a line never splits).
  - **Tests:** `MediaCoreBrowser.SnapshotCarriesFrameCounters` (every key in the snapshot and in the
    command reply), `BrowserSourceState.SerializesEveryHealthValue`,
    `BrowserSourceState.EngineNamesTheBrowserThisBuildRuns` (`native/tests/BrowserSourceTest.cpp`),
    `steady` / `generation` in `BrowserRing.CountersSplitPaintedHeldLate`; shell
    `ShowInputRosterServiceTests.BrowserSourceWithLateFramesShowsWarningHealth` and
    `BrowserSourceHealthTrackerTests` (labels, the 10 s window, held vs dropped, generation rebaseline,
    failed/starting, capped error, ISO, perf.log line on one line); `NativeMediaCoreStateMapperTests`
    `BrowserSourceHealthReachesTheMappedSnapshot`, `MalformedBrowserSourcesNodeNeverDropsTheSync`,
    `MalformedBrowserSourceRowsAreSkippedAndTheGoodRowsMap` (wire and typed sync paths).
- **Shell:** Sources tab "Add browser source" (URL + size), Browser group in the
  unified picker (`ShowInputKind.Browser` is capture-class everywhere), control API
  `browser.add` / `browser.remove` / `browser.reload`. **Sizes:** 3840x2160, 2560x1440, 1920x1080
  (default), 1280x720, 960x540. They follow the GPU tier like the canvas picker
  (`GpuTierPolicy.OfferedBrowserSourceSizes`): above the tier's canvas ceiling (under 8 GB or unknown VRAM:
  1080p) they are offered only when the operator lifts the limits in Settings. `browser.add <url> <w> <h>`
  picks an offered size and refuses a listed size above the tier; any other size falls back to 1920x1080.
  Tests: `GpuTierPolicyTests.BrowserSourceSizes_FollowTheCanvasCeiling`.
- **CEF is pinned (OGraf lane 1, #1571).**
  `native/cmake/CoreVideoCef.cmake` fetches the CEF 158 Standard Distribution by URL + SHA-256
  (`COREVIDEO_CEF_ARCHIVE` / `FETCHCONTENT_SOURCE_DIR_CVP_CEF` for offline builds; a version check
  guards the override), builds `libcef_dll_wrapper` with the project runtime (`/MD`), delay-loads
  `libcef.dll`, and stages the runtime (en-US locale only) and the bootstrap beside the host DLL and in
  `scripts/build-native-dev.ps1`. `corevideo-browser-host.exe --version` prints `cef <version>` and
  exits 0, or exits 3 when `libcef.dll` is missing or another build. CI caches the archive by
  version + hash. `scripts/package-alpha.ps1` ships the build's `cef-runtime` folder, the bootstrap and
  the host DLL, and `Test-AlphaPackage.ps1` checks them (Task 7, `cef-updates.md`). Plan:
  `docs/superpowers/plans/2026-12-24-cef-browser-host-lane1.md`; spike: `docs/qa/2026-12-cef-osr-spike.md`.
- **Frame ring import (OGraf lane 1, Task 3; used by the Task 5 reader above).**
  `modules/D3DSharedTextureImport.{h,cpp}`: `ImportedBgraTexture::open(device, name, expectedAdapter, error)`
  opens one of the host's named ring textures (BGRA, `SHARED_NTHANDLE | SHARED_KEYEDMUTEX`, exported with
  `IDXGIResource1::CreateSharedHandle`) read-only with `ID3D11Device1::OpenSharedResourceByName` and wraps
  it as a `GpuVideoFrame` (`D3D11Bgra`) with an SRV on the opening device. The compositor never samples
  it directly: the Task 5 reader copies it into a `D3DVideoImage` (see above for why).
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
  `-StaticPage`, `-LatePaint`, `-QuitAtStartup`, `-GpuKill`, `-PaintsStop`, `-BusyPage`, `-SkipFrame`) runs the host
  against `scripts/qa/assets/frame-counter.html` with an isolated profile and prints `SELFTEST PASS`/`FAIL`:
  rAF counter decoded from the BMP dump, one paint per begin frame, sandboxed subprocesses with
  `--use-adapter-luid`, the control block read from another process, the steady flag, the script playing the
  core on the doorbell with no late paint after steady, exit 8 on device removal, NoChange on a static page
  that answers every paint-liveness probe for 25 s with no missed frame when its animation ends (#1609), one
  skipped paint of an animating page after steady counted as exactly that missed frame (`-SkipFrame`, #1609), exit 9 within 8 s of killing the run's own host's GPU
  process (animating and static page; nothing else is touched) or of the drop-paints hook, a page busy for 5
  s in a synchronous loop never judged dead, the final frame shown after a late paint, a clean exit with no
  orphan subprocess when stdin closes during start-up, and that the deleted bridge's BR-1 spawn line is
  refused. By hand: `corevideo-browser-host.exe --url <url> --width 640 --height 360 --free-run-fps 60
  --dump-bmp out.bmp --dump-after-ms 8000 --exit-after-ms 10000` (stdin must stay open: EOF quits) prints
  pixel stats, a `DUMP begins= paints= nochange= dropped=` line and a stats line every 5 s.
- **Known limits:** no page audio (BR-3), no interactivity/zoom/custom CSS (BR-2).
- **Measured 4K figure (rig run 4b, RTX 4090, `docs/qa/2026-12-cef-browser-host-acceptance.md`):** 4 browser
  sources at 3840x2160 and 60 fps on a 3840x2160 canvas, plus 8 fake 1080p Zoom feeds, kept up losslessly for 1800 s.
  - **At Program buffer 3 (2026-12-27): PASS.**
    - Recording: 108,621 frames per source, 0 defects.
    - Browser path: per source 108,014 painted, 0 held / late / missed / dropped.
    - Program: 108,014 produced = delivered, 0 underruns.
    - Render tick: p99 1.45 ms. GPU: 55 % mean / 64 % max, VRAM 6.49 GB.
  - **At Program buffer 2 (2026-12-26):** the browser path was equally clean, but Program lost 1 frame in 30 min. One
    4K GPU readback took longer than a frame; normal 4K readbacks take 7-11 ms. Since #1640 a canvas above 1080p runs
    Program at least 3 frames.
  - **Not measured:** more than 4 sources at 4K.
  - **How to add a 4K source:** the shell's `browser.add` offers 3840x2160 and 2560x1440 within the GPU tier (#1642).
    The core's `browser-add` accepts up to 4096x4096.
- **Frame ring contract (OGraf lane 1, #1571; spec `2026-12-24-ograf-cef-design.md`
  §8.2).** `native/src/modules/BrowserFrameRing.h` (header-only, tests
  `native/tests/BrowserFrameRingTest.cpp`) defines what the CEF host and the core
  share. The host writes it since Task 4 (`native/browser-host/cef/FrameRingWriter.cpp`); the core
  reads it since Task 5 (`modules/BrowserFrameRingReader.cpp`).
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
    slot N. Painted k → Fresh, show k. NoChange → Held, keep the shown texture (whether the
    tick counts Held or Late is the adapter's call: a frame an animating page missed is Late,
    #1609, **Missed frames**). None, an older slot, a newer slot (never shown early), an
    out-of-range index, or tick 0 → Late, keep the shown texture. The ring depth is 3.
  - The header has no Win32 includes and never blocks; only the name helpers allocate,
    and they run when a ring is opened, never on the render tick.
- **Build gotcha honored:** the new exe is in BOTH the cmake `--target` list AND the
  staging list in `scripts/build-native-dev.ps1`. Same-change fix: that script no longer
  aborts after a FRESH zoom-SDK stage (`$LASTEXITCODE` was null → treated as failure).
