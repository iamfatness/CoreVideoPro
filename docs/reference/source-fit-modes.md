# Source fit modes: Fill, Fit, Fit + blur, Stretch (#1383)

How a scene layer frames its source inside its box (`SourceRoute.FitMode`, wire `fitMode`, core
`CompositorRenderPlanLayer::fitMode`).

| Mode | Wire | Picture |
|---|---|---|
| Fill | `fill` | Crop the over-long axis so the source covers the box. The route default. |
| Fit | `fit` | Whole source visible, centred, dark bars (`0xff05080c`). |
| Fit + blur | `fit-blur` | Whole source sharp and centred (exactly Fit's geometry); the bars are the same source, Fill-framed, blurred and darkened. |
| Stretch | `stretch` | Full source to the full box, aspect ignored. |

When the source aspect matches the box (within the core's 0.1 %), all four draw the same pixels: Fit + blur
takes the ordinary path and draws no blur.

## Why Fit + blur exists

Owner, 2026-12-07: a 9:16 phone clip (576x1024) added to the Speaker + Slides scene showed forehead-to-nose
only on Program. Not a compositor bug: Fill keeps the middle ~32 % of a 9:16 clip's height in a 16:9 box and
scales a 576-wide clip up 3.3x. Rulings:

1. A media clip or image layer whose aspect differs from its box defaults to Fit + blur. Real Gaussian blur,
   no frosted fallback. Matching aspect: pixel-identical to before.
2. The operator switches Fill / Fit / Fit + blur / Stretch from the Studio layer menu (Preview side; Take
   carries it to Program). The Sources inspector's "Content fitting" lists Fit + blur too.
3. A layer whose fit was set explicitly keeps it.

## The draw (D3D11, Metal, CPU preview: the same three stages)

Per Fit + blur layer that has real pixels and bars to fill (`compositor/FitBlur.h`):

1. The source with Fill framing, scissored to the layer box, at layer opacity.
2. A blur of exactly that box with the P9 glass machinery ([backdrop-blur.md](backdrop-blur.md): the same
   kernel, half-float stages and CPU reference `backdropReference`), darkened by `kFitBlurDarken` (35 % black),
   composited at layer opacity. Sigma is `kFitBlurSigmaOfTargetHeight` (2.5 %) of the target height: 27 px at
   1080p, 4.5 px on the 320x180 CPU preview, so the look is the same on every monitor.
3. The source again with Fit framing on top, at layer opacity.

Unlike a glass plate, the blur reads only the layer's own box: `backdropLayerRegion` starts the region at the
box (no padding, not on the frame grid) and sets `BackdropRegion::clampX1/clampY1`, so every full-resolution
load stops at the box edge on all three paths (D3D11 copies only the box; Metal clamps the in-place read; the
CPU reference clamps its loads). A box smaller than the frame therefore never pulls a neighbouring layer into
its bars. Glass plates leave `clampX1/clampY1` at 0 (the frame edge), so their behaviour is unchanged.

Without pixels (a slate, warming, black-on-stall) there is nothing to blur and the layer frames like Fit. If
the pass cannot run (shader compile failure, failed scratch reservation, no bound target, removed device), the
layer draws Fit's plain bars and the Program frame carries `source-fit-blur-unavailable` with
`health: degraded`. Never a sharp or fake fill.

Cost: one region copy (Windows) and four draws/dispatches per Fit + blur layer per frame, using the scratch the
glass pass already reserves with the Program target. A full-frame box at 1080p runs at 1/8 resolution
(d = 8, radius 11). Not separately benchmarked.

| Piece | File |
|---|---|
| Constants, layer-confined region, `resolveFitBlurDraw` | `native/src/compositor/FitBlur.h` |
| `fit-blur` = Fit geometry for the sharp pass; `normalizeRouteFitMode` (core route parse) | `native/src/compositor/CompositorLayout.h` |
| Load clamp in the CPU reference | `native/src/compositor/BackdropBlur.h` (`backdropReference`) |
| Windows | `D3D11CompositorAdapter::drawLayer` (uses `D3D11BackdropBlur`) |
| Mac | `MetalCompositorAdapter::drawLayer` (uses `MetalBackdropBlur`, clamp in `apply`) |
| CPU preview | `fillSyntheticProgramFramePreview` (`ProgramFramePreview.cpp`) |
| Core route parse (Program and Preview) | `MediaCore.cpp` (`normalizeRouteFitMode`) |

Tests: `FitBlur.*` (portable: geometry, region, CPU reference never reads outside the box, CPU preview full
frame, neighbour leak, matching aspect identical, no-pixels), `D3D11FitBlur.*` (GPU pass vs CPU reference
within `kBackdropReferenceTolerance`, compositor end to end: centre equals Fit, bars blurred, no neighbour leak,
matching aspect identical to Fill and Fit), `MediaCoreCommand.ProgramRouteParseKeepsFitBlur` and the
`fit-blur` steps in `PreviewSameSourceFramingEditsReachTheCompositor`. Metal has no Fit + blur test yet
(compiled in Mac CI only).

## The default rule (shell)

`SourceFitDefaults` (`native-shell/CoreVideoPro.WinUI/Services/SourceFitDefaults.cs`), pure:

- Applies to a layer that shows a media asset directly (`media:<asset>`, not a drawn graphic, not a Show Input
  slot layer: a slot can later hold a camera, which must not inherit a fit chosen for a clip).
- Only when the operator has not chosen a fit (`SourceRoute.FitModeExplicit` false) and has not touched the
  framing (`SourceFramingModified` false: a persisted non-default fit, zoom or pan is kept).
- Only when the natural size is known and its aspect differs from the box aspect (box rect x 1920x1080) by
  more than `AspectTolerance` (2 %).
- It sets `FitMode = "fit-blur"` and `SourceFramingModified = true` (otherwise route normalization resets an
  unmodified route to Fill). `FitModeExplicit` stays false.

Natural size: `MediaAsset.NaturalWidth/NaturalHeight` from `MediaBinService`. PNG / JPEG / GIF headers were
already read; #1383 adds MP4 / MOV (`IsoBmffDimensions`: first video track's `tkhd`, display size, a 90 / 270
degree matrix swaps width and height, `moov` read capped at 16 MB). WebM is still unknown, so the rule waits.

Where it runs, all on the Preview-editable routes (`GetPreviewEditableRoutes`, the S2b draft for a live scene),
so Program changes only through Take:

- `AddCanvasSource` (Studio add-source with a media asset): the new layer.
- `OnPreviewSceneIdChanged` (cueing a scene; skipped mid-Take): layers whose size became known since they were
  added, and layers in shows saved before the rule (their Fill was the old default, not a choice).
- `RefreshMediaBin`: sizes that became known when the library reloads.

A live scene that the rule changes shows as a pending change on Take, like any Preview edit.

`AppendOverlayRoute` (Add overlay) is unchanged: it sizes the box to the asset's aspect and sets Fit
explicitly, so Fit and Fill draw the same there.

## Explicit choice

`SourceRoute.FitModeExplicit` (persisted `PersistedSceneRoute.FitModeExplicit`, absent = false; carried by
`Clone`, `NormalizeRouteUpdate`, `ApplyNormalizeRouteUpdate`, `ApplyRouteValues`). Set by
`SceneCanvasLayerViewModel.ApplyRoute` when the layer's `FitMode` differs from the route's (the Sources inspector
and the Studio menu both go through it; `SyncFromRoute` does not). Fill is also the default value, so only this
flag tells an explicit Fill from an untouched layer. **Reset framing** clears it, handing the layer back to the
rule.

## The Studio layer menu

Preview monitor menu (`MonitorMenuBuilder`): each layer submenu (the source under the pointer and every entry in
Sources in this scene ▸) ends with **Fit ▸**: Fill, Fit, Fit + blur, Stretch, the current mode checked. Action
`local.layer.fit`, args `[sceneId, routeId, mode]`, handled by `MonitorMenuActions` →
`StudioViewModel.SetPreviewLayerFitMode`, which refuses a scene that is not on Preview ("Cue the scene to Preview
first"), a missing layer and a locked layer, and otherwise sets the layer model's `FitMode` (the inspector's
path). The Program monitor menu never offers Fit ▸. There is no control API action for fit.

## Mac

The core draws `fit-blur` on Metal. The Mac shell stores and sends any `fitMode` string unchanged and its layer
inspector picker gains Fit+blur. The Studio menu entry, the default rule and MP4 probing are parity rows
(`docs/mac-parity-plan.md` §4 item 4).

## Framing glide (zoom and pan easing, CVP Remote)

A route's zoom and pan are `sourceScale` (0.25-4) and `sourceOffsetX/Y` (-1..1) on `load-scene-graph`. A route may
also carry `framingGlideMs` (0..3000, clamped; NaN or negative = 0), a per-load instruction that is never stored on
the route. When a non-Take reload of the **same scene id** moves a route's zoom or pan and `framingGlideMs > 0`, the
core eases from what is on air now to the new values over that time. Remote protocol contract:
`cvp-remote-design/docs/remote-protocol.md` section 4. The shell side (sending `framingGlideMs` from the remote
TD's joystick / Apply on air) is Lane 1's change.

- **Curve.** A single move from rest is ease-in-out `cubic-bezier(.65,0,.35,1)` (solver:
  `graphics::cubicBezier` in `graphics/GraphicsEasing.h`; lerp: `smart_move::detail::lerp`). A retarget while the
  picture is moving keeps its position and velocity: the new glide is the critically damped spring Smart move uses
  (`w = 6.6384 / T`), started from `(x0, v0)`: `x(t) = to + r(t) - (t/T) r(T)`, `r(t) = (c1 + c2 t) e^(-w t)`,
  `c1 = x0 - to`, `c2 = v0 + w c1`. It pulls toward the new target from the first frame, so a held joystick tracks
  evenly instead of easing in from rest after each update; the small linear term (about e^-6.6 of the gap) makes
  every glide land exactly on its target at T.
- **Clock.** The render clock, the one Take transitions use: `renderSyntheticTick` advances glides by the frame
  interval (`round(1000 / outputFps)` ms) for the frame just drawn, before the Take state advances. The first frame
  after the load draws t = 0. A glide's clock runs only while Program draws its route
  (`compositor::programSidesDrawn`): the loaded scene except during a cold-media hold or a Smart move Clear, and the
  Take's outgoing copy (`takeTransition_.outgoingRoutes`) through a fade / dip / wipe / Smart move or a cold hold,
  so an outgoing zoom keeps moving instead of freezing mid-zoom.
- **Continuity.** A route glides only from its predecessor with the same wire `routeId`, unique in both graphs, and
  the same occupant (`mode`, `participantId`, `personId`, `captureDeviceId`, `mediaAssetId`, `mediaAssetPath`). An
  empty or duplicated `routeId`, or a new person in the box, applies at once. A reload whose framing for that route
  is unchanged keeps the running glide on its own clock.
- **Immediate.** `framingGlideMs` absent or 0, any Take (even to the same scene id: it crossfades, never also
  glides), the first load, or a new route: applied on the next frame, exactly as before. A route that never glides
  draws its own `sourceScale/Offset` floats unchanged, so plans for scenes without `framingGlideMs` are identical to
  before. Glide-0 Preview nudges cost one scan per route on the command thread and one inactive check per route per
  frame, no allocation.
- **Where.** `compositor/FramingGlide.h` (pure), held per route on `MediaCore::SceneRouteState::framingGlide`, set by
  `MediaCore::carryFramingGlides`, resolved in `buildRenderPlanForScene`. D3D11, Metal and the CPU preview all draw
  from that plan, so the glide is the same on Windows and Mac with no adapter change.
- **Scope.** Program `load-scene-graph` only. `set-preview-scene` ignores `framingGlideMs` (Preview edits apply at
  once).

`set-participant-transform` was removed with its `transformCount` snapshot field, the shell's `TransformCount` /
`ParticipantTransformCount` and their mapper line: it only incremented a counter, nothing sent it, and framing is
the route fields above.

Tests: `FramingGlide.*` (curve against an independent bisection reference, symmetry, monotonic, clamp, t = 0 /
mid / exact end, mid-flight retarget, velocity kept across a retarget, rapid retargets never stall, the drawn-sides
rule, 0 and unchanged-target rules) and `FramingGlideScene.*` (the production path: `load-scene-graph` -> render
tick -> the plan the compositor receives; eased ticks, retarget without a jump, absent / 0 immediate, Take to another
or the same scene never glides, outgoing glide keeps moving through a fade, new occupant / duplicate / missing
`routeId` immediate, unchanged re-sync keeps the glide).

## Unverified

- Not run in the app: no live Program, Preview or output capture of a portrait clip has been judged. The outputs
  gate (zero-tolerance per-frame identity) for a show with a Fit + blur layer is unrun.
- Metal: compiled and tested only in Mac CI; no Metal Fit + blur test exists.
- GPU cost of a full-frame Fit + blur layer inside a loaded show is not measured.
- Framing glide: unit- and core-tested only; not run in the app, not judged on Program pixels, and not tested on
  Metal (it needs no Metal code, but Mac CI is the only Mac evidence).
