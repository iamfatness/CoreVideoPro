# Plan — #1528 Tiles members: real zoom and pan for framing

Spec: [`docs/superpowers/specs/2026-12-22-tiles-member-framing-1528-design.md`](../specs/2026-12-22-tiles-member-framing-1528-design.md).
**Do not start until the owner approves the spec and answers its open questions.** Task 5 depends on open questions 1
and 2.

Rules for every task:

- One task = one PR, merged to `main` before the next one branches. No stacked PRs. Mac CI is advisory.
- TDD: the named failing tests first, then the code.
- Docs in the same PR as the change they describe (CLAUDE.md doc index, `docs/reference/*`).
- No explanatory UI copy: labels, values, actions and status only.
- Build on a fresh worktree under `D:\dev` (`npm run build:native-dev`, copy zoom-runtime). Never build or launch on the
  show machine while a show is live.
- Native tests: `powershell -ExecutionPolicy Bypass -File scripts/test-native.ps1` builds and runs
  `corevideo-native-tests.exe` (under `native/build`); a single group runs with one `--gtest_filter` pattern (the shim
  takes one pattern).

Sizes: S = under a day, M = one to two days.

---

## Task 1 — Core: a member's zoom and pan reach the plan and the pixels (M)

No shell change, so nothing sends the fields yet and every existing plan is identical.

**Failing tests first.**

- `native/tests/CompositorFramingTest.cpp`:
  `TEST(CompositorFraming, CropZoomAndPanStayInsideTheCroppedWindowAndNeverLetterbox)`: 1920×1080 into a 4:3 and a 9:16
  dest, `fill`, crop 10 / 20, scale ∈ {1, 1.5, 4}, offsets ∈ {−1, 0, 1}: `u0 ≥ 0.10`, `u1 ≤ 0.80`, `!hasLetterbox`,
  `contentW/H == dest`.
- `native/tests/TilesRenderPlanTest.cpp`:
  - `TilesRenderPlan, AMembersFramingOverrideReachesItsTileLayer` (override `sourceScale 2, sourceOffsetX 0.5,
    sourceOffsetY -0.25` on one member; the other member's layer stays 1 / 0 / 0; crop unchanged).
  - `TilesRenderPlan, MemberFramingClampsToFillTheTile` (scale 0.5 → 1, 9 → 4, offsets ±3 → ±1, NaN → default).
  - `TilesRenderPlan, APreviewEditOfOnlyAMembersFramingReappliesThePreviewWall` (two `set-preview-scene` that differ only
    in `sourceScale`: the second is applied, `previewSceneRevision` moves).
- `native/tests/RenderedPlacementTest.cpp`: `RenderedPlacement, BoxesCarryTheDrawnFraming` (publish a plan with a
  framed tile layer; `json()` boxes carry `sourceScale`, `sourceOffsetX`, `sourceOffsetY`).
- `native/tests/TilesDecorationTest.cpp`: extend `TilesDecoration.D3DPixelsHaveRoundedMaskInsetBorderAndAnalyticGlow`
  with the three-bar source at `sourceScale = 2`, `sourceOffsetX = 1`: the tile centre (160, 90) is the right bar
  (blue > 245, green and red < 10); the corner pixel (81, 37) is still cut away and (83, 90) is still the red border.

**Code.**

- `native/src/core/MediaCore.h`: `TilesMemberOverride` gains `float sourceScale = 1.f, sourceOffsetX = 0.f,
  sourceOffsetY = 0.f;`, `compositor::FramingGlide framingGlide;` and `framing()` (as `SceneRouteState::framing()`).
- `native/src/core/MediaCore.cpp`:
  - `parseTilesLayer` (`:2082`): read `sourceScale` (clamp 1..4), `sourceOffsetX/Y` (clamp −1..1), non-finite → default.
  - `applyPreviewScene` signature loop (`:4398-4402`): append the three values.
  - Tile layer build (`:5770-5780`, beside `sourceCropLeftPercent`): `const auto f = item.framingGlide.current(item.framing());`
    → `layer.sourceScale/OffsetX/OffsetY`.
- `native/src/core/RenderedPlacement.h`: `Box` gains the three floats; `publish` copies them; `json()` writes them.
- `native-shell/CoreVideoPro.MediaCore/Models/NativeMediaCoreProtocol.cs`: `NativeMediaCorePlacedBox` gains
  `SourceScale = 1`, `SourceOffsetX`, `SourceOffsetY`. Regenerate the typed observation model if
  `contracts/generate.mjs --check` asks (`CoreObservationModel.g.cs`).
- Docs: `docs/reference/remote-protocol.md` section 4 (`tiles.overrides[id]` framing fields; placement box fields);
  `docs/reference/tiles-composed-source.md` (member framing: order crop → fill → zoom → pan, range 1..4, clamps).

**Verify.**

```
powershell -ExecutionPolicy Bypass -File scripts/test-native.ps1
corevideo-native-tests.exe --gtest_filter=TilesRenderPlan*
corevideo-native-tests.exe --gtest_filter=CompositorFraming*
corevideo-native-tests.exe --gtest_filter=TilesDecoration*
corevideo-native-tests.exe --gtest_filter=RenderedPlacement*
npm run contract:check
dotnet test native-shell/CoreVideoPro.MediaCore.Tests/CoreVideoPro.MediaCore.Tests.csproj
```

Outputs gate: the existing pixel / identity suites pass unchanged (no golden or fixture edits).

---

## Task 2 — Core: Program glide for members (M)

**Failing tests first** (`native/tests/FramingGlideTest.cpp`; extend `GlideRig` with `loadTiles(sceneId, wallId,
members, {memberId: framing}, glideMs)` and a recorder for `tile:` layers):

- `FramingGlideTiles, AMemberGlidesOnTheRenderClockAndLandsExactly` (10 ticks of 17 ms, first tick draws t = 0).
- `FramingGlideTiles, ARetargetMidGlideContinuesFromTheOnAirValue`.
- `FramingGlideTiles, AMemberWithNoPriorOverrideGlidesFromTheDefaultFraming`.
- `FramingGlideTiles, AbsentOrZeroGlideAppliesOnTheNextFrame`.
- `FramingGlideTiles, ATakeANewWallIdOrANewMemberNeverGlides`.
- `FramingGlideTiles, AResyncThatDoesNotMoveTheFramingNeitherStartsNorCancelsAGlide`.
- `FramingGlideTiles, AnOutgoingMemberKeepsGlidingThroughAFadeTake`.
- `FramingGlideTiles, PreviewNeverGlides` (`set-preview-scene` with `framingGlideMs` applies at once).

**Code.**

- `native/src/core/MediaCore.cpp` `loadSceneGraph` (`:2493-2615`): when `sameSceneReload`, move `tilesLayer_` into a
  local `previousTiles` before `tilesLayer_ = {}`; while parsing, collect `framingGlideMs` per override id (only when
  `sameSceneReload`); after `parseTilesLayer` (`:2614`) call `carryTilesFramingGlides(previousTiles, glideMs)`.
- New `MediaCore::carryTilesFramingGlides(const TilesLayerState&, const std::map<std::string, double>&)` (declared beside
  `carryFramingGlides`, `MediaCore.h:1202`): same wall `layerId`, member id in the previous `members`; previous target =
  previous override framing or 1 / 0 / 0; `compositor::retargetFramingGlide(...)`. A member with a glide but no new
  override entry (reset to defaults by removal) applies at once.
- `MediaCore::advanceFramingGlides` (`:5113`): advance `tilesLayer_.overrides[*].framingGlide` with `drawn.incoming` and
  `takeTransition_.outgoingTiles.overrides[*].framingGlide` with `drawn.outgoing`.
- Docs: `docs/reference/source-fit-modes.md` "Framing glide" (Tiles members: continuity = same wall id + member id;
  Program only); `remote-protocol.md` section 4 (`framingGlideMs` on a Tiles override).

**Verify.**

```
powershell -ExecutionPolicy Bypass -File scripts/test-native.ps1
corevideo-native-tests.exe --gtest_filter=FramingGlide*
corevideo-native-tests.exe --gtest_filter=TilesRenderPlan*
```

---

## Task 3 — Shell: member framing in the store, the wire and CVP's Members panel (M)

After this, CVP's own operator can zoom and pan a member (Preview draft, Update for Program). No remote change.

**Failing tests first.**

- `native-shell/CoreVideoPro.WinUI.Tests/TilesMembershipPolicyTests.cs`:
  - `TilesMemberOverrideCloneCopiesTheFraming`.
  - `PersistedOverridesWithoutFramingLoadAtTheDefaults` and `PersistedFramingIsClampedOnLoad`
    (`ScenePersistenceService.FromPersisted`).
  - `TilesOverridePolicyCreateKeepsTheMembersFraming` (the `scene.tiles.override.set` path).
- `native-shell/CoreVideoPro.MediaCore.Tests/MediaCoreCommandBuilderTests.cs`:
  - `TilesOverrideFramingIsSentOnlyWhenNotTheDefault`.
  - `TilesOverrideFramingGlideIsSentOnlyWhenSetAndClampedToTheContractRange` (twin of
    `FramingGlideIsSentOnlyWhenSetAndClampedToTheContractRange`).
- `native-shell/CoreVideoPro.WinUI.Tests/TilesFixtureTests.cs`: unchanged and green (`contracts/tiles.fixtures.json`
  byte-identical).

**Code.**

- `native-shell/CoreVideoPro.WinUI/Models/ProductionModels.cs`: `TilesMemberOverride` gains `SourceScale = 1`,
  `SourceOffsetX`, `SourceOffsetY`; `Clone()` copies them.
- `native-shell/CoreVideoPro.WinUI/Services/ScenePersistenceService.cs` `FromPersisted`: clamp the three on load.
- `native-shell/CoreVideoPro.WinUI/Services/TilesOverridePolicy.cs`: `Create` takes the current override and keeps its
  framing; caller `StudioViewModel.SetTilesOverride` (`StudioViewModel.Tiles.cs:77`) passes it.
- `native-shell/CoreVideoPro.MediaCore/Models/MediaCoreProductionSyncContext.cs:91`: `MediaCoreTilesOverrideWire` gains
  `double SourceScale = 1, double SourceOffsetX = 0, double SourceOffsetY = 0, int? FramingGlideMs = null`.
- `native-shell/CoreVideoPro.WinUI/Services/TilesLayerWire.cs`: map the three.
- `native-shell/CoreVideoPro.MediaCore/Services/MediaCoreCommandBuilder.cs` `SerializeTilesLayer` (`:210`): write
  `sourceScale/sourceOffsetX/sourceOffsetY` only when not 1 / 0 / 0, `framingGlideMs` only when set (0..3000).
- `native-shell/CoreVideoPro.WinUI/ViewModels/SceneWorkspaceMemberEditor.cs`: `Zoom`, `Pan`, `Tilt` (validated 1..4,
  −1..1; write through `Edit`), `ResetFraming()` (checkpoint, 1 / 0 / 0); add the three to `Refresh()`.
- `native-shell/CoreVideoPro.WinUI/Views/SourcesPage.xaml` (`:386-388`, after `Crop right`): three
  `cvcontrols:SliderValueControl` with `Header="Zoom"` (Minimum 1, Maximum 4, DefaultValue 1, Unit %, DisplayScale 100,
  StepFrequency 0.01), `Header="Pan"` and `Header="Tilt"` (−1..1, DefaultValue 0, Unit %, DisplayScale 100), each
  `EditStarted="OnAdjustmentStarted"`; a `Reset framing` button. `SourcesPage.Workspace.cs`: `OnResetTileFraming`.
- Docs: `docs/reference/tiles-composed-source.md` (Members panel controls, persistence, undo).

**Verify.**

```
dotnet test native-shell/CoreVideoPro.MediaCore.Tests/CoreVideoPro.MediaCore.Tests.csproj --filter "FullyQualifiedName~MediaCoreCommandBuilderTests"
dotnet test native-shell/CoreVideoPro.WinUI.Tests/CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --filter "FullyQualifiedName~TilesMembershipPolicyTests|FullyQualifiedName~TilesFixtureTests"
npm run test:native-shell
```

App check (fresh worktree build, not the show machine): Sources ▸ a Tiles scene ▸ Members ▸ a member: Zoom 200 %, Pan
50 %; the Preview monitor shows it; Undo restores; Update puts it on Program; restart keeps it. A UIA probe asserts the
three sliders and the button are visible at the default and minimum window size, plus a screenshot.

---

## Task 4 — Control action `scene.tiles.framing.set` and placed tile framing (M)

**Failing tests first.**

- `native-shell/CoreVideoPro.WinUI.Tests/RemoteControlRulesTests.cs`:
  - `TilesFramingRequestChecksTheRouteRanges` (`ParseTilesFraming`: scale 1..4, offsets −1..1, glideMs 0..3000,
    required fields, error strings).
  - `TilesFramingKeepsThePinCropAndOrder` (`WithFraming`; a fresh override is never pinned).
  - `TilesFramingEditFollowsTheRouteBusRules` (pure decision: Preview only → draft; Program only → stored; both + glide →
    stored; both, no glide → draft).
  - `PlacedTileBoxesCarryTheStoredFramingTarget` (`Placed` with a member lookup; route boxes unchanged).
- `contracts/control-manifest.test.mjs`: catalog count 168 with `scene.tiles.framing.set`.
- `native-shell/CoreVideoPro.Control.Tests`: `ControlManifestExportTests` and `LeaseRulesTests` green after regeneration
  (the action is covered, `td`/`eic` reach it through `scene.*`).

**Code.**

- `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs`: the entry after `scene.tiles.crop.set` (title "Frame a
  tile", one `request` JSON param, the shape in the description).
- `native-shell/CoreVideoPro.WinUI/Services/RemoteControlRules.cs`: `TilesFramingRequest`, `ParseTilesFraming`,
  `WithFraming`, the bus decision, and `Placed(...)` gains a `Func<string, TilesMemberOverride?>` for tile boxes.
- `native-shell/CoreVideoPro.Control/ControlState.cs` `ControlPlacedBox`: trailing `double Scale = 1, double OffsetX = 0,
  double OffsetY = 0, int? FramingGlideMs = null`.
- `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.RemoteControl.cs`:
  - `_tilesFramingGlides` and `TilesFramingGlideFor(sceneId, sourceId)` (twin of `_framingGlides` / `FramingGlideFor`).
  - `ApplyTilesFraming(TilesFramingRequest)`: Preview edit through `UpdateGallery`; Program edit writes the stored scene,
    the Preview draft when it is that scene and `_workspaceSavedScenes` (the `PersistPinned` precedent), records the glide,
    `SaveProductionOutputPreferences()`, `SyncLiveSceneEditIfNeeded(ActiveSceneId)`; unchanged = no-op.
  - `SceneSummaries`: pass the member lookup (stored wall for the Program scene, else the Preview draft).
- `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.cs` `BuildTilesLayerWire` (`:13768`): optional glide lookup;
  the Program call (`:9454`) passes `TilesFramingGlideFor`.
- `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs`: add to the action list (`:112`) and dispatch.
- Contracts: `COREVIDEO_WRITE_CONTROL_CONTRACT=1` regenerates `contracts/control.manifest.json`;
  `contracts/control.platforms.json` row `{"id": "scene.tiles.framing.set", "mac": "blocked", "blockedOn": "TIL"}`;
  `COREVIDEO_REWRITE_ACTION_VECTORS=1` if the vector test asks; `npm run contract:generate`.
  `services/remote-gateway/role-table.json`: no edit.
- Docs: `docs/reference/remote-control-api.md` (action row; `scenes[].placed[]` tile fields), `remote-protocol.md`
  sections 1 and 2, CLAUDE.md doc-index row for `remote-control-api.md`.

**Verify.**

```
dotnet test native-shell/CoreVideoPro.Control.Tests/CoreVideoPro.Control.Tests.csproj
dotnet test native-shell/CoreVideoPro.WinUI.Tests/CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --filter "FullyQualifiedName~RemoteControlRulesTests"
node --test contracts/control-manifest.test.mjs
npm run contract:check
cd services/remote-gateway && npm test
```

App check: `POST /invoke scene.tiles.framing.set` against a fresh build with a Tiles scene on Preview, then on Program
with `glideMs: 1000`; `GET /snapshot` `programPlacement` shows the member's `sourceScale` passing through intermediate
values and landing.

---

## Task 5 — Remote pages: one set of framing controls for every box (M)

Apply the owner's answers to open questions 1 and 2 first; the steps below assume the recommendations.

**Failing tests first** (`services/remote-gateway/test/pages/`; split the Tiles cases out of `preview-crop.test.js` into
`tile-framing.test.js` and add it to `test:pages` in `services/remote-gateway/package.json`):

- A placed tile box maps its stored `scale/offsetX/offsetY` and `srcAspect = 16/9 × (1 − crop)`.
- `toWire` / `clampDraft` for a tile box stay within 1..4 and −1..1.
- Framing and Quick frame build `scene.tiles.framing.set {sceneId, sourceId, scale, offsetX, offsetY, glideMs}` (no
  `routeIndex`, no `scope`); Program waits for Apply on air (Glide 1000 / Jump 0); Quick frame sends `glideMs: 0` and is
  blocked when Preview is also on Program.
- Reset: framing 1 / 0 / 0, plus `scene.tiles.crop.set {0, 0}` on Preview when the crop is not zero.

**Code.**

- `services/remote-gateway/public/map.js` `placedBox`: tile `framing` from the box, `srcAspect` from the crop.
- `services/remote-gateway/public/frame.js`: remove the tile-only `crop` draft, `shiftCrop`, `setCrop`, `tileCtl`; `select`,
  `startDrag`, `zoomBy`, `liveSend`, `framingArgs`, `driver.get` and `buildSide` treat a tile like a route; hide the
  scope control for a tile; Reset as above.
- `services/remote-gateway/public/td.js` Quick frame: drop `qfCrop` / `qfTileCtl`; `qfPaint` shows `#qfJoyRow` for a
  tile; `qfSend` and `$('#qfReset')` as above.
- Delete `services/remote-gateway/public/tilecrop.js`; remove `#tileCtl` (`frame.html:94`), `#qfTile` (`td.html:281`,
  `:507`) and their CSS in `cvp.css`; keep `fromCrop` / `toCrop` in `previewcrop.js` only if Reset still needs them.
- `services/remote-gateway/public/transport-demo.js`: answer `scene.tiles.framing.set` in the synthetic show.
- `services/remote-gateway/package.json`: bump the page version as #1531 did.
- Docs: `docs/reference/remote-protocol.md` section 8 "Framing from the Preview tile" (members get the joystick, zoom and
  Apply on air; crop is a CVP control).

**Verify.**

```
cd services/remote-gateway && npm test
npm run contract:check
```

Browser check (Playwright against the local gateway with `transport-demo.js`): Framing and TD Quick frame on a Tiles
member at phone and desktop widths, screenshot each; no horizontal scroll; axe scan clean.

---

## Task 6 — Mac follow-up recorded, backlog closed, live acceptance (S)

**Code / docs.**

- `docs/mac-parity-plan.md` §4: a new item for Tiles member framing (model, persistence, wire with a shared
  `contracts/tiles.fixtures.json` case, `TilesInspector` Zoom / Pan / Tilt / Reset framing, `MetalTilesPixelTest` case,
  `scene.tiles.framing.set` unblocked from `TIL`). File it as a GitHub issue and link it from the item and from the
  BACKLOG row.
- `docs/BACKLOG.md` "CVP Remote framing — December 21": the #1528 row records what shipped, with links to the PRs.

**Live acceptance** (owner rig, matched clean build, after any show; the spec's steps 1–6): Preview live from Framing
and Quick frame; Program waits for Apply on air and glides (snapshot `programPlacement` sampled every 100 ms shows
intermediate `sourceScale` values for about 1 s); restart keeps it; Members panel shows the same values; Undo and Reset
framing; recording, NDI and virtual camera show the framed member; an unframed Tiles scene is unchanged. Results go in
the PR and the backlog row, bounded by what was actually run.

**Verify.**

```
npm run contract:check
git diff --stat main -- docs
```
