# Virtual camera (program feed → a webcam for Zoom/Teams/OBS)

## Colour (#1452, 2026-12-14)

The camera's NV12 is the Program tap, **BT.709 limited range** (`Bt709Limited.h`), and the DLL's media
type says so (`MF_MT_YUV_MATRIX` BT.709, `MF_MT_VIDEO_NOMINAL_RANGE` 16-235, 709 primaries/transfer;
`MediaSource::BuildMediaType`). Before #1452 it was BT.601 with no attributes. Media Foundation's own
converter honours the attributes (unit-tested); whether Zoom/Teams/browsers read them is NOT measured.
A camera DLL upgrade needs the Frame Server refresh (`installer.md`, #781) before consumers see the new
type. See `output-colour.md`.

## Registration failure recovery (#857)

### Desktop-user installation boundary (October 19)

The installed desktop launch read an October 15 user alias while the installing
Codex/PowerShell context read the current alias for the same SID. Explicit HKU
reads and a child with no package identity were insufficient independent controls.
A limited interactive Task Scheduler worker reproduced the real desktop view.

Camera setup now preflights, backs up, changes and reads back the user alias in
that independent user context. The machine phase still owns the protected DLL,
hash and machine key. The user worker verifies that exact protected/installed DLL
identity, refuses unknown registrations and refuses mutation while CoreVideo is
running. A fresh private pipe carries its correlated result rather than another
potentially redirected AppData file. The temporary task is removed; a failed or
missing worker prevents setup from reporting success. Native ownership guards
remain unchanged. Uninstall preserves another installation's user alias.

Clean-runner installer qualification inspects that independent user boundary.
It explicitly leaves camera delivery and Unassign acceptance unverified. After
installation, launch the owner's regular desktop shortcut, verify the actual
shell/core paths and obtain OS-consumer camera frames. Through the retained
Sources control, Unassign and reuse the input immediately without restart or
unrelated Program/ISO changes. Both must pass before installed acceptance; these
functional checks do not replace full-workload frame-delivery qualification.

`Build draft beta candidate` runs only on GitHub's Windows runner against an
exact main SHA. Its build can run beside main CI, but the exact-source CI and
CodeQL must pass before any draft upload. It builds the production payload, probes compiled Sources
controls and packages the six immutable beta assets into an unaccepted draft.
The owner PC is not an installer/QA runner during a show. Draft notes and the
candidate evidence keep both desktop acceptance results unverified; run the
separate exact-asset installer qualification before post-show local acceptance.

Webcam enable is desired state, not proof that Windows accepted startup. The
asynchronous owner formerly marked a failed start as applied and never tried
again while enable remained true. Repairing the registry alone therefore left
the camera failed with zero publications. Registration failures (`CAMERA_`)
now retry on the camera worker at most once per second, including when no video
arrives. Stop cancels the retry; non-registration Windows failures and exceptions
do not enter this automatic retry loop. The last failure remains visible until
an observed successful start clears it.

Each ownership check opens a fresh user hive with `RegOpenCurrentUser` and closes
it after inspecting/repairing the alias. It does not rely on the process-cached
predefined HKCU mapping or invalidate Windows' cache globally. The machine owner,
protected DLL path, and user-owner guards still apply; unknown keys are never
overwritten. A discrepancy between the predefined and fresh user mapping emits
a diagnostic without printing registry values. Registration is checked before
opening/resetting the pixel slot, so refused retries cannot invalidate its pixels.

The October 14 controlled installed-path comparison reproduced the recovery
latch: after external repair, the baseline stayed failed with zero publications;
the candidate recovered in the same PID and an OS receiver read 300 1080p60
samples. This qualifies registration recovery, not pixel-identity continuity or
a meeting soak. The original October 10/13 false ownership read's initiating
cause remains unproven. The fresh-hive change removes a cached-context exposure;
the injected predefined-mapping test is not proof that this caused those events.

## Reader delivery evidence

The #517 delivery evidence replaces the old `Fill` sample with a
`[vcam-delivery-v2]` summary at the same one-per-60-attempts frequency. Counters
belong to one process/stream instance; `run` changes on Start. `fresh`, `held`,
and `slate` count only samples whose Media Foundation event enqueue succeeded;
failed sample creation/enqueue is separate. Read outcomes distinguish unchanged
publication, seqlock contention, unavailable mapping, uninitialized mapping and
invalid header. Format mismatch is separate from a successful SHM read.

`lastPublication` is the last successfully read SHM publication counter, NOT
a Program identity and not necessarily the image last emitted (for example when
dimensions mismatch). The unchanged V1 pixel ABI contains no producer epoch.
Neither fresh reads nor event enqueue prove receiver display or lip sync.
`receiverVerified=0` is deliberate.

`COREVIDEO_DELIVERY_TRACE=1`, sampled when the publisher starts, enables an
optional 80-byte `vcam-correlation-v1.shm` sidecar alongside the pixel mapping.
The shipping 32-byte pixel header and NV12 payload remain unchanged. The sidecar
uses the existing mapping access policy and its own seqlock, carrying a producer
epoch, backing-file identity, pixel seqlock/publication, Program sequence, and
monotonic delivery/publication timestamps. The reader accepts identity only when
stable records before and after its pixel copy match the actual pixel mapping.
Publisher start invalidates previous identity even when tracing is disabled.
Missing, racing, stale or incompatible records produce uncorrelated reads.

Identity travels with the buffered NV12 packet through the publisher's replaceable
pending slot. `lastReadProgramSequence` describes the last correlated read;
`lastProgramSequence`, `epoch`, and `programIdentityVerified` describe the last
successfully enqueued sample. A held sample retains its previous pixel identity,
including after a fresh read with incompatible dimensions. Slate has no Program
identity. `unobservedProgramFrames` counts gaps between correlated reads, without
claiming which upstream boundary lost them. Epoch changes and regressions have
separate counters. Legacy V1 records never establish Program identity.

Run `node scripts/qa/vcam-delivery-evidence.mjs --log <vcam-serve.log>` on a copied
serve log. It reports per-instance/run counter deltas, rejects malformed records
and counter regression, and marks old uninstrumented logs unavailable. Exit 0
means valid evidence was parsed, never that delivery passed. The emission interval
maximum is lifetime data; Stop/Start idle time is excluded. Logging is still the
existing synchronous periodic logger; bounded background tracing, source-to-Program
identity and end-to-end receiver qualification remain separate spec slices.

Tests redirect both SHM and the serve log using `COREVIDEO_VCAM_SHM_DIR`.

### Native fixture directory and cleanup (#1131)

`VirtualCameraTestDirectory` creates a fresh directory below the test process's
temporary directory, with a protected, inheritable current-user FullControl
DACL. It never reuses an existing directory. This gives the private parent
delete-child permission even when the QA root grants only Modify. The production
backing-file DACL remains read/write: do not add delete permission there or
change production's never-unlink rule to fix a test.

Static test setup checks directory creation, the environment override and the
resolved slot. Any failure exits before tests run, with the stage, error code
and private path; it never falls back to ProgramData. The override remains set
through static teardown. Cleanup accepts only the four known private slot/log
filenames and refuses a missing or reparse-point root. Delete failures report
the actual Win32 code and path. The no-file and backing-file-swap preconditions
assert successful cleanup explicitly; destructor cleanup reports failures
without throwing during unwinding.

For local qualification, set TEMP, TMP and COREVIDEO_VCAM_SHM_DIR below the QA
evidence root before launching from `native/build-dev`. No manual FullControl
adjustment to that root is needed. The restricted-parent regression constructs
a Modify-only parent, verifies delete-child is denied there, then opens a real
production-policy backing file in its fresh private child and verifies deletion.
The compiled DLL receiver test still loads this build's DLL directly and checks
actual MF samples, pixels and PTS without changing camera registration. This
does not qualify registered OS-camera delivery or installed-app behavior.

_Moved verbatim from `CLAUDE.md` (#737). Paths are relative to the repo root._

The program appears system-wide as **"CoreVideo Pro Camera"** at native **1080p60**.
It is an out-of-process, user-mode COM Media Foundation source DLL
(`native/virtualcam-dll/` → `corevideo-virtualcam.dll`, CLSID
`{8B4B2C9E-2C4A-4E1D-9C7A-CDEF01234567}`) that the Windows **Frame Server** loads on
demand; the core registers it as a virtual camera via `MFCreateVirtualCamera`.

Pipeline: **core → cross-session shared memory → DLL → Frame Server → app**.

- **Cross-session shared memory is the whole trick.** The core publishes from the user's
  **session 1**, but the Frame Server serves the camera from the **session-0** `FrameServer`
  svchost — so a `Local\`-named mapping is a *different* object in each session and the DLL
  only ever saw the standby slate. Non-elevated processes can't create a `Global\` object
  (`SeCreateGlobalPrivilege`). **Fix = a file-backed mapping** at
  `%ProgramData%\CoreVideoPro\vcam-frame.shm` with a permissive DACL
  (`D:(A;;FRFW;;;WD)(A;;FR;;;AC)` — Everyone + ALL APPLICATION PACKAGES,
  `FILE_ATTRIBUTE_TEMPORARY` so it stays in cache). Same path in every session → the OS
  keeps it coherent. See `openVirtualCameraShmFile`/`mapVirtualCameraShmView` in
  `native/src/modules/VirtualCameraShm.h`; used by the publisher (writer), the DLL's
  `SharedFrameReader` (reader), and the round-trip test. Layout: 32-byte header
  (magic `0x43564643`, then seqlock `seq`/`w`/`h`/`fps`/`byteLen`/`frameNumber` as u64)
  followed by an NV12 payload; the writer uses a seqlock, the reader retries on an odd seq.
- **No flashing:** the DLL caches `lastGood_` and re-serves it on a transient read miss;
  it only falls back to the slate after ~30 missed frames (`MediaStream.cpp`).
- **THE SOURCE PACES DELIVERY (2026-07-12).** The pipeline requests the next sample the
  moment the previous completes — completing `RequestSample` immediately free-runs the
  serve chain at CPU speed (measured ~2000 samples/s = ~6GB/s of 3MB copies through the
  Frame Server + every consumer; Zoom's video process burned 8+ cores and system audio
  glitched whenever the camera was consumed). `MediaStream::RequestSample` now waits
  until the next frame is DUE (high-res waitable timer; plain Sleep quantizes to ~40fps).
  Inspect `%ProgramData%\CoreVideoPro\vcam-serve.log` for reader delivery evidence.
  The new `vcam-delivery-v1` counters distinguish emitted fresh, held and slate
  samples; the older once-per-60 `Fill` lines cannot establish frame continuity.
- **NEVER delete the SHM file** (`openVirtualCameraShmFile`): readers hold the file
  object via FILE_SHARE_DELETE; delete+recreate orphans them on the unlinked file and
  they degrade to frozen frames / the slate forever (program/slate strobing when a stale
  and a fresh instance interleave). The writer opens IN PLACE and re-asserts the DACL
  (`SetKernelObjectSecurity`); the reader self-heals by re-opening by path after ~1s of
  frozen seq (`SharedFrameReader::kReopenAfterUnchangedReads`).
  **AND NEVER RUN A TEST AGAINST THE PRODUCTION SLOT (2026-09-20 incident).** The
  round-trip suite unlinks the slot between cases, and it did so at the real
  `%ProgramData%` path: every `corevideo-native-tests.exe` run on this box while the
  installed beta was live unlinked the file the core was publishing into (the
  delete succeeds under the open writer), the core kept writing the orphaned file
  object and reported healthy, the Frame Server's reader got ERROR_FILE_NOT_FOUND on
  the path and served the standby slate — the owner saw a grey bar in Zoom until they
  toggled the camera, twice in one morning, each time 6 s after another agent's test
  exe was rebuilt. `virtualCameraShmDir()` now honors `COREVIDEO_VCAM_SHM_DIR`, and
  `VirtualCameraShmRoundtripTest.cpp` sets it at static-init time to a per-process
  fresh `%TEMP%\cvp-vcam-shm-test-<pid>-<tick>-<attempt>` directory for the WHOLE test binary (the DLL reader,
  the real publisher and the test writer all resolve through that one helper);
  `TheSuiteNeverResolvesTheProductionSlotPath` pins it. Production never sets the
  variable. Any new test that touches the slot inherits the redirect for free — never
  hard-code the ProgramData path in a test.
- **Serve diagnostics:** the DLL logs to `%ProgramData%\CoreVideoPro\vcam-serve.log`
  (pre-created by the publisher with a permissive DACL — locked-down Frame Server
  workers cannot write `C:\Windows\Temp`, which left the serving side unobservable).
- **No latency drift:** the DLL stamps each sample with `MFGetSystemTime()` (a live source),
  never an accumulating `nextPts_ += frameDuration_` counter.
- **Dims must match.** The DLL media type is **fixed 1920×1080@60** (`MediaSource.h`), so
  `MediaCore::syncVirtualCamera` HARD-PINS 1920×1080@60 and ignores the shell's command
  w/h/fps — a mismatch makes the DLL reject the frame → slate.
- **Off-thread readback (why it's ~free).** Reading a 4K program back on the render thread
  froze Take/preview (~20ms under `coreMutex`); on the audio worker it starved audio. The
  fix: on the render tick the compositor does a cheap GPU **scale-blit** of the program
  into a *dedicated* 1080p keyed-mutex shared texture (`exportVcamSharedTexture`,
  fullscreen-triangle identity draw — do NOT reuse the program `sharedTexture_`, WinUI
  already holds its keyed mutex and a third consumer deadlocks). A **second D3D device** on
  its own thread (`vcamTapLoop`) does AcquireSync/CopyResource→staging/Map/NV12-convert, and
  the output worker just does a cheap NV12 copy (`takeVcamNv12`). Net render
  cost ≈ 1ms. Rule: GPU→GPU `CopyResource` is microseconds; GPU→CPU-staging map+read is
  ~8–12ms and MUST live on a dedicated device/thread, never under `coreMutex` or the audio
  worker.
- **THE TAP THREAD PUBLISHES — never the output worker (2026-08-07).** The vcam used to be
  published from the ~50Hz audio/output worker, whose 20ms period is an AUDIO constant
  (960 samples at 48k). Gating video on it capped a 60fps program at **50fps** and added up
  to 20ms of quantisation to a path whose entire budget is one 16.7ms frame — measured:
  render 59.7fps, output worker 49.7Hz, **vcam published 50.0fps**. It publishes through
  `ICompositor::setVcamFrameSink` on the tap thread now (**59.9fps** measured, matching the
  DLL's declared 60). `MediaCore` must NOT also publish when
  `compositor->publishesVcamFrames()` or every frame goes out twice, and `~MediaCore` MUST
  clear the sink — `modules_` is declared before `virtualCamera_`, so the publisher dies
  first while the tap thread is still running. Note the OLD claim here ("the last ~10fps is
  the scalar `convertBgraToNv12`") was doubly stale: the GPU convert had already shipped,
  and the real cap was the worker cadence. Verify with
  `node scripts/measure-program-out-latency.mjs`, which reads the same seqlock header the
  DLL reads and attributes the published rate to a stage.
- **PROGRAM VIDEO HAS ITS OWN 60Hz TICK (2026-08-07).** `encoder->submit` used to run on the
  ~50Hz audio worker, so recordings muxed **49.9fps** of a 60fps program — measured properly
  with ffprobe on identical 25s content: **1251 frames before, 1495 after (59.7fps)**.
  `JsonRpcServer` now runs a `videoOutputThread` at 60Hz driving
  `MediaCore::renderVideoOutputTick`, and the audio worker submits **audio only** (guarded by
  `videoOutputTickRunning_`, so direct/unit-test callers keep the old synchronous path).
  Lock order is unchanged and MUST stay so: `coreMutex` (brief snapshot of `lastProgramFrame_`)
  → `audioOutputMutex_` (encoder), never both at once, never reversed — the two workers
  serialise on `audioOutputMutex_`, which the audio side holds only ~13% of the time
  (`work=2.6ms` per 20ms tick). Do NOT instead raise the audio worker to 60Hz: that breaks
  the 960-sample block contract (spec 4.2) its pacer exists to hold.
  **`takeVcamNv12` yields each tap generation exactly ONCE**, so only the video tick may take
  it; it leaves the newest frame in `latestProgramNv12_` and the audio worker reads that for
  the senders. Two callers would starve each other.
  Measured end state: render 59.9fps, video tick 59.8/s, audio worker 50.0/s, vcam 60.0fps.
- **THE VIDEO TICK IS SIGNALLED, NOT PACED (2026-08-08) — three designs were measured and
  only the third is correct.** It waits on `videoOutCv_` until the render thread publishes a
  new program frame (bounded 20ms so it can still deliver a sender stop when the program is
  idle), so the wait IS the pacing.
  1. **60Hz pacer — WRONG, and dangerously plausible.** A 60Hz sampler against a 60Hz
     producer is the frame-pairing problem the Zoom synchroniser exists to fix: it muxed
     **51.7fps** of a 60fps program. The same build on another run read 59.7fps, because it
     depends on the phase the two threads start in — so a single green measurement proves
     nothing here.
  2. **120Hz pacer — fixes the aliasing, breaks the show.** Sampling above Nyquist works,
     but the extra `coreMutex` acquisitions dropped the 8x1080p60 drill to **57.4fps** with a
     **141ms** command p99.
  3. **Condition variable — correct.** One wakeup per real frame: 59.9fps recorded (three
     consecutive runs), drill 60.0fps at 4.3ms hold, command p99 **47.4ms** (BETTER than the
     51.2ms baseline).
  **NEVER notify under `coreMutex`.** The first CV attempt signalled inside the render lock,
  waking a thread that instantly blocked on the lock still held — command p99 51ms → 107ms.
  `MediaCore::notifyProgramFramePublished()` is called by `JsonRpcServer` AFTER the lock
  scope closes, and must stay there.
- **Counters that count SUBMITS are not frame rates.** `recording.proof.programFrameCount`
  counts submits, so it read ~50/s and looked like the muxed rate; it also read 911 on a
  30fps SRT source whose file held 498 frames. When judging a recording's rate, count frames
  in the ARTIFACT (`ffprobe -count_frames`) over its duration — same discipline as "verify
  PIXELS, not stream presence".
- **THE SENDERS ARE SPLIT TOO (2026-08-08): video on the 60Hz tick, audio on the audio
  worker.** FFmpeg takes program video and program audio through **two separate inputs**
  (a rawvideo pipe and a PCM pipe), so they never had to arrive in one call — but
  `sync()` carried both, which pinned the whole stream to the ~50Hz worker. Now
  `renderVideoOutputTick` calls `sync()` (video + destinations + settings) and the audio
  worker calls the new `IOutputSender::submitAudio`. Measured: sender fed **50.0fps
  before, 60.0fps after**.
  Three things this required, each a trap on its own:
  1. **A LAYOUT DECLARES AUDIO — the sender must NOT wait for PCM to learn it exists.**
     This is the one that cost a full debugging round. The FFmpeg arg list bakes in the
     audio input, so if the first `sync()` carries no PCM the process starts with
     silence (`anullsrc` then; the sender's own silent PCM since #1708); when audio
     then arrives it must RESTART — and **an SRT listener accepts
     ONE caller**, so the reconnect is refused (`Connection to srt://... failed: I/O
     error`) and the stream never recovers. It was intermittent because it depended on
     whether the first PCM beat the first sync. `sync()` now latches the layout from
     `audioChannels`/`audioSampleRate` ALONE (`haveRealAudio_`, sticky, never cleared by a
     video-only call), and `renderVideoOutputTick` passes the layout whenever
     `audioRoutingSends_` is non-empty. **Read FFmpeg's own stderr log
     (`ffmpegStderrPath_`, a temp file) before theorising about the sender** — it named
     this in one line after an hour of guessing.
  2. **`Kind::Audio` is never dropped** in `AsyncOutputSender` — video is state (newest
     wins), audio is a timeline. Queued audio MERGES into the newest pending audio item,
     capped at 5s, and never clobbers the session snapshot.
  3. **The video tick must run one tick past the last destination** (`senderSyncActive_`):
     senders are STOPPED by a `sync()` carrying no destinations, so returning early the
     moment outputs clear would strand a live stream running.
  Direct/unit-test callers (no video tick) keep the original single-call path behind
  `videoOutputTickRunning_`.
- **Gate the sender's cadence on its BEST interval, not the median.** The defect is a
  STRUCTURAL cap — video fed from the ~50Hz audio worker can never exceed ~50 on any
  interval (main measures 49.8 median / 50.2 best). A busy machine makes
  `AsyncOutputSender` coalesce and dip (46–53fps observed mid-build), which a
  median-based gate reports as the same failure. The peak separates "capped" from
  "loaded". `validate-srt-output.mjs` also needs a listener head start before the core
  calls — and **never probe the port with a UDP bind to test readiness**: SRT is UDP, so
  the probe steals the port from the listener it is waiting for and turns an intermittent
  race into a reliable failure (tried it; it made things worse).
- **A STREAM'S CONTAINER FPS CANNOT PROVE ITS CADENCE.** FFmpeg pads duplicates up to its
  declared `-r`, so a sender fed at 50fps still emits a stream that ffprobe reads as
  **59.9fps** — identical to a healthy one. The defect is only visible in the sender's OWN
  accepted-frame counter (`framesSent`: ~250 per 5s interval at 50Hz, ~301 at 60Hz), which
  is what `validate-srt-output.mjs` now gates. Same family as the recording counter that
  counted submits: **measure the thing, not a proxy that survives the bug.**
- **Enable it:** control API `POST http://127.0.0.1:8011/invoke
  {"action":"transport.virtualcam.set","args":[true]}` (or the transport toggle in the UI).
- **Verify the feed:** read the 32-byte header of the ProgramData file; `frameNumber`
  delta/sec = the publish fps.

**Rig ops for the DLL (READ before rebuilding it):**
1. Setup installs an administrator-owned, hash-versioned copy in
   `Common Files\CoreVideoProCamera\<sha256>\corevideo-virtualcam.dll`, with
   read/execute access for LocalService and users. HKLM owns the COM registration;
   HKCU is an alias to the same runtime. `Register-VirtualCamera.cmd` invokes the
   ownership-aware helper and requests elevation. Silent setup must already be
   elevated; failure is reported, rather than silently installing a broken camera.
   The dev wrapper requires an explicit `-AppDirectory`; it never selects a stale
   checkout automatically. Startup repairs only a missing/stale alias owned by
   this app, from an installed machine runtime. Unknown ownership and machine
   paths fail with named diagnostics.
2. DLL versions are immutable while installed. The Frame Server keeps a loaded
   camera DLL mapped until its service host exits, so after an upgrade it can keep
   serving the OLD DLL (#781). Setup's camera step now refreshes it: when the
   running `FrameServer` instance holds a different CoreVideo camera DLL (or its
   identity cannot be shown), `Refresh-FrameServer.ps1` stops it (bounded 20 s,
   never a kill) and restarts it if it was running; a provably current or stopped
   instance is left alone. If it cannot be removed, Setup keeps the registration,
   exits 3 and warns: close camera apps or restart Windows. Details and exit codes:
   `docs/reference/installer.md` ("Frame Server refresh"). The new DLL loads
   lazily on the next activation, so verify it with `Install-VirtualCamera.ps1
   -Action Inspect -AppDirectory <app>` (64-bit evidence; `servingIdentityVerified`
   is true only after the CURRENT FrameServer PID logged `Serving module path=`
   for the registered DLL) or `scripts/qa/camera_serving_evidence.py` /
   `native-camera-continuity.py` during a trial. Access-denied module inspection is
   **unverified**. Even a matching loaded module is not proof of pixels reaching a
   particular receiver. Not yet verified on an installed upgrade (owner acceptance
   pending).
   Uninstall removes only its owned keys and tries to delete its unreferenced
   runtime after an exclusive write-open and hash check. Loaded images, rollback
   references, and uncertain cases are retained; it never forces removal or
   schedules a reboot delete. No production SHM file is deleted.
3. Build target: `cmake --build native\build-dev --config Release --target
   corevideo-virtualcam corevideo-native corevideo-native-tests`.
4. `native/virtualcam-dll/VcamLog.h` is gated serve-tracing for debugging the DLL side.

## Independent camera pixel receiver

`COREVIDEO_QA_VCAM_SHM_ONLY=1` (QA only, #1572) publishes the slot without the registration check, repair or
`MFCreateVirtualCamera`; it is refused unless `COREVIDEO_VCAM_SHM_DIR` names a private folder
(`VirtualCameraQaShmOnly.h`, tests `VirtualCameraPublisher.QaShmOnlyPublishesTheSlotWithoutAnOsCamera`). The latency
harness reads Program from a development core this way: `docs/reference/latency-measurement.md`.

For an explicitly selected synthetic QA run only, `COREVIDEO_QA_PROGRAM_COUNTER=1` adds complementary binary Program-sequence markers at the top and bottom of the Program image. This changes output pixels and must never be enabled for a live show. It defaults off. GPU ClearView writes the markers before the normal Program-buffer/NV12 path; a hardware test decodes the resulting delivered NV12 packet and matches its Program identity.

When another OS camera consumer is open, build the opt-in native target
`corevideo-shared-camera-receiver` and invoke it with the registered Windows
device ID and a bounded capture duration (1–7500 seconds). It activates that
device with WinRT MediaCapture SharedReadOnly and reads delivered NV12 guard-row
pixels, without opening the publisher mapping or directly loading its DLL.
The existing camera pixel judge checks its original arrival timestamps and
identities. Realtime/latest acquisition may drop frames; those remain missing
identities and fail rather than being interpolated. Callback records are bounded
in memory and written after capture. Acquisition/capacity failures, missing
markers and incomplete captures cannot pass. This receiver does not prove display
presentation, recording content or third-party consumer scheduling.

Build `corevideo-vcam-receiver` and run `corevideo-vcam-receiver 90 > receiver.ndjson` while the candidate camera is enabled. The probe enumerates the OS camera and negotiates 1920x1080 NV12 at 60/1 through Media Foundation. It reads no publisher mapping. The header anchors receiver-monotonic arrivals to UTC with `startUnixUs`, and the judge derives post-warmup coverage from actual first/last measured arrivals. Each sample records monotonic arrival, media PTS and decoded pixel identity; malformed/complement-mismatched patterns are null. An independent watchdog ends a stalled receiver with incomplete evidence.

`node scripts/qa/camera-pixel-receiver.mjs receiver.ndjson` excludes the first 30 seconds, requires at least 30 measured seconds, rejects incomplete captures, resets, duplicates, gaps, reordering, invalid markers and unexplained arrival intervals over 33.4 ms. This proves only the tested OS receiver pixels, not another application's presentation, audio alignment or the full-workload qualification.

For boundary isolation, `corevideo-vcam-receiver 90 --dll <absolute-DLL-path>` instantiates that DLL's media source directly through Media Foundation without changing COM registration. Its evidence is marked `receiverMode=direct-dll`; the judge always reports `osCameraContinuityVerified=false` for that mode. This diagnostic distinguishes a candidate reader from an older DLL served by Frame Server. Registered paths alone do not prove the loaded module: a conflicting machine-wide CLSID can select a different DLL from the installer's per-user registration.

The #517 reader repair enables bounded publication recovery by default. It
uses at most 64 high-resolution retries and two total payload copies,
and never begins another wait beyond the original next sample boundary minus delivery reserve. A delayed wake permits one final read under the same copy budget; any original-deadline miss remains counted.
`COREVIDEO_CAMERA_READ_RETRY=0` in the reader process is a diagnostic negative
control. Missing or invalid mappings do not retry. Retry reads do not accelerate
orphaned-mapping reopen cadence. Serving logs distinguish writer-active and
copy-change contention, recovered reads and original-deadline misses; held/slate
pixels still fail continuity. See [the recovery contract and evidence limits](camera-reader-contention.md).
A producer-process environment variable does not configure Frame Server.

The compiled DLL round trip seeds an inactive history file before opening the
reader. It exercises legacy reads first, then starts history on that same
file. Creating the history file during the phase-crossing check would make
the expected pixel order depend on the reader's one-second retry interval
for a missing file.

The request schedule uses absolute sample slots. A request that enters late can
proceed immediately, and the following request waits for the time remaining
until its slot. A pair of calls can therefore take less than 10 ms even at
60 fps. Test the scheduled targets, waits and read deadlines with explicit
100 ns ticks in `VirtualCameraRequestSchedule` tests. The compiled DLL
round trip verifies actual Media Foundation samples, increasing PTS and both
retained pixel identities across a publication boundary. Use the OS receiver
continuity gate above for delivery timing qualification.

For controlled Windows Frame Server qualification, explicitly build the excluded
`corevideo-virtualcam-retry-qa` target in Release. It produces a separately named
diagnostic DLL with publication retry enabled and logs `[vcam-retry-qa]` when a
stream initializes. Normal builds and release packaging continue to use the
bounded-recovery `corevideo-virtualcam` target. This avoids changing the
Windows service environment to inject a test flag. Record the diagnostic DLL
hash and actual loaded module path; registering a path alone is not provenance.
Preserve and restore the installed camera registration after the trial. An OS
receiver trial with this DLL qualifies that diagnostic combination, not an
unmodified release package.

The excluded `corevideo-vcam-publication-qa` executable and
`corevideo-virtualcam-publication-qa-off` / `-on` DLLs provide an isolated
publication experiment. Build all in Release. Their fixed mapping directory is
`%ProgramData%\CoreVideoPro\camera-publication-qa`; the production mapping is
never opened. The publisher refuses to run while CoreVideo's app/core is live
and uses a single-writer mutex. Invoke it as `SECONDS ODD_US --isolated-test`
(1–180 seconds of scheduled frames, 0–25000 microseconds held in the writing
state). Delays beyond one frame intentionally overrun source cadence and may
lengthen wall-clock runtime. No pixel mapping is deleted on exit.

For OS-hosted trials, preserve the installed camera registration, select the
exact diagnostic DLL, grant only the serving account's required read/execute
access, and verify its loaded module before measuring. Start the publisher
long enough to cover setup, the 30-second warmup and the receiver capture.
Compare otherwise identical off/on cases, retain every trial, and restore the
installed registration afterward. The targets are excluded from normal builds
and the package script copies only the production DLL.

Publisher evidence records actual writing windows and rational 60 Hz deadlines;
receiver evidence includes a host-monotonic arrival timestamp. Run
`node scripts/qa/publication-qa-evidence.mjs PUBLISHER.ndjson RECEIVER.ndjson`
to check source deadline overruns and publication-to-receiver pixel age. This
summary validates evidence, not continuity; run `camera-pixel-receiver.mjs`
separately. A lower delivered sample cadence fails even if successive identities
are consecutive. Compare full content latency and A/V using the final
qualification harness, rather than treating publication age as display latency.

## macOS

The Mac virtual camera is a CoreMediaIO Camera Extension
(`us.iamfatness.corevideopro.shell.camera`) shipped inside the app at
`Contents/Library/SystemExtensions/`. The core publishes Program frames to it; Zoom,
FaceTime, Photo Booth, Teams, Meet and OBS see "CoreVideo Pro Camera" (or the name set
under Camera name). It needs a Developer ID build installed in `/Applications`.

### Install and approve

1. Install from the notarized `.pkg` (the only Mac installer; it also installs the core copy the camera verifies, in `/Library/Application Support/CoreVideo Pro/`).
2. Turn on **Virtual camera** in the footer flyout. macOS shows an approval prompt.
3. Approve under System Settings: macOS 15+ General, Login Items & Extensions, Camera
   Extensions; macOS 14 Privacy & Security, then Allow next to the CoreVideo Pro message.
   The flyout moves to live on its own; no relaunch.
4. The first enable records the opt-in. Every later launch first asks macOS what is
   installed: our exact extension version already enabled submits nothing at all; an older
   version is replaced (see Updates).

### Updates (owner requirement 2026-11-15: no support tickets)

The extension carries its OWN version, `CameraConstants.extensionVersion`, as both
`CFBundleVersion` and `CFBundleShortVersionString`, never the app's build number. macOS
replaces an installed extension whenever that version changes, and a replacement made while
an app holds the camera can leave the old copy "terminated waiting to uninstall on reboot"
and the new one with no device until a restart (seen on the owner's Mac, build 2 to 3:
`2883 [activated enabled]`, `2881 [terminated waiting to uninstall on reboot]`, no device).
So:

- **Avoid needless swaps, and never ship a changed extension under an old version** (a Mac
  that has that version installed would never get it). The version moves only when the
  extension changes. `scripts/camera-extension-version.sh` records, next to the version in
  `scripts/camera-extension-version.record`, a sha256 of everything the extension bundle is
  built from (every file under `mac-shell/Sources/CoreVideoProCamera` and
  `mac-shell/Sources/CameraExtensionKit`, `scripts/macos-camera-extension.entitlements`, and the
  `camera-extension-hashed` blocks in `make-macos-shell-bundle.sh` (the extension Info.plist)
  and `Package.swift` (the extension target and its linker settings)) plus the camera
  provisioning profile's UUID. `release-macos.sh` checks the profile it signs with and the one
  embedded in the built extension; CI checks the rest. Any change without a bump fails.
  **Renewing the camera provisioning profile needs an `extensionVersion` bump.** To ship an
  extension change: bump `extensionVersion`, run
  `scripts/camera-extension-version.sh update --profile <camera profile>`, commit the record.
  The version started at **3000**, above every build number (up to about 2883) the extension
  used to carry, so the one-time transition is an upgrade, never a downgrade. Only ever
  increase it. (3001: the device model carries the version; 3002: the gate's wider inputs.)
- **Never swap in use.** Before replacing, the shell reads our device from the CoreMediaIO
  HAL (`kCMIODevicePropertyDeviceIsRunningSomewhere`). Our own core's sink stream also makes the
  device run, so an opted-in launch with the output on holds the first `on` until the launch
  decision (and any swap it starts) is done: with no other app on the camera the update simply
  happens at launch, then the output starts. When another app has the camera: no request, a
  second line under the status ("An update to CoreVideo Pro Camera is ready. Quit apps that are
  using the camera (Zoom, Teams, Photo Booth…), then click Update camera.", or, while our own
  output is on and the app cannot tell who else holds it, "…Close any other apps using the
  camera, then click Update camera — your camera output pauses for a few seconds."),
  and an **Update camera** button (flyout and Settings > System). The update installs by itself
  once the camera is free (re-checked every 5 s, and at once when the virtual camera is turned
  off). Update camera shows "Updating camera…", pauses our own output for the swap (the saved
  setting is unchanged), waits up to 5 s for the device to stop, replaces, and resumes only
  after the replacement finished. The replacement delegate re-checks at the moment macOS
  offers the swap. Running from another folder or a dev build, "Move CoreVideo Pro to the Applications
  folder…" comes first.
- **Say when only a restart helps.** A launch that finds an older copy still uninstalling and
  no device goes straight to "Restart your Mac to finish updating the virtual camera." and
  submits nothing. After a completed (or already-active) activation the shell waits up to 10 s
  for OUR version's device: the device model UID carries the extension version
  (`CoreVideo Pro Camera/<version>`), because the old copy's device has the same UID and lingers
  while it exits. If it never appears and macOS reports an older copy uninstalling, or our
  version not enabled, the status becomes the restart message (also when macOS itself answers
  "will complete after reboot"). Mid-session, the core reporting the camera lost for over 10 s
  re-runs the check. It stays until a relaunch finds the device.

### Remove

Settings > System > **Remove virtual camera**. macOS may ask for your password. The
camera disappears from other apps (relaunch them to refresh their lists). This also clears
the opt-in; the next enable asks for approval again.

### Troubleshooting by status text

| Status text | Meaning and fix |
|---|---|
| Virtual camera off | The toggle is off. |
| An update to CoreVideo Pro Camera is ready. Quit apps that are using the camera (Zoom, Teams, Photo Booth…), then click Update camera. (second line) | A new extension version is bundled and another app is using the camera, so nothing was replaced; the old copy still works. Quit the apps and click Update camera, or just wait: it installs by itself when the camera is free. If it stays, Health > Virtual camera "running somewhere (any app)" says whether macOS still sees the camera running. |
| An update to CoreVideo Pro Camera is ready. Close any other apps using the camera, then click Update camera — your camera output pauses for a few seconds. (second line) | Our own output is on, so the app cannot tell whether another app also holds the camera (or nobody has been seen). Close other camera apps if any, then click Update camera. "Quit apps…" is shown only while our output is off and another app is seen on the camera; it clears as soon as the camera reads free. |
| Updating camera… | Update camera is running: our output is paused until the swap finishes. |
| Installing the virtual camera... | The OS request is in flight. Wait. |
| Allow CoreVideo Pro Camera in System Settings to finish setup. | Approval pending. Use "Open System Settings", approve, no relaunch needed. |
| Move CoreVideo Pro to the Applications folder to use the virtual camera. | The app runs from another folder. Install from the `.pkg`. |
| Restart your Mac to finish updating the virtual camera. | macOS answered "will complete after reboot", or the update completed but no device appeared within 10 s and macOS lists an older copy uninstalling (or ours not enabled). Restart; nothing else fixes it. Health > Virtual camera lists the installed versions and states. |
| This build can't install the virtual camera (development build without a provisioning profile). | An unsigned dev bundle; use a release build. |
| This copy of CoreVideo Pro isn't signed to install the camera. / macOS policy blocked the camera extension. | The signing or provisioning profile does not authorize the extension, or MDM blocks it. |
| Couldn't install the virtual camera (code N). | OSSystemExtensionErrorDomain code N; see the shell log. |
| Connecting to CoreVideo Pro Camera... | The extension is installed but not reachable yet (restarting, or updated). The core retries every second. |
| Virtual camera live (WxH) | Working. |
| Virtual camera failed / a core warning | The core's own failure; see the core log. |

Other apps show a slate (not a frozen frame) whenever the core is not publishing.

### End-to-end script

`scripts/macos-vcam-e2e.sh [--app] [--restart-extension]` runs on the owner's Mac with the
signed app installed and the extension approved. It probes the device as a real consumer
(no producer: slate; red feeder: program pixels; feeder gone: slate; optional extension
kill; `--app`: the control API, framer, mirror and quit-to-slate). Output goes to
`dist/vcam-e2e/<timestamp>/`.

### Logs

- Extension: `log show --predicate 'subsystem == "us.iamfatness.corevideopro.camera"' --last 10m`
  (categories source, sink, auth).
- Shell: `~/Library/Logs/CoreVideoPro-shell.log` (`vcam-ext:` lines); core: `CoreVideoPro-core.log`
  (`[virtualcam]` lines). Settings > System has Reveal buttons.
- Registration: `systemextensionsctl list` shows the installed extension versions.
- Health tab > Virtual camera, and `shell-state.json` > `virtualCamera` in a support bundle:
  bundled extension version, installed versions and states, device registered, in use, last
  activation result.

### Release gates

`scripts/release-macos.sh` verifies both provisioning profiles before building (the
release fails when the signing certificate or a profile has under 14 days left, warns
under 60; the certificate expires 2027-02-01), runs
`scripts/camera-extension-version.sh check` (the version gate above) in preflight,
`scripts/check-macos-camera-extension.sh --release` on the built app (check (c): the
extension's `CFBundleVersion` is `CameraConstants.extensionVersion`), and records
`cameraExtension` (`bundleVersion` = the extension version, `profileExpires`, `certificateExpires`) in
`manifest.json`. `scripts/make-macos-pkg.sh` fails if the pkg payload lacks the extension
binary.
