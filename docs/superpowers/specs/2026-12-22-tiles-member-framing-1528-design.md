# Tiles members: real zoom and pan for framing (#1528) — design

Status: **for owner approval.** Nothing here is built. Researched read-only on `main` at 97c77493.

## Ruling and intent

Owner ruling 2026-12-21 on remote framing from the Preview tile: **"Left/right now, zoom later."** The left/right half
shipped in #1529 (the core reports what it drew: `previewPlacement` / `programPlacement` → `state.scenes[].placed`), #1530
(`scene.tiles.crop.set`, a member's left/right crop on Preview) and #1531 (Framing and TD Quick frame work from the Preview
tile; a Tiles member gets Slide / Tighten / nudge / Reset over the crop).

This is the "zoom later" half. A CoreVideo Tiles member gets the same framing a scene route has: zoom (scale) and pan
(offset X/Y), drawn by the core, eased on Program like `scene.route.framing.set` (#1472), edited from CVP's own Members
panel and from the remote pages with the controls route boxes already have.

## Acceptance (issue #1528)

1. A Tiles member on Preview zooms and pans live from the remote Framing page and the TD Quick frame.
2. On Program the change waits for **Apply on air**, then glides (1 s eased) or jumps, as a route does.
3. The change persists with the scene like a local edit in CVP (restart keeps it).
4. The outputs gate is unaffected: a show that never frames a member renders bit-identical plans and pixels.

## What exists today (findings)

- **Core.** `TilesMemberOverride` (`native/src/core/MediaCore.h:97`) is `{hasRect, rect, cropLeftPercent, cropRightPercent,
  hasZ, z}`. `parseTilesLayer` (`MediaCore.cpp:2082`) reads the wire `overrides` node. The tile layer build
  (`MediaCore.cpp` around `:5776`) sets `layer.fitMode = "fill"`, the crop, the rect and the order, and leaves
  `layer.sourceScale/OffsetX/OffsetY` at their 1 / 0 / 0 defaults.
- **The compositor math already exists.** `compositor::computeSourceFraming` (`native/src/compositor/CompositorLayout.h:327`)
  takes scale, offset and crop together, and D3D11 (`D3D11CompositorAdapter.cpp:2044`, and the Fit + blur fill at `:2126`),
  Metal (`MetalCompositorAdapter.mm:3106`, `:3176`) and the CPU preview (`ProgramFramePreview.cpp:496`) all pass
  `layer.plan.sourceScale/OffsetX/OffsetY` **and** the crop. Routes use it; Tiles members just never set it.
- **The Tiles decoration** (rounded mask, inset border, glow: `compositor/TilesDecorationParams.h`) is computed from the
  layer's own rect in canvas pixels, not from the rendered image, so a zoomed picture is still clipped to the tile's shape.
- **Glide.** `compositor::FramingGlide` (`FramingGlide.h`) is pure and per value-triple (scale, offsetX, offsetY). Routes hold
  one in `SceneRouteState::framingGlide`; `MediaCore::carryFramingGlides` retargets on a same-scene reload; 
  `advanceFramingGlides` runs the clock only while Program draws the route (`programSidesDrawn`), including the Take's
  outgoing copy. Reference: `docs/reference/source-fit-modes.md` "Framing glide".
- **Tiles reset per load.** `loadSceneGraph` sets `tilesLayer_ = {}` on every load (T1 rule) and re-parses; the Take keeps the
  outgoing wall in `takeTransition_.outgoingTiles`. The Preview wall (`previewTilesLayer_`) is gated by a signature string
  (`MediaCore.cpp:4386-4411`) that lists every override field.
- **Shell store.** `TilesMemberOverride` (`native-shell/CoreVideoPro.WinUI/Models/ProductionModels.cs:183`) is persisted
  as-is inside `PersistedDynamicGallerySettings.Overrides` (`ScenePersistenceService.ToPersisted/FromPersisted`), so new
  properties with defaults load old shows unchanged. Every copy goes through `Clone()`.
- **Shell wire.** `TilesLayerWire.From` → `MediaCoreTilesOverrideWire(Rect, CropLeftPercent, CropRightPercent, Z)`
  (`MediaCoreProductionSyncContext.cs:91`) → `MediaCoreCommandBuilder.SerializeTilesLayer` (`:210`). Program's wall is
  `BuildTilesLayerWire(ProgramScene)`, Preview's `BuildTilesLayerWire(PreviewScene)` (`StudioViewModel.cs:9454`).
- **CVP's own controls.**
  - Routes: Sources page ▸ Source tab, `Zoom` (0.25–4, shown as %), `Pan`, `Tilt` (−1..1, shown as %), `Reset framing`
    (`SourcesPage.xaml:472-475`, `SceneCanvasLayerViewModel`).
  - Tiles members: Sources page ▸ Members, `Crop left`, `Crop right`, `Reset this tile crop`, pin and order
    (`SourcesPage.xaml:383-397`, `SceneWorkspaceMemberEditor`). Every slider drag is one undo step
    (`EditStarted="OnAdjustmentStarted"` → `Workspace.Checkpoint()`).
  - Local edits go to the Preview working draft (`EnsureWorkspaceDraft`, `UpdateGallery`); a scene also on Program shows a
    pending **Update** (`HasWorkspaceWallChanges`).
- **Remote today.** `scene.tiles.crop.set` writes the draft through `UpdateGallery` (Preview only, no glide).
  `scene.route.framing.set` (`StudioViewModel.RemoteControl.cs:428` `ApplyRouteFraming`) writes the stored routes for an
  on-air edit, the Preview working copy for a Preview edit, and queues a per-route glide (`_framingGlides`, held for the
  glide + 2 s) that rides the next sync as `framingGlideMs`. The pages (`frame.js`, `td.js`) give route boxes the joystick,
  zoom rocker, Exact values, Reset, and on Program **Apply on air** with **Glide 1 s (eased)** / **Jump**. Tiles members get
  `tilecrop.js` (Slide / Tighten / ◀ ▶ / Reset) instead.
- **Fit + blur** (#1383, owner ruling 2026-12-07) is the default for a media clip or image whose aspect differs from its
  box. It does not apply here: every Tiles member is drawn `fill` (`TilesRenderPlan.EveryTileFillsRatherThanFits`), and
  members are people (Zoom participants and local cameras / sources), not clips. This design keeps members `fill`.

## Design

### 1. Data model

One member's framing is three numbers, the same as a route's:

| Field | Range | Default | Meaning |
|---|---|---|---|
| `sourceScale` | **1 … 4** | 1 | Zoom. 1 = the picture exactly fills the tile (today's look). |
| `sourceOffsetX` | −1 … 1 | 0 | Pan. A fraction of the available travel, as `computeSourceFraming` reads it for routes. |
| `sourceOffsetY` | −1 … 1 | 0 | Tilt. Same. |

How they compose, in the order the core already applies them (`computeSourceFraming`):

1. **Crop** (existing, 0–45 % a side) narrows the source window. The cropped window's aspect is
   `sourceWidth × (1 − left − right) / sourceHeight`.
2. **Fill** scales that window so it covers the tile rect (the member rect: pinned `rect`, else the grid solver's cell,
   mapped into the wall rect). The over-long axis overflows.
3. **Zoom** multiplies the filled size by `sourceScale`.
4. **Pan / tilt** moves the oversized picture behind the tile, `offset × |rendered − tile| / 2` on each axis. Sampled UVs
   stay inside the cropped window (`u = crop.left + u × crop.width`).

**No empty area, by construction.** With `fill` and `scale ≥ 1` the rendered picture is at least the tile's size on both
axes, and any offset in −1..1 keeps it covering the tile. So the member range is **1 … 4**, not the route editor's
0.25 … 4: below 1 a fill tile would show the wall background inside it. The core clamps a member's scale to 1 … 4 and its
offsets to −1 … 1 (non-finite → default), whatever the shell sends; the shell validates first and refuses out-of-range
remote requests. Fit + blur is not involved (members are `fill`, above).

Crop and framing stay separate fields. Crop is the member's shape edit (CVP's Members panel and `scene.tiles.crop.set`);
framing is zoom and pan inside that shape. A remote zoom never rewrites the crop, and a crop never resets the framing.
`scene.tiles.override.clear` (Return to automatic) removes the whole override, framing included, as it does crop today.

A member whose framing is 1 / 0 / 0 is identical to today: the fields are omitted from the wire, the core's defaults are
1 / 0 / 0, and the plan carries the same floats as before (acceptance 4).

### 2. Core

**Wire** (`load-scene-graph` `tiles.overrides[id]` and `set-preview-scene` `tiles.overrides[id]`), all optional:
`sourceScale`, `sourceOffsetX`, `sourceOffsetY` (stored), and `framingGlideMs` (0..3000, a per-load instruction, never
stored; read only by `load-scene-graph`), the same names and clamps as a route.

**State.** `TilesMemberOverride` gains `float sourceScale = 1, sourceOffsetX = 0, sourceOffsetY = 0`,
`compositor::FramingGlide framingGlide`, and `framing()` returning a `compositor::RouteFraming`, exactly like
`SceneRouteState`. A member with no override entry draws 1 / 0 / 0 (no entry is created for it).

**Plan.** In the tile layer build, beside the crop:
`const auto f = item.framingGlide.current(item.framing()); layer.sourceScale = f.scale; …OffsetX/Y`. No compositor code
changes on D3D11, Metal or the CPU preview: they already draw `sourceScale/Offset` with the crop. The glow pass copy
(`tiles-glow:`) inherits the same values and ignores them (it draws no picture).

**Glide (Program only), mirroring routes:**

- `loadSceneGraph`: when `sameSceneReload`, move the outgoing `tilesLayer_` into a local before the T1 reset, parse the new
  wall, then `carryTilesFramingGlides(previous, glideMsByMember)`.
- Continuity: same wall `layerId`, and the member id was in the previous wall's `members` (the member id is the
  occupant: a different person is a different id). The previous framing is the previous override's
  `framingGlide.current(framing())`, or 1 / 0 / 0 when it had no override. Then
  `compositor::retargetFramingGlide(previousGlide, previousTarget, newTarget, glideMs)`, unchanged: an unchanged target
  keeps a running glide; a moved target starts from what is on air with its velocity (bezier from rest, spring while
  moving); glide 0 or absent applies at once.
- Never glides: a Take (even to the same scene id), the first load, a new wall id, a new member.
- Clock: `advanceFramingGlides` also advances every `tilesLayer_.overrides[*].framingGlide` when `drawn.incoming`, and
  `takeTransition_.outgoingTiles.overrides[*]` when `drawn.outgoing`, so an outgoing zoom keeps moving through a fade or a
  cold hold exactly like a route.
- Preview applies at once. `applyPreviewScene` never reads `framingGlideMs`, and its signature string (`MediaCore.cpp:4399`)
  gains the three framing values so a Preview edit re-applies.

**Placement.** `RenderedPlacement::Box` gains the drawn `sourceScale/OffsetX/OffsetY` (snapshot `previewPlacement` /
`programPlacement` boxes), so a test or a live probe can watch a Program glide land through `GET /snapshot`. These are
the drawn values (mid-glide while gliding); the remote pages read the stored target from the shell instead (section 4).
`contracts/observation.schema.json` keeps `previewPlacement` / `programPlacement` typed-only; `NativeMediaCorePlacedBox`
gains the three fields.

**Cost.** Per member per frame: one inactive-glide check (as routes). No allocation in steady state.

**Mac / Metal.** The core and `computeSourceFraming` are shared and the Metal adapter already passes
`plan.sourceScale/Offset` with the crop, so a Mac core draws member framing with no Metal code. The Mac shell has its own
Tiles model and inspector (`mac-shell/Sources/CoreVideoProShell/TilesSettings.swift`, `TilesLayerPayload.swift`,
`TilesInspector.swift`) and never sends the new fields, so Mac behaviour is unchanged. **The Mac lane is a recorded
follow-up**, not part of this issue: the model fields and persistence, the wire (with a shared case in
`contracts/tiles.fixtures.json`), `Zoom` / `Pan` / `Tilt` / `Reset framing` in `TilesInspector`, a `MetalTilesPixelTest`
case, and the control action (`contracts/control.platforms.json` row `blocked` on `TIL`, like `scene.tiles.crop.set`).
It is recorded in `docs/mac-parity-plan.md` §4 and filed as an issue. Mac CI stays advisory.

### 3. Control API and action

**New action `scene.tiles.framing.set`** (switcher, covered by the lease):

```
{sceneId, sourceId, scale: 1..4, offsetX: -1..1, offsetY: -1..1, glideMs?: 0..3000}
```

Why a new action and not an extension of `scene.tiles.crop.set`:

- It is the Tiles twin of `scene.route.framing.set`: same field names, ranges and `glideMs`, so the pages reuse
  `framing.js` (`toWire` / `clampDraft`) and one Apply on air path for every box.
- The semantics differ from crop.set: crop.set is Preview-only and has no glide; framing has Preview, Program and glide
  rules. Folding them into one action would make crop.set's required fields optional and mix percent crop with normalised
  framing.
- crop.set's contract (#1530, already on the manifest and in the pages) stays exactly as it is. No caller breaks.

Behaviour, identical to `ApplyRouteFraming` for one route:

| The scene is | No glide (`glideMs` absent or 0) | `glideMs > 0` |
|---|---|---|
| On Preview only | The Preview draft changes (`UpdateGallery`), live on Preview. | Same; Preview never glides. |
| On Program only | Every stored copy changes; on air at once. | Every stored copy changes; Program glides. |
| On both | The Preview draft changes (a pending Update), as routes do. | Every stored copy changes; Program glides. |
| On neither | Refused: "Scene '…' is not on Preview or Program." | Refused. |

"Every stored copy" is the precedent `IMukanaHandsEditHost.PersistPinned` set: the stored scene in `_scenes`, the Preview
draft when it is that scene, and a saved draft in `_workspaceSavedScenes`; then `SaveProductionOutputPreferences()`, so the
on-air edit survives a restart and never shows as a pending Update. Refusals: unknown scene, a scene with no Tiles wall,
a `sourceId` that is not a member choice (`TilesMemberChoicePolicy.Contains`), out-of-range values. An unchanged framing is
a no-op (no sync). A framing edit never pins a member and keeps its crop, pin and order (`RemoteControlRules.WithFraming`,
the twin of `WithCrop`).

**Contracts and access.**

- `ControlActionRegistry` entry → regenerate `contracts/control.manifest.json`
  (`COREVIDEO_WRITE_CONTROL_CONTRACT=1`), add the `contracts/control.platforms.json` row (`mac: blocked`, `TIL`), bump the
  catalog count in `contracts/control-manifest.test.mjs` (167 → 168), then `npm run contract:generate` (writes
  `ControlManifest.generated.swift`, the gateway `src/access-rules.ts` / `public/access-rules.js`,
  `ControlSwitcherRoles.g.cs`, and the generated lease table in `remote-control-api.md`).
- `services/remote-gateway/role-table.json` needs **no edit**: `td` and `eic` already allow `scene.*`; `gfx`, `a1`, `a2` and
  `producer` cannot reach it. Not lease-exempt; a `td` follows the lease (`lease-held`), any other role gets
  `needs-switcher`.
- `StudioControlSurface` lists the action and dispatches it to `ApplyTilesFraming`.

**State.** `state.scenes[].placed[]` tile boxes gain `scale`, `offsetX`, `offsetY` and `framingGlideMs` (the pending glide,
as routes report it): the **stored target** of the copy the remote edits (the stored scene when the scene is on Program,
else the Preview draft), never the mid-glide value. Route boxes are unchanged (their framing comes from `routes[]`).

**Docs.** `docs/reference/remote-control-api.md` (action row, state addition), `docs/reference/remote-protocol.md`
(section 1 action, section 2 state, section 4 core wire, section 8 framing note), `docs/reference/source-fit-modes.md`
"Framing glide" (Tiles members), `docs/reference/tiles-composed-source.md` (member framing), CLAUDE.md doc-index row for
`remote-control-api.md`.

### 4. Shell (Windows WinUI)

- **Model and persistence.** `TilesMemberOverride` gains `double SourceScale = 1, SourceOffsetX, SourceOffsetY`, all three in
  `Clone()`. `ScenePersistenceService.FromPersisted` clamps them (scale 1–4, offsets −1..1, non-finite → default). Old shows
  load at 1 / 0 / 0. `TilesOverridePolicy.Create` (used by `scene.tiles.override.set`) keeps the member's existing framing
  instead of dropping it (it builds a fresh override today).
- **Wire.** `MediaCoreTilesOverrideWire` gains `double SourceScale = 1, SourceOffsetX = 0, SourceOffsetY = 0,
  int? FramingGlideMs = null`. `SerializeTilesLayer` writes the three only when not 1 / 0 / 0 and `framingGlideMs` only
  when set and clamped to 0..3000, so every existing payload, `contracts/tiles.fixtures.json` and the Mac builder stay
  byte-identical. `BuildTilesLayerWire(scene, glideFor)` attaches pending glides only for the Program wall.
- **Pending glides.** `_tilesFramingGlides` keyed `sceneId|sourceId`, held for the glide + 2 s, the same shape and rule as
  `_framingGlides`.
- **Local Studio UI (the same edit in CVP).** Sources page ▸ Members, under the crop sliders, the controls CVP already uses
  for a route, with the same labels and units:
  `Zoom` (1–4, shown as %), `Pan` (−1..1, %), `Tilt` (−1..1, %), `Reset framing`.
  `SceneWorkspaceMemberEditor` gains `Zoom`, `Pan`, `Tilt` and `ResetFraming()`, writing through `WorkspaceWallChange` like
  the crop. Labels, values and actions only; no help text.
- **Undo.** Each local slider drag is one undo step (`EditStarted="OnAdjustmentStarted"`), `Reset framing` one step, as
  crop. Remote edits are not undo steps (as `scene.tiles.crop.set` and `scene.route.framing.set` today). The workspace
  undo restores a whole-wall snapshot, so a local Undo can also revert a remote edit made after that checkpoint; that is
  today's behaviour for crop and is kept.
- **Preview vs Program locally.** Unchanged: local edits go to the Preview draft; a scene also on Program shows the
  pending **Update**, and Update applies it at once (no glide; see open question 3). The remote's Apply on air is the only
  path that glides, as for routes.

### 5. Remote pages

One set of controls for every box. A Tiles member gets exactly what a route box has; `tilecrop.js` goes.

| Today on a Tiles member (#1531) | After |
|---|---|
| Tighten slider | Zoom: the rocker, `+` / `−` keys, the wheel, Exact values "Zoom" |
| Slide slider, sideways drag | Pan: the joystick, drag, arrow keys, Exact values "Left / right" |
| (none) | Tilt: the joystick, drag, arrow keys, Exact values "Up / down" |
| ◀ ▶ nudge buttons | Arrow keys and the joystick (the route nudge) |
| Reset (crop 0 / 0) | Reset (framing 1 / 0 / 0; see open question 1 for the crop) |
| Preview only | Preview live; Program waits for Apply on air, Glide 1 s (eased) / Jump |

- `map.js` `placedBox`: a tile box's `framing` comes from the box's `scale` / `offsetX` / `offsetY` / `framingGlideMs`, and
  its geometry carries `srcAspect = 16/9 × (1 − (cropLeft + cropRight) / 100)` so `clampDraft` / `toWire` convert against
  the cropped window (16:9 sources, the assumption routes already make).
- `frame.js`: `isTile()` boxes use the route draft, `driver`, `liveSend`, `Apply on air` and `Revert`, sending
  `scene.tiles.framing.set {sceneId, sourceId, ...toWire(draft), glideMs}`. The "This scene / Every scene" scope control is
  not shown for a tile (framing is per scene). The `#tileCtl` host and the tile-only branches go.
- `td.js` Quick frame: a tile shows `#qfJoyRow` like a route and sends `scene.tiles.framing.set` with `glideMs: 0`; Quick
  frame stays Preview-only and keeps its "Also on Program · Full framing" block. Reset as above. Auto-centre follows the
  route rule (needs the source's face position).
- `tilecrop.js` and its `#tileCtl` / `#qfTile` hosts are removed; `previewcrop.js` keeps `fromCrop` / `toCrop` only if
  Reset still clears the crop (open question 1), else they go too. `transport-demo.js` answers the new action.
- No explanatory copy: the side panel shows the member's name, `Tiles`, values and actions only.

### 6. Tests

- **Native unit.**
  - `CompositorFramingTest`: crop + zoom + pan compose inside the cropped window and never letterbox for any scale in
    1..4 and offset in −1..1 (`fill`).
  - `TilesRenderPlanTest`: an override's framing reaches the `tile:` layer; a member without one draws 1 / 0 / 0; scale
    below 1 and non-finite values clamp; the Preview signature changes when only framing changes.
  - `FramingGlideTest` (scene rig with a Tiles wall): a same-scene reload with `framingGlideMs` eases a member on the render
    clock and lands exactly; retarget mid-glide continues; Take, new member and new wall id apply at once; an outgoing
    member keeps gliding through a fade Take; a resync that does not move framing neither starts nor cancels a glide.
  - `RenderedPlacementTest`: boxes carry the drawn scale / offsets.
- **Pixel.** `TilesDecorationTest.D3DPixelsHaveRoundedMaskInsetBorderAndAnalyticGlow` gains a zoom-and-pan case on the
  three-bar source (scale 2, pan right → the right bar fills the tile centre) and checks that the rounded corner and the
  border stay at the tile rect. Mac: a `MetalTilesPixelTest` case in the Mac follow-up.
- **Outputs gate.** The existing release gate (outputs zero-tolerance per-frame identity) passes unchanged; no fixture or
  golden changes in this work.
- **Shell (`CoreVideoPro.WinUI.Tests`, `CoreVideoPro.MediaCore.Tests`).** `RemoteControlRulesTests`: parse ranges and
  refusals, `WithFraming` keeps pin / crop / order and never pins, the Preview / Program / both decision, tile boxes in
  `Placed` carry the stored target. `MediaCoreCommandBuilderTests`: framing fields only when not default,
  `framingGlideMs` only when set, clamped. `TilesFixtureTests` unchanged and green. Persistence round trip with old JSON
  (no fields) and clamping. `TilesOverridePolicy.Create` keeps framing. `Clone` copies the three fields.
- **Contracts.** `contracts/control-manifest.test.mjs` count 168; `npm run contract:check`; `ControlManifestExportTests`.
- **Gateway.** `test/pages/preview-crop.test.js` (renamed or split into `tile-framing.test.js`): a tile box maps its stored
  framing and cropped aspect; `toWire` for a tile; the TD and Framing pages build `scene.tiles.framing.set` args; Reset;
  `npm test` in `services/remote-gateway` (vitest + pages).
- **Live acceptance** (after the owner's show, on a matched clean build, owner rig, 3+ Zoom guests in a Tiles scene):
  1. Tiles scene on Preview only. From Framing on a phone: zoom a member to about 2× and pan; the Preview tile and the
     multiview Preview cell follow live; Program untouched (`GET /snapshot` `programPlacement` unchanged).
  2. Same from the TD Quick frame.
  3. Take the scene. On Framing, push the member: nothing moves on Program until **Apply on air**; with Glide 1 s the
     snapshot `programPlacement` member's `sourceScale` moves through intermediate values for about 1 s and lands on the
     target; with Jump it lands on the next frame.
  4. Restart CVP: the Program and Preview walls show the same framing.
  5. In CVP, Sources ▸ Members: the member's Zoom / Pan / Tilt show the remote's values; change them, Undo, Reset framing.
  6. Recording, NDI and the virtual camera show the framed member; a second Tiles scene never framed is pixel-identical to
     before.

## Open questions for the owner

1. **Does the remote Reset on a Tiles member also clear its left/right crop?** Recommended: **yes on Preview** (one Reset
   returns the member to the wall's own look; it is the only way to undo a crop set from the remote by #1531), **framing
   only on Program** (the crop does not glide, so it is never changed on air from the remote).
2. **Do Slide / Tighten (the left/right crop) stay on the remote at all?** Recommended: **no.** Pan and zoom do the
   framing job; the crop stays a CVP Members control, and the remote gets one set of controls for every box.
3. **Should CVP's own Update glide a member's framing change on Program?** Recommended: **not in this issue.** Routes do not
   glide on a local Update today; if wanted, it is one rule for routes and members together, as its own item.

## Out of scope

- Framing the same person in every scene (`scope: source`) for Tiles members.
- A member who rejoins Zoom under a new id loses framing, as crop today (overrides are keyed by member id).
- Glide on the multiview Preview cell (Preview always applies at once).
