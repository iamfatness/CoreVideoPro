# Mac parity inventory, consolidated (step 2)

Sources: 01-05 in this folder. Verified 2026-12-02, read-only, against `origin/main` 8c80791d and
`origin/feat/graphics-operate` 8a460dff (PR #1285). Nothing was built or run.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `N/` = `native/src/`.

## 1. Counts

| | have | partial | missing | os-limited | unverified | total |
|---|---|---|---|---|---|---|
| Raw (5 files) | 148 | 36 | 79 | 7 | 2 | 272 |
| De-duplicated | 133 | 34 | 65 | 7 | 1 | 240 |
| After verification (section 3) | 134 | 33 | 65 | 7 | 1 | 240 |

32 rows are aliases of a row in another area (canonical first, alias in brackets):

- have (15): OPS-07/09 [STU-5, IO-36]; OPS-13 [STU-67]; OPS-63 [STU-4]; OPS-58 [STU-12, AUD-27]; STU-43/44 [OPS-41];
  STU-17 [OPS-42]; AUD-19/20 [STU-42]; AUD-9 [STU-63]; GFX-9 [STU-27]; OPS-65 [IO-20]; OPS-44 [IO-33];
  STU-9 [AUD-26]; OPS-24 [AUD-25].
- partial (2): OPS-60 [STU-6]; OPS-15..23 [GFX-51].
- missing (14): OPS-60/61 [GFX-52, AUD-30]; IO-11/12 [STU-30]; IO-13 [STU-31]; IO-9 [STU-32]; IO-10 [GFX-25];
  OPS-10 [STU-62]; OPS-11 [STU-68]; OPS-08 [IO-40]; IO-39 [GFX-47]; IO-42 [OPS-39, AUD-32]; IO-45 [OPS-40];
  GFX-45 [OPS-37].
- unverified (1): IO-14 [STU-54].

Two alias pairs disagreed (IO-14/STU-54, IO-45/OPS-40); section 3 settles them.

## 2. Gap clusters

Layers: SC shared core, MT Metal, ME Mac engine, SH Mac shell, PK release packaging, RC remote control only.
"Workflow" = a new Mac operator workflow must be designed; otherwise capability-only.

| # | Cluster | Members | Operator cannot | Layers | Hard dependencies | macOS constraints | Workflow | Size | In progress |
|---|---|---|---|---|---|---|---|---|---|
| C1 | Program buffer and frame delivery | IO-42 [OPS-39, AUD-32], OPS-27, IO-43 | Absorb a late render with a 2/3-frame buffer; prove per-frame delivery | MT, SC, SH, RC | none | Needs a Metal buffer; nothing D3D carries over | no | L | S1-S3 in progress |
| C2 | Show input scale | STU-28, STU-35 | Use 16 slots; rely on auto-assign stopping at 8 Zoom guests | SH | none | none | no | S | 16 slots in progress |
| C3 | Zoom screen share and route targets | STU-25, STU-24 | Put a guest's screen share on air; target spotlight or a role | SH, ME (live test) | none | none | small | M | no |
| C4 | Network ingest | IO-11, IO-12 [STU-30], IO-13 [STU-31] | Bring SRT, RTMP or NDI in as a source | PK, SC (NDI is `_WIN32`), SH, RC | C2 for slot count | Listener ports trigger the firewall prompt; NDI needs a dlopen path and NDI Tools | yes (add/remove network source) | L | no |
| C5 | Browser sources and web graphics | IO-9 [STU-32], IO-10 [GFX-25], OPS-29 | Use a web page as a source or overlay | PK, SH, RC, host untested | Web page rows need #1285 | WKWebView offscreen replaces WebView2; helper must be signed and bundled | yes | M-L | no |
| C6 | Scene builder depth | STU-16, 18, 21, 22, 23, 60 | Zoom/pan a source in its box; add text or colour items; undo, lock, fit/centre; move the Tiles wall and layer over it; start from Panel/Closing presets; name a scene on creation | SH (MT check for text/fill) | none | none | partly | L | no |
| C7 | Tile names and Tiles remote | STU-61, GFX-26, OPS-10 [STU-62] | Show names on Tiles; drive Tiles remotely | SH, RC, SC via #1285 | GFX-26 needs #1285 | none | no | M | no |
| C8 | Graphics operate (1.3 behaviour) | GFX-3, 4, 5, 7, 10, 11, 12, 13, 14, 24, 30, 46 | Update a graphic on air; slots; scene ties; 32 instances; thumbnails; air clock; caption rows; operate from Studio; toggle F-keys | SC via #1285, MT (thumbnails), SH | #1285 merged | F-keys are media keys by default | yes (Studio rail equivalent, key map) | XL | no |
| C9 | Graphics playlist and library | GFX-15, 33, 34, 35, 36, 41, 44, STU-41 | Add, remove, duplicate or reorder rows; pick a pack look; use starters; import packages, images, logos; bind fields; edit a source's lower-third text | SH | Build on the 1.3 Manage model (#1285) | none | yes | L | no |
| C10 | Graphics authoring | GFX-37, 38, 39, 40, 29, 31 | Build or design a graphic; set the palette; sample a colour | SH, MT (authoring preview, colour sample unverified) | C9 | none | yes | XL | no |
| C11 | Remote data feeds | GFX-42, 43 | Drive graphics from Sheets, RSS, JSON or a push API | SH | C9 | Credentials in Keychain | no | M | no |
| C12 | Show portability and file safety | GFX-45 [OPS-37], OPS-36, OPS-33, OPS-35 | Move a show between machines or platforms; recover corrupt settings; roll back an upgrade | SH | `.cvpgraphics` needs #1285; OPS-33/35 do not | none | small | M | no |
| C13 | Graphics remote control | OPS-15..23 [GFX-51], graphics fields of OPS-30/31 | Run graphics from Companion, OSC or HTTP | RC where the local feature exists | C8, C9 | none | no | M | no |
| C14 | NDI completeness | OPS-08 [IO-40], IO-38, IO-39 [GFX-47], GFX-48 | Toggle NDI remotely; send NDI at 60 fps; send a graphics key | RC, SH, MT (key pass) | Key and 60 fps after C1 | NDI runtime installed by the operator | no | M | NDI control actions in progress |
| C15 | Stream and canvas options | IO-26, 27, 28, 29, 30, 46, 24, 17, 32, IO-45 [OPS-40] | Stream H.265, at 60 fps, above 20 Mbps, at its own size; use platform presets; run a 50 fps canvas | SH (core already encodes HEVC) | 60 fps acceptance after C1 | No AV1 and one encoder on Apple Silicon; no VRAM tiers | no | M | no |
| C16 | Audio and media gaps | AUD-21, AUD-22, IO-5, IO-7 | Capture system audio; fix a guest's lip sync; air an audio-only clip; audition with sound | SH; SC + SH for system audio | none | Process tap needs macOS 14.2+ and a TCC prompt; app targets 13 | small | M | no |
| C17 | Comms | AUD-34..41 | Use talkback without setting an env var | SH (remove gate), ME | Live session with a co-host | none known | no | S | awaiting live test |
| C18 | Context menus, jump-to-edit, workspace | OPS-60 [STU-6, GFX-52, AUD-30], OPS-61, OPS-28, OPS-59, OPS-11 [STU-68], OPS-64 | Right-click an object for its actions; jump to its editor and back; resize the split; reach commands from the menu bar | SH, RC | Graphics menus after C8 | Menu bar and Cmd shortcuts are the Mac convention | yes | M | no |
| C19 | Supportability | OPS-46, 47, 49, 50, 51, 52, rest of OPS-30/31 | Send a crash report; keep the last session's core log; see CPU/memory/disk; hear about updates; get a triage summary | SH, PK | none | Crash reports are `.ips`; a Finder launch has no shell env | no | M | no |
| C20 | Install lifecycle and first run | OPS-55, OPS-43, OPS-54, OPS-56 | Uninstall cleanly; be guided through permissions | PK, SH | none | TCC prompts; system extension approval; no pkg uninstaller | yes (permissions checklist) | S-M | no |

Verification-only, no spec: IO-14 [STU-54] capture-card embedded audio needs a card on the bench.
Out of scope rows that sit inside clusters: OPS-21 and feedback `autoLowerThirds` (Set & Forget).

## 3. Verification of the 20 claims that most affect scope

| # | Claim (IDs) | Verdict | Evidence |
|---|---|---|---|
| 1 | Zoom screen share cannot be put on air from the Mac shell (STU-25) | confirmed | Core handles `set-screen-share-source` (`N/core/MediaCore.cpp:1495`); the engine subscribes shares (`native/zoom-engine/engine/main-macos.mm:1680-1857`). In `M/` "screen-share" appears only in a comment (`AppModel.swift:61`), an audio routing row (`:4604`) and lower-third subject kinds. No route mode or command is sent, and `ZoomSourceBudget.swift` never requests a share. Shell-only gap. |
| 2 | Corrupt prefs reset silently (OPS-33) | confirmed | `M/ShellPrefs.swift:405-410`: `try?` decode, any failure returns `ShellPrefs()`. No backup, no notice. |
| 3 | A 9th guest is auto-assigned and gets no video (STU-35) | confirmed | `M/ShowInputAssignmentLaw.swift:83-98` `fill` has no cap; Windows stops at `MaxAutoAssignedZoomSlots` (`ShowInputRosterService.cs:19,405`). Mac budget is 8 (`ZoomSourceBudget.swift:33`). Today it affects slots 9-10 only; **with 16 slots it affects up to 8 guests, so C2 must port the cap.** |
| 4 | H.265 streaming is missing only in the shell (IO-27) | confirmed | Core maps h265 to `hevc_videotoolbox` (`N/modules/EncoderPolicy.h:79-109`). Shell hard-codes `"videoCodec": "h264"`, `"allowEnhancedRtmp": false` (`M/StreamDestinations.swift:154-178`). |
| 5 | A Mac browser host exists but is not built (IO-9) | confirmed | `native/browser-host/main-macos.mm`; CMake target `native/CMakeLists.txt:549-556` (WKWebView). `scripts/release-macos.sh:184-191` does not set the flag; `make-macos-shell-bundle.sh:182` says it is not bundled; `M/Overlays.swift:18` "DELIBERATELY NOT BUILT". The core adapter has non-Windows paths (`BrowserSourceHostAdapter.cpp:16,624`). Host untested in any release. |
| 6 | Mac has 10 slots (STU-28) | confirmed | `M/ShowInputAssignmentLaw.swift:16`. |
| 7 | SRT/RTMP/NDI ingest are not on the Mac (IO-11/12/13) | partly | Not built: confirmed (`release-macos.sh:184-191`). NDI receive is `_WIN32`-only (`NdiReceiveCaptureAdapter.cpp:19`). The table's open caveat is half resolved: the bundled FFmpeg is built with libsrt and audited for rtmp/srt protocols (`scripts/build-macos-ffmpeg.sh:81-94,228`). Demuxer/decoder coverage for ingest was not confirmed. |
| 8 | No way to add, remove, duplicate or reorder playlist rows (GFX-15) | confirmed | Only `addDefaultRows` (`M/GraphicsModel+Playlist.swift:122`); the only remove functions are for layouts and templates. |
| 9 | No Builder or Designer (GFX-37/38) | confirmed | `M/GraphicsDesignPane.swift:19`; disabled actions `GraphicsDataSheets.swift:91-97`, `GraphicsInspector.swift:150`. |
| 10 | 1.3 graphics core features exist only on the branch (GFX-11/12/14/26) | confirmed | `GraphicsSlots.h`, `GraphicsSceneTies.h`, `GraphicsTileNames.h`, `GraphicsInstanceThumbnails.*` are in `N/graphics/` on the branch and absent on main. The branch changes 9 `mac-shell` files (195 lines), mostly the generated manifest. The shared core arrives with the merge; the shell work does not. |
| 11 | No NDI graphics key on Metal (IO-39) | confirmed | No `selectGraphicsKey` override in `MetalCompositorAdapter.mm`; default returns false (`N/modules/Interfaces.h:1533`). |
| 12 | No Program buffer on Metal (IO-42) | confirmed | Only `D3DProgramBuffer.h` on main; Metal has pass timers, no buffer. |
| 13 | Comms is hidden behind an env var (AUD-34..41) | confirmed | `M/AppModel.swift:7034` `COREVIDEO_SHELL_COMMS == "1"`. |
| 14 | Guest lip sync is shell-only work (AUD-22) | confirmed | Core command at `N/rpc/JsonRpcServer.cpp:264`; no symbol in `M/`. |
| 15 | Source zoom/pan missing (STU-22) | confirmed, narrower | `SceneLayer` has no scale/offset (`M/AppModel.swift:117-128`), but the core already parses `sourceScale`/`sourceOffsetX/Y` (`MediaCore.cpp:2338-2340`). Shell work; Metal honouring it was not checked. |
| 16 | Stream and NDI fixed at 30 fps, no 50 fps canvas (IO-28/38/46) | confirmed | `"fps": 30` (`M/StreamDestinations.swift:153-177`); `ndiStreamFps { 30 }` (`M/NdiOutput.swift:99`); picker 60/30/24 (`M/SettingsPane.swift:64-71`). |
| 17 | Core log is lost on relaunch; no crash offer; crash count always 0 (OPS-47/50/51) | confirmed | `CoreLog` calls `createFile(contents: nil)` at launch (`M/AppModel.swift:7229-7235`); `crashReports: { [] }` (`:6578`); no `CrashReport*.swift` exists. |
| 18 | Capture cards are unverified (STU-54) | **wrong** | IO-14 is right. Windows' DeckLink/AJA SDK adapters are published "omitted / no-live-pixels" (`N/modules/ModuleComposition.cpp:599-607`), so Windows cards also arrive through the OS camera stack; Mac enumerates `AVCaptureDeviceTypeExternal` (`AvfCaptureDeviceAdapter.mm:376`). Status `have`; embedded audio still untested. |
| 19 | GPU-limit guard is missing (OPS-40) | **wrong status** | Same capability as IO-45. There are no VRAM tiers on Apple Silicon, so it is `os-limited`, pending an owner decision on a chip/memory equivalent. |
| 20 | HLS is partial because https is not verified (IO-24) | partly | The code fact is right (`N/modules/RtmpFfmpegArgs.h:190-201`: the HLS branch returns before `-tls_verify`). But the builder is shared, so Windows passes the same arguments. It is a security defect on both platforms, not a parity gap. Reclassified `have` for parity; keep the defect in C15. Whether Windows' FFmpeg verifies by default is not established from the repo. |

Result: 16 confirmed, 2 partly, 2 wrong. Corrections: STU-54 to `have`; OPS-40 to `os-limited`; IO-24 to
`have` plus a shared defect; STU-35 grows with 16 slots; STU-22, STU-25, AUD-22 and IO-27 are shell-only.

Also confirmed in passing: `transport.ndi.*` blocked on main (`contracts/control.platforms.json:27-29`);
deployment target macOS 13 (`mac-shell/Package.swift:6`).

## 4. Owner questions

1. **macOS minimum.** The app targets 13; system audio (AUD-21) needs 14.2+. Recommend raising the minimum to
   14.2 rather than shipping a version-gated feature.
2. **Graphics authoring on Mac (C10, XL).** Full Designer parity, or ship operate + playlist + import first?
   Recommend C12 and C9 first so shows authored on Windows run on Mac, Designer last.
3. **Legacy graphics.** Windows 1.3 retired the legacy keyer, cue rack and cue workspace (GFX-36, GFX-49,
   OPS-19). Recommend the Mac does not build them and retires its legacy keyer when C8 lands.
4. **NDI graphics key.** Marked "out of scope for macOS 1.0" in the contract. Recommend in scope for parity,
   after the Program buffer.
5. **View modes (OPS-11).** The Mac has one Studio view. Recommend dropping `view.setMode` as not applicable.
6. **Jump-to-edit remote actions (OPS-28).** 1.3 calls them Windows only. Recommend Mac context menus and
   Edit/Back locally, remote `ui.edit.*` later.
7. **GPU limits guard (IO-45).** Recommend an advisory notice keyed on chip class, not a refusal.
8. **Network ingest scope and order (C4).** Recommend SRT and RTMP first (FFmpeg already carries them), NDI
   receive after the NDI licence question (roadmap D6).
9. **Update check, crash upload, telemetry key (C19).** Windows' update check is off by default. Recommend
   crash offer and log retention now; update check when a feed exists.
10. **Uninstall (OPS-55).** Recommend an in-app "Remove CoreVideo Pro components" action plus a documented
    script.
11. **Auto lower-thirds remote actions (OPS-21).** Recommend marking them not applicable with Set & Forget.
12. **Capture cards.** Which card can be put on the bench to settle embedded audio?
13. **Audition with sound (IO-7).** Muted by design (D4). Recommend audible audition through the monitor device.

## 5. Proposed specs and order

One spec per cluster. Lanes run in parallel; order within a lane is top to bottom.

| Lane | Start now (before #1285, before buffer) | After #1285 merges | After Program buffer lands |
|---|---|---|---|
| A Core/Metal | C1 (in progress) | | C14 key and 60 fps; IO-43 requalification |
| B Studio shell | C2 (in progress), C3, C6, C18 (non-graphics menus) | C7, C18 graphics menus | |
| C Graphics | C12a (prefs backup, upgrade backup) | C8, then C9, then C13 and C11, then C10; C12b (`.cvpgraphics`) | |
| D Audio | C17 (live test, ungate), C16 | | |
| E Outputs/ops | C14 control (in progress), C15, C19, C20, C4, C5 sources | C5 web page rows | C15 60 fps acceptance |

Suggested first five specs: C3, C12a, C15, C16, C6 (shell-led, no dependencies). Write the C8 spec now
against the branch; build it only after #1285 merges.
