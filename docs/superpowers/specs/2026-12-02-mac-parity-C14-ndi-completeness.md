# C14 NDI completeness: design spec

Verified read-only on 2026-12-02 against `origin/main` 8c80791d, `origin/feat/graphics-operate` 8a460dff (Windows 1.3),
`origin/feat/mac-ndi-control-actions` 4116bc8b (PR #1297) and `origin/feat/mac-program-buffer` 78f66be8 (PR #1296).
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `W/` = `native-shell/CoreVideoPro.WinUI/`, `N/` = `native/src/`.

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today |
|---|---|---|---|
| IO-40 [OPS-08] | Turn NDI on/off remotely, read its state | `transport.ndi.set/toggle`, feedback `ndi` (`W/Services/StudioControlSurface.cs:274-277`) | Blocked on main (`contracts/control.platforms.json:27-28,129`). Built in PR #1297; not part of this spec's build. |
| IO-38 | Send NDI at the stream frame rate, up to 60 | NDI row takes the stream profile's fps (`W/ViewModels/StudioViewModel.StreamDestinations.cs:63-75`) | `ndiStreamFps { 30 }` (`M/NdiOutput.swift:99`). The core feeds NDI from a CPU copy of Program made on every second full tick (`N/compositor/MetalCompositorAdapter.mm:257-275`, `harvestAndKickFullResTap`), so 30 unique pictures a second is the ceiling whatever the shell asks for. |
| IO-39 [GFX-47] | Send on-air graphics with transparency as a second NDI source for a downstream switcher | `renderGraphicsKeyPass` + `D3DGraphicsKeyTap` (`N/modules/D3D11CompositorAdapter.cpp:3945`), sender role `GraphicsKey` (`N/modules/NdiOutputSenderAdapter.cpp:49`), settings rows and summary (`W/ViewModels/StudioViewModel.cs:1945-1959`) | Metal has no `selectGraphicsKey` / `supportsGraphicsKey` override, so `ndi-graphics-output` reads `omitted (compositor-has-no-graphics-key)` (`N/modules/ModuleComposition.cpp:540-542`). Shell shows "NDI graphics key is not available on Mac." (`M/NdiOutput.swift:36`). |
| OPS-08 (key part) | Turn the key on/off and name it remotely | `transport.ndi.graphicsKey.set` (`W/Services/NdiGraphicsKeyControl.cs`); state `ndiGraphicsKeyOn`, `ndiGraphicsKeyName` | `notApplicable` (`control.platforms.json:29`). PR #1297 lists the `graphics-key-equals-program` vector as a Mac exclusion. |
| GFX-48 | See a small live picture of exactly what the key carries | 1.3 only: `renderGraphicsKeyPreview`, 480x270, leased (`N/modules/GraphicsKeyPreview.h`, `W/Controls/GraphicsRailOnAir.cs`) | Not on main for either platform. On 1.3 only D3D11 overrides `supportsGraphicsKeyPreview` (`Interfaces.h:1538`), so the Mac state is `unsupported`. |

Everything between the compositor and the wire is already shared and already compiled into the Mac core: the layer
rule, un-premultiply, the frame-numbered ring, staleness, stamping and the send verdict (`N/modules/GraphicsKeyPixels.h`),
the plan flag and stamping in `N/core/MediaCore.cpp:6217,7973-7979`, and the key sender. The gap is the Metal half.

## 2. Operator jobs

- A venue's switcher (TriCaster, vMix, a second CoreVideo) takes our lower thirds and bugs over its own cameras; the
  operator turns the key on once and runs graphics as usual.
- A video engineer in another room toggles NDI or the key from a Stream Deck before doors.
- The graphics operator glances at the key picture to confirm that what the downstream switcher is keying is what they
  think is on air, including during Fade to black.
- A 60 fps show feeds a 60 fps NDI recorder or monitor wall without every second picture being a repeat.

## 3. macOS constraints and opportunities

- **CPU reads of full pictures are the expensive part.** A full-size read from an IOSurface target cost about 20 ms
  inline and "starved requests" (`MetalCompositorAdapter.mm:262-264,649-650`). The key must be read from a plain
  shared-storage texture or buffer on a worker thread, never from an IOSurface and never under `coreMutex`.
- **The Program buffer changes where pictures come from.** Under the buffer every Program reader moves to the current
  slot (plan Task 4), and stage S5c supplies NDI "from the CPU picture" with the 320x180 fallback removed (buffer spec
  rows 245, 345; plan outline item 6). The ring already matches a key to a delayed Program frame number
  (`GraphicsKeyRing::select`), which is why the owner placed the key after the buffer.
- **NDI runtime.** Not bundled; found at run time from `NDI_RUNTIME_DIR*`, `/usr/local/lib`, `/Library/NDI SDK for
  Apple` (`N/modules/NdiRuntimeCandidates.h:28-53`). The key sender shares the loaded library (reference-counted init).
- **Local network privacy (macOS 15 and later).** NDI discovery is mDNS; macOS asks the user once per app and silently
  blocks if refused (Apple TN3179). No `NSLocalNetworkUsageDescription` was found outside docs on main; see section 10.
- **Shell pictures are IOSurfaces looked up by id** (`M/AppModel.swift:2263`, `M/GradeEditorModel.swift:271`), so a key
  preview is one more small IOSurface, not a new transport.
- **Opportunity:** `NSWindow.occlusionState` tells the shell exactly when the rail is not visible (covered, minimised,
  other Space), which is a better lease condition than Windows' host-visible flag.
- **HIG:** settings changes report inline, never by alert; text commits on Return or focus loss (already the NDI
  editor's rule).

## 4. Proposed Mac workflow

**Where it lives.** No new screen. The NDI card (Settings) and the NDI footer flyout already share `NdiOutputEditor`
(`M/NdiOutputViews.swift`); the key rows replace the "not available on Mac" sentence. The key picture sits at the top of
the C08 Graphics rail and its pop-out window.

```
NDI
 (●) NDI output              Live · CoreVideo Pro Program + key
 Program name [CoreVideo Pro Program    ]   Group [public     ]
 (●) Graphics key            On-air graphics with transparency, as a second NDI source
 Key name     [CoreVideo Pro Program Graphics]        (placeholder = the default name)
 Sending 1920 × 1080 at 60 fps (follows Stream frame rate)
```

```
 Graphics | Room
 ON AIR   2 on air · 1 cued                    [Hide all…]
 ┌───────────────────────────────┐  ▾
 │ ▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒  KEY · PGM │   480 × 270 over a checkerboard
 │ ▒▒ Jane Doe · Director ▒▒▒▒▒▒▒ │
 └───────────────────────────────┘
 NDI key  Live · CoreVideo Pro Program Graphics       (line shown only while the key is on)
```

**Live steps.** Turn on NDI output, turn on Graphics key, optionally name it. From then on Show, Hide, Update and Take
drive the key with no extra step. The frame rate is not an NDI control: it follows the stream frame rate picker from
C15, and the last line of the card states what is actually being sent.

**Keyboard and pointer.** Both toggles and the name field are in the Tab order with VoiceOver labels "NDI graphics
key" and "NDI graphics key name". The chevron beside the key picture collapses it (remembered per Mac); collapsing
releases the lease. Clicking the "NDI key" line opens the NDI flyout. No new shortcuts.

**Errors.** A refused toggle snaps back and the reason appears in the status line in Windows' words. A key that cannot
be sent while NDI runs is dropped alone and the status line says "(graphics key not sent: <reason>)"; Program NDI
keeps running. A key with no fresh picture for 250 ms goes transparent and the "NDI key" line reads "Warning · NDI
graphics key has no fresh graphics frame (over 250 ms); sending a transparent key." The key picture shows "Nothing on
air", "Starting the key preview…", or the picture; never a stale frame after a core restart.

**Until the Program buffer delivers NDI per frame**, the card's last line reads "Sending … at 30 fps (60 fps needs the
Program buffer)" and the shell sends `fps: 30`, so a receiver is never told 60 while getting 30 unique pictures.

**Differences from Windows, and why.**
- The "NDI key" status line under the picture and the "Sending …" line are Mac additions. Windows has a summary line
  in Production settings only; a Mac operator runs from the rail and footer and should not open Settings to learn that
  the downstream key went transparent.
- The key picture can be collapsed and uses window occlusion for its lease; Windows ties it to rail expanded + tab
  active.
- The key picture also appears in the pop-out Graphics window (C08 decision), since Mac operators put it on another
  display.

## 5. Behaviour that must be identical to Windows

- **What is in the key:** only layers with a graphics instance id and overlay content (`graphicsKeyLayerSelected`).
  No video, no legacy overlays, no glass backdrop plates. BGRA with straight alpha, transparent pixels `0,0,0,0`, no
  audio, the Program source's group, Program size.
- **Timing:** the key sent with a Program frame is the key rendered with that frame at buffer depth 2 and 3; stale
  after 250 ms means transparent plus `key-stale`, never the last graphic held.
- **Key follows Fade to black** (1.3: graphics at `1 - black`), and the preview mirrors the key.
- **Rules:** the key rides with NDI; toggling it never interrupts Program NDI; a bad key is dropped alone except a key
  name equal to the Program name, which turns all of NDI off.
- **Default name** `<program name> Graphics`, trimmed to 64 characters (`ResolveNdiGraphicsKeyName`).
- **Refusal text, verbatim** (`W/Services/StudioStreamOutputValidation.cs:266-347`): "Turn on NDI output first; the
  graphics key is a second NDI source that rides with it."; "NDI graphics key is not available in this native core
  build (missing ndi-graphics-output)."; "NDI graphics key name must be 64 characters or fewer."; "NDI graphics key
  name contains characters NDI does not allow (< > : \" / \\ | ? *)."; "NDI graphics key name must differ from the NDI
  program name."
- **Remote:** `transport.ndi.graphicsKey.set(on, name?)`: whole request validated first; a supplied name is validated
  even when turning off; omitted name keeps, empty restores the default; one save and one output sync. State keys
  `ndiGraphicsKeyOn`, `ndiGraphicsKeyName` are the selection, not delivery. OSC `/cvp/transport/ndi/graphicsKey/set`.
- **Preview words** (`GraphicsKeyPreviewWords`), lease protocol (`set-graphics-key-preview-demand {leaseMs}`, 3 s cap,
  1 s renewal, `0` releases), 480x270, at most every second Program frame, one transparent frame then idle.
- **Settings stay machine preferences**, not show-file content, on both platforms.

## 6. What must be built, by layer

- **Shared core.** Nothing for the NDI key: `GraphicsKeyPixels.h`, `MediaCore`, `ModuleComposition` and the sender are
  used as they are. For the preview, the 1.3 shared parts (`GraphicsKeyPreview.h`, plan flag, snapshot node, demand
  command) arrive with PR #1285; the texture fact needs an `iosurfaceId` form beside `sharedHandleHex`. That is an
  additive wire field; Windows ignores it. No Windows behaviour changes.
- **Metal** (`N/compositor/MetalCompositorAdapter.mm`). (a) A key pass after the Program pass, in the same command
  buffer as the Program slot: transparent BGRA target, selected layers only, backdrops off, faded once. (b) A Metal
  key tap: blit to shared storage, completed handler wakes a worker, the worker un-premultiplies with the shared
  `unpremultiplyBgra` and publishes to a `GraphicsKeyRing` tagged with the Program frame number; pooled buffers; the
  shared `GraphicsKeyRetryLatch`; everything freed the first tick the plan flag drops. (c) Overrides:
  `supportsGraphicsKey`, `selectGraphicsKey`, `graphicsKeyActive`, later `supportsGraphicsKeyPreview`. (d) Preview: one
  premultiplied scale of the key composite into a 480x270 IOSurface, reusing the NDI key's composite when both are on.
  The alpha blend factors of the existing overlay pipeline must be checked to accumulate premultiplied alpha correctly
  over a transparent target (not verified).
- **NDI at 60.** No new code here beyond the Program buffer's S5c. This spec adds the acceptance and the capability
  the shell reads (a published "NDI is fed per delivered frame" fact, for example from the buffer state) to lift the
  30 cap.
- **Mac Zoom engine, packaging.** No change, except confirming the local network usage string (section 10).
- **Mac shell.** `NdiOutputSettings` gains `graphicsKeyEnabled`, `graphicsName` (additive decode). `NdiOutputPolicy`
  ports `ResolveNdiGraphicsKeyName`, `ValidateNdiGraphicsKeyName`, `NdiGraphicsKeyRefusal`,
  `IncludeNdiGraphicsKeyDestination`, the name-collision clause of `ValidateNdiOutput`, the summary suffix and the
  " + key" status. `destinationSettings` adds the `ndi-graphics` row. `coreHasNdiGraphicsKey` from the capability, nil
  while the core is down. `ndiStreamFps` follows the stream fps when the core says NDI is fed per frame.
  `NdiOutputEditor` gains the rows. Rail: key picture view, lease object, occlusion conditions, core-generation guard.
- **Remote control and contracts.** `control.platforms.json:29` to `supported`; dispatch in `M/ControlSurface.swift`;
  state keys; regenerate `ControlManifest.generated.swift`; re-record the Companion Mac fixture; remove the Mac
  exclusion for `graphics-key-equals-program`; add shared `ndi-graphics-key-set` vectors to
  `contracts/control.action-vectors.json` and replay them on both shells (new Windows test wiring, no behaviour change).

## 7. How it is verified

- **Metal pixels** (twins of `D3D11Compositor.GraphicsKey*`): over a grey Program with one video layer, one legacy
  overlay and one graphic, the key holds only the graphic; exact straight-alpha values at alpha 0, mid and 255; glass
  plate absent; all-transparent with nothing on air; at full Fade to black the key is transparent; resources freed when
  the flag drops.
- **Frame match:** with the buffer at depth 2 and 3, the key stamped on each delivered Program frame has the same frame
  number (`exact`), using the QA counter graphic. Stale path: stall the tap, expect transparent and `key-stale` within
  250 ms, and recovery.
- **Isolation:** toggling the key 100 times leaves Program NDI `framesSent` advancing with no restart (Mac run of
  `AsyncOutputSender.TogglingTheGraphicsKeyNeverInterruptsProgramNdi`).
- **On the wire:** the NDI test receiver the buffer work adds (S10b), first proven lossless. Program: 3600 distinct
  counter values in 60 s at 60 fps, no repeats, no gaps. Key: BGRA with alpha, non-zero alpha only inside the graphic's
  rectangle, same counter as Program.
- **Cost:** interleaved key-off/key-on pairs on a quiet Mac at 1080p60, buffer 3: render p99 delta, zero underruns and
  zero missed deadlines in every block; repeat with the preview leased. Any underrun fails.
- **Shell and remote:** shared vectors through the real dispatcher over HTTP, OSC and WebSocket; preference round
  trip; lease stops within 3 s when the rail is hidden, the window is occluded or the shell is killed.
- **Needs a live session or hardware:** a real downstream keyer on a second machine (vMix, TriCaster or OBS with NDI)
  keying our source over its own picture; a 4K canvas; a real meeting.

## 8. Size, dependencies, order

**L overall** (the inventory said M; it did not count the Metal readback, which is real-time work with on-air risk).

1. **NDI at 60 fps (S).** Waits for Program buffer S5c and the C15 stream fps picker. Mostly acceptance and the cap.
2. **Key output, shell and remote together (M).** Waits for buffer stage L1 (slot-based Program) and PR #1297. Lands
   as one piece so the toggle never ships ahead of a compositor that makes the key.
3. **Key preview (M).** Waits for PR #1285 on main (shared preview core), the C08 rail, and item 2.

Unblocks: the last three NDI rows of the control contract; C08's ON AIR strip gets its picture.

## 9. Decisions for the owner

1. **NDI rate before the buffer delivers NDI per frame.** (a) Hold NDI at 30 and say so in the card; (b) advertise the
   stream rate anyway. **Recommend (a)**: (b) tells receivers 60 while every second picture repeats.
2. **Where the key picture lives.** (a) Top of the Graphics rail and its pop-out, collapsible; (b) also an optional
   multiviewer cell. **Recommend (a)** now; (b) is a core multiviewer change and can follow.
3. **The "NDI key" status line under the picture** (Mac addition). (a) Show while the key is on; (b) Settings only, as
   Windows. **Recommend (a)**.
4. **A matte view** (alpha shown as grey, for an engineer checking the key signal). Not on Windows. (a) Not now;
   (b) click the picture to switch. **Recommend (a)**, noted as a cross-platform idea.
5. **Published NDI state.** PR #1297 publishes the selection as `ndiOutputOn`, as Windows does, although its plan
   asked for observed state. (a) Keep Windows' meaning on both; (b) change both. **Recommend (a)**; live state stays in
   `ndiOutputStatus`.
6. **Un-premultiply on CPU or GPU.** (a) The shared CPU routine, measured; move to a shader only if the cost run fails;
   (b) shader first. **Recommend (a)**: identical pixels to Windows by construction.

## 10. Not verified

- The exact Windows status-line wording with the key on (`StudioOutputTelemetry.NdiStatus` was not located; the " + key"
  suffix is cited from the comment at `M/NdiOutput.swift:50`).
- Whether the shipped Mac app declares `NSLocalNetworkUsageDescription` / Bonjour services, and whether NDI discovery
  from the core child process has been exercised on macOS 15 or later. The string was found only in docs on main.
- That the Metal overlay blend state writes correct premultiplied alpha into a transparent target; the Program target
  is opaque, so this has never mattered there.
- Metal key cost at 1080p60 and 4K; the 20 ms figure is from a code comment about IOSurface reads, not a measurement
  of the proposed path.
- How S5c will expose "NDI is fed per delivered frame" to the shell; the buffer plan covers S1 to S3 in detail and
  S5c only as an outline.
- Whether 1.3's fade handling for the key exists on main's D3D11 pass (read on the 1.3 doc only).
- PR #1297 and PR #1296 were read as branches; their review state and final shape were not checked.
- The C08 rail does not exist on main; the rail mockup follows the approved C08 spec.

## Routing

Per ROUTING.md. The final whole-branch review of each of the three parts is fable.

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| Plans for parts 1 to 3 | Design | fable | fable (independent) | Splits real-time Metal work from shell ports and fixes landing order against two open PRs |
| Metal key pass (target, layer selection, backdrops off, fade, release on flag drop) | Metal | opus | opus, adversarial | Metal resource lifetime inside the Program slot's command buffer; a mistake puts wrong pixels on a downstream switcher |
| Metal key tap (blit, completion, worker, pool, ring publish, retry latch) | Metal | opus | opus, adversarial | Concurrency and frame matching against the Program buffer; stale or torn key on air |
| Metal pixel and frame-match tests, stale-path test | Metal tests | opus | opus | The tests are the proof for the two packages above; weak assertions would pass a wrong key |
| NDI 60 fps cap lift and the core fact the shell reads | Shared core, Mac shell | opus | opus | Touches shared `native/src` and a delivery claim |
| Swift port of key name, refusal and destination rules with shared vectors | Mac shell | sonnet | sonnet | Port of pure Windows functions with exact strings |
| `NdiOutputEditor` rows, status and "Sending" line, preference fields | Mac shell | sonnet | sonnet | Precise UI from this spec; additive preferences, no migration |
| `transport.ndi.graphicsKey.set` dispatch, state keys, output sync as one edit | Remote control | sonnet | opus | Changes the on-air destination list; one sync, never two |
| Contract row, generated manifest, Companion fixture, vector file, Windows vector replay | Contracts | haiku | sonnet | Mechanical regeneration and test wiring |
| Key preview Metal pass and IOSurface export, `iosurfaceId` fact | Metal, shared core | opus | opus | Extra pass on the render thread plus an additive shared wire field |
| Key preview view, lease, occlusion conditions, core-generation guard | Mac shell | sonnet | sonnet | Port of `GraphicsKeyPreviewLease` and feed rules with tests listed; cannot change Program |
| Local network usage string check and fix | Packaging | opus | opus, plus fable before release | Entitlement and privacy surface |
| Cost runs (key on/off, preview leased) and NDI receiver runs on a quiet Mac | Verification | opus | none (controller reviews) | Measurement |
| Downstream keyer session on a second machine | Verification | owner or opus-driven checklist | controller | Needs hardware and a person |
