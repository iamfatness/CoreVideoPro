# C10 Graphics authoring on the Mac

Date 2026-12-02. Verified read-only against `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff
(PR #1285, unmerged). Nothing was built or run. Last in graphics by owner decision 2: it sits on the approved C8
rail, the C9 Manage list, look picker and Library, and C12b import.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `N/` = `native/src/`, `MC/` = `native-shell/CoreVideoPro.MediaCore/`,
`W/` = `native-shell/CoreVideoPro.WinUI/Controls/`. "1.3" means the branch.

## 1. Capabilities to match

| ID | The operator must be able to | Windows | Mac today |
|---|---|---|---|
| GFX-37 | Build a graphic from a look: pick what it is, pick a look, fill it in against a live preview, Play in / out, save to the playlist with a key; duplicate and delete designs | `W/GraphicsBuilderControl*.cs`, `MC/Services/GraphicsBuilder*.cs`, `GraphicsDesignService.cs`, `GraphicsDesignWorkflow.cs` | Missing. `M/GraphicsDesignPane.swift:19` "arrives in a later release"; only Data table and Data crawl are live |
| GFX-38 | Design on a canvas: layers (add, rename, reorder, group, hide, lock), drag, resize, nudge, snap, undo, with the preview drawn by the Program renderer at display rate | `W/GraphicsDesignerControl*.cs`, `GraphicsAuthoringCanvas.cs`, `MC/Services/GraphicsTemplateEditor*.cs` (1,219 lines), `GraphicsDesignerModel.cs`, `GraphicsSnap.cs`, `GraphicsWorkspaceSession.cs` | Missing. "Open in Design" disabled (`M/GraphicsInspector.swift:149-151`) |
| GFX-39 | Motion: per-layer In and Out bars, Out mirrors In, line or word builds, looping accents, whole-graphic presets, play preview | `W/GraphicsDesignerControl.Motion*.cs`, `MC/Services/GraphicsMotionModel.cs`, `GraphicsTemplateEditor.Motion.cs` | Missing. The core motion engine is shared (`N/graphics/GraphicsMotion.cpp`) |
| GFX-40 | Content: text effects (outline, shadow, minimum size), shapes with stroke, glass, content width, image layers, SVG logos | `W/GraphicsDesignerControl.Content.cs`, `MC/Services/GraphicsTemplateEditor.Content.cs`, `GraphicsSvgRaster.cs` | Missing. The Metal core already renders all of it (GFX-32) |
| GFX-29 | Set the show palette (ten `brand.*` colours, Auto text colours, app default) and recolour every graphic that uses it | `W/GraphicsPaletteControl.cs`, `MC/Models/GraphicsPalette.cs` | Partial. Model ported with vectors (`M/GraphicsPalette.swift`); "No Mac palette UI yet" |
| GFX-31 | One colour control everywhere: hex, RGB and alpha, palette swatches, last twelve colours, contrast and broadcast warnings, link to or detach from a palette colour, pick from a frozen Program frame | `W/CvColorField.cs`, `MC/Services/GraphicsColourSampler.cs`, `N/core/ColourSample.h` | Missing in the shell. The core command is shared and on main |

Found while verifying, not in the inventory: the Designer's **Variables** tab (`W/GraphicsVariablesPanel.cs`: add, rename,
delete, kind, max length, sample value, "If empty", "Used by"), the **New design** dialog (four blank kinds or copy a
look, `W/GraphicsDesignStartDialog.cs`) and the **sample text** buttons (`MC/Services/GraphicsPreviewSamples.cs`). All
are included here so they are not dropped. `graphics.palette.updateOnAir` (GFX-30) is C8.

## 2. Operator jobs

1. The client's brand colour is wrong by a shade an hour before air. Change it once; every graphic follows, and what
   is on Program changes only on Update.
2. No stock look fits. Start from the nearest one, move the logo, widen the plate, change the entrance, save it as the
   show's own design and put it on a key.
3. A sponsor sends an SVG logo and a screenshot of their brand page. Place the logo in a bug and sample their colour.
4. Mid-show, off air: a title is too long for its plate. Open the design, check it against long sample text, fix the
   sizing, save; the row uses the new version the next time it is shown.

## 3. macOS constraints and opportunities

- **The live preview is the one Metal gap.** Windows draws the Designer canvas through the private preview worker
  (`N/modules/D3D11CompositorAdapter.cpp:978`). The Metal worker exists and the Mac shell already shows its IOSurface
  for the grade editor (`M/GradeEditorWindow.swift:397-401`), but for a graphics draft it answers
  `native-appearance-preview-not-built` (`N/compositor/MetalGradePreview.mm:159`, "P5"). Everything upstream is shared:
  the draft compiler and its layer geometry (`N/graphics/GraphicsTemplateDraft.cpp:61`, in the common source list
  `native/CMakeLists.txt:137`) and `GraphicsInstances::authoringPreview`.
- **The shell must not lay out text.** Windows takes layer boxes from the core's resolved layout
  (`GraphicsAuthoringCanvas.cs` header). The Mac does the same, so in-place text editing on the canvas is not offered;
  double-click focuses the text field in the inspector.
- **Eyedropper.** The core freezes its Program thumbnail (at most 320x180) and reads the pixel the operator clicked
  (`N/core/MediaCore.cpp:1012-1035`); Metal fills that thumbnail (`N/compositor/MetalCompositorAdapter.mm:573-576`), so
  no Metal work is expected. `NSColorSampler` (macOS 10.15+, no Screen Recording permission) can also sample anything
  on screen; it returns display-space colour, which must be converted to sRGB.
- **Wide-gamut displays.** Swatches and the frozen frame must be drawn tagged sRGB or the colour seen is not the
  colour stored.
- **SVG.** Windows validates against an element allow-list and rasterises to PNG with Svg.Skia in the shell
  (`GraphicsSvgRaster.cs`: 1 MiB, 4,096 elements, depth 32, no DTD). Only the PNG is stored, so documents stay
  compatible whichever rasteriser the Mac uses. AppKit has no documented, bounded SVG rasteriser.
- **Mac editing conventions** (HIG: Undo and redo, Inspectors, The menu bar, Drag and drop; from memory): a document
  window with an edited dot, Cmd-S, Cmd-Z and Shift-Cmd-Z, eight resize handles, Shift to constrain, Option-drag to
  copy, Cmd to suspend guides, an Arrange menu, pinch to zoom. Windows has Undo only (64 steps,
  `GraphicsWorkspaceSession.cs:329`), one resize handle, Alt for "move the whole graphic" and Ctrl to suspend snapping.
- **Space is Take** through an app-wide key monitor (`M/TransportKeys.swift`), so Space-drag panning is unavailable.
- **Private previews already give way under load** (`MetalGradePreview.mm:490`), which is what keeps Program's frame
  delivery safe while someone designs during a show.

## 4. Proposed Mac workflow

**Three places, by how deep the operator needs to go.**

1. **Colours** (Graphics tab > Design > Palette, and a colour well wherever a colour is set).
2. **New Graphic**: C9's look picker grows a fill-in pane. This is the Mac's Builder; there is no separate Builder page.
3. **The Designer**: its own window per design, so it can sit on a second display while Studio and the rail stay live.

The Graphics tab switch becomes **Manage | Library | Design**. Design shows Your designs as core-rendered cards
(New Design…, Duplicate, Delete, Open), the Palette, and the existing Data table… and Data crawl….

**Colour well.** A swatch with the hex beside it. Clicking opens a popover: show palette swatches, the last twelve
colours, hex and R G B Alpha fields, the contrast and broadcast notes, **Pick from Program** (freezes the thumbnail in
the popover; click a pixel) and **Pick from Screen** (the system loupe). A linked colour shows its token chip; editing
it asks "Change it for the whole show" or "Detach just this", as on Windows. Edits commit when the popover closes.

**Palette.** Ten rows in Windows' order and wording, Auto for the four text colours, Clear for the two team colours,
"Save as app default", "Use app default". Cue and Preview recolour as rows are committed; when anything on Program
uses a changed colour the pane and the C8 rail show **Update on air** with the count the core reports.

**New Graphic** (`+`, Cmd-N in the Graphics tab, or "Customise…" on a row):

```
┌ New Graphic ────────────────────────────────────────────────────────────┐
│ Lower third ▾  News Sports Worship …  │  ▓▓▓▓▓▓▓▓ live preview ▓▓▓▓▓▓▓▓ │
│ ▣ Two-line   ▣ Strap   ▣ Tab          │  ▓ Dr. Amara Chen            ▓ │
│ ▣ Banner     ▣ Slab    ▣ Minimal      │  ▓ Epidemiologist            ▓ │
│                                       │  [Play in] [Play out]  Short ▾ │
│ FILL IT IN                            │ COLOURS  ● Primary  ● Accent   │
│ Name [Dr. Amara Chen ]  ☐ From Sources│ Position  drag the preview     │
│ Title [Epidemiologist ]               │ Hides after [Off ▾]  Key [F4▾] │
│ Logo [Choose…]                        │ Name in playlist [Chen title ] │
│            [Open in Designer]   [Cancel]   [Add to Playlist]           │
└─────────────────────────────────────────────────────────────────────────┘
```

Return adds the row; nothing is cued or shown. Without the fill-in pane this is exactly C9's picker, so the two ship
as one control.

**Designer window** (title = design name; File > New Design… offers the four blank kinds or "copy a look"):

```
┌ ● Guest strap — Design ───────────────────────────────────────────────────────┐
│ [T][▭][◯][╱][Image][Clock]  Sample: Short ▾  Snap ◉  75% ▾   [Save] [Save to Playlist ▾]│
├ LAYERS ───────┬───────────────────────────────────────┬ [Layer|Variables|Motion]┤
│ 👁 T Name   🔓│   ┌ ─ ─ ─ ─ title safe ─ ─ ─ ─ ─ ─ ┐  │ NAME · TEXT LAYER       │
│ 👁 T Title  🔓│   ¦   ▫────────▫────────▫          ¦  │ X 96  Y 842  W 720 H 64 │
│ 👁 ▣ Logo   🔒│   ¦   ▫ Dr. Amara Chen  ▫ ←guide   ¦  │ Opacity ━━━━━━━○ 100%   │
│ ▾ ▭ Plate     │   ¦   ▫────────▫────────▫          ¦  │ Typeface [Inter ▾] 48   │
│    ▭ Accent   │   └ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ┘  │ Colour ● brand.onPrimary│
│               │                                       │ Shows [Variable: name ▾]│
│ [+] [−] [⚙]   │                                       │ ▸ Text effects ▸ Width  │
├ MOTION  [In|Out] ☑ Out mirrors In  ▶ Play in  ▶ Play out  ⟲ Loop ─────────────┤
│ Name   ░░████████░░░░░░   Title  ░░░░░██████░░░   Plate ███████░░░░░░░   0…1 s │
│ Saved as version 4. The playlist row uses it the next time it is shown.        │
└────────────────────────────────────────────────────────────────────────────────┘
```

- **Select and move.** Click a layer on the canvas or in the list. Drag moves; eight handles resize; Shift constrains
  to one axis or keeps proportion; arrows nudge 1 px, Shift-arrows 10 px (as Windows); Cmd held suspends snapping.
  Green guides appear when an edge or centre meets the frame, the safe area or another layer (`GraphicsSnap` rules).
  Selecting the top "Graphic" row moves the whole graphic (Windows: Alt-drag or a toggle).
- **Edit menu.** Undo, Redo, Duplicate (Cmd-D, or Option-drag), Delete. **Arrange menu:** Bring Forward / Send
  Backward / to Front / to Back, Group (Option-Cmd-G), Ungroup. Reordering is also drag in the list, onto a group to
  nest. Double-click a name to rename.
- **Canvas view.** Pinch or Cmd-plus/minus zooms, two-finger scroll pans, Cmd-0 fits. Sample menu swaps Short, Long
  and Empty text to test fit.
- **Inspector.** Layer tab: position and size, opacity, then per kind (text, shape, image, crawl) with Windows' fields
  as disclosure sections: Text effects, Shape stroke, Glass, Content width. Sliders apply live as one undo step per
  drag; there are no Apply buttons (Windows has "Apply stroke" and the like). Variables tab and Motion tab as Windows.
- **Motion strip.** One bar per layer; drag a bar to retime, an end to change duration; click a bar to set its move,
  feel, direction, build and loop in the Motion tab. Presets fill every bar.
- **Images.** Add > Image opens a file panel, or drop a PNG, JPEG, HEIC, TIFF or SVG on the canvas; it becomes an
  image layer at the drop point. "New image variable" makes it a per-row choice.
- **Save.** Cmd-S saves a new version of the design. "Save to Playlist" adds or updates a row and offers a key.
  Closing with unsaved edits asks Save / Don't Save / Cancel; the draft is also remembered by the session, as on Windows.
- **Errors.** A refused edit (locked layer, group into itself, glass limit, variable in use) shows in the status line
  at the bottom in Windows' words and changes nothing. If the preview is unavailable the canvas says why and editing
  by numbers still works. While a save runs, editing pauses.

**Differences from Windows, and why.** The Builder is folded into the add flow (one way to add a graphic). The Designer
is a window, not a page (second display; Studio stays in view). Redo, eight handles, Option-copy, Cmd for no-snap,
an Arrange menu, drop-to-place and live inspector controls are what a Mac designer's hands already do. "Pick from
Screen" is a Mac addition. None of this changes what is written to the document.

## 5. Behaviour that must be identical to Windows

- **Nothing here reaches air.** Every edit is to the private draft. Program and Preview change only when a row is
  shown, cued or updated (C8). Palette: Cue and Preview at once, Program only on Update on air.
- **Documents.** The `designs`, `palette` and row sections key for key; ids and name rules (`GraphicsDesignIds`);
  Save always makes a new version; 32 designs; the 16-definition library and its eviction rule; only a playlist-row pin
  blocks Delete. The template JSON an edit produces must equal what `GraphicsTemplateEditor` produces for the same
  edit. A design made on either platform opens, edits and airs on the other.
- **Vocabulary and limits.** Moves, feels, builds, loops, presets, 12-word build limit (`GraphicsMotionModel`); weights,
  overflow, fit and align choices; glass blur range and four plates per graphic; SVG and image limits; typeface list
  (`GraphicsDesignerChoices.Fonts`); snap distances.
- **Colour.** `#RGB`, `#RRGGBB`, `#RRGGBBAA`; twelve recents; the contrast and broadcast thresholds
  (`GraphicsColorChecks`); "Pick from Program" returns the frozen pixel and the core's refusal codes.
- **Words.** Windows' labels, notes and refusals, except where a Mac convention names the command (Redo, Arrange).
- **Remote.** Authoring has no remote actions on Windows (checked in `contracts/control.manifest.json`); none are added.

## 6. What must be built, by layer

- **Shared core.** Nothing planned. Any fix to the draft compiler found on the Apple raster path ships on Windows too
  and is flagged then.
- **Metal.** Serve `lowerThirdPreview` in `MetalGradePreview.mm`: draw the authored overlay into the editor's IOSurface
  with the same Core Text raster, backdrop blur and motion clock Program uses, including Play in / out / Loop, under
  the existing shed rule. No change to the Program path.
- **Mac Zoom engine, packaging.** Nothing.
- **Mac shell, model.** Ports of `GraphicsWorkspaceSession` (draft, 64-step undo, plus redo), `GraphicsTemplateEditor`
  (structure, content, motion, assets), `GraphicsDesignerModel`, `GraphicsSnap`, `GraphicsHandleHold`,
  `GraphicsMotionModel`, `GraphicsDesignService`/`Workflow`/`Eviction`, `GraphicsBuilder`, `GraphicsPreviewSamples`,
  `GraphicsColorChecks`, the colour sampler client, SVG validation and rasterising. `M/GraphicsDocument.swift` already
  reads and writes `designs`; `M/GraphicsGateway.swift` already carries template install.
- **Mac shell, screens.** Colour well and popover; Palette pane; fill-in pane on C9's picker; Design surface
  (replacing `M/GraphicsDesignPane.swift`); Designer window (scene in `M/ShellApp.swift`, canvas chrome over the
  existing IOSurface presenter, layers list, inspector, motion strip); Edit, Arrange and File menu items.
- **Contracts.** New vectors under `contracts/graphics-shell/`: editor operations (input template, operation,
  expected template), snap, motion model, colour checks, design lifecycle. Run by both shells: additive Windows test
  work, no Windows product change.

## 7. How it is verified

- **Logic.** Swift ports pass the shared vectors; undo and redo round-trip to byte-equal drafts.
- **Compatibility.** A design saved by the Mac passes the Windows document validator; a Windows fixture design opened,
  edited and saved on the Mac differs only by the edit. Both directions as fixtures.
- **Pixels.** Headless Metal core: the private preview of a draft equals Program read-back of the same design once
  shown, for one look per pack plus glass, gradient and build cases. An SVG fixture lands as the expected PNG size.
- **Program is untouched.** Hash Program before and after an editing session; and a 60 fps run with the Designer
  playing a loop shows no added underruns or missed deadlines against the same run without it (quiet Mac, per the
  frame-delivery rule).
- **Colour.** Pick from Program returns the known colour of a test card pixel; a P3 display check by eye.
- **Untrusted input.** SVG refusal fixtures: DTD, external reference, script, oversize, too deep, too many elements.
- **Screens.** Offscreen snapshots of the popover, palette, New Graphic and Designer at 1360 and 1920.
- **Needs a person.** Drag and resize feel, guide behaviour, pinch zoom, VoiceOver through layers and inspector, a
  real second display.

## 8. Size, dependencies, order

**XL.** About 2,400 lines of Windows decision code to port with vectors, one Metal feature, and the largest set of new
screens in the parity work.

Waits for C8 (Update on air, rail), C9 (look picker, Library, image import, package cache) and therefore #1285.
Unblocks nothing else; C12b already carries designs.

Staged delivery, each stage shippable:

| Stage | Contains | Size | Needs Metal preview |
|---|---|---|---|
| A. Colours | Colour well, recents, checks, both eyedroppers, Palette pane | M | no |
| B. New Graphic | Metal private preview; fill-in pane, Play in / out, per-graphic colours and position, Save to playlist, Your designs (duplicate, delete) | L | yes |
| C. Designer, layout | Window, layers, select / move / resize / nudge / snap, undo and redo, text, shape and image basics, Variables, Save | L | yes |
| D. Designer, content | Text effects, stroke, glass, content width, SVG, image variables | M | yes |
| E. Designer, motion | Motion strip and tab, presets, builds, loops | M | yes |

**First useful version = A + B.** An operator can brand a show and make their own graphic from any look on the Mac,
with a truthful preview; designs made in the Windows Designer already open, air and can be refilled. A alone can ship
with C9 if wanted, since it needs no Metal work.

## 9. Decisions for the owner

1. **Where the Designer lives.** (a) Its own window [recommended]; (b) a page inside the Graphics tab, as Windows.
2. **Builder.** (a) Fold it into C9's add flow as "New Graphic" [recommended]; (b) a separate four-step Builder page.
3. **First release.** (a) Stages A + B, then C, D, E as they land [recommended]; (b) hold everything until E.
4. **Redo.** (a) Add Shift-Cmd-Z [recommended, Mac convention]; (b) Undo only, as Windows.
5. **Screen eyedropper.** (a) Offer "Pick from Screen" beside "Pick from Program" [recommended]; (b) Program only.
6. **System colour panel.** (a) Our popover only, so palette links, recents and checks are always present
   [recommended]; (b) add a "More…" button opening the macOS Colors window.
7. **SVG rasteriser.** (a) Bundle a small open-licence rasteriser in the Mac shell behind the Windows allow-list
   [recommended: bounded and testable]; (b) use AppKit's image loading; (c) move rasterising into the shared core for
   both platforms (Windows change).
8. **Live inspector controls instead of Apply buttons.** (a) Live, one undo step per gesture [recommended]; (b) Apply
   buttons as Windows.
9. **Text editing on the canvas.** (a) Inspector only now, as Windows [recommended]; (b) ask for in-place editing as a
   later cross-platform feature (needs core caret geometry).
10. **Copy and paste layers between designs** (not on Windows). (a) Later, after E [recommended]; (b) with stage C.

## 10. Routing

Per `ROUTING.md`. The final whole-branch review is fable.

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| Shared vectors for editor operations, snap, motion model, colour checks, design lifecycle, plus the C# tests that run them | contracts, Windows tests | sonnet | sonnet | Transcribing existing C# decisions into fixtures |
| Metal private graphics preview (`lowerThirdPreview`, play clock, shedding) | Metal | opus | opus, adversarial | Metal resource lifetime on a worker beside Program |
| Program frame-delivery run with the Designer open | measurement | opus | none (controller reviews results) | Quiet-Mac evidence run |
| Session port: draft, undo and redo, preview revisions, handle hold | Mac shell model | sonnet | opus | Port with vectors, but it owns unsaved work and the rule that nothing reaches air |
| Template editor ports (structure, content, motion, assets), designer model, snap, motion model | Mac shell model | sonnet | sonnet | Port of Windows logic against shared vectors |
| Design lifecycle: create, save version, duplicate, delete, install, eviction | Mac shell model | sonnet | opus | Writes the show file; persistence and pin rules |
| Colour well, recents, checks, palette pane | Mac shell screens | sonnet | sonnet | Shell feature from a precise plan |
| Eyedroppers (core freeze and pick client, screen sampler, sRGB handling) | Mac shell | sonnet | opus | Small, but colour-space mistakes are silent |
| SVG validation and rasterising | Mac shell import | opus | opus, plus a fable pass before release | Untrusted file parsing |
| New Graphic fill-in pane, Design surface | Mac shell screens | sonnet | sonnet | Extends C9's picker with specified tests |
| Designer window: canvas chrome, gestures, layers list, inspector, menus | Mac shell screens | opus | sonnet | Gesture and outline timing against asynchronous native layout is hard to get right from a plan |
| Motion strip and Motion tab | Mac shell screens | sonnet | sonnet | Shell feature over a ported model |
| Preview-equals-Program pixel checks, compatibility fixtures both ways | verification | opus | none (controller reviews results) | Evidence run against a headless core |
| Snapshot fixtures, wording constants, contract regeneration | mechanical | haiku | sonnet | Mechanical |

## 11. Not verified

- Nothing was built or run. In particular: that the draft compiler's layer geometry resolves correctly on the Core
  Text path, and what the Metal private preview costs at display rate.
- That "Pick from Program" works on the Metal core end to end; the code path reads a thumbnail Metal fills, but the
  preview pump's state on the Mac was not checked.
- Whether `ColourSample.h` and the Metal thumbnail lines cited from the branch are identical on main (the file exists
  on both).
- `NSColorSampler` permission behaviour on macOS 14 and 15, and AppKit's SVG loading; both from memory.
- `GraphicsColorChecks` thresholds, `GraphicsDesignerChoices.Fonts` contents and the snap distances were not read;
  section 5 names them as the source.
- Whether Windows' Builder has capabilities beyond those listed (its Feeds and Data panels belong to C11 and GFX-20/21;
  "Edit tile names" belongs to tile names, outside this cluster).
- The proposed shortcuts (Cmd-N, Cmd-D, Option-Cmd-G, Cmd-0, Arrange keys) against existing shell bindings, and how
  the app-wide transport key monitor behaves while the Designer window is key (Space must not Take from a text field).
- HIG references are from memory, not fetched.
