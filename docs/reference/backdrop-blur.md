# True backdrop blur ("glass", P9)

Spec: `docs/reference/graphics-styles-color-lower-thirds-spec.md` section 6.1, row P9. Owner ruling
2026-11-27: true backdrop blur is required on Windows and Mac, with no frosted fallback, and it must hold
the outputs release gate (zero dropped frames at 1080p60 with two pack graphics plus a crawl on air).

## What it is

A template `rect` may carry `backdrop: {blur, tint}`:

- `blur`: the Gaussian radius in px at 1080p (template units at placement scale 1). Required, 1 to 64.
  The pass uses sigma = blur / 2, scaled with the graphic's on-screen size.
- `tint`: `#RRGGBB` / `#RRGGBBAA`, or a colour field or brand token, like every colour. Optional
  (default fully transparent). It is mixed over the blurred picture by its alpha.
- At most **four glass plates per template** (`template-backdrop-limit`). This is a frame-budget bound.
- Only on a rectangular `rect` (the plate), optionally rounded. A polygon or skewed plate (P3) is refused
  (`template-backdrop-shape`), because the compositor masks glass to a rounded rectangle and would blur
  outside the outline. Anywhere else the key is refused like any unknown property.

The overlay raster draws the plate's fill as usual and never sees the backdrop. The compositor blurs the
Program pixels already composited beneath the plate, tints them, masks them to the plate's rounded
rectangle, and then draws the graphic over them. Fill opacity, the plate's node opacity, layer opacity,
key/motion opacity, motion transforms and clips all apply to the glass exactly as they apply to the plate.

## Second user: Fit + blur layers (#1383)

A scene layer in `fit-blur` mode reuses this pass to blur its own Fill-framed source behind the sharp Fit picture
([source-fit-modes.md](source-fit-modes.md)). Its region comes from `backdropLayerRegion` (`FitBlur.h`): no padding,
not grid-aligned, and `BackdropRegion::clampX1/clampY1` stop every load at the layer box, on D3D11 (copy of the box
only), Metal (clamp in `MetalBackdropBlur::apply`) and the CPU reference. Glass plates leave the clamp at 0 (the
frame edge), so everything below is unchanged for them. Its failure warning is `source-fit-blur-unavailable`.

## Third user: focus pull on graphics runs (#1420)

A layer whose move is `focus` blurs its own pre-rastered run while `placement.blurPx >= kFocusBlurMinBlurPx`
(1.5 drawing px, controller ruling T6-small: below it the run draws sharp, so text never sits at the minimum 2x
downsample through the ease's tail and then snaps; a settled run resolves nothing). The blur is isotropic and uses
the horizontal scale (a vertical grow ancestor blurs it by the horizontal factor). `compositor/FocusBlur.h` reuses `backdropKernel` and `backdropLayerRegion`: the
region is the run's atlas slice in ATLAS px, loads clamped to the slice (slices are stacked with only a
2 px gutter, so an unclamped load would read the neighbour). Sigma is `blurPx / 2` drawing units mapped
to atlas px by `slice.width / placement.destination.width`. Unlike glass and Fit + blur, which blur
opaque Program RGB and write alpha 1, a run is premultiplied BGRA with transparent surroundings, so the
focus reference (`focusBlurReference`) blurs **all four premultiplied channels** and composites with the
sharp run's premultiplied blend (`src * k + dst * (1 - src.a * k)`, k = opacity x reveal-edge coverage);
an RGB-only blur would draw opaque boxes around text. Its constant block is `FocusBlurShaderConstants`
(160 bytes). The D3D11 and Metal passes are judged against that reference with
`kBackdropReferenceTolerance`. D3D11 and Metal are below ("Focus pull (per-run blur)").

## Focus pull (per-run blur) on D3D11 (#1420)

`D3D11BackdropBlur::applyRun`, called from `D3D11Compositor::drawOverlayLayer`'s run loop
(`drawFocusRun`) instead of the sharp textured quad, only for a run where `focusBlurRuns(placement.blurPx)`
and `resolveFocusBlurDraw` succeeds. Every other run, and every graphic without a focus entrance, takes the
unchanged sharp path: no new render-thread work when nothing is blurring.

- **Source = the run's own atlas slice.** The downsample reads the overlay atlas SRV directly (no region
  copy, no Program read) with integer loads clamped to the slice (`source.zw`, further clamped to the
  atlas), so the neighbouring slices 2 px away never leak in. Never blur a run by reading Program.
- **Alpha-preserving stages** (ruling 4): `focusDownsample`, `focusBlur` and `focusComposite` in
  `kFocusPixelShaders` carry all four premultiplied channels; the glass stages stay RGB-only. The
  composite bilinear-upsamples with the sharp draw's uv mapping, multiplies by opacity x the reveal-edge
  feather (the overlay shader's expression), and blends premultiplied (ONE, INV_SRC_ALPHA, the
  compositor's `premultipliedBlendState_`), scissored to `bounds`.
- **Coverage = the sharp draw's** (carry T6-c2, measured): pixel centre inside the destination on the left
  and top (triangle edges), but the right and bottom are D3D11's implicit viewport scissor, which truncates
  a fractional edge. `clipToD3D11ViewportScissor` applies that to the bounds;
  `D3D11FocusBlur.FocusPassHonoursTheMaskAndRevealEdge` draws the same run with the real overlay shader
  and the focus pass over a transparent target and finds them identical (max 0 levels) on the RTX 4090
  and on WARP, including the mask scissor and the feather.
- **Scratch:** the two half-float low planes the glass pass already reserves with Program (nothing new is
  allocated, nothing is created per frame). A slice whose low-resolution size exceeds them is refused.
- **Per run per frame:** three low-resolution draws and one composite draw, four constant-buffer
  `Map(WRITE_DISCARD)`s; no create, copy, read-back, flush or wait.
- **Failure:** pass not ready, scratch not reserved, no bound target or a refused draw: the run draws
  sharp (with its fade) and the frame carries `graphics-focus-unavailable` and `health: degraded`.
  Tests force it with `setFocusBlurUnavailableForTest` (`CompositorFaultInjection.h`).
- **The NDI graphics key pass** draws focus runs too (the run's own pixels, alpha preserved).

Parity: `D3D11FocusBlur.RunPassMatchesTheCpuReference` (a text-like premultiplied slice between red
neighbours, blurPx 12 / 8 / 2, at 1920x1080 and at an odd 1366x769 with the run off the bottom edge):
max 1 level on every channel against `focusBlurReference`. End to end,
`D3D11FocusBlur.CompositorFocusPullSharpensToTheSharpRaster`: a settled focus layer is pixel-identical to
the same template with a fade, and mid-entrance it is softer (max text step 49 vs 111) with no warning.

## Focus pull (per-run blur) on Metal (#1420)

`MetalBackdropBlur::applyRun`, called from `MetalCompositor::drawOverlayRuns` (`drawFocusRun`) under the same
rule as D3D11: only for a run where `focusBlurRuns(placement.blurPx)` and `resolveFocusBlurDraw` succeed.

- **Encoder split, as glass:** Metal cannot read while rendering, so `drawFocusRun` ends the render
  encoder, `applyRun` encodes one compute encoder (`focusDownsample` reading the run's atlas slice
  directly, then the two `focusBlur` stages, all four premultiplied channels, into the reserved half-float
  planes) and one render encoder (loadAction Load, `focusComposite` with the premultiplied overlay blend,
  scissored to `bounds`), and the run loop continues in a fresh encoder that loads the target. Every run
  sets all of its own state, so nothing is lost across the split. A monitor pass uses the monitor queue's
  scratch (`monitorBackdropBlur_`), never Program's.
- **Coverage = Metal's own sharp draw** (carry T7-c1, measured, not assumed): Metal's sharp run draw is the full-screen triangle clipped to a fractional viewport, with no implicit viewport scissor, so all four edges follow the pixel-centre rule: a column or row whose centre lies inside a fractional right or bottom edge IS drawn. The composite's own centre test therefore matches it with no clip (`clipToD3D11ViewportScissor` is D3D11-only). `MetalFocusBlur.FocusPassHonoursTheMaskAndRevealEdge` draws the run with the real `compositorOverlay` pipeline and with the focus pass over a transparent target: max 0 levels apart, including the mask scissor, the feather and the 500.8 / 230.8 edges (Mac CI, Apple M-series paravirtual GPU, 2026-12-15).
- **Failure:** no pass command buffer, pass not ready, scratch not reserved or a refused draw: the run draws
  sharp and the frame carries `graphics-focus-unavailable`.

Tests (run only in the `native-metal-macos` CI job; the stub build never compiles them):
`MetalFocusBlur.RunPassMatchesTheCpuReference`, `...FocusPassHonoursTheMaskAndRevealEdge`,
`...CompositorFocusPullSharpensToTheSharpRaster`, `...UnavailablePassDrawsSharpAndWarns`. Measured on Mac CI (run 49491171466): parity max 1 level at every case; settled focus pixel-identical to the fade; mid-entrance max text step 45 vs 111 for the same fade.

## Where the code is

| Piece | File |
|---|---|
| Schema, limits, plate collection (`collectBackdrops`) | `native/src/graphics/GraphicsTemplate.{h,cpp}` |
| Kernel plan, fixed-grid region, per-frame geometry, constant layout, **CPU reference** | `native/src/compositor/BackdropBlur.h` (portable, shared) |
| Windows pass (HLSL) | `native/src/compositor/D3D11BackdropBlur.{h,cpp}`; wired in `D3D11CompositorAdapter::drawBackdrops` |
| Mac pass (MSL) | `native/src/compositor/MetalBackdropBlur.{h,mm}`; wired in `MetalCompositorAdapter::drawBackdrops`; focus runs in `drawFocusRun` |
| Plates travel with the prepared raster | `CompositorOverlayRaster::activeBackdrops`, `CoreTextOverlayRaster::activeBackdrops` |
| Designer (Windows) | `GraphicsTemplateEditor.SetBackdrop`, "Glass" expander in `GraphicsDesignerControl.Content.cs` |

## The pass (identical stages on both GPUs)

1. **Downsample** the region by d (a power of two, at least 2) with an exact box filter into a half-float
   plane. d is the smallest factor that keeps sigma/d at or below 4 low-resolution px.
2. **Horizontal**, then 3. **vertical** Gaussian: 2r+1 discrete taps (r at most 12), normalized weights
   from `backdropKernel`, reads clamped to the region.
4. **Composite** into the bound target: manual bilinear upsample, tint, rounded-rectangle coverage
   (signed distance, 1 px AA), straight-alpha blend, scissored to plate ∩ clip.

The region is aligned to a grid fixed to the frame (multiples of d), not to the plate, so a moving plate over
a still picture does not shimmer. The low-resolution sigma subtracts the variance the box downsample and the
bilinear upsample already add.

Windows copies the region out of the bound target (`CopySubresourceRegion`) and reads the copy, so the pass
works on any BGRA8 target without an SRV and without a read/write hazard. Mac ends the render encoder,
reads Program directly in a compute encoder, composites in a render encoder with `loadAction Load`, then the
compositor continues in a fresh encoder. The Mac pass is a shader matching the Windows kernel, not MPS:
MPS's kernel is not the Windows kernel, and parity is judged against one reference.

## Resource and realtime rules

- Shaders, states and the constant buffer compile once with the compositor pipeline.
- Scratch (a BGRA8 region copy on Windows, two half-float planes at half resolution on both) is reserved
  **with the Program target** (`ensureRenderTarget` / Program `ensureTarget`), so a glass graphic going to
  air allocates nothing. Only a secondary target larger than Program grows it, once. At 1080p: 8 MB copy +
  2 x 4 MB planes (Windows), 2 x 4 MB (Mac).
- Per frame and plate: one region copy (Windows) and four draws/dispatches. No create, no map-for-read,
  no flush, no wait. Plates are resolved into a POD (`BackdropDraw`); nothing is allocated.
- Graphics without glass cost nothing: `collectBackdrops` returns null and the compositor skips the pass.

## Failure handling (loud, never a silent fallback)

If the pass is unavailable (shader compile failure, a failed reserve, a target that is not BGRA8, a removed
device), the plate still draws its own fill without blur and the Program frame carries the warning
`graphics-backdrop-unavailable` and `health: degraded`. There is no frosted stand-in. A device removed mid-show
fails every later call the same way; the pass is rebuilt with the compositor that owns the new device
(`d3d-device-loss.md`).

The NDI graphics key pass skips glass: a key is composited downstream over pictures this core never sees,
so there is nothing true to blur. The plate's fill still keys.

## How parity is judged

The raster parity harness (`native/tests/fixtures/graphics-parity/`) compares overlay rasters, which never
contain the backdrop, so it cannot judge this pass, and no fake raster fixture was added. Instead each
GPU's output is compared, on its own platform, against the **CPU reference** `backdropReference` in
`BackdropBlur.h` (half-float intermediates emulated), over the same fixtures (`native/tests/BackdropBlurFixture.h`):

- `D3D11BackdropBlur.MatchesTheSharedCpuReferenceAt1080p`, `...AtSmallBlurAndOddSizes` (Windows);
- `MetalBackdropBlur.MatchesTheSharedCpuReferenceAt1080p`, `...AtSmallBlurAndOddSizes` (Mac CI).

Tolerance: no 8-bit channel may differ from the reference by more than `kBackdropReferenceTolerance` (2)
levels. Windows and Mac therefore match each other within 4 levels through the reference.
End to end, `D3D11BackdropBlur.CompositorBlursProgramUnderAGlassPlate` and its Metal twin push a glass
template over a hard checker through the real compositor and check the picture inside the plate is blurred
and the picture outside is untouched.

## Frame budget

`D3D11BackdropBlurBench.TwoGlassPlatesAt1080p` times the whole pass (copies, both blurs, both composites)
for two lower-third-sized plates at 1080p (1060x168 at blur 32, and 640x288 at the maximum blur 64) with
D3D11 timestamp queries, 600 frames after 30 of warm-up. It reports; it does not assert (CI GPUs differ).
`D3D11BackdropBlurBench.WorstCaseFourFullFramePlatesAt1080p` times the schema's bound: four full-frame
plates at blur 16 (half resolution, full 25-tap kernel: the most work per output pixel a plate can ask for).

Measured 2026-11-28, NVIDIA GeForce RTX 4090, Release `corevideo-native-tests.exe` (core exe 4,379,136
bytes), idle desktop, isolated pass:

| Workload | GPU mean | p50 | p99 | max | CPU encode mean / p99 |
|---|---|---|---|---|---|
| Two plates (1060x168 blur 32, 640x288 blur 64) | 36.3 us | 36.4 us | 38.5 us | 46.1 us | 2.8 us / 22.6 us |
| Worst case: 4 full-frame plates, blur 16 | 204.0 us | 196.6 us | 222.2 us | 224.3 us | 6.1 us / 39.6 us |

Two plates cost about 0.2 % of the 16.67 ms frame, and the worst case the schema permits about 1.3 %. On
this GPU the pass is very likely to fit with large headroom. That is an inference from an isolated
measurement, not proof of the gate.

**Focus pull** (`D3D11FocusBlurBench.*`, same harness; measured 2026-12-15, same RTX 4090, Release
`corevideo-native-tests.exe`, isolated pass): four runs blurred together, a lower third's name and title
(996x62, 996x42) and a Q&A's question and asker (1400x120, 600x48), at 1080p and at 4K (sizes x2). The 16
tile-name plates of the outputs workload never focus (spec 6.6), so they add no focus work.

| Workload (4 runs) | blurPx | Downsample | GPU mean | p99 | max | Per run | CPU encode mean / p99 |
|---|---|---|---|---|---|---|---|
| 1080p, entrance start | 24 | 4 | 38 us | 39 us | 41 us | 9.5 us | 2.4 us / 6.0 us |
| 1080p, mid-ease | 6 | 2 | 34 us | 35 us | 37 us | 8.5 us | 2.7 us / 17.8 us |
| 4K, entrance start | 48 | 8 | 60 us | 61 us | 62 us | 15 us | 3.2 us / 20.3 us |
| 4K, mid-ease | 12 | 2 | 54 us | 55 us | 57 us | 13.5 us | 4.5 us / 22.3 us |

Four focus runs cost about 0.2 % (1080p) and 0.4 % (4K) of a 16.67 ms frame on this GPU, isolated.

**In a loaded show:** the spec 6.6 worst case (a lower third and a Q&A entering with focus pull while 16 Tile
names plates enter on a 16-up wall, Program buffer 3, Program recording) against origin/main's core, at 1080p60
and 4K30, is recorded in [`docs/qa/pack-motion-ab-2026-12.md`](../qa/pack-motion-ab-2026-12.md) (render-thread
CPU time per slot, Program buffer underruns and output deadline misses; GPU time is not measured there).

**Unverified:** the outputs release gate itself. No 30-minute outputs soak with two glass pack graphics
plus a crawl on air at 1080p60 has been run. The bench measures the pass in isolation on an idle GPU, not
the pass inside a loaded show with encoders, ISO and the vcam running. Mac GPU time is not measured on
customer hardware (Mac CI runs on a virtual GPU).
