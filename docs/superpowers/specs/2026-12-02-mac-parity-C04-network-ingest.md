# C4 Network ingest (SRT, RTMP, NDI in): design spec

Verified read-only on 2026-12-02 against `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff.
For this cluster the 1.3 branch differs from main in one place only: where Windows stores RTMP ingest
settings for an isolated run (`StudioViewModel.RtmpIngest.cs`). Nothing was built or run.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `W/` = `native-shell/CoreVideoPro.WinUI/`, `N/` = `native/src/`.
Owner decisions applied: all three protocols ship as one piece of work (DECISIONS 8); NDI licence approved.

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today |
|---|---|---|---|
| IO-11 [STU-30] | Receive up to 16 SRT feeds (listener or caller, host, port from 10000, latency, stream ID, passphrase), with picture and embedded sound | `W/Views/SourcesInputsPage.xaml:159-250` "SRT ingest"; `W/ViewModels/StudioViewModel.SrtIngest.cs`; `W/Models/SrtIngestSource.cs`; core `N/modules/SrtIngestCaptureAdapter.cpp`, `SrtFfmpegArgs.h` | Not built: `scripts/release-macos.sh:181-191` sets neither ingest option. The adapter has a POSIX path (`fork`/`execvp`, `:1210-1253`) that has never run on a Mac. No shell screen. |
| IO-12 [STU-30] | Receive up to 16 RTMP pushes, one listener URL each | `SourcesInputsPage.xaml:256-306`; `StudioViewModel.RtmpIngest.cs`; `W/Services/RtmpIngestSourceStore.cs` (saved, encrypted) | Same as above. |
| IO-13 [STU-31] | Use any NDI source on the network as an input, with its sound | No catalog: discovered sources appear in the capture device list with vendor `ndi` (`W/Services/ShowInputRosterService.cs:144-155`); core `N/modules/NdiReceiveCaptureAdapter.cpp` | Adapter is compiled only under `defined(_WIN32)` (`:19,29,447`) and loads the Windows DLL. No shell screen. |
| (all) | Assign a network source to a slot, see it in multiview, scenes, Tiles, ISO and the mixer; nudge its audio sync; see health | Sources arrive as `capture:<id>` devices, so everything downstream is unchanged | The Mac already maps vendor `srt`/`rtmp`/`ndi` to the Windows kind names for remote control (`M/ControlSourceId.swift:53-55`) and Tiles labels (`M/TilesPolicies.swift:88-90`). The slot picker has no group for them (`M/SourcesWorkspace.swift:72-104`). |

Findings that shape the work:

- **The bundled Mac FFmpeg can very likely decode ingest already.** Its configure line has no
  `--disable-everything` (`scripts/build-macos-ffmpeg.sh:224-229`), so the stock demuxers, decoders and
  scaler are in. The build audit does not check them; it checks encoders, protocols and muxers only.
- **Ingest does not yet use the Mac child guard.** Outputs spawn FFmpeg through `N/modules/PosixChildProcess.h`
  so a core crash cannot leave a child running. Ingest still forks directly. An orphaned ingest child keeps
  the port.
- **Every feed is decoded on the CPU and piped as 1920x1080 60 fps BGRA** (`SrtIngestCaptureAdapter.cpp:143-145`,
  `SrtFfmpegArgs.h:258-260`), about 500 MB/s per feed. On Windows a helper prepares these frames for the
  GPU; that helper is created only for D3D11 (`N/modules/ModuleComposition.cpp:437-438`). How the Metal
  compositor copes with several such feeds is not measured.
- **Earlier Mac planning already covered this** (`docs/superpowers/plans/2026-11-22-mac-outputs-ingest-browser-phase4.md`
  Tasks 10-11, spec section 5.2) but the ingest tasks were not done, and the three owner-hardware checks
  they need are still open (section 10).

## 2. Operator jobs

1. A remote presenter or a second site sends a camera over SRT from a phone app or hardware encoder; the
   operator gives them an address and puts the feed in a slot.
2. A guest's OBS or an event encoder pushes RTMP at the Mac for a pre-produced feed.
3. Another machine on the same network (a graphics PC, a PTZ camera, a second CoreVideo) is already sending
   NDI; the operator picks it from a list.
4. Mid-show a feed drops; the operator sees that at a glance, the picture follows the dropout rule, and the
   feed returns by itself when the sender reconnects.

## 3. macOS constraints and opportunities

- **Local Network privacy (macOS 15 and later).** Finding NDI sources and reaching LAN senders needs the
  user's consent, asked once and attributed to the app the user launched; refusal fails silently at the
  socket. The app needs `NSLocalNetworkUsageDescription`, and `NSBonjourServices` if it browses by Bonjour
  (Apple TN3179). Not present in the repo today. Which app the prompt names for our core child is
  unmeasured (outcomes row B-3).
- **Application firewall.** A listener asks "accept incoming connections?" unless the binary is signed and
  "automatically allow downloaded signed software" is on, which is the default (Apple Support HT201642).
  Expected to be silent for our signed FFmpeg; unmeasured (outcomes row I-1).
- **Ports.** 10000-10015 and 1935 are above 1024, so no administrator rights are needed.
- **NDI runtime.** The core finds the operator's `libndi.dylib` through `N/modules/NdiRuntimeCandidates.h`
  (environment variables, `/usr/local/lib`, the NDI SDK folder). The core's entitlements already allow
  loading it (`scripts/macos-core.entitlements`). Install location on a real Mac is unverified (rows N-1, N-2).
- **Secrets.** `M/KeychainStore.swift` exists and already holds stream keys.
- **Opportunity: hardware decode.** Apple Silicon decodes H.264 and HEVC in VideoToolbox. The argument
  builder already accepts extra input options (`SrtFfmpegArgs.h:233`), so the Mac can add
  `-hwaccel videotoolbox` without changing Windows arguments.
- **Opportunity: the Mac knows its own addresses.** It can show the exact address to give a sender instead
  of `0.0.0.0`.

## 4. Proposed Mac workflow

**Where.** The Sources tab, in one new section "Network sources" beside "Capture devices"
(`M/SourcesTable.swift:396`). One list for all three kinds, one Add button. Windows has two separate
expanders and no NDI list; a single list suits the Mac because the operator thinks "a feed from the
network", and the tab is already a table plus side sections, not a stack of expanders.

```
Network sources                                  2 live · 3 configured    [ + Add ]
SRT   Remote camera 1    srt://192.168.1.20:10000     ● Live 1080p30       Copy address  Edit  Remove
RTMP  RTMP 1             rtmp://192.168.1.20:1935/…   ○ Waiting for sender Copy address  Edit  Remove
NDI   STUDIO-PC (vMix)   found on network             ● Live 1080p60       Use in slot
NDI   PTZ-2 (Channel 1)  found on network             ○ Not connected      Use in slot
```

**Steps.**
1. `+ Add` opens a menu: SRT source, RTMP source. A popover asks only what is needed: SRT shows mode, port
   (pre-filled with the next free one from 10000), latency 120 ms, optional stream ID and passphrase; RTMP
   shows one URL field pre-filled `rtmp://0.0.0.0:1935/live/` plus a generated stream name.
2. The row shows the address the sender should use, built from the Mac's active interface, with **Copy
   address**. The RTMP stream path is masked in the row and copied in full; it never appears in names,
   status or logs (Windows rule, `W/Models/RtmpIngestSource.cs:24-25`).
3. NDI sources need no adding. They appear as found. If the NDI runtime is missing the section shows one
   line with a "Get NDI Tools" link. If Local Network access is refused it shows one line with "Open
   Privacy settings".
4. Assigning is the normal slot picker, which gains a **Network** group (prefixes "SRT · ", "RTMP · ",
   "NDI · "). **Use in slot** on a row assigns it to the first empty slot. Assigning starts the listener
   or receiver, as Windows does on connect.
5. Live: the row dot and the existing Signal and Audio columns show state. The audio nudge offered for
   cameras is offered for network sources too (they carry sound).

**Keyboard and pointer.** The list is keyboard reachable; Return edits, Delete removes after an inline
confirm when the source is in a slot, Cmd+C on a row copies the address. Right-click offers the same
actions. No new global shortcuts.

**Errors, each a sentence on the row.** Port in use ("Port 10000 is in use by another source or app");
invalid RTMP URL (Windows sentence); sender not connected ("Waiting for sender"); decoder failing
(the Windows health line: state, last frame age, error counts); feed stopped ("No new frames for 2.1 s");
build without the capability ("... is unavailable in this native build."). A feed that drops on Program
follows the existing dropout rule (`M/SourcePolicies.swift`), never a blank or a guess.

**Differences from Windows, on purpose.** One list instead of two expanders; copyable real address;
secrets in the Keychain; permission lines for Local Network and the firewall; zero sources allowed
(Windows refuses to remove the last one).

## 5. Behaviour that must be identical to Windows

- Wire: `configure-srt-ingest-sources`, `configure-rtmp-ingest-sources` (`N/core/MediaCore.cpp:1465-1467`),
  `connect-capture-device`; same field names, defaults (listener, `0.0.0.0`, port 10000+n-1, 120 ms) and
  caps (16 each).
- Device ids and vendors (`rtmp-ingest-NN`, `ndi-<hash>`, vendor `srt`/`rtmp`/`ndi`), so slots, show files
  and remote ids match. Sources are `capture:<id>`; picture and sound share that id.
- RTMP URL validity rule and its sentences (`RtmpIngestSourcePolicy.IsValid`); the SRT health line
  (`W/Services/SrtIngestStatusPolicy.cs`).
- Remote control: no new actions. `input.assign capture:<id>`, `source.capture.online.set` and the kind
  names `SrtIngest`/`RtmpIngest`/`Ndi` already exist and are supported on the Mac.
- On air: a network source is an ordinary source. Take, cue, dropout, ISO, the fader law and the
  frame-delivery rule apply unchanged. Config is re-sent on every core restart.
- A saved slot whose source is gone reads "Saved source unavailable", never a substitute.

## 6. What must be built, by layer

- **Shared core.**
  - `NdiReceiveCaptureAdapter.cpp`: remove the Windows-only condition and load the library through the
    same loader and candidate list as NDI output. **Touches a file Windows compiles**; Windows behaviour
    and its DLL search order must stay byte-for-byte, proven by the existing Windows tests.
  - `SrtIngestCaptureAdapter.cpp` POSIX branch only: spawn through `PosixChildProcess` and the child guard;
    verify the `pipe:3` audio path; pass Mac-only hardware-decode input options.
  - Feed frames to Metal efficiently (today only D3D11 gets the preparation helper).
- **Metal.** Accept ingest frames without per-frame CPU cost that threatens Program; measured in section 7.
- **Mac Zoom engine.** None.
- **Mac shell.** New `NetworkIngest.swift` (models, wire, policies, Keychain) and views; the Network
  section; picker group and `SourceType` cases in `M/SourcesWorkspace.swift`; audio nudge for network
  sources; re-send on core generation in `AppModel`; Diagnostics rows.
- **Packaging.** Turn on the three build options in `scripts/release-macos.sh` and the Mac CI job; extend
  the FFmpeg audit with the ingest demuxers, decoders and raw outputs; add the Local Network usage text
  (and Bonjour service types if required) to the app's Info.plist; licence notice for NDI.
- **Remote control and contracts.** No manifest change. Add Mac tests that a network source is
  assignable and reported with the Windows kind name.

## 7. How it is verified

- **Automated, on the Mac:** `SrtFfmpegArgsTest`, the health policy tests, `NdiReceiveFramePolicyTest`,
  `NdiPixelConvertTest`; a new loopback test (the bundled FFmpeg publishes SRT and RTMP to a listener and
  frames plus sound arrive); the NDI integration test un-gated for Apple, self-skipping visibly without a
  runtime; a kill-the-core test proving no ingest child or port survives.
- **Pixels and sound:** `scripts/validate-srt-ingest.mjs` for both transports on the Mac. It judges mean
  luma and audio peak in the Program recording, and that a restarted sender resumes on the same source.
  An equivalent run for NDI using our own NDI output as the sender.
- **Frame delivery:** the show drill with 1, 4 and 8 network feeds alongside Zoom load, on a quiet named
  machine, judged per frame. The result sets the number we state as qualified.
- **Shell:** policy tests for ids, ports, URL rule, masking, picker groups, core-restart re-send, and
  that no secret reaches prefs, logs or the support bundle.
- **Needs a person and hardware:** firewall on with a signed build (I-1); a clean user account for the
  Local Network prompt (B-3); a Mac with NDI Tools (N-1, N-2); a phone SRT app, OBS over RTMP, and an NDI
  sender on another machine, each taken to Program in a test meeting.

## 8. Size, dependencies, order

**L.** The SRT/RTMP core exists but is unproven on the Mac; NDI receive needs a loader port; the shell
surface is new; three OS-permission behaviours are unmeasured; and the CPU frame path may need Metal work
once measured. Waits for: C2 (16 slots) to make 16 feeds usable; the owner-hardware checks. Suggested
internal order, still one piece of work: packaging and loopback proof, then NDI loader, then shell, then
load measurement. Unblocks: remote-camera and second-site workflows, and receiving another CoreVideo's
NDI or SRT output.

## 9. Decisions for the owner

1. **Screen layout.** (a) One "Network sources" list with one Add button; (b) three separate sections as
   on Windows. Recommend (a).
2. **Do SRT sources survive a relaunch?** Windows forgets them each launch and keeps only RTMP. (a) Mac
   saves both, passphrase in the Keychain, and we file a Windows issue; (b) copy Windows. Recommend (a):
   a slot bound to a forgotten source reads "unavailable" every launch.
3. **NDI runtime.** (a) Operator installs NDI Tools, as NDI output does today; (b) bundle the NDI library
   in the app. Recommend (a) for this work, and (b) later if the approved licence covers redistribution;
   please confirm what the approval covers.
4. **How many feeds.** Allow 16 of each as Windows does, publish the measured number that holds 60 fps,
   and warn above it rather than refuse (consistent with decision 7). Recommend this.
5. **Removing the last source.** Windows keeps at least one SRT and one RTMP row. Recommend the Mac allows
   none.
6. **Hardware decode on the Mac.** Recommend on by default if the measurement shows it helps, with
   automatic fallback to software for a feed it cannot decode.

## Routing

Per ROUTING.md. A starting recommendation per work package; the controller may change it at dispatch.

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| Implementation plan for this spec | design | fable | fable (independent) | Design work; three protocols, unmeasured OS behaviour. |
| Build options on, FFmpeg audit extended, CI gates | packaging | sonnet | sonnet | Script changes with a clear pass/fail audit. |
| Info.plist Local Network text, Bonjour types, NDI notice | packaging | opus | opus, plus a fable pass before release | Entitlement and privacy-prompt surface. |
| Ingest spawn through the child guard; `pipe:3` audio; loopback and kill-the-core tests | shared core (POSIX branch) | opus | opus, adversarial | Network listener, child process and descriptor ownership; a mistake orphans a port or stalls audio. |
| NDI receive loader port off `_WIN32` | shared core | opus | opus | Shared `native/src` file that also ships on Windows. |
| Ingest frames into Metal; hardware-decode option | shared core, Metal | opus | opus, adversarial; fable after two failed rounds | Can put late or stale video on air; Metal resource lifetime. |
| Load measurement at 1, 4 and 8 feeds | measurement | opus | none (controller reviews results) | Quiet-Mac measurement run. |
| `NetworkIngest.swift` models, wire, URL and port policies, status line | Mac shell | sonnet | sonnet | Port of Windows logic with shared vectors. |
| Keychain storage, masking, redaction, persistence of sources | Mac shell | opus | opus, plus a fable pass before release | Credentials and redaction; persistence. |
| Network section views, picker group, audio nudge, Diagnostics rows | Mac shell | sonnet | sonnet | Shell feature from a precise plan. |
| Re-send config on core generation; saved-slot unavailable state | Mac shell | sonnet | opus | Touches on-air state after a core restart. |
| Remote-control tests for network sources (no manifest change) | remote control | sonnet | sonnet | Tests against existing actions. |
| Owner-hardware check write-up (I-1, B-3, N-1, N-2) | docs | haiku | sonnet | Mechanical recording of observed results. |
| Final whole-branch review | all | — | fable | Rule: final review is always fable. |

## 10. Not verified

- The POSIX ingest path, including `pipe:3` audio, has never run on a Mac.
- FFmpeg decoder and demuxer coverage is inferred from the configure line, not from the built binary.
- Firewall prompt behaviour for the signed FFmpeg (I-1); Local Network prompt and which app it names (B-3).
- Where NDI Tools installs `libndi.dylib` and whether a signed core can load it (N-1, N-2).
- Whether NDI discovery on macOS needs `NSBonjourServices` entries, and which.
- Metal cost of CPU BGRA frames at 1080p60 for several feeds; whether `-hwaccel videotoolbox` works with
  the current pipe output.
- What the approved NDI licence permits (redistribution, wording, logo).
- The SRT device id format was not read from `SrtIngestSource.DeviceId`; RTMP and NDI ids were.
- Apple document numbers (TN3179, HT201642) are cited from memory, not fetched.
