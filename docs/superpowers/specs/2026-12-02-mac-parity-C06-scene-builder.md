# C6 Scene builder depth (Mac)

Status: design spec for owner approval. Not an implementation plan.
Evidence: read-only `git show` / `git grep` on `origin/main` and `origin/feat/graphics-operate`, 2026-12-02.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `W/` = `native-shell/CoreVideoPro.WinUI/`, `N/` = `native/src/`.

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today |
|---|---|---|---|
| STU-22 | Zoom (25-400%), pan and tilt a source inside its box; reset framing | Zoom/Pan/Tilt sliders + Reset framing, `W/Views/SourcesPage.xaml:395-398`; wire `sourceScale`/`sourceOffsetX/Y`, `MediaCoreCommandBuilder.cs:278` | Missing in shell. `SceneLayer` has no fields (`M/AppModel.swift:117-128`). Core parses them (`N/core/MediaCore.cpp:2338`, `:3858`) and Metal passes them to `computeSourceFraming` (`N/compositor/MetalCompositorAdapter.mm:1886`) |
| STU-23 | Add a Text item and a Colour background item; edit text and colour | `StudioViewModel.SceneGraphics.cs` `WorkspaceAddGraphic`/`WorkspaceEditGraphic`; `SceneGraphicRasterizer.cs` writes a content-addressed PNG (`scene-graphic-<sha256>.png`, text 1920x216, colour 2x2) and routes it as a still, `fitMode: stretch` | Missing. Layers are a slot, active speaker or a bin still. The still path it needs exists (`mediaAsset*` route fields, `M/AppModel.swift:3684-3697`) |
| STU-21 | Undo/Redo, lock, Fit, Centre, Reset transform, Reset opacity, Move to back, hide/show, duplicate layer, name a layer | `W/ViewModels/SceneWorkspaceViewModel.cs`: 64-deep snapshot history (routes + wall + background + selection), `ToggleLock`, `Fit`, `Center`, `ResetTransform`, `MoveToBack`, `ToggleVisibility`, `Duplicate`, `Rename` | Forward/back, Reset to preset, Save only (`M/SceneCanvas.swift:33-39`). No undo, lock, hide, fit/centre |
| STU-60 | Move and resize the Tiles wall; put layers above or below it; add a wall to a layered scene; remove it | Wall is a workspace item (`SceneWorkspacePolicy.WallRoute`); order in bands of 256 (`OrderStride`, `NormalizeOrder`); authored routes are sent beside the wall (`StudioViewModel.cs:9131-9135`) | Wall opacity only. `wallRect`/`wallOrder`/`wallLocked` are stored and sent (`M/TilesSettings.swift:93-97`, `M/TilesLayerPayload.swift:96-98`) but have no editor. Layers on a Tiles scene are refused (`M/AppModel+Tiles.swift:14`); routes forced empty (`M/AppModel.swift:3669`) |
| STU-16 | Start from Solo, Two people, Screen + presenter, Tiles, Panel grid, Closing | `W/Services/StarterSceneFactory.cs`; rects in `SceneCanvasLayoutService.cs` (`PanelRects`, `SpeakerSlidesRects`) | Fullscreen, Side by side, PiP, Tiles (`M/SceneCanvas.swift:42-46`) |
| STU-18 | Name a scene when creating it | `SceneNamingDialog` before create (`docs/reference/scenes.md` "Naming") | Auto-named "Scene N" (`M/AppModel.swift:3923-3931`); rename and the Windows refusal text already ported (`:3826-3829`) |

Adjacent, same Windows view model, included so nothing is dropped: arrow-key nudge (1 px, Shift 10 px), Esc cancels a drag, snap guides with a toggle (`W/Controls/SceneCanvasEditorControl.xaml.cs:657-745`), and Import image as a layer.

## 2. Operator jobs

1. Rehearsal: a guest sits off-centre in a wide shot; the operator zooms and pans that source inside its box without asking the guest to move.
2. Pre-show: build a "Panel + title" look: Tiles wall shrunk to the lower two thirds, a text title above it, the logo over everything.
3. Mid-show, off air: adjust the cued scene, make a mistake, press Cmd-Z, then Take. Locked layers cannot be nudged by a stray drag.
4. Show setup: create "Closing" from a starter, typing its name once, instead of building it from a blank canvas.

## 3. macOS constraints and opportunities

- No OS permission is involved. No capability is blocked by macOS.
- Undo: AppKit/SwiftUI give every window an `UndoManager` (`@Environment(\.undoManager)`), which drives Edit > Undo/Redo and Cmd-Z / Shift-Cmd-Z and names the action in the menu ("Undo Move Layer"). HIG "Undo and redo" expects this rather than toolbar-only buttons. The shell currently has no Edit commands for scenes (`M/ShellApp.swift:113-116`).
- Text raster: Core Text / AppKit can draw the PNG off the frame path, as Windows does with GDI+. Windows uses Segoe UI Bold 120 px, shrink-to-fit, centred, no wrap. Segoe UI is not on macOS, so identical glyphs are impossible without shipping a font (decision 9.2).
- Colour: `NSColorPanel` / SwiftUI `ColorPicker` gives an eyedropper and saved swatches for free. Windows refuses anything but `#RRGGBB`, no alpha.
- HIG pointer conventions a Mac operator expects on a canvas: Option-drag duplicates, Shift constrains, arrow nudge with Shift for 10x, Cmd-D duplicate, Delete removes, Cmd-[ / Cmd-] and Opt-Cmd-[ / ] for order, Cmd-L lock, trackpad pinch to magnify.
- Stills live under `~/Library/Application Support/CoreVideoPro/media/<kind>/` (`M/MediaBin.swift:57`); generated PNGs fit there.
- The canvas shows the Preview scene; edits ride the Preview draft and reach Program only on Take (`M/SceneCanvas.swift:1-9`). That contract is kept.

## 4. Proposed Mac workflow

Everything stays in the existing Scenes tab and the Studio "Edit layout" overlay, which already share `CanvasEditor`. No new window.

```
Scene builder  Panel + title   1920x1080      [+ Add v] [Undo][Redo]  Save  Scene v  TAKE
+--------------------------------------------------+  LAYERS            (top first)
|  TITLE TEXT                               [logo] |   = Logo            eye  lock
|  +--------------------------------------------+  |   = Title (Text)    eye  lock
|  |  CoreVideo Tiles wall  (drag / resize)     |  |   = Tiles wall      eye  lock
|  |   [tile][tile][tile]                       |  |   = Colour          eye  lock
|  +--------------------------------------------+  |  ------------------------------
+--------------------------------------------------+  INSPECTOR: Title
  Snap [on]   Fit  Centre  Reset                      Text  [ TITLE TEXT          ]
                                                      Colour [swatch] #FFFFFF
                                                      X Y W H   Opacity
INSPECTOR for a feed adds:  Zoom 100%  Pan 0  Tilt 0  [Reset framing]  [Frame in box]
```

Steps and behaviour:

- **Add menu**: Show input, Active speaker, Image from bin, Import image, Text, Colour background, CoreVideo Tiles wall (disabled when the scene already has one).
- **Layer list** replaces today's cards as the order control: drag rows to reorder; the Tiles wall is one row. Eye and lock per row. A locked row cannot be moved, resized, reordered, edited or removed; it can still be selected and unlocked.
- **Framing (STU-22)**: sliders match Windows ranges (zoom 0.25-4, pan/tilt -1..1). Mac addition: "Frame in box" mode (double-click the layer, or the button). In that mode a drag pans the picture inside the fixed box and pinch or scroll zooms; Esc or click-away leaves it. This is the Photos/Keynote crop gesture a Mac operator already knows; Windows has sliders only.
- **Text and colour (STU-23)**: text commits on Return or focus loss, colour through the system colour panel; each commit writes a new content-addressed PNG and swaps the layer's still. Program keeps showing the old PNG until Take, because the old file is never rewritten.
- **Undo**: registered with the window `UndoManager`, one step per gesture (a whole drag, a slider scrub, one text commit), named in the Edit menu. History is per scene edit session, capped at 64 like Windows, and is cleared when another scene is cued. Undo never reaches Program.
- **Wall (STU-60)**: selecting the wall row shows handles on the canvas; drag and resize write `wallRect`; "Edit Tiles" still opens the existing Tiles inspector for members and style. Removing the wall row turns the scene back into an ordinary layered scene, undoable.
- **New scene (STU-16/18)**: the Scene menu's New opens one sheet: starter grid (Solo, Two people, Screen + presenter, Panel grid, Closing, CoreVideo Tiles, plus the Mac's existing Picture in picture) and a name field prefilled with a unique name. Return creates; Esc cancels and changes nothing.
- **Keys**: Cmd-Z / Shift-Cmd-Z, arrows nudge 1 px (Shift 10), Delete, Cmd-D, Option-drag copy, Cmd-L lock, Cmd-] / Cmd-[ forward/back, Opt-Cmd-[ to back, Esc cancels a drag in progress. Keys act only while the canvas has focus, so they never collide with show hotkeys.
- **Errors**: status line under the header, as today (`sceneEditMessage`). A PNG that cannot be written leaves the layer unchanged and says why. Editing with no Preview scene keeps the existing refusal. A missing still sends no route (existing rule at `M/AppModel.swift:3686`).

Differences from Windows, and why: undo lives in the Edit menu rather than only on toolbar buttons; framing has a direct-manipulation mode; colour uses the system panel; the starter chooser and the name prompt are one sheet instead of chooser then dialog. Capability is the same in each case.

## 5. Behaviour that must be identical to Windows

- Wire: `sourceScale` clamped 0.25-4, `sourceOffsetX/Y` clamped -1..1, `fitMode`, `opacity`, `rect`, `workspaceAuthored: true` on every authored layer, hidden layer = not composited.
- Order: bands of 256. Authored layers and the wall are renumbered as Windows `NormalizeOrder` does, so a layer can never land between two tiles (the wall uses up to 129 orders). The Mac's current `zIndex: index` (`M/AppModel.swift:3681`) is not safe beside a wall.
- Tiles scene still sends no generated tile routes; only authored layers.
- Text/colour: kinds `text` and `color`; defaults "TITLE" `#FFFFFF` and `#101820`; text limit 4096; default rects text (0.15, 0.40, 0.70, 0.14), colour full canvas; refusal "Enter a color as #RRGGBB."; raster canvas 1920x216 for text, bold, centred, shrink to fit.
- Starter names and rects: Solo, Two people, Screen + presenter, Panel grid, Closing, CoreVideo Tiles; rects from `SceneCanvasLayoutService`.
- Naming refusals verbatim ("Enter a scene name.", duplicate text); already ported.
- Take, cue and Program isolation unchanged. No new remote actions: Windows has none for builder edits on main (`contracts/control.platforms.json` lists only `scene.select`, `cueWithRoutes`, `route.set`, `list`, `restoreStarters`, tiles). 1.3 adds an in-app "Remove from scene" with refusals "On air: the scene is on Program", "Cue the scene to Preview first", "That layer is locked" (`W/ViewModels/StudioViewModel.SceneWorkspace.cs` on the branch); the Mac's remove action should use the same text.
- Saved scene field names follow Windows camelCase (`sourceScale`, `editorLocked`, `visible`, `displayName`, `graphic {kind,text,color}`), as Tiles already does for later show-file portability (`M/TilesSettings.swift:5`).

## 6. What must be built, by layer

- **Shared core**: nothing required. One recommended change that touches Windows: `warnIfRoutesAndWallCollide` (`N/core/MediaCore.cpp:1865`, called at `:2383` and `:3931`) counts every route, so authored layers beside a wall raise a scene warning on both platforms. Count only non-`workspaceAuthored` routes. Behaviour on air is unchanged.
- **Metal**: no new code expected. Framing and `hasFillColor` are already honoured (`MetalCompositorAdapter.mm:1336`, `:1886`). Needs pixel proof (section 7), since none exists for Mac.
- **Mac Zoom engine, packaging, contracts, remote control**: nothing.
- **Mac shell**:
  - `SceneLayer` / `PersistedLayer` (`M/AppModel.swift:117`, `M/ShellPrefs.swift:55`): add scale, offsets, locked, visible, display name, graphic; all optional on decode.
  - `sceneRoutes` (`M/AppModel.swift:3669-3720`): emit the new fields, band ordering, and authored layers for Tiles scenes; retire `tilesLayersRefusal` and its tests (`M/ShellTestsTiles.swift:643-646`).
  - New pure types: order policy (twin of `SceneWorkspacePolicy`), scene history (snapshot of layers + tiles settings + background + selection), graphic rasteriser (twin of `SceneGraphicRasterizer`), starter factory with the Windows rects (extends `layoutRects`, `M/AppModel.swift:3588`).
  - `M/SceneCanvas.swift`: layer list with drag reorder, wall row and handles, frame-in-box mode, snap guides, keys, inspector sections.
  - `M/ShellApp.swift`: Edit menu commands; New scene sheet; `newScene` takes a name.
  - Logo bug: today it is appended at `zIndex: count`; it must take the top band so it also rides a Tiles scene (inventory STU-26 note).

## 7. How it is verified

- Shell unit tests (existing `ShellTests*` pattern): wire fields and clamps per layer; band ordering with a wall at every position; locked layer refuses each mutation; undo/redo round trips including wall rect and text; history cap; starter rects equal the Windows numbers; name refusals; old prefs decode; rasteriser is content addressed and never rewrites an existing file.
- Pixel evidence on Program, real Metal core, fake engine: (a) a test-pattern source at zoom 2, pan 1 shows the expected quadrant; (b) a `#101820` colour layer reads that colour at centre; (c) a text layer has non-background pixels inside its rect and none outside; (d) a layer ordered above the wall covers the wall and one ordered below is covered, at a pixel inside a tile; (e) a hidden layer contributes nothing. Capture from a recording or the Program readback, not the editor.
- Take isolation: edit the Preview draft while the same scene is not on Program and confirm Program pixels do not change until Take; edit a text layer whose old PNG is on Program and confirm Program holds.
- Core test for the warning change (Windows and Mac suites).
- Needs a person: trackpad pinch and Option-drag feel; VoiceOver labels on the layer list. No live meeting or hardware is required.

## 8. Size, dependencies, order

**L.** Shell-only apart from one small shared warning fix, but it spans the layer model, persistence, the wire builder, a rewritten layer list, undo across layers and Tiles settings, and a pixel harness the Mac scene path does not have. No hard dependency. Suggested order: (1) model + wire + band order + pixel harness, (2) framing, lock/hide, fit/centre, undo, keys, (3) text and colour, (4) wall as a layer, (5) starters and name-on-create. Coordinate with C2 (16 slots) on the Panel grid starter's input count, and with C3 on STU-24/25 route modes, which add entries to the same Add menu. Unblocks C18 scene context menus ("Remove from scene") and makes Windows-authored scenes representable for a later show-file import.

## 9. Decisions for the owner

1. **Undo placement.** (a) Edit menu + Cmd-Z plus toolbar buttons [recommended]; (b) toolbar buttons only, as Windows.
2. **Text font.** (a) Ship one open-licence bold sans in the Mac app and render with it, so text looks the same on every Mac but differs slightly from Windows' Segoe UI [recommended; then propose Windows adopts the same font later]; (b) system font (SF Pro Bold); (c) bundle a metric-compatible Segoe substitute.
3. **Frame-in-box gesture.** (a) Sliders plus drag/pinch mode [recommended]; (b) sliders only.
4. **Starter list.** (a) Windows' six plus keep Picture in picture [recommended]; (b) exactly Windows' six.
5. **Existing Mac starter scenes** (Fullscreen, Side by side, PiP seeded on the rail) versus Windows' five catalog scenes (Intro, Interview, Speaker + Slides, Panel, Closing). (a) Keep the Mac rail seed, add the missing looks as starters only [recommended, no change to existing users' rails]; (b) reseed to the Windows catalog with migration.
6. **Shared warning fix** (section 6). (a) Fix in core for both platforms [recommended]; (b) leave and accept a standing scene warning on layered Tiles scenes.
7. **Undo scope.** (a) Per scene, cleared on cueing another scene, never across Take [recommended]; (b) one history across scenes.

## 10. Not verified

- Metal output for `sourceScale`/offsets and for a route still above/below a wall: code paths read, no pixels captured.
- Whether Windows surfaces the routes-plus-wall warning to the operator; only the core call sites were read.
- Windows `SpeakerSlidesRects` and `PipRects` numbers and `GetStarterRoutes` bindings (which input lands in which box) were located but not transcribed.
- Whether the Mac sends `wallLocked` anywhere or only stores it; `wallVisible` is sent as opacity 0 (`M/TilesLayerPayload.swift:98`).
- How the Mac `CanvasEditor` draws layer content (live picture or placeholder), which affects how usable frame-in-box is without looking at Preview.
- No portable show file exists on Mac yet (scenes live in `ShellPrefs`); field-name parity is preparation only.
- The 1.3 branch was checked only for the six scene-workspace files; one changed (`StudioViewModel.SceneWorkspace.cs`, +25 lines).
- Commit hashes of the two refs were not re-read; the inventory's (8c80791d, 8a460dff) are assumed current.
