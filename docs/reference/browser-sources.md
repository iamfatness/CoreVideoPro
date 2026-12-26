# Browser sources (BR-1, 2026-07-13 — render-only URL sources)

> **Current (2026-12-25):** this is the shipping WebView2 host. The Program-clocked CEF host that replaces it is planned
> ([#1571](https://github.com/iamfatness/CoreVideoPro/issues/1571) lane 1; spike passed, Task 1 in progress), not shipped.

_Moved verbatim from `CLAUDE.md` (#737). Paths are relative to the repo root._

`docs/capture-sources-spec.md` §4 status block has the full shape. The short version:

- **One `corevideo-browser-host.exe` per source** (`native/browser-host/`, the
  zoom-engine isolation pattern — page content never runs in the core). It renders the
  URL in a windowed WebView2 controller inside a borderless WS_EX_TOOLWINDOW positioned
  OFF the virtual desktop, **WGC-self-captures its own window**, and publishes BGRA into
  a `Local\CoreVideoPro.browser.<pid>.<n>` seqlock SHM (`BrowserSourceShm.h` — same
  layout as the WinUI capture bridge). **Real alpha survives** (rig-verified: transparent
  page regions arrive premultiplied alpha=0), so graphics tools key over program.
- **Two non-obvious host requirements:** Chromium marks offscreen windows occluded and
  throttles rAF to ~1fps — the host passes
  `--disable-features=CalculateNativeWinOcclusion` (+ background-throttling off), which
  is what makes offscreen rendering sustain ~28fps; and the window must be per-monitor
  DPI-aware with `RasterizationScale` pinned to 1.0 or CSS pixels ≠ frame pixels.
- **Core side:** `BrowserSourceHostAdapter` (owned directly by MediaCore, not in
  ModuleSet) — commands `browser-add {url,width,height,fps}` / `browser-remove` /
  `browser-reload {browserId}`; frames keyed `capture:browser:<n>` merge into the
  capture stream, sources enumerate as capture devices (vendor "browser"), health in the
  snapshot `browserSources` node. Supervision mirrors `CaptureReaderStallPolicy`:
  host death → LOUD stderr + last frame held 2 s → slate, respawn with 5→10→20→40→60 s
  backoff, **give up after 5 consecutive failures** (operator reload resets). Spawns run
  on the adapter's supervisor thread, never under `coreMutex`. URLs are validated (no
  quotes/whitespace/control chars; http(s)/file/data only) because they ride a
  CreateProcessA command line. Host stdin is the control pipe: `reload\n`, EOF = quit
  (no orphan hosts).
- **Shell:** Sources tab "Add browser source" (URL + preset), Browser group in the
  unified picker (`ShowInputKind.Browser` is capture-class everywhere), control API
  `browser.add` / `browser.remove` / `browser.reload`.
- **WebView2 SDK is VENDORED** at `third_party/webview2/` (NuGet 1.0.3800.47, BSD-style
  license, static loader — provenance in its README). The evergreen **Runtime** is
  probed at host startup and missing-runtime fails loudly (exit 3).
- **CEF is pinned alongside (OGraf lane 1, #1571; WebView2 still renders until Task 4).**
  `native/cmake/CoreVideoCef.cmake` fetches the CEF 150 Standard Distribution by URL + SHA-256
  (`COREVIDEO_CEF_ARCHIVE` / `FETCHCONTENT_SOURCE_DIR_CVP_CEF` for offline builds; a version check
  guards the override), builds `libcef_dll_wrapper` with the project runtime (`/MD`), delay-loads
  `libcef.dll`, and stages the runtime (en-US locale only) beside the exe and in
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
- **Self-test / render proof without the app:** run the host standalone —
  `corevideo-browser-host.exe --url <url> --width 640 --height 360 --fps 30
  --dump-bmp out.bmp --dump-after-ms 8000 --exit-after-ms 10000` prints machine-checkable
  pixel stats (mean BGRA + samples) and a capture-fps line every 5 s.
- **Known BR-1 limits:** per-frame CPU copy on the render tick (same cost as one bridge
  capture device; BR-1.5 = keyed-mutex shared texture), no page audio (BR-3), no
  interactivity/zoom/custom CSS (BR-2), navigation is unrestricted (popups/downloads are
  blocked). Static pages deliver ~0 fps by design (WGC fires on change; the core
  re-serves the held frame).
- **Frame ring contract (OGraf lane 1, #1571; spec `2026-12-24-ograf-cef-design.md`
  §8.2).** `native/src/modules/BrowserFrameRing.h` (header-only, tests
  `native/tests/BrowserFrameRingTest.cpp`) defines what the CEF host and the core will
  share. Nothing uses it yet: the host and the core adapter still run the BGRA SHM above
  until lane 1 Tasks 4–5 land.
  - **Names, per host generation:** `Local\CoreVideoPro.browser.<corePid>.<n>.<gen>.tex<k>`
    (k = 0..2, keyed-mutex BGRA textures), `.ctl` (control block mapping), `.bell`
    (begin-frame doorbell event). A respawn or resize gets a new `<gen>`, so a stale or
    old-size ring is never opened. These extend the BR-1 SHM name, so they never equal it.
  - **Control block:** 64 bytes, every offset pinned by `static_assert`
    (magic `CVBR`, version 1, width, height, generation, atomic `requestedSlot` /
    `requestedTime100ns` written by the core, atomic `seq`, then `latest = {beginSlot,
    outcome, ringIndex}`). The atomics are asserted lock-free so they work across two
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
