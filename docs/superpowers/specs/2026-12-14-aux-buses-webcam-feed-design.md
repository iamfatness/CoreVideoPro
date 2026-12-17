# Aux buses, webcam-out feed and talent confidence view (#1428)

Status: design, owner rulings 2026-12-14.

## 1. Intent

The owner wants a second and third video feed out of CoreVideo Pro, alongside Program. For example, the Tiles wall goes to a venue screen while the show goes to Zoom and the stream, or the multiviewer goes to a confidence monitor. Today Program is the only video bus. The NDI graphics key is the only other picture.

They also want the **webcam out** (the virtual camera other apps pick, e.g. the host's own Zoom client) to be routable rather than always Program. Its feeds are a specific source, Program, the multiviewer, and a new **talent confidence view**. The talent view puts the active-speaker Program shot next to the grade screen's scopes and the speaker's own mic meter, framed by the existing OH Framer overlay. Whoever is on Program can then see their own framing, level and how their colour comes through the system, live, as they speak.

## 2. Owner rulings (2026-12-14)

- **Two aux buses.** Each has a **clean / with graphics** switch.
- **Aux feeds:** Program, Preview, any single source, the Tiles wall, the multiviewer, and the talent view (the talent view is the owner's own idea).
- **Aux destinations:** **NDI** and **fullscreen on a chosen monitor**. AJA/Blackmagic cards become another destination when card support exists, so the design must leave room for them.
- **Webcam out** gets the same feed picker. To start: a specific source, Program, the multiviewer, and the talent view.
- **Talent view meter:** the **on-Program person's own mic level**, plus a small Program mix meter.
- **Talent view framing:** the existing **OH Framer** PNG overlay, not new guides.

## 3. What exists today (recon, origin/main b9182058)

- **Webcam out:** fixed 1920×1080@60 NV12, always Program with graphics.
  - Windows path: `exportVcamSharedTexture` scale-blits the Program target into a dedicated keyed-mutex texture, `vcamTapLoop` reads it back on its own device and thread, then `AsyncVirtualCameraPublisher` writes to vcam SHM. In buffered mode, the Program buffer's NV12 goes to the same sink.
  - Mac path: a Metal NV12 tap.
  - **OH Framer** (`GpuWebcamFramer`, `docs/reference/webcam-framer.md`) is applied on the publisher worker, after the camera's NV12 is forked. It also draws a Program LUFS-S meter, and it touches no other output.
- **NDI:** `ndi` sends Program (UYVY plus Program audio). `ndi-graphics` sends a graphics-only key pass (D3D11 only). Each sender is supervised (`SupervisedOutputSender` → `AsyncOutputSender`).
- **No clean Program texture exists.** Graphics are drawn into Program; the key pass draws graphics alone.
- **Multiviewer:** rendered by the core into `multiviewSharedTexture`, independent of any window (`computeMultiviewLayout`, `renderMultiview`, isolated monitor worker by default). Labels and tally are shell-drawn metadata; borders are baked in. Only one shell surface can present it at a time.
- **Tiles wall:** not its own render. It is a scene layer expanded into member layers per bus. There is no offscreen wall texture yet (persistent-sources slice 2 is not done).
- **Preview:** its own composite, which exists only while a preview scene exists.
- **Per-source textures:** on-demand exports only (Inspector demand up to 16, 3 s lease). There are no always-on per-source textures.
- **Grade scopes:** a 1536×512 waveform/vectorscope texture, rendered on the grade worker for a *source*, driven by a 3 s-lease demand (≤ 3 editors). It cannot target Program today.
- **Meters:** per participant, output and pre-mute input RMS/peak dBFS. Who is on Program is known: `renderedProgramSources_`, `tallySpeakerId()`, `program-tally-fact`. The Program mix has LUFS M/S/I and true peak.
- **No fullscreen-on-a-monitor output** exists on either platform. The Windows multiview popout is a plain window.
- **Budget:** Program, multiview and preview share the render thread unless monitors are isolated (the Windows default). `MonitorShedPolicy` sheds monitor passes past 90 % of budget. Readbacks must stay off the render thread: 8–12 ms each, on their own device and thread. New exporters must be Deferred, because creating one costs 13–21 ms.

## 4. Goals

1. **Aux 1 and Aux 2**, each with:
   - a **Feed**: Program, Preview, Source *N*, Tiles wall, Multiviewer, Talent view
   - **Graphics**: Clean or With graphics, which applies to the Program, Preview and Tiles wall feeds
   - **Destinations**, any combination of:
     - **NDI**, with its own stream name and audio (§6.5)
     - **Fullscreen** on a chosen display
2. **Webcam out feed picker:** Program (the default, unchanged behaviour), Source *N*, Multiviewer, Talent view. Program-clean and the wall are allowed too, because they come free with the aux feeds. OH Framer stays a separate on/off, applied after the feed as today.
3. **Talent view:** a core-rendered layout (§6.4).
4. **Card outputs later:** a destination interface that an AJA/Blackmagic sender can implement without touching feeds.
5. **Control API and Companion:** `aux.feed.set`, `aux.graphics.set`, `aux.ndi.set`, `aux.fullscreen.set`, `vcam.feed.set`, and state nodes. Settings persist per show.
6. **Windows and Mac.** Windows first. The Mac lane follows with a parity row; the NDI aux and talent view need Metal paths.

## 5. Non-goals

- No independent aux *mixing*: no separate Take or transitions per aux. An aux shows an existing picture, it does not switch its own show. "Preview" means the Preview bus.
- No per-aux audio mixing beyond the choices in §6.5.
- No AJA/Blackmagic SDK work now.
- No new multiviewer layouts beyond what exists.

## 6. Design

### 6.1 Feeds are core pictures, outputs select them

This follows the persistent-sources principle: pictures are produced once, and outputs select them. The core keeps a small **feed registry**. Each feed is a GPU texture at the Program canvas size (the multiview uses its own size), produced only while something selects it.

| Feed | Producer | Extra GPU cost when selected |
|---|---|---|
| Program (with graphics) | existing Program target | none (reused) |
| Program clean | a copy of the Program target taken **before the graphics pass** | 1 full-frame copy per tick |
| Preview (with or clean) | existing Preview composite (+ clean copy the same way); forces the preview scene composite to stay alive while selected | 0–1 copy; Preview can no longer be shed while selected |
| Source *N* | the source's own frame, letterboxed to canvas (a one-layer pass, no graphics) | 1 small draw |
| Tiles wall (with or clean) | a wall-only composite: a scene with just the wall layer, sharing the wall's animation state (`TilesWallSource`) | 1 composite (≈ wall cost, ~4.6 ms worst case at 8×1080p60) |
| Multiviewer | existing `multiviewSharedTexture` | none (reused; isolated monitor worker) |
| Talent view | layout pass (§6.4) | 1 small layout composite + scopes on Program |

- Each producer runs only while at least one consumer (Aux 1, Aux 2 or webcam) selects it. Unselected feeds cost nothing, and Program output is byte-identical to today when no aux is configured.
- The **clean copy** requires the compositor's graphics pass to be last on the Program target, which is the case today (the key pass mirrors it). If a future pass draws after graphics, it must be decided whether it belongs in "clean".
- **Wall feed:** first version is a second wall composite. The persistent-sources wall texture (slice 2) would later make it free; the design doesn't wait for it.
- **Budget rule:** feed production runs on the **isolated monitor worker** where it can (multiview, talent layout, source letterbox). Program-clean is a copy on the render thread (cheap). The wall composite is the only heavy feed. If the tick budget is exceeded, feeds shed like monitors (`MonitorShedPolicy`), never Program. A shed feed reports it, loudly, in its output status.

### 6.2 Aux buses

- `Aux 1` and `Aux 2` are records: `{feed, graphics, ndi: {on, name, audio}, fullscreen: {on, displayId}}`. They are persisted in the show file, defaulting to off.
- **Aux NDI** is a new `ndi` sender role (`Aux1` and `Aux2`) on the existing `NdiOutputSenderAdapter`. It reads the feed's 1080p NV12 tap through the same readback machinery as Program NDI, on its own device and thread. It runs at the stream output profile's fps and is wrapped by the existing supervisor. Names default to `<program name> Aux 1` and must be unique (NDI's 64-character rule).
- **Aux fullscreen** (§6.3).
- **Card destination** (future): a `VideoDestination` interface `{start(format), submit(frame), stop(), health}` that NDI-aux and fullscreen already satisfy, so an AJA/Blackmagic sender plugs in later.

### 6.3 Fullscreen on a chosen display

- On Windows, the presenter is a **core-owned borderless topmost window** on the chosen display with its own flip-model swapchain. It is presented by an isolated presenter thread that draws the feed texture at display refresh. Core-owned keeps it independent of shell UI stalls.
  - On Mac, a borderless `NSWindow` at screen level is presented from the core's IOSurface feed (shell-hosted is acceptable on Mac if core-owned windows are not workable; builder's call).
- **Display picker** lists connected displays by name and resolution. The display used by the Studio UI is marked "(Studio window)" and not selectable by default.
- **Quality bar:** a fullscreen window is a DWM-composited surface, so it falls under the **UX tolerance** in CLAUDE.md (no hold > 100 ms, omission < 1 %), **not** the output zero-tolerance gate. On a monitor matching the output fps it should be near-perfect, and that is measured and reported.
- **Esc does not close it.** It closes only from the aux settings or the control API, so a stray keypress on a venue machine can't black out the screen. On display disconnect it reports `display missing` and resumes when the display returns.

### 6.4 Talent confidence view

Rendered by the core at 1920×1080:

```
┌────────────────────────────────┬─────────────┐
│                                │  Waveform   │
│   Program (with graphics)      │  (Program)  │
│   1440×810, top-left           ├─────────────┤
│                                │ Vectorscope │
│                                │  (Program)  │
├────────────────────────────────┼─────────────┤
│  name of person on Program     │ ▮▮▮▮▯ mic   │
│                                │ ▮▮▯ PGM mix │
└────────────────────────────────┴─────────────┘
```

(The exact geometry is the builder's call; the intent is that Program dominates and the scopes are readable at webcam size.)

- **Program picture:** the Program feed. With graphics is my call, because the person should see the lower third that will cover them. A clean variant is not offered in v1.
- **Scopes:** waveform and vectorscope of Program. This needs a **Program scope target**: a new demand kind on the grade-scope worker that analyses the delivered Program texture (256×144 analysis, 10 Hz, as for sources) instead of a source frame. The scopes measure what the system sends, which is the owner's point ("how their colour is represented through the system").
- **Mic meter:** the input RMS/peak (pre-mute, dBFS) of **the person on Program**. In a single-person shot that is `tallySpeakerId()`, the active speaker on Program. If several people are on Program, it is the active speaker among them, or the loudest in the last 300 ms if Zoom names no speaker. The meter uses broadcast ballistics with a peak hold (dBFS scale with −18 and −6 marks) and is labelled with the person's name. When nobody is on Program it reads "No one on Program".
- **Program mix meter:** small, LUFS-S plus true-peak, from the existing loudness state.
- **OH Framer:** when the webcam framer is on, it frames the talent view exactly as it frames Program today, on the publisher worker, after the feed. The talent layout keeps the framer's safe area clear of scopes and meters: the scopes sit outside the framer's opening, or the layout insets so they do. Builder to confirm against the PNG.
- The meters and labels are drawn in the core with the graphics text and shape primitives at ≤ 30 Hz (my call). No shell involvement, so it works headless and over NDI.
- Available as a feed for the webcam and for Aux 1 and Aux 2.

### 6.5 Audio on aux NDI

- **Default:** Program audio on every aux NDI (my call). It keeps NDI receivers simple, and a venue wall usually wants the show sound.
- Per aux: **Program**, **None** (silent), or **Source's own** (only when the feed is Source *N*).

### 6.6 Webcam out feed

- `vcam.feed` takes `program` (default), `program-clean`, `source:<id>`, `wall`, `multiview` or `talent`.
- The vcam tap scale-blits from the selected feed texture instead of `renderTarget_`. The rest of the path (readback device and thread, SHM, OH Framer, mirror) is unchanged.
- **Buffered mode:** today buffered vcam takes the Program buffer's NV12. Non-Program feeds take the unbuffered tap, so they can lead the buffered Program by 2–3 frames. That is acceptable for monitoring feeds (my call), and the UI says so: "not delayed with Program".

### 6.7 UI

- **Windows:** a new **Outputs → Aux** section in Settings (the Production Settings window) with two cards, Aux 1 and Aux 2. Each card has a Feed picker, Clean / With graphics, NDI on + name + audio, and Fullscreen on + display.
  - The webcam footer control gains a **Feed** picker next to the existing OH Framer toggle.
  - The Studio footer shows a small chip per active aux: "AUX 1 · Wall → NDI, Display 2". It goes amber on shed or error, using the destination-lifecycle wording rules.
- **Mac:** the same, in the Mac settings and footer.

## 7. Acceptance

1. **Aux NDI** (gated feeds per §8; Multiviewer and Talent view are judged with the UX tolerance, not per-frame identity): with Aux 1 = Tiles wall (clean) → NDI and Aux 2 = Multiviewer → NDI, while Program records and streams a different scene for 30 min at 1080p60:
   - Program, ISO, webcam and stream outputs still pass the per-frame release gate (zero tolerance).
   - Both aux NDI streams are received and judged with the same per-frame identity tooling.
   - Render mean/p95 is within 10 % of the no-aux baseline when the wall feed is unselected, and the wall composite cost is measured and reported.
2. **Clean vs with graphics:** a title on air appears on With graphics aux and is absent on Clean aux, with no other pixel difference (decode compare).
3. **Webcam feed:** switching the webcam to Source, Multiviewer, Talent view and back to Program changes the vcam picture within 2 frames and never drops the camera (the receiving app keeps the device). OH Framer applies on top of each feed.
4. **Talent view:**
   - With active speaker on Program in the test meeting, as speakers change, the label, mic meter and scopes follow the person on Program within 300 ms.
   - The scopes match the grade screen's scopes run on the same Program frame (same analysis, within tolerance).
5. **Fullscreen:** on a second display, a 30 min soak meets the UX tolerance. Display unplug and replug recovers. Esc does nothing.
6. **Off means off:** with no aux and the webcam on Program, every existing output is byte-identical to v1.4.0 and existing tests are unchanged.
7. **Supervisor:** killing the aux NDI receiver or blocking its send never affects Program or any other output (existing isolation tests extended).

## 8. Owner rulings after review (2026-12-14)

- **Clean = all graphics removed, and it still follows Fade to black.**
  - Clean removes every graphic: show-wide graphics, Tile names, scene-tied graphics, captions, and graphics mixing through a transition.
  - FTB still fades the clean feed.
  - **This replaces §6.1's "copy before the graphics pass".** The recon found graphics are not a single final pass: per-scene graphics are built into each scene's plan and mix through the Take transition. So **Program clean is a second Program composite with graphics layers filtered out** (`graphicsKeyLayerSelected` inverted), with transitions and FTB applied identically.
  - Its cost is one Program composite on the render thread, and only while something selects it. It is measured and reported in the §7.1 A/B; the 10 % target applies with clean unselected.
- **Aux release gate:**
  - **Gated** (zero tolerance, never shed): aux feeds of Program, Program clean, Tiles wall and Source. These are produced on the render thread with guaranteed delivery and judged per frame. Identity markers are extended beyond `COREVIDEO_QA_PROGRAM_COUNTER` to the wall and clean composites.
  - **Monitor-grade** (may shed and say so, like fullscreen): Multiviewer and Talent view.
  - §7.1 is amended to match.
- **Defaults accepted:**
  - Aux NDI carries **Program audio** (None or Source's own per aux).
  - **Aux feeds are kept in step with the delayed Program buffer.** Gated aux feeds use frame-number-tagged rings, as the NDI key does (`GraphicsKeyRing`), so there is no lip-sync offset against Program audio.
  - The **talent view shows Program with graphics**.
  - The **multiviewer feed has labels and tally drawn in by the core**, matched to each exported frame. This is a new work item, because today they are shell-drawn.
  - The **webcam on a non-Program feed is not delayed** to match Program, and the UI says "not delayed with Program".

### 8.1 Builder decisions (author's calls after the builder check; correct if wrong)

1. **Resolution.** Aux NDI follows Program NDI's resolution policy. Feeds render at the Program canvas size, and the readback is at the NDI output profile size. Readback stays on its own device and thread. At 4K canvas with two gated aux, the cost is measured and reported in the §7.1 A/B, not assumed.
2. **Preview feed is clean-only in v1.** Its Clean / With graphics switch is disabled ("Preview has no graphics on aux yet"), because "Preview with graphics" would need the cued-graphics projection rendered in the core, which exists only in the Studio UI today.
3. **Talent-view mic for a non-Zoom person on Program:**
   - If the source has a mapped audio input (capture or SRT/NDI audio), meter that input.
   - Otherwise show "No mic for <source>" and the Program mix meter only.
   - For a clip on Program, show only the Program mix meter.

## 9. Left to the builder

- Exact talent-view geometry against the OH Framer opening.
- The feed-registry data structure and how a feed is "selected" (refcount by consumer).
- Whether Mac fullscreen is core-owned or shell-hosted.
- Plan slicing. Suggested:
  1. feed registry + Program clean + webcam feed picker (Program, Source, Multiviewer)
  2. Aux NDI × 2
  3. talent view (Program scope target, meters, layout)
  4. fullscreen presenter
  5. wall feed
  6. Mac lane
  7. soak and qualification

## 10. Approaches considered

- **Feed registry + select (chosen; the only sensible way):** pictures are produced once and selected by outputs, matching persistent sources. Most feeds reuse textures that already exist.
- **A full mixer per aux:** each aux renders its own scene with its own Take. Rejected because it needs a scene composite per aux every tick for no requested gain, and adds a second switching workflow the owner didn't ask for.
- **Shell-side aux** (the WinUI shell re-presents textures to NDI/windows): rejected because outputs must not depend on the UI thread (output gate, `realtime-isolation-audit.md`).
