# C16 Audio and media gaps: design spec

Verified 2026-12-02, read-only, against `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `N/` = `native/src/`, `W/` = `native-shell/CoreVideoPro.WinUI/`.
Lead document: `docs/superpowers/plans/2026-11-22-mac-audio-phase4.md` Tasks 7-12 (checked below; where
this spec departs from it, it says so). The 1.3 branch changes none of the files this cluster rests on
except `N/rpc/JsonRpcServer.cpp` (unrelated graphics commands).

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today |
|---|---|---|---|
| AUD-21 | Bring everything the computer plays into the console as one source | `W/Services/AudioCaptureDeviceDiscoveryService.cs:35-39,117-137`; WASAPI loopback `N/modules/WasapiAudioCaptureSourceAdapter.cpp:287` | Missing. No tap symbol in `M/` or `N/`. The core refuses a default loopback and tells the operator to install BlackHole (`N/modules/CoreAudioCaptureSourceAdapter.cpp:232`). `M/LocalAudioSource.swift:12-13` says so. |
| AUD-22 | Trim one Zoom guest's lip sync (±10 ms steps, ±200, reset; gone when the guest rejoins) | `W/Views/AudioPage.xaml:1014`, `W/ViewModels/GuestAvSyncController.cs` | Missing in the shell only. Core command (`N/rpc/JsonRpcServer.cpp:264`), snapshot (`N/core/CoreStateCapture.cpp:740-760`) and `GuestAvSyncTest` (`native/CMakeLists.txt:1119`) are on the Mac build. The model already has what the control needs: `selectedAudioStripId` (`M/AppModel.swift:5004`), `zoomAudioSourceIds` (`:494`). |
| IO-5 | Put an audio-only clip (a bed, a sting, a voice-over) on air | Cued like any asset: `StudioViewModel.cs:14534` `AddSelectedMediaAssetToPreview` | Refused by the shell only: `M/AppModel.swift:5851-5854`. **The reason given there is stale.** The core now gives an audio bed one transparent picture so the layer draws nothing (`N/modules/MediaClipDecoder.cpp:187-207`), keeps it alive on its audio (`N/core/MediaTransports.h:752-777`), and the AVF reader reports `NoVideoTrack` (`N/modules/AVFoundationMediaDecoderAdapter.mm:444,567`). |
| IO-7 | Hear a bin asset before it goes to air, without it reaching Program | `W/Controls/MediaAssetPreviewHost.xaml.cs:158-184` (a `MediaPlayer`, not muted, no device set, so it plays on the Windows default output) | Picture only: `M/MediaPreviewPlayer.swift:5-6,48,55` forces `isMuted = true`. Audio files get no local player at all (`M/ShellApp.swift:1730-1746`). |

## 2. Operator jobs

1. A guest on a slow connection is visibly out of sync; the A1 pulls that one guest's audio or video until the lips match, mid-show.
2. A YouTube clip, a soundboard app or a browser tab needs to be heard by the audience now, without rewiring the Mac.
3. Walk-on music or a voice-over file starts on a Take and runs under the scene.
4. Before airing a clip, the operator checks in headphones that it is the right file and the level is sane.

## 3. macOS constraints and opportunities

- **Process tap.** `AudioHardwareCreateProcessTap` is macOS 14.2+ and Objective-C only (Xcode SDK
  `CoreAudio/AudioHardwareTapping.h:43-44`). The owner raised the minimum to 14.2 (DECISIONS 1), so the
  plan's "unsupported, use BlackHole" state (plan OD-7) is dropped: one path, no version gate in the UI.
  The floor itself is still 13 in `mac-shell/Package.swift:6`, `scripts/make-macos-shell-bundle.sh:129,206`
  and `scripts/check-macos-camera-extension.sh:142`; that change must land first.
- **Permission.** A tap raises the "System Audio Recording" TCC prompt and needs
  `NSAudioCaptureUsageDescription`. There is no public preflight; a denied tap is expected to deliver zeros.
  The core is a bare helper executable spawned by the shell, so which app the prompt names is unknown until
  tried on a signed bundle (plan Task 9, Q1-Q4).
- **No endpoint, so no endpoint guard.** WASAPI loopback hears our own monitor and Windows guards by
  endpoint equality. A tap is per process: the only feedback protection is excluding our own processes.
  `CATapDescription.bundleIDs` and `processRestoreEnabled` are macOS 26+ (`CATapDescription.h:135-136,
  166-167`); on 14.2-25 exclusion is by audio process object and must be rebuilt when our engine respawns.
- **Opportunity.** Because a tap is per process, the Mac can later offer "one app only" (for example just
  the browser). Not parity; listed under decisions.
- **Audition routing.** `AVPlayer.audioOutputDeviceUniqueID` (macOS 10.9+, `AVPlayer.h:590`) sends one
  player to one Core Audio device by UID. The shell already persists the monitor device by UID
  (`M/MonitorOutputDevice.swift`). No permission involved.
- **HIG.** Per-object adjustments belong in a popover anchored to the object and in its context menu;
  permission denials link to the exact System Settings pane.

## 4. Proposed Mac workflow

**Guest lip sync (Audio > SHOW).** Select a guest strip. In the rack column under the channel name a
button shows the current trim ("Lip sync 0 ms"). It opens a popover:

```
┌ GUEST LIP SYNC · Dana R. ────────────────┐
│ Audio later ◀──────●──────▶ Video later  │
│   [ −10 ]   [  +40 ms  ]   [ +10 ]       │
│   Audio +40 ms later          [ Reset ]  │
│ Cleared when the guest rejoins.          │
└──────────────────────────────────────────┘
```

Left/Right arrows step 10 ms, Option-0 resets, Esc closes. The same item ("Lip Sync…") is on the strip's
right-click menu (C18 owns the menu). The button is dimmed, with the reason as its help text, for any strip
that is not a live Zoom guest and in Program-mix audio mode. Differences from Windows: a slider instead of
a number box plus Apply (each step applies at once, which is what a nudge-by-ear job needs), and the
control is offered only on real guest strips (Windows also enables it on the local and media strips, where
the core silently drops the value; plan OD-4). On a core restart the shell clears its copy and does not
re-send: the new core is a new guest incarnation.

**System audio (Audio > SETUP > Local audio source).** The device menu's first item is
"System audio (all apps)", above the input devices. Choosing it and switching the source on raises the
macOS prompt once. Never selected by default (it would prompt unasked; Windows defaults to loopback
because Windows has no prompt). It is the same `local-machine-audio` strip with the same five default
sends, so routing, fader and remote routes are unchanged.

```
Local audio source                      [ On ]
Device   [ System audio (all apps)        ⌄ ]
● Audio detected · 48 kHz
```

States under the menu: "Starting system audio"; "Audio detected"; "No audio detected. If something is
playing, allow CoreVideo Pro under Privacy & Security > Screen & System Audio Recording. [Open Settings]";
"System audio could not start (code)". CoreVideo Pro's own output (monitor, audition, Zoom engine) is never
captured. Difference from Windows: Windows lists one loopback entry per output device; the Mac has one
entry because a tap does not belong to a device.

**Audio-only clip (Media tab).** "Cue in Preview" works for an audio file exactly as for a clip; Take rolls
it from the top. Because nothing shows in Preview, the cue must be visible elsewhere: the bin row gets the
existing cued/playing indicator, the status reads "Bed cued in Preview; Take to start playback on Program",
and the scene's layer list shows the item with a speaker glyph and no canvas box. Level is the Media strip.

**Audition with sound (Media tab).** The existing Audition button plays the selected asset on the
**monitor output device** at the monitor volume. A speaker toggle beside it (default on) silences it for a
picture-only check. Audio files gain a compact player (name, position, duration). Space toggles audition
when the bin has focus.

```
[ ▶ Audition ]  [ 🔈 ]  on MOTU M2 (monitor)            [ Cue in Preview ]
```

Audition is silent, with the reason shown, when: the asset is on Program (the monitor bus already carries
it; a second copy would be out of step); or the monitor device is the same device as an enabled local
audio source, or `monitorFeedbackRisk` is set (the sound would loop back into Program). If the chosen
monitor device is unplugged it follows the existing fallback and warning. Difference from Windows: Windows
plays on the system default output with no guard; the Mac honours the owner's rule (DECISIONS 13).

## 5. Behaviour identical to Windows

- Lip sync: wire command and payload, step 10, clamp ±200, revision gating, serialised sends, cleared on
  leaving the meeting and on rejoin; label and status strings from `GuestAvSyncController.cs`.
- System audio: source id `local-machine-audio`, default sends, strip law (no strip, no bus), session and
  persistence through the existing local-source prefs.
- Audio bed: cue and Take semantics, "already cued" refusal text, playback governed by the `media` strip
  alias, pause/resume through `set-media-transport`, plays once unless the asset is a loop.
- Audition never changes on-air state and sends nothing to the core.
- Remote control: Windows has no action or feedback for any of the four (`contracts/control.manifest.json`
  lists only mastering, monitor, route, vst, zoomMode, rundown). None are added.
- Show files: nothing new is stored; lip sync is session-only on both platforms.

## 6. What must be built, by layer

- **Shared core (system audio only).** New `N/modules/ProcessTapPolicy.h` (pure: exclusions, rebuild and
  debounce decisions), `CoreAudioProcessTap.{h,mm}` behind an `IProcessTapPlatform` seam, a
  `coreaudio-tap-loopback` kind in `CoreAudioCaptureSourceAdapter.cpp`, built on its own worker thread
  (never inside `configure()`, which runs under `coreMutex`). Rebuild on default-output, sample-rate,
  process-list and coreaudiod-restart events. **Touches Windows:** a new `digitalSilence` field on
  `CaptureAudioSourceMetrics` in `N/modules/Interfaces.h` and a `captureDigitalSilence` snapshot field in
  `N/core/CoreStateCapture.cpp`. No Windows behaviour change, but `Interfaces.h` is included everywhere:
  clean rebuild and `npm run contract:check`.
- **Metal.** Nothing new. Confirm the bed's transparent 2x2 frame draws nothing (section 10).
- **Mac Zoom engine.** No code. It must be in the exclusion list.
- **Mac shell.** New `M/GuestAvSync.swift`, command in `M/CoreCommands.swift`, button in
  `M/AudioWorkspace.swift` (rack, near `:283`); system-audio entry, states and hint in
  `M/LocalAudioSource.swift` (the entry must not depend on the input-device list or a snapshot, so it
  reaches a respawned core's first reassert); delete the refusal at `M/AppModel.swift:5851-5854` and invert
  `media-review/cue-refuses-audio-only`; `M/MediaPreviewPlayer.swift` gains device UID, volume and a pure
  "may this audition be audible" policy; audio player in `MediaSelectedCard` (`M/ShellApp.swift:1722`).
- **Packaging.** `NSAudioCaptureUsageDescription` in `scripts/make-macos-shell-bundle.sh` (location to be
  confirmed by the spike); the 14.2 floor; CHANGELOG "Not yet" lines 70-74 removed.
- **Remote control, contracts.** Snapshot schema only.

## 7. How it is verified

- **Lip sync.** Shell tests transcribed from `W.Tests/GuestAvSyncControllerTests.cs` plus generation reset
  and non-guest refusal. Audio/video evidence: add `--guest-av-offset-ms` to `scripts/validate-av-clap.mjs`
  (absent today) and show the clap skew moves by the offset (+40 ms gives −40 ± 17). Live: owner trims a
  real guest and sees it clear on rejoin.
- **Audio bed.** Record Program while a 440 Hz WAV is taken: the recording's decoded audio carries the tone
  at the Media fader level, Program mean luma and a pixel hash are unchanged against the same scene without
  the bed, and the Media fader at zero silences it. Bed longer than the stall backstop plays to its end.
- **Audition.** Policy tests for every silent case. Real check on a two-device Mac: tone present on the
  monitor device, absent from a Program recording, with system audio enabled at the same time (proves the
  shell is excluded from the tap).
- **System audio.** Policy tests on every build; adapter tests with a fake platform (configure returns
  while the build is blocked; rate change never mislabels a frame; engine appearing rebuilds exclusions).
  Then on the **installed, signed build only**: prompt names the app; deny shows the hint; a −20 dBFS 1 kHz
  tone records at −20 ± 1 dBFS and 1000 ± 5 Hz, including across an output-device switch; with the monitor
  on and nothing else playing the source stays digitally silent for 30 s; no orphan aggregate after
  `kill -9`; `mac-show-drill.py --load 8` passes per-frame with the tap on, on a quiet machine.
- Needs hardware or a live session: second audio device, real meeting with a guest, signed install.

## 8. Size, dependencies, order

- **C16a: lip sync, audio bed, audition.** M. Shell only, no dependencies, can start now. Order: audio bed
  (S, mostly deleting a refusal and proving pixels), lip sync (S-M), audition (S-M).
- **C16b: system audio.** L. Two-day spike on a signed bundle first; the spike can stop the design (TCC
  attribution from a helper). Waits for the 14.2 floor. Audition's "shell is excluded" proof waits for it.
- The inventory's single "M" understates this: three small shell items and one native feature with
  permission, signing and threading risk. Unblocks: CHANGELOG parity claims for audio; C20's permissions
  checklist gains one row.

## 9. Decisions for the owner

1. **Split C16 into a (now) and b (after spike)?** Recommend yes.
2. **Which apps does system audio capture?** (a) everything except CoreVideo Pro's own processes, including
   the operator's own Zoom app, as Windows does; (b) also exclude Zoom.app to prevent doubled guests.
   Recommend (a), with a later "choose apps" option as a Mac extra.
3. **Audition when Monitor is switched off:** (a) audition still plays (Monitor governs the Program feed,
   Audition is its own explicit button); (b) Monitor off silences audition too. Recommend (a).
4. **Audition default:** sound on when Audition is pressed (recommended, matches DECISIONS 13), or off
   until the speaker toggle is clicked.
5. **Lip sync control:** slider popover with immediate apply (recommended) or the Windows number box plus
   Apply.
6. **If the spike shows the prompt cannot be attributed to CoreVideo Pro from the helper:** launch the core
   as its own bundle, or create a public aggregate device in the shell (visible in every app's device
   menu, leaks on a crash). Recommend deciding only with spike evidence.
7. **Windows issues to file, not fix here:** audition plays on the default output and can reach Program
   through a loopback source; lip sync is enabled on non-guest strips.

## 10. Not verified

- Every tap behaviour marked for the spike: which app the prompt names, where the usage string must live,
  whether denial is detectable, whether AUHAL can read a private tap aggregate, exclusion of a respawned
  engine, behaviour on device and rate changes. Nothing was run.
- The exact System Settings pane name on macOS 14.2 through 27.
- That Metal draws the bed's fully transparent 2x2 BGRA frame as nothing, and how the Mac scene editor
  shows a layer whose asset has zero natural size. The decoder tests exist; no Program pixel test was found.
- That an audio bed's sound reaches Program end to end on the Mac build (decoder and transport tests were
  read, not run).
- That two clients (core monitor adapter and the shell's AVPlayer) share one output device cleanly on all
  interfaces, and the latency of AVPlayer on a non-default device.
- Whether the Windows preview's sound is in practice captured by a Windows loopback source (inferred from
  code: no device or mute is set).
