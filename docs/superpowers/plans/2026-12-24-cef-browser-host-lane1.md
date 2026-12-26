# Program-clocked CEF browser host (OGraf lanes 0–1) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the Windows WebView2 browser host with an off-screen CEF host. Each Program tick drives
one frame, and the frame reaches the compositor as a GPU texture, so every browser source and Web page row
runs at 60 fps on the Program clock.

**Architecture:**
- The core signals a begin-frame doorbell for each live host in the `CapturePoll` tick phase.
- The host calls `SendExternalBeginFrame`, copies CEF's `OnAcceleratedPaint` texture GPU to GPU into a ring
  of 3 named keyed-mutex NT-handle textures, and publishes a per-frame outcome in a small shared control
  block.
- The core opens the ring once per host generation and samples the newest frame for slot ≤ N−1 as
  `VideoFrame::gpuPixels`.

**Tech Stack:** C++20, D3D11 (`ID3D11Device1::OpenSharedResourceByName`, `IDXGIKeyedMutex`), CEF binary
distribution (version pinned by Task 0), CMake `FetchContent`, GoogleTest, NSIS packaging.

**Spec:** `docs/superpowers/specs/2026-12-24-ograf-cef-design.md` (approved 2026-12-24). This plan covers
§11 steps 0 and 1, and the build and notices parts of §8.8. The OGraf renderer (§8.3–§8.5), the two
control surfaces (§8.6, §8.7) and release packaging (§8.8 size gate, runbook) get their own plans after
this lands. They depend on what the spike measures.

## Global Constraints

- Windows 10/11 x64 only. The Mac keeps `native/browser-host/main-macos.mm` (WKWebView) untouched.
- The executable keeps its name, `corevideo-browser-host.exe` (spec §8.1).
- No HTML frame reaches Program through the CPU on the render tick (spec §4).
- Frame timing follows the Program clock, never the monitor or the Windows compositor (spec §4).
- No WebView2 left in the Windows app when this lane merges (spec §4, §8.8).
- Page content never runs in the core process. Nothing on the render tick waits on a host (spec §4, §8.2).
- Supervision is unchanged: `BrowserHostRestartPolicy` 5→10→20→40→60 s, give up after 5, last frame held
  2 s then slate, operator reload resets (spec §8.1).
- Ring depth is 3. The sample at tick N+1 takes the newest outcome for slot ≤ N, a one-frame (16.7 ms)
  cushion (spec §8.2).
- Browser sources keep unrestricted top-level navigation, including `file:` / `data:` URLs. Popups,
  downloads, permission prompts and devtools are blocked. The Chromium sandbox is on (spec §8.1).
- Profile and cache live under `%LOCALAPPDATA%\CoreVideoPro\browser-host` (the existing path, so the test
  isolation rules in `graphics-playout.md` still hold).
- Adapter mismatch is a loud start failure, never a CPU fallback (spec §8.1).
- Merge as we go: each task is its own PR to `main`, merged before the next starts. Mac CI is advisory.
- No explanatory UI copy. Status and errors only.

## Review Focus

1. **The host is alive but wedged** (no outcomes, process still running). Expected: frames are counted
   late, the last frame holds 2 s, then the slate shows and the host is killed and restarted like a dead
   one. Test in Task 5: `BrowserRing.WedgedHostIsTreatedAsDeadAfterTwoSeconds`.
2. **The page stops animating** (a static slide). Expected: *no change* outcomes, counted held and not
   late, and the same texture re-served. Test in Task 2: `BrowserRing.NoChangeIsHeldNotLate`.
3. **Hybrid-GPU machine, where CEF's GPU process lands on the other adapter.** Expected: the host exits
   with a named adapter-mismatch error, health `failed` with `lastError` saying so, and never a CPU
   path. Test in Task 3: `D3DSharedTextureImport.RefusesTextureFromAnotherAdapter`.
4. **A source re-added at a new size, or a host respawned, while the core still holds the old ring.**
   Expected: generation-suffixed names, so the core never opens a stale texture and never samples an
   old-size frame. Test in Task 5: `BrowserRing.RespawnOpensOnlyTheNewGeneration`.
5. **GPU device removed in the host** (driver reset). Expected: the host rebuilds its ring under a new
   generation, the gap is counted, and the core reopens. Test in Task 4 rig script:
   `scripts/qa/browser-host-selftest.ps1 -DeviceRemoved`.

---

### Task 0: Spike — CEF off-screen at Program clock (throwaway, evidence only)

**Files:**
- Create (throwaway branch `spike/cef-osr`, never merged): `D:\dev\cvp-cef-spike\` minimal CEF OSR app.
- Create (merged): `docs/qa/2026-12-cef-osr-spike.md`.

**Interfaces:**
- Produces: the pinned CEF version and its SHA-256, the exact `OnAcceleratedPaint` handle type in that
  version, the Chromium switch that selects the GPU adapter, and the measured numbers below. Tasks 1, 3
  and 4 use these.

- [ ] **Step 1:** Pick the latest CEF stable Windows x64 "Standard Distribution". Record the version
  string and SHA-256.
- [ ] **Step 2:** Build a windowless browser with `shared_texture_enabled = true`,
  `external_begin_frame_enabled = true` and a transparent background. Drive `SendExternalBeginFrame` from
  a 16 666 µs anchored timer. Load a page that draws its `requestAnimationFrame` count as pixels.
- [ ] **Step 3:** In `OnAcceleratedPaint`, copy GPU to GPU into a named keyed-mutex NT texture. Open it by
  name from a second process on a D3D11 device and read the counter back.
- [ ] **Step 4:** Measure on the owner's RTX 4090 box. Record each in the QA note:
  - 10 min at 1080p60, 1 browser: begin → paint latency p50/p99/p99.9 and paints per begin frame;
  - the same at 4 browsers;
  - the largest number of 3840x2160 browsers that holds 60 fps;
  - per-host private memory;
  - the adapter-selection switch working on the box;
  - the CEF runtime directory size, and that directory compressed with LZMA (the installer estimate).
- [ ] **Step 5:** Gate. The spike passes only with **zero late paints over 10 min at 1080p60 with 1 and 4
  browsers**, where late means p99.9 begin → paint > 12 ms. If it fails, stop and report to the owner. Do
  not start Task 1.
- [ ] **Step 6:** Commit the QA note on its own docs PR and merge it.

```bash
git add docs/qa/2026-12-cef-osr-spike.md
git commit -m "docs(qa): CEF off-screen Program-clock spike results (OGraf lane 0)"
```

**Spike result (2026-12-25, `docs/qa/2026-12-cef-osr-spike.md`).** CEF `150.0.26+g3457369+chromium-150.0.7871.323`.
Every begin frame painted exactly once and the consumer saw every counter in order, at 1080p60 with 1
and 4 browsers for 10 min. p99.9 begin → paint was ≤ 5.8 ms, and 4 × 4K60 held. Under Step 5's wording
(p99.9 > 12 ms) the gate passes. Two single paints took 14.3/14.5 ms in the 4-browser run: inside the
frame, nothing dropped. Owner ruling 2026-12-25: the gate passed; ship en-US Chromium locales only;
`--disable-component-update` is mandatory. Findings that
Tasks 1, 4 and 5 must carry:

- **`--disable-component-update` is required.** Without it, the component updater stalls the browser UI
  thread 45–90 ms once, 6–8 min after launch, dropping 4–5 frames on every browser in the host.
- **Never `--disable-frame-rate-limit`:** it breaks one-paint-per-begin-frame.
- **Handle:** `OnAcceleratedPaint` gives an NT handle (`cef_shared_texture_handle_t`), BGRA, with no keyed
  mutex, valid only inside the callback. Open it with `OpenSharedResource1` and copy it into the ring
  (≤ 2.1 ms p99.9).
- **Adapter:** `--use-adapter-luid=<HighPart>,<LowPart>` in decimal. It works, but it fails silently: an
  unknown LUID falls back to the default GPU, the software adapter gives software paints only, and hex
  stops the GPU process. The host must verify the adapter itself: a cross-adapter open fails with
  `0x80070057`, and any software paint counts as a mismatch (exit 7; Task 4 moved it off 4, which the
  Windows host already used and the Mac host uses).
- **Startup:** settle 3 s after browser creation before counting frames. Before that, one frame was
  always skipped about 4 s in.
- **Memory:** 311 MB Private Bytes for one 1080p host; each extra browser in a host adds about 80 MB at
  1080p and about 190 MB at 4K. Browsers sharing a host share its UI-thread stalls, so keep one host per
  target (spec §8.1).
- **Size:** 405.8 MB installed, 125.0 MB LZMA (355.5 / 116.8 MB with en-US locales only). This is slightly
  above the 90–120 MB estimate; ship en-US only.
- **Unproven:** the Chromium sandbox (CEF 150 needs its sandbox launcher layout; Task 4 builds it and the
  rig run in Task 8 must use it), a real second GPU, and a page that stops animating.

---

### Task 1: Pinned CEF dependency and build target

**Files:**
- Create: `native/cmake/CoreVideoCef.cmake`
- Modify: `native/CMakeLists.txt:133` (option text), `:628-650` (Windows browser-host target)
- Modify: `scripts/build-native-dev.ps1:97,183` (build and stage the CEF runtime files beside the exe)
- Modify: `.github/workflows/ci.yml` (cache the CEF archive; build with `COREVIDEO_WITH_BROWSER_HOST=ON`
  on the Windows job)

**Interfaces:**
- Produces: CMake target `cvp_cef` (an interface target: include dirs, `libcef.lib`,
  `libcef_dll_wrapper`) and the variable `COREVIDEO_CEF_RUNTIME_DIR` (the Release/Resources files to
  stage).

- [ ] **Step 1:** Add `FetchContent_Declare(cvp_cef URL <spike URL> URL_HASH SHA256=<spike hash>)`. Use
  the header comment style of `CoreVideoWebRtc.cmake` (pinned, offline override via
  `FETCHCONTENT_SOURCE_DIR_CVP_CEF`). Build `libcef_dll_wrapper` with the project's MSVC runtime (`/MD`; CEF's
  default is `/MT`). Stage only the en-US locale.
- [ ] **Step 2:** Make the Windows `corevideo-browser-host` target also link `cvp_cef`. Keep
  `third_party/webview2` linked; Task 4 removes the WebView2 code and Task 7 removes the SDK. Embed the
  CEF manifest (`compatibility.manifest`) and copy `COREVIDEO_CEF_RUNTIME_DIR` beside the exe as a
  post-build step.
- [ ] **Step 3:** Add a `--version` flag to the host that prints `cef <version>` and exits 0. It needs no
  GPU.
- [ ] **Step 4:** Verify.
  Run: `pwsh scripts/build-native-dev.ps1` then `dist\native-dev\corevideo-browser-host.exe --version`
  Expected: `cef <pinned version>`, exit 0.
- [ ] **Step 5:** Commit and open the PR. Real runs still use the WebView2 code path, unchanged, until
  Task 4 replaces it.

```bash
git commit -m "build: pin CEF and build the Windows browser host against it (OGraf lane 1)"
```

---

### Task 2: Frame ring control block and sampling rule

**Files:**
- Create: `native/src/modules/BrowserFrameRing.h` (header-only, POD layout + pure functions)
- Test: `native/tests/BrowserFrameRingTest.cpp` (register in `native/CMakeLists.txt` test list near
  `tests/BrowserSourceTest.cpp`)

**Interfaces:**
- Produces:
  ```cpp
  namespace corevideo::modules::browserring {
  constexpr int kRingDepth = 3;
  enum class Outcome : uint32_t { None = 0, Painted = 1, NoChange = 2 };
  struct Entry { uint64_t beginSlot; Outcome outcome; uint32_t ringIndex; };   // ringIndex valid for Painted
  struct ControlBlock {            // shared memory, name "Local\CoreVideoPro.browser.<pid>.<n>.<gen>.ctl"
    uint32_t magic, version, width, height;
    uint64_t generation;
    std::atomic<uint64_t> requestedSlot;     // core writes; host reads after the doorbell event
    std::atomic<int64_t>  requestedTime100ns;
    std::atomic<uint32_t> seq;               // seqlock over `latest`
    Entry latest;                            // newest outcome the host published
  };
  std::string textureName(uint32_t corePid, uint32_t ordinal, uint64_t generation, int ringIndex);
  std::string controlName(uint32_t corePid, uint32_t ordinal, uint64_t generation);
  std::string doorbellName(uint32_t corePid, uint32_t ordinal, uint64_t generation);
  enum class SampleKind { Fresh, Held, Late };
  struct Sample { SampleKind kind; int ringIndex; };   // ringIndex = texture to show (-1 if none yet)
  // tickSlot = the Program slot being rendered now; the frame wanted is for tickSlot-1.
  Sample selectForTick(const Entry& latest, uint64_t tickSlot, int lastShownRingIndex);
  bool readLatest(const ControlBlock&, Entry& out);   // seqlock read; false on torn
  void publish(ControlBlock&, const Entry&);           // host side
  }
  ```

- [ ] **Step 1:** Write the failing tests.

```cpp
TEST(BrowserRing, PaintedForPreviousSlotIsFresh) {
  auto s = browserring::selectForTick({41, Outcome::Painted, 2}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Fresh); EXPECT_EQ(s.ringIndex, 2);
}
TEST(BrowserRing, NoChangeIsHeldNotLate) {
  auto s = browserring::selectForTick({41, Outcome::NoChange, 0}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Held); EXPECT_EQ(s.ringIndex, 1);
}
TEST(BrowserRing, OutcomeOlderThanPreviousSlotIsLate) {
  auto s = browserring::selectForTick({39, Outcome::Painted, 0}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Late); EXPECT_EQ(s.ringIndex, 1);   // keep showing last
}
TEST(BrowserRing, OutcomeNewerThanPreviousSlotIsNeverShownEarly) {
  auto s = browserring::selectForTick({42, Outcome::Painted, 0}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Late);   // slot 42's frame belongs to tick 43
}
TEST(BrowserRing, TornReadIsRejected) { /* seq odd -> readLatest false */ }
TEST(BrowserRing, NamesCarryGeneration) {
  EXPECT_EQ(browserring::textureName(100, 2, 7, 1), "Local\\CoreVideoPro.browser.100.2.7.tex1");
}
```

- [ ] **Step 2:** Run and confirm failure.
  Run: `ctest --test-dir build/native -R BrowserRing --output-on-failure`
  Expected: FAIL (header missing).
- [ ] **Step 3:** Implement `BrowserFrameRing.h`. `readLatest` / `publish` use the same seqlock
  discipline as `BrowserSourceShm.h` (odd seq while writing, acquire/release). A wanted slot of
  `tickSlot - 1` with outcome `None` counts as Late.
- [ ] **Step 4:** Run and confirm pass. Same command. Expected: PASS.
- [ ] **Step 5:** Commit and PR.

```bash
git commit -m "feat(browser): frame ring control block and Program-slot sampling rule (OGraf lane 1)"
```

---

### Task 3: Cross-process shared texture import in the core

**Files:**
- Create: `native/src/modules/D3DSharedTextureImport.h`, `native/src/modules/D3DSharedTextureImport.cpp`
- Test: `native/tests/D3DSharedTextureImportTest.cpp`

**Interfaces:**
- Consumes: `GpuVideoFrame` (`modules/GpuVideoFrame.h`), `D3DVideoImage` view conventions
  (`modules/D3DVideoFrame.h:59`).
- Produces:
  ```cpp
  class ImportedBgraTexture final : public GpuVideoFrame {   // backend D3D11Bgra
   public:
    static std::shared_ptr<ImportedBgraTexture> open(ID3D11Device1* device, const std::wstring& name,
                                                     LUID expectedAdapter, std::string& error);
    // Acquire with 0 ms timeout; false = producer holds it (caller treats as Held).
    bool acquire(); void release();
    ID3D11ShaderResourceView* srv() const;
  };
  ```

- [ ] **Step 1:** Write the failing tests. They use a WARP device pair in one process, the same approach
  as the existing D3D tests.

```cpp
TEST(D3DSharedTextureImport, OpensNamedKeyedMutexTextureAndReadsPixels) { /* producer creates
  DXGI_SHARE_HANDLE NT + KEYEDMUTEX BGRA 64x64 filled 0x80402010, CreateSharedHandle(name);
  consumer open() -> acquire() -> copy to staging -> first pixel == 0x80402010 */ }
TEST(D3DSharedTextureImport, AcquireTimesOutWithoutBlockingWhileProducerHoldsIt) { /* producer
  AcquireSync(0) held; after one warm-up acquire/release, consumer acquire() returns false in < 50 ms
  (a real wait would block until release; 50 ms, not 2 ms, so a loaded CI runner cannot flake it) */ }
TEST(D3DSharedTextureImport, RefusesTextureFromAnotherAdapter) { /* expectedAdapter = {1,1};
  open() returns null; error == "browser texture adapter mismatch". Also a WARP texture opened on a
  hardware device with its own LUID: open() fails "browser texture open failed: open 0x80070057" and
  existsOnAnotherAdapter() is true ([SKIPPED] without a hardware adapter) */ }
TEST(D3DSharedTextureImport, MissingNameFailsLoudly) { /* error starts "browser texture open failed";
  open() never runs the cross-adapter diagnosis */ }
```

As built: key 0 on both sides of the keyed mutex (mutual exclusion; freshness comes from the control
block), read-only open, and `OpenSharedResourceByName` returns `E_INVALIDARG` for both a missing name and
a cross-adapter texture, so the slow diagnosis `existsOnAnotherAdapter()` is separate from `open()`.

- [ ] **Step 2:** Run and confirm failure.
  Run: `ctest --test-dir build/native -R D3DSharedTextureImport --output-on-failure`
  Expected: FAIL.
- [ ] **Step 3:** Implement with `ID3D11Device1::OpenSharedResourceByName(name, DXGI_SHARED_RESOURCE_READ,
  ...)`. Compare the opened resource's adapter (via `IDXGIDevice::GetAdapter` desc LUID) with
  `expectedAdapter`. Copy the error strings exactly as written in the tests.
- [ ] **Step 4:** Run and confirm pass. Expected: PASS.
- [ ] **Step 5:** Commit and PR.

```bash
git commit -m "feat(d3d): import named keyed-mutex textures from another process (OGraf lane 1)"
```

---

### Task 4: The CEF host

**Files:**
- Replace: `native/browser-host/main.cpp`. It becomes CLI + process entry only.
- Create:
  - `native/browser-host/cef/HostOptions.h`: header-only parsing, unit-tested.
  - `native/browser-host/cef/CefHostApp.{h,cpp}`: `CefApp`, command-line switches, settings.
  - `native/browser-host/cef/OsrClient.{h,cpp}`: `CefClient` / `CefRenderHandler` /
    `CefLifeSpanHandler` / `CefRequestHandler` / `CefDownloadHandler`.
  - `native/browser-host/cef/FrameRingWriter.{h,cpp}`: the ring textures, the control block and the
    doorbell thread.
  - `native/browser-host/cef/ControlPipe.{h,cpp}`: stdin lines, kept for `reload` / `quit` and EOF
    (enough for browser sources; the framed duplex channel arrives with the OGraf plan).
- Create: `scripts/qa/browser-host-selftest.ps1`
- Test: `native/tests/BrowserSourceTest.cpp` (add `HostOptions` tests)

**Interfaces:**
- Consumes: `browserring::*` (Task 2), the pinned CEF version and adapter switch (Task 0).
- Produces: host CLI
  `--url <u> --width <w> --height <h> --core-pid <pid> --ordinal <n> --generation <g> --adapter-luid <hi:lo>`,
  with self-test flags `--free-run-fps <f> --dump-bmp <path> --dump-after-ms <ms> --exit-after-ms <ms>`.
  Exit codes (as built, `src/modules/BrowserHostExitMessage.h`): 0 ok; 1 bad arguments / start
  failure; 2 renderer crash (unchanged); 3 CEF runtime files missing (was WebView2 runtime missing);
  4 frame output not created (was BGRA SHM not created); 5 profile folder refused (unchanged);
  7 adapter mismatch; 8 device removed. 6 stays free (the Mac host plan reserves it).

- [ ] **Step 1:** Write the failing `HostOptions` tests.
  - `HostOptions.ParsesClockedArgs`: every field set.
  - `HostOptions.RejectsMissingGeneration`.
  - `HostOptions.RejectsSizeOutside16To4096`.
  - `HostOptions.FreeRunOnlyWithSelfTest`: `--free-run-fps` without `--dump-bmp` → error
    "free-run is self-test only".
- [ ] **Step 2:** Run and confirm failure.
  Run: `ctest --test-dir build/native -R HostOptions`
  Expected: FAIL.
- [ ] **Step 3:** Implement the host.
  - **Settings:** `windowless_rendering_enabled`, `no_sandbox = false`, `root_cache_path` and
    `cache_path` under `%LOCALAPPDATA%\CoreVideoPro\browser-host` (honouring the
    `WEBVIEW2_USER_DATA_FOLDER`-style override the isolation rules use: rename to
    `COREVIDEO_BROWSER_PROFILE_DIR` and update `OwnerDataGuardTests`). Apply the adapter switch from Task
    0, `shared_texture_enabled`, `external_begin_frame_enabled`, background ARGB 0, device scale 1.0.
  - **Handlers:**
    - `OnBeforePopup` → cancel.
    - `OnBeforeDownload` → cancel.
    - permission requests → deny.
    - devtools → disabled.
    - `OnRenderProcessTerminated` → exit 2.
  - **Doorbell thread:** waits on the event, reads `requestedSlot`, and posts `SendExternalBeginFrame` to
    the CEF UI thread.
  - **Paint:** `OnAcceleratedPaint` copies into ring slot `(k+1) % 3` under its keyed mutex, then
    `publish({slot, Painted, k})`.
  - **No paint:** if no paint arrives before the next doorbell, publish `{slot, NoChange, last}`.
  - **Device removed:** recreate the textures under `generation + 1`, print
    `browser-host: device removed, new generation <g>` on stderr, and exit 8 so the core respawns with
    the new generation. Respawn is simpler than live re-negotiation and has the same effect.
- [ ] **Step 4:** Run the unit tests and confirm pass. Same command. Expected: PASS.
- [ ] **Step 5:** Write `scripts/qa/browser-host-selftest.ps1`.
  - It runs the host with `--free-run-fps 60` against `scripts/qa/assets/frame-counter.html` (Task 7's
    page) and `--dump-bmp`, and asserts the counter pixel advanced.
  - `-DeviceRemoved` triggers `ID3D11Device5`-style removal through the test hook
    `COREVIDEO_BROWSER_TEST_REMOVE_DEVICE_AFTER_MS` and asserts exit 8 with the stderr line.
  - Run on the rig. Expected: `SELFTEST PASS` twice.
- [ ] **Step 6:** Commit and PR. WebView2 code is deleted from `main.cpp` here. The core adapter still
  reads the old BGRA SHM until Task 5, so in this PR the Windows host also writes one BGRA copy to
  `BrowserSourceShm` when `--shm` is given. Task 5 deletes that bridge in the same lane, before any
  release.

```bash
git commit -m "feat(browser-host): CEF off-screen host with Program-clocked frame ring (OGraf lane 1)"
```

**As built (Task 4, 2026-12-25).** Differences from the steps above, and what Task 5 must carry:

- **No paint = a 12 ms deadline, not "before the next doorbell".** The core samples slot N at tick N+1
  *before* it rings slot N+1 (the Task 2 ordering rule), so a NoChange published at the next doorbell
  would always arrive after the sample and every static-page tick would read Late. The host publishes
  `{slot, NoChange, last}` when no paint arrives within `FrameRingWriter::kPaintDeadlineMs` = 12 ms of
  the begin frame (spike p99.9 begin → paint ≤ 5.8 ms). A later paint still publishes Painted and is
  counted `latePaints`; since the core may already have read NoChange for that slot, the next unpainted
  slot republishes `{slot, Painted, last}` (`repeats`), so a page that stops right after a late paint
  still shows its final frame (self-test `-LatePaint`). A lost paint (keyed mutex contention, size,
  open failure) publishes None, invalidates the view every begin frame, and unpainted slots stay None
  until CEF paints again. Nothing is published before the first paint. Task 5: `Held` keeps the shown
  texture and ignores `ringIndex`, which is why the host repeats Painted rather than relying on NoChange.
- **Steady flag.** The control block's reserved word is now atomic `hostFlags`; the host sets
  `kHostSteady` 3 s after browser creation once it has painted (spike settle). Task 5: keep the source
  "starting" and do not count Late until the flag is set; never sleep the core for it.
- **Keyed mutex.** Key 0 both sides (Task 3); the host tries `(k+1)%3` and `(k+2)%3` with a 0 ms
  acquire, then one 4 ms acquire, and publishes `Outcome::None` for a paint it cannot place.
- **Device removed** exits 8 after printing the line; it does not recreate textures first (the respawn
  builds them). The test hook simulates the removal reason: no D3D11 call removes a device on demand.
- **Profile per origin.** Chromium's process singleton refuses two CEF processes on one
  `root_cache_path`, so each host takes `<profile>\cef\<host>-<hash8>` keyed by the URL's origin
  (`-2`..`-8` when that origin is already open; a ninth is exit 1), named mutex while running, pruned
  after 30 days unused. The review asked for the core's `--ordinal`; ordinals are reassigned every
  core run and the BR-1 spawn line has none, so an origin key is what keeps one site's cookies away
  from another page across restarts.
- **Exit 0x80000003.** CEF's bootstrap ends with a FATAL check (STATUS_BREAKPOINT) when
  `corevideo-browser-host.dll` is missing; mapped in `BrowserHostExitMessage.h`. `CefInitialize`
  failure is exit 1, not 3 (the runtime check already passed).
- **GPU-less machines.** Any software `OnPaint` is exit 7, so a machine with no hardware adapter
  (the Azure acceptance VM) gets no browser sources. Loud, by spec §8.1.
- **Sandbox on** via CEF's console bootstrap: `corevideo-browser-host.exe` is `bootstrapc.exe` and the
  host is `corevideo-browser-host.dll`. Task 7 must ship both and the CEF runtime, and must check
  whether the install folder needs CEF's LPAC ACL (`icacls <dir> /grant *S-1-15-2-2:(OI)(CI)(RX)`,
  `SET_LPAC_ACLS` in CEF's cmake); the dev build ran without it (see the Task 4 PR).
- **BGRA bridge.** The host still accepts the BR-1 spawn line (`--fps --shm`, no ring arguments) and
  clocks itself at `--fps`; Task 5 switches `spawnHost` to the ring arguments and deletes the bridge
  (`FrameRingWriter::Bridge`, `HostOptions` `shm`/`fps`, the `--fps` clock).

---

### Task 5: Core adapter on the frame ring, begin-frame tick phase

**Files:**
- Modify: `native/src/modules/BrowserSourceHostAdapter.{h,cpp}`. The Windows path uses the ring;
  `#else` (POSIX/Mac) keeps the SHM + `CpuReader` path unchanged.
- Modify: `native/src/core/MediaCore.cpp:6440-6470` (CapturePoll phase) and the `renderSyntheticTick`
  signature to carry the slot index from `renderDisplayTick` (`MediaCore.cpp:6226-6241`).
- Modify: `native/src/modules/BrowserSourceHostAdapter.cpp:632-738` (`spawnHost` args).
- Delete: the Task 4 `--shm` bridge in the host.
- Test: `native/tests/BrowserSourceTest.cpp`

**Interfaces:**
- Consumes: Tasks 2, 3 and 4.
- Produces:
  ```cpp
  // Never blocks: writes requestedSlot/time and SetEvent for each live host.
  void BrowserSourceHostAdapter::beginFrame(uint64_t programSlot, int64_t presentationTime100ns);
  // Windows: emits VideoFrame{participantId "capture:browser:<n>", gpuPixels = ImportedBgraTexture}.
  std::vector<VideoFrame> pollVideoFrames(int64_t timestampMs, uint64_t programSlot);
  ```
  It also adds `framesPainted`, `framesHeld`, `framesLate`, `generation` and `adapterLuid` to
  `BrowserSourceTelemetry`.

- [x] **Step 1:** Write the failing tests. They use an in-process fake host: a test helper that creates
  the control block, doorbell and WARP ring textures under the names the adapter expects, with
  `COREVIDEO_BROWSER_HOST_PATH` pointed at a nonexistent exe so no real host starts.
  - `BrowserRing.AdapterEmitsGpuFrameForPreviousSlot`: the fake publishes `{41, Painted, 2}`.
    `pollVideoFrames(t, 42)` returns one frame with `hasGpuPixels()` and no CPU pixels.
  - `BrowserRing.BeginFrameNeverBlocks`: 1000 calls take < 1 ms total with the fake host stalled.
  - `BrowserRing.WedgedHostIsTreatedAsDeadAfterTwoSeconds`: no outcomes for 2 s → health `failed`,
    `lastError == "browser host stopped producing frames"`, a restart is scheduled, and the frame stops
    being emitted after the 2 s hold.
  - `BrowserRing.RespawnOpensOnlyTheNewGeneration`: generation 7 textures exist, the host respawns as
    8, and the adapter opens only the `.8.` names and never samples generation 7.
  - `BrowserRing.CountersSplitPaintedHeldLate`: a scripted outcome sequence gives the exact counts.
  - `MediaCoreBrowser.BeginFrameCalledOncePerDisplayTickWithIncreasingSlot`.
  - The existing BR-1 supervision tests (restart policy, validation, nonexistent exe → loud failure)
    stay green unchanged.
- [x] **Step 2:** Run and confirm failure.
  Run: `ctest --test-dir build/native -R "BrowserRing|MediaCoreBrowser|BrowserSource" --output-on-failure`
  Expected: the new tests FAIL; the old tests PASS.
- [x] **Step 3:** Implement.
  - **Spawn:** pass the Task 4 CLI with the core's render adapter LUID.
  - **Open:** after spawn, open the control block and the 3 textures by name with Task 3's `open`.
    Retry for at most 2 s on the supervisor thread, never on the render thread. Open on the
    compositor's own D3D11 device (`ImportedBgraTexture` has one SRV, for the device that opened it).
  - **Adapter diagnosis:** if the retry window ends with `open 0x80070057`, call
    `ImportedBgraTexture::existsOnAnotherAdapter(name, renderLuid)` **once**: true →
    `lastError "browser texture adapter mismatch"`, no restart; false → the open-failed error. Never per
    retry or per tick: it creates a D3D11 device on every other adapter.
  - **Compositor:** `D3D11CompositorAdapter` accepts only `D3DVideoImage` / `D3DI420VideoImage`
    (`dynamic_pointer_cast` + `view(consumerId)` in program admission and `acquireSourceTex`). Teach
    both this type (or wrap it), or the frame is refused as incompatible. `ImportedBgraTexture` is
    mutable and render-thread-owned: `acquire()` before sampling, `release()` after the pass, on the
    render thread, before the last reference can drop.
  - **Abandoned key:** `lastAcquireResult() == WAIT_ABANDONED` → reopen the ring at once; do not wait
    for the 2 s wedge rule.
  - **Tick:** in CapturePoll, call `pollVideoFrames(t, slot)` (which samples the outcome for `slot - 1`)
    **before** `beginFrame(slot, time)`. The control block holds only the newest outcome, so ringing first
    lets a fast host overwrite slot `N-1` with `N` and the tick reads Late (Task 2 review). Test:
    `BrowserRing.SamplesBeforeRingingSoAFastHostNeverStealsTheTick`.
  - **Select:** `selectForTick` picks the texture. `acquire()` returning false counts as Held.
  - **Wedge rule:** 2 s with no new outcome → treat the host as dead.
  - **Exit codes:** 7 → `lastError "browser texture adapter mismatch"` with no restart (it can't heal;
    Task 4 already made 7 permanent in `isPermanentBrowserHostExit`); 8 → restart immediately (device
    removed; Task 4 left the normal backoff, Task 5 adds the immediate restart).
- [x] **Step 4:** Run and confirm pass. Same command. Expected: PASS, including the unchanged BR-1
  tests.
- [x] **Step 5:** Commit and PR.

```bash
git commit -m "feat(browser): core samples the CEF frame ring on the Program clock (OGraf lane 1)"
```

**As built (Task 5, 2026-12-26).** Differences from the steps above, and what Tasks 6-8 must carry:

- **The compositor samples a copy, not the ring texture.** `modules/BrowserFrameRingReader.{h,cpp}` opens
  the ring on the compositor's own device (`ICompositor::programVideoConsumer()`, the D3D11 compositor's
  `gpuConsumer_`). On Fresh the render thread `acquire()`s (0 ms) the ring texture, `CopyResource`s it on
  the compositor's immediate context into one of 4 core-owned BGRA textures, and `release()`s it at once.
  The frame's `gpuPixels` is that copy as a `D3DVideoImage` with a view for the compositor's consumer, so
  Program admission and `acquireSourceTex` take it with no compositor change and no upload (the real-host
  test asserts `sourceTexStats` uploads 0). Sampling in place would hold the host's key across admission's
  per-source "held" cache and the read leases (several ticks), starving the host, or release it while a
  GPU read is in flight. A copy target is reused only at `use_count() == 1`. Cost: one GPU copy per fresh
  frame (8 MB at 1080p), no CPU. The isolated monitor renderer gets a `D3DVideoFramePool(monitor)` copy
  as `monitorGpuPixels`, published when its GPU copy completes (a tick later); the supervisor builds that
  pool on a consumer change and the render thread re-copies the shown picture into it even on Held
  ticks (a static page reaches a late monitor). A fresh frame the core cannot place counts
  `framesDropped`, never Held (review: a counted hold passes the release gate).
- **No compositor device, no browser sources.** `programVideoConsumer()` is null without GPU ingress
  (`COREVIDEO_CPU_SOURCE_PREPARATION=0` without `COREVIDEO_GPU_CAPTURE=1`, software, Metal). Every
  browser source then fails at once (permanent) with "Browser sources need the D3D11 compositor's GPU
  device"; production has it (CPU preparation is on by default).
- **Slots.** `MediaCore::nextBrowserProgramSlot`: the Program content slot + 1 (the host ignores 0),
  strictly increasing across cadence re-anchors and slot-less direct ticks. `renderSyntheticTick` takes
  the slot from `renderDisplayTick`. Every tick: `pollVideoFrames(t, slot)` then `beginFrame(slot, t100ns)`.
- **Generations** are per source, from 1, one per launch (failed launches included). Respawn never
  rings or samples an earlier generation.
- **Wedge rule, precisely:** judged on the render thread on ticks that sample: a doorbell left
  unanswered for 2 s, once the host has answered at least once (a loop that pauses after ringing never
  trips it). No answer at all within 30 s of the first doorbell (and 120 sampling ticks) is `browser
  host never painted`. Both restart with backoff. A respawn clears the shown picture and the steady
  flag (slate, `starting`). `WAIT_ABANDONED` reopens once per generation; a second abandon restarts the
  host under a new generation. Readers are destroyed off the adapter mutex.
- **Exit 8** restarts at once but still counts toward giving up
  (`BrowserHostRestartPolicy::onFailureRetryNow`), so a device that keeps disappearing stops after 5.
- **Counters** are in `BrowserSourceTelemetry` only (`framesPainted`, `framesHeld`, `framesLate`,
  `framesDropped`, `generation`, `adapterLuid`); Task 6 puts them in the snapshot and perf.log
  (`framesDropped` too: add it to the Task 6 snapshot keys, perf.log line and health mapping). Health stays `starting`
  until `kHostSteady`; Late is never counted before it.
- **Tests.** The fake-host tests live in their own file, `native/tests/BrowserRingAdapterTest.cpp`
  (launch hook + suspended cmd.exe as the "process" + injected clock; no 2 s sleeps). Fail-first: the 9
  new tests failed against the old adapter/HostOptions, all 52 in the filter passed after. The review round
  (2026-12-26) added 8 more (paused loop, never painting, dropped not held, late monitor, second abandon,
  exit 7, open-window expiry with one diagnosis, ISO); the re-review added a monitor renderer that
  goes away and comes back, and ISO after an abandon reopen. The real-host
  test is `BrowserSourceRing.OptInRealHostReachesTheCompositorAsAGpuFrameWithNoUpload`
  (`COREVIDEO_CAPTURE_TESTS=1`): a `data:` page's colour read back from the production compositor's
  Program (admitted `ready`, zero uploads), then the frame-counter page for 600 ticks after steady,
  paced at 60 Hz: painted 599, held 1, late 0 on the RTX 4090. The test sets an isolated
  `COREVIDEO_BROWSER_PROFILE_DIR` and refuses to run with a profile under the owner's folder (the
  old opt-in test let the real host write `%LOCALAPPDATA%\CoreVideoPro\browser-host\cef`).
- **Bridge deleted:** `FrameRingWriter::Bridge`, `HostOptions` `shmName` / `fps` and the `--fps` clock;
  `--shm` / `--fps` are refused as unknown arguments (exit 1), and the self-test's `-Bridge` mode became
  a check that the BR-1 line is refused. The Mac host and the POSIX adapter path (SHM + `CpuReader`) are
  unchanged.
- **ISO of a browser source ([#1600](https://github.com/iamfatness/CoreVideoPro/issues/1600), v1.6.0
  blocker, fixed here):** the WGC pattern. Each reader gets a `D3DCaptureCpuBranch` from the supervisor
  on the first ISO demand (a failure fails only the ISO, `isoError`);
  MediaCore passes the tick's demand to the adapter and appends `takeCpuVideoFrames()` to the ISO CPU
  arrivals. While an ISO demands the source, each fresh copy (and the shown one when the demand starts)
  is copied without waiting and converted off the render thread, keeping the GPU frame's identity. Real
  host: an ISO of the animating page lost 0 of 599 painted frames.

---

### Task 6: Snapshot, perf.log and shell health

**Files:**
- Modify: `native/src/core/CoreStateCapture.cpp` (the `browserSources` node)
- Modify: the perf.log writer, next to the existing per-output lines (one line per browser source every
  10 s)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/ShowInputRosterService.cs` (health from the new
  fields)
- Test: `native/tests/BrowserSourceTest.cpp`, `native-shell/CoreVideoPro.WinUI.Tests/` (roster health
  test)

**Interfaces:**
- Produces: the snapshot `browserSources[]` gains `framesPainted`, `framesHeld`, `framesLate`,
  `generation` and `engine: "cef <version>"`. The perf.log line is
  `[browser] <id> painted=<n> held=<n> late=<n> gen=<g>`.

- [x] **Step 1:** Write the failing tests.
  - `MediaCoreBrowser.SnapshotCarriesFrameCounters`: JSON contains those exact keys.
  - Shell: `ShowInputRosterServiceTests.BrowserSourceWithLateFramesShowsWarningHealth`: `framesLate`
    rising over 10 s → health label `Late frames` with the count. Labels and values only.
- [x] **Step 2:** Run and confirm failure.
  Run: `ctest --test-dir build/native -R MediaCoreBrowser` and
  `dotnet test native-shell/CoreVideoPro.WinUI.Tests --filter BrowserSource`
  Expected: FAIL.
- [x] **Step 3:** Implement the fields, the perf.log line and the roster mapping.
- [x] **Step 4:** Run and confirm pass. Same commands. Expected: PASS.
- [x] **Step 5:** Commit and PR.

```bash
git commit -m "feat(browser): frame counters in snapshot, perf.log and Show Inputs health (OGraf lane 1)"
```

**As built (Task 6, 2026-12-26).** Differences from the steps above:

- **One serializer.** `native/src/core/BrowserSourceState.h` (`browserSourcesJson`) writes both the session
  snapshot and the `browser-add` / `remove` / `reload` reply (they were two hand-copied lists). Keys added:
  `framesPainted`, `framesHeld`, `framesLate`, `framesDropped`, `steady`, `generation`, `adapterLuid`,
  `isoReady`, `isoError`, `engine` (`restartCount`, `lastError` were already there).
- **`engine`** is `BrowserSourceHostAdapter::engineName()`: `cef <pinned version>` on the ring build,
  `wkwebview` on the Mac, `none` elsewhere. CMake reads the version from the pin line in
  `native/cmake/CoreVideoCef.cmake` (the line CI reads) into `COREVIDEO_CEF_VERSION_STRING`; the ring build
  fails to compile without it. The core build never fetches CEF.
- **perf.log is written by the shell**, beside the audio return output lines (the core has no perf.log
  writer): `[browser] <id> health=<h> steady=<0|1> painted=<n> held=<n> late=<n> dropped=<n> gen=<g>
  restarts=<n> iso=<0|1>` plus ` error='...'` / ` isoError='...'` when set, every 10 s.
- **The shell reads `browserSources`** (it dropped the node before) row by row, like `captureDevices`:
  `CoreProtocolParser.ParseBrowserSources` fills `[JsonIgnore]` `BrowserSources` on the typed snapshot and the
  wire state (review of #1605: binding it in the one serializer call let a malformed row drop the whole sync).
  The observation contract keeps `browserSources.typed: omit`.
- **Health mapping** is `Services/BrowserSourceHealthTracker.cs`, not `ShowInputRosterService`: a 10 s
  window (monotonic time) over the cumulative counters; a counter decrease or a new generation rebaselines.
  Dropped and late warn (`dropped frames <n>`, `late frames <n>`, `Recovering`); held never does (#1038).
  Failed shows `lastError` (capped at 60 characters on the row); starting shows `starting` /
  `restarting · <n>`. Lowercase like the row's other states (the plan's `Late frames` became `late frames`). The label replaces the browser row's connection word on Sources
  (`CaptureDevice.HealthLabel`) and `CaptureDevice.SourceHealth` sets the multiview tile's `FeedHealth` in
  `ShowInputRosterService`. No XAML change.
- **Tests.** Native: `MediaCoreBrowser.SnapshotCarriesFrameCounters`, `BrowserSourceState.SerializesEveryHealthValue`,
  `BrowserSourceState.EngineNamesTheBrowserThisBuildRuns`, `steady` / `generation` asserts in
  `BrowserRing.CountersSplitPaintedHeldLate` (62/62 in the browser filter on the RTX 4090 box). Shell:
  `ShowInputRosterServiceTests.BrowserSourceWithLateFramesShowsWarningHealth`, `BrowserSourceHealthTrackerTests` (15),
  `NativeMediaCoreStateMapperTests.BrowserSourceHealthReachesTheMappedSnapshot`, `MalformedBrowserSourcesNodeNeverDropsTheSync`,
  `MalformedBrowserSourceRowsAreSkippedAndTheGoodRowsMap`. Fail-first was by construction (the tests name types
  and keys that did not exist), not a red run.

---

### Task 7: Remove WebView2, ship CEF, update docs

**Files:**
- Delete: `third_party/webview2/`, `docs/alpha-third-party-inputs/webview2-LICENSE.txt`,
  `docs/alpha-third-party-inputs/webview2-NOTICE.txt`
- Create: `docs/alpha-third-party-inputs/cef-LICENSE.txt`, `docs/alpha-third-party-inputs/chromium-credits.html`
  (the distribution's generated credits)
- Modify: `docs/alpha-third-party-inventory.md` (drop the WebView2 row, add CEF/Chromium with the pinned
  version)
- Modify: `scripts/package-alpha.ps1:53` (native list + the CEF runtime files and `locales\`),
  `scripts/alpha/Test-AlphaPackage.ps1` (assert each CEF runtime file is present),
  `scripts/alpha/installer.nsi` if it lists files
- Modify: the Windows-side WebView2 references from the repo grep:
  - `native-shell/CoreVideoPro.MediaCore/Services/CoreVideoAppData.cs`
  - `CrashDumpScanner.cs` (CEF's `crashpad` dumps under the profile dir)
  - `MediaCoreSupervisor.cs`
  - `MediaCoreBridgeService.cs`
  - `GraphicsAcceptanceProbe.cs`
  - `OwnerDataGuardTests.cs`
  - `CrashDumpScannerTests.cs`
  - `SourcesInputsPage.xaml` (any runtime-missing status)
  - `.github/workflows/ci.yml`
- Modify docs:
  - `docs/reference/browser-sources.md`: rewrite the Windows half for CEF; keep the Mac half.
  - The CLAUDE.md index row.
  - `docs/capture-sources-spec.md` §4 status.
  - `docs/reference/graphics-playout.md:2418,2470` (profile env var rename).
- Create: `scripts/qa/assets/frame-counter.html` (draws the rAF count as an 8x8-block binary code,
  top-left; used by Tasks 4 and 8).

**Interfaces:**
- Consumes: Tasks 1–6.

- [ ] **Step 1:** Write the failing check: a new test `NoWebView2OnWindows` in
  `native-shell/CoreVideoPro.WinUI.Tests/`. It greps the Windows source roots (`native-shell`,
  `native/src`, `native/browser-host/main.cpp`, `scripts`, `third_party`) for `WebView2` and fails on any
  hit. Allowed: `docs/archive`, `mac-shell`, `main-macos.mm`.
- [ ] **Step 2:** Run and confirm failure.
  Run: `dotnet test native-shell/CoreVideoPro.WinUI.Tests --filter NoWebView2OnWindows`
  Expected: FAIL listing the files above.
- [ ] **Step 3:** Make every listed change.
- [ ] **Step 4:** Run the check and the packaging gate.
  Run: the same test; then `pwsh scripts/package-alpha.ps1` and
  `pwsh scripts/alpha/Test-AlphaPackage.ps1 -Zip <out>`.
  Expected: PASS; the package test lists every CEF runtime file as present.
- [ ] **Step 5:** Record the installer and installed sizes, before and after, in
  `docs/release-evidence.md`.
- [ ] **Step 6:** Commit and PR.

```bash
git commit -m "chore: ship CEF and remove WebView2 from the Windows app (OGraf lane 1)"
```

---

### Task 8: Acceptance on the rig (spec §9.1, §9.3, §9.4)

**Files:**
- Create: `scripts/qa/browser-frame-verdict.py` (reads a Program recording, decodes the
  `frame-counter.html` code per frame, checks for exactly +1 per frame, and prints `PASS` / `FAIL` with
  the first defect and its counts)
- Create: `docs/qa/2026-12-cef-browser-host-acceptance.md`

**Interfaces:**
- Consumes: Tasks 1–7, `scripts/qa/outputs-drill.ps1` conventions.

- [ ] **Step 1:** Write the verdict script's own tests: `scripts/qa/test_browser_frame_verdict.py` with
  synthetic frame sequences.
  - +1 each frame → PASS.
  - One repeat → FAIL `repeat at frame <i>`.
  - One skip → FAIL `skip at frame <i>`.
  - Reorder → FAIL.
- [ ] **Step 2:** Run.
  Run: `python -I -m pytest scripts/qa/test_browser_frame_verdict.py`
  Expected: FAIL, then PASS after implementing.
- [ ] **Step 3:** Rig run A. 30 min at 1080p60: one browser source on Program showing `frame-counter.html`
  full-frame, Program recording on.
  Expected: `browser-frame-verdict.py` PASS, zero late, zero held (the page always animates), and
  render-tick p99 within the outputs-drill budget.
- [ ] **Step 4:** Rig run B, the same 30 min plus:
  - 4 browser sources (the OGraf target count);
  - 8 live Zoom feeds;
  - Program buffer at 2, then at 3.
  Expected: PASS on both; record GPU, memory and per-source counters.
- [ ] **Step 4b:** Rig run B at a 3840x2160 canvas, with the number of 4K browser sources Task 0 measured
  as sustainable.
  Expected: PASS. Publish that number as the 4K limit in `docs/reference/browser-sources.md`.
- [ ] **Step 5:** Rig run C, isolation. During run A, kill the host, then a CEF renderer subprocess, then
  the CEF GPU subprocess.
  Expected for each kill:
  - the last frame holds 2 s, then the slate shows;
  - the host restarts with backoff;
  - health and `lastError` report it;
  - render-tick p99 is unchanged from run A;
  - the verdict reports exactly the gap and nothing else.
- [ ] **Step 6:** Rig run D, regression. Every existing Web page row and `browser.*` control id works.
  Run the BR-1 tests and the graphics acceptance probe's Web page cases.
  Expected: PASS.
- [ ] **Step 7:** Write the QA note with hardware, build SHA, durations, numbers and failures. Bound the
  claims by the window (30 min is 30 min).
- [ ] **Step 8:** Commit and PR.

```bash
git commit -m "docs(qa): CEF browser host acceptance — Program-clocked 60 fps (OGraf lane 1)"
```

**As built (fixes #1607 and #1608 from the Task 8 shakeout, 2026-12-26).** Rig acceptance D2 and D1:

- **#1607, a lost GPU process froze the source while it reported live.** Killing the CEF GPU process makes
  Chromium relaunch it, but CEF's shared-texture paints come from a viz frame capturer that lived in the
  old GPU process and is never reattached, so `OnAcceleratedPaint` never fires again and the host answered
  NoChange forever. CEF 150 has no GPU-crash callback, so in-host recovery is not possible; the host exits
  and the core restarts it. `browser-host/cef/PaintLiveness.h` (pure, `BrowserPaintLiveness.*`), driven
  from every begin frame and armed by the first paint: `Invalidate(PET_VIEW)` after 1.5 s without a paint,
  again every 300 ms, dead 2 s after the first probe; a begin-frame gap over 500 ms restarts the timers;
  `CefHostApp` is now the `CefBrowserProcessHandler`, and `OnBeforeChildProcessLaunch` (logged with its
  time) turns a second `--type=gpu-process` into an immediate probe. Dead → **exit 9** (`kExitGpuLost`,
  `kBrowserHostExitGpuLost`, not permanent: the normal backoff, hold 2 s, slate, health `failed`,
  `lastError` names the GPU process). After exit 9 the host waits 1.5 s for the browser to close and its
  watchdog terminates it at 2.5 s (8 s otherwise). A probe outstanding 500 ms publishes None (Late,
  `stale`) instead of NoChange. Test hook `COREVIDEO_BROWSER_TEST_DROP_PAINTS_AFTER_MS`. Tests:
  `BrowserPaintLiveness.*` (8), `BrowserHostExitMessage.ExitNineNamesTheLostGpuProcessAndRestarts`,
  `BrowserRing.ExitNineRestartsWithBackoffAndNamesTheGpu`; self-test `-GpuKill` (kills only the run's own
  host's gpu-process child, animating and static page), `-PaintsStop`, `-StaticPage` extended to 25 s.
- **#1608, one missed paint after every host start was counted as held.** `kSettleMs` 3000 → 7000, and
  steady also needs 3 s with no late paint and no unanswered begin frame (capped at 15 s so an
  always-late page still goes live and its late frames count). The core counts `framesHeld` only once the
  host is steady, like `framesLate`. Deadline misses are not relabelled Late (that would penalise every
  OGraf animation that finishes). A paint answering a liveness probe is not counted `latePaints`. The host
  logs the first 20 late paints with their begin → paint delay and every child-process launch time.
  Self-test: steady read at 9.5 s, steady waited for up to 15 s, `latePaints == latePaintsAtSteady` over
  the 20 s doorbell run; `BrowserRing.CountersSplitPaintedHeldLate` asserts no hold counted before steady.
- **Measured (RTX 4090, 2026-12-26).** Calibration: a static page answered 15 of 15 probes in 25 s, the
  slowest within 1 ms (the repaint lands inside the probe's own begin frame), so the probe is not a
  timer guess. `-GpuKill`: exit 9 2.1 s after the kill on both pages (the relaunch hint fired), no
  orphaned subprocess. `-PaintsStop`: exit 9 3.6 s after paints stopped (1.5 s idle + 2 s). All the
  self-test modes and `BrowserSourceRing.OptInRealHost...` pass (600 ticks after steady: painted 600,
  held 0, late 0). **The start-up stall was not reproduced outside the app:** standalone and in the
  real-host test the only late paint was the first paint (+256 ms after browser creation, 13-16 ms
  after its begin frame); child launches were the GPU process and two utilities before creation, two
  renderers at +1 ms and one utility at about +2.1 s. The rig's in-app hosts logged `latePaints=2`
  in their first 5 s, so the stall needs the app's load; the new late-paint and child-launch lines
  will name it on the next rig run. The settle fix does not depend on knowing the cause.
- **Review of #1614 (same PR).** (1) A busy page is not a dead one: self-test `-BusyPage`
  (`frame-counter.html?busyAt=600&busyMs=5000`, a 5 s synchronous loop on the page's main thread) exits 0
  with 3 of 3 probes answered within the frame (viz re-delivers the last frame without the renderer), so
  the detector needed no change. (2) `stalls` (begin-frame gaps over 500 ms that reset the liveness
  timers) is in the stats, `DUMP` and `final counters` lines, so a doorbell too slow for liveness shows.
  (3) Restart loop: a persistently lost GPU restarted about every 15 s forever, because the host's first
  frame reset the failure streak. `BrowserHostRestartPolicy::onHealthy(now)` now forgets the streak only
  after 60 s of healthy frames with no failure (`kHealthyResetMs`; the ring path counts frames only once
  steady), so exits 8 and 9 that keep coming reach give-up after 5 and the source shows `failed` until an
  operator reload. Tests: `BrowserHostRestartPolicy.AHostThatDiesWithinAMinuteOfHealthKeepsItsStreak`,
  `BrowserRing.RepeatedGpuLossGivesUpAfterFive` (fake host, injected clock).
