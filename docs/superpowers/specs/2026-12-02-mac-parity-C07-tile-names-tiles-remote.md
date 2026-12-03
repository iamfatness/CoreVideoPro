# C7 Tile names and Tiles remote (Mac)

Status: design spec for owner approval. Not an implementation plan.
Evidence: read-only `git show` / `git grep` on `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff
(PR #1285, unmerged), 2026-12-02. Nothing was built or run.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `W/` = `native-shell/CoreVideoPro.WinUI/`,
`MC/` = `native-shell/CoreVideoPro.MediaCore/Services/`, `N/` = `native/src/`. "1.3" means the branch.

The cluster is three pieces with different dependencies:
**C7a** Tiles remote (now), **C7b** "Name each tile" as Windows 1.2 has it (now), **C7c** smart tile names (after #1285 and the C8 rail).

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today |
|---|---|---|---|
| OPS-10 [STU-62] | Create a Tiles scene and edit the Preview wall from Companion, OSC or HTTP: auto fill, manual slot, never show, background, pin/crop a tile, clear a pin, names on/off | 8 actions, `W/Services/StudioControlSurface.cs:331-352` calling `W/ViewModels/StudioViewModel.Tiles.cs`; any thrown refusal becomes the failure text (`:202`) | All 8 `blocked TIL` (`contracts/control.platforms.json`), no case in `M/ControlSurface.swift`. The local model already has every edit with the Windows refusal text (`M/AppModel+Tiles.swift:54,211-295,569`; `TilesOverridePolicy.create`, `M/TilesPolicies.swift:305`) |
| OPS-30 (part) | Light a button from `previewTilesNamesOn` | `StudioControlSurface.cs:1002` | Field `blocked TIL`; the OSC router already lists it (`M/ControlOscRouter.swift:50`) |
| STU-61 (1.0-1.2) | Put one name line in each tile of a wall, in the lower-third style | Toggle `W/Views/SourcesPage.xaml:327`; wire `style.nameEachTile`; core emits `tile-name:<member>` overlay layers (`N/core/MediaCore.cpp:5194`, `N/compositor/TilesNameLine.h`) | Toggle shown disabled, wire always `false` (`M/TilesInspector.swift:497-501`, `M/TilesLayerPayload.swift:92`). The saved value is kept. Metal already holds the last raster for these layers (`N/compositor/MetalCompositorAdapter.mm:2069`, test `MetalCompositor.AHeldNameLineKeepsItsTextWhileTheResizedRasterPrepares`) |
| GFX-26 (1.3) | Tile names row: a designed plate on each named person in a multi-up scene or solo shot; plates follow tiles; compact under 180 px, none under 90 px; names from Sources then Zoom; junk names flagged with Fix name; Hide tile name per person; People list; one grouped ON AIR chip; armed when nobody is on screen | Core `N/graphics/GraphicsTileNames.h`, `GraphicsInstancesTileNames.cpp`; shell logic `MC/GraphicsTileNames*.cs` and `GraphicsPlayoutService.TileNames.cs` (1,423 lines in 8 files); UI `W/Controls/GraphicsTileNamesChip.cs`, `GraphicsPlayoutControl.TileNames.cs` | Missing in core (main) and shell |
| OPS-22 (part) | Remote: fix a name, show or hide one person's plate | `graphics.tileNames.fixName`, `graphics.tileNames.person.set` (1.3 manifest) | `blocked GFX` |
| GFX-46 (part) | Scenes that had "Name each tile" on become ties of the Tile names row, once, with a backup | `W/Services/TileNamesSceneMigration.cs` (backup tag `pre-name-each-tile`) | Missing |

Also on the branch and placed elsewhere: `ui.graphics.tileNames.design` (opens the plate in the Designer) belongs to C10 and owner decision 6 (remote `ui.edit.*` later).

## 2. Operator jobs

1. A panel of six is on a Tiles wall. The audience must know who is who without the operator building six lower thirds.
2. A guest joined as "iPhone". The operator fixes that one name in seconds, off air, before the wall is taken.
3. A producer with a Stream Deck builds and adjusts the wall (seat a guest, drop one, change the backdrop) while the operator's hands stay on Take.
4. Cutting from the panel to a solo shot and back, names appear and leave with the picture, with nothing to press.

## 3. macOS constraints and opportunities

- No permission, entitlement or hardware is involved. Nothing here is blocked by macOS.
- Remote Tiles actions arrive on the existing loopback control server and OSC router; no new listener, so no new firewall prompt.
- Text for both name styles is drawn by the shared raster through Core Text (`N/compositor/CoreTextOverlayRaster.mm`). Glyphs differ from Windows by font availability, as for every graphic (golden `segoe-substitution.png`).
- A sheet or alert is window-modal and would stop Space reaching Take (C8 spec, section 3). Windows' Fix name is a `ContentDialog`; the Mac should use an inline field or popover.
- The Mac sends `set-brand-kit` without `lowerThirdAppearance` (`M/Overlays.swift:118-122`), so 1.2 name lines would use the core default style (`tilesNameDefaultAppearance`) in brand colours.
- Opportunity: right-click menus (C18) and the Graphics | Room sidebar (C8) give two natural places for "Fix name" and "Hide tile name" beside the person they affect.

## 4. Proposed Mac workflow

**C7a Tiles remote.** No new screen. The eight actions call the existing model functions on the main actor, act on the Tiles scene in Preview only, and never touch Program. The Tiles inspector, if open, shows the remote change at once because both write the same `TilesSettings`. A refused action returns the Windows sentence and also sets the Studio status line, so the operator sees why a producer's button did nothing.

**C7b Name each tile (interim).** The existing switch in Tiles inspector > Names becomes live. The disabled caption goes; the Windows help text stays. Remote `scene.tiles.names.set` flips the same switch.

**C7c Smart tile names.** Lives in the C8 rail, the Tiles inspector and the C18 menus:

```
┌ ON AIR ─────────────────────────────── Hide all… ┐
│ ● Names · 4                    2:10       [Hide] │   red; "Tile names · armed (nobody on screen)" = outline only
├ [ Graphics | Room ]                    [Pop Out] ┤
│ F4 ▣ Tile names · Broadcast pack    [Cue] [Hide] │
│  ▾ People                                        │
│    Ana Reyes        from Sources                 │
│    iPhone           from Zoom  ⚠ device name     │
│       [ Ana's guest name      ] ⏎   ← inline Fix │
│    Chen Wu          from Zoom   tile too small   │
│    Input 5          no name            [Fix name]│
│    Sam Ortiz        hidden        [Show tile name]│
└──────────────────────────────────────────────────┘
Tiles inspector > Names:   [x] Name people on screen     (ties the Tile names row to this scene)
Scene / source / multiview tile right-click (C18):  Name people on screen · Fix name (for tile names)… · Hide tile name
```

Live steps:
- **Turn names on for a scene**: the scene's right-click menu or the Tiles inspector switch, "Name people on screen". It ties the row to that scene (creating the row from the show's pack if absent). Program changes on the next cut, never at once. Works on a wall or a solo-shot scene.
- **Show / Hide / Cue / F-key**: the row behaves as any rail row; one press moves every plate together. Pressing while armed hides.
- **Fix a name**: click the flagged person; the row turns into a text field prefilled with the current name. Return saves it as the Sources name, Esc cancels. Space still Takes when the field is not focused. If that plate is drawn on Program, the row turns amber "edits not on air" and waits for Update (C8, Cmd+U); if it is not drawn, the new name is simply what appears next.
- **Hide one person**: "Hide tile name" in the People list or the person's right-click menu; the plate leaves with its own exit.
- **Errors**: same rail footer and row line as C8, 6 s, Windows words. Never an alert.

Differences from Windows, and why: Fix name is inline, not a dialog, so Take is never blocked; the People list sits in the shared right sidebar C8 defined; the per-scene switch is offered on the scene's context menu and the Tiles inspector, where a Mac operator already edits the wall. Capability is identical.

## 5. Behaviour that must be identical to Windows

- **Remote**: action ids, parameters, OSC addresses and results as the manifest. Refusals verbatim: "Queue a CoreVideo Tiles scene in Preview first.", "Tiles slot must be an integer from 1 to 64.", "Choose an available source for this Tiles slot.", "Choose an available background source.", "Choose an available tile source.", "Name must be 1–128 characters.", "No source {id} on this show.", "That playlist row is not a Tile names row.", "shown must be true or false."
- **`scene.tiles.names.set`**: 1.2 meaning (sets `nameEachTile` on the Preview Tiles scene) until C7c ships; then the 1.3 meaning (adds or removes the Preview scene in the row's "Only in" ties, any scene kind). `previewTilesNamesOn` reports whichever is in force.
- **On air**: who is a tile, multi-up, full/compact/none thresholds, placement, the 200 ms join/leave fade, plates leaving with the picture, and "armed is not on Program" are core decisions; the shell never places a plate.
- **Who gets a plate** (`MC/GraphicsTileNames.cs`): Sources name and title first, else Zoom name with no title, never a device name for a camera, never the operator's own Zoom video, at most 16 with people on Program first; control and bidi-override characters stripped from Zoom names; junk flags device-name, generic-name, emoji-only, email, too-long.
- **Update rule**: a rename of a drawn plate waits for Update; an undrawn plate takes it directly with `whileUndrawn`.
- **Words**: `MC/GraphicsOperateWords.cs` ("Names · N", "Tile names · armed (nobody on screen)", "from Sources", "from Zoom", "tile too small", "no name", "Fix name…", "Hide tile name", "Show tile name", "Choose a tile name style", the burned-in Zoom names warning, the layout refusal).
- **Show file**: row kind `tileNames`, `HiddenSourceIds`, ties, and the plate instance id scheme `playlist-<rowId>-<sha256(sourceId)[:12]>`; `nameEachTile` stays in saved scenes.
- **Migration**: one run, backup first, same log lines; a row already "All except" is skipped and listed.

## 6. What must be built, by layer

- **Shared core**: nothing for C7a/C7b. C7c arrives with #1285 (placement, `graphics-group-trigger`, `tile` binding, 32 instances, the 14 pack templates under `native/resources/graphics-packs/*/templates/tile-name*.json`). No shared change is proposed, so nothing here affects Windows.
- **Metal**: no code expected. The 1.2 name line and the 1.3 plates are ordinary overlay layers; the branch does not touch `MetalCompositorAdapter.mm` and adds no tile-specific D3D11 code. Needs proof: a name-line wall test under reflow (the "retention under load" check the Mac Tiles plan deferred, decision D3 there), and Metal goldens for the 14 tile-name templates (the branch ships Windows goldens only).
- **Mac Zoom engine, packaging**: nothing.
- **Mac shell**
  - C7a: eight cases in `M/ControlSurface.swift` (new `ControlSurface+Tiles.swift`); by-source-id variants of pin/crop and background (today's `setTilesPin`/`setTilesBackgroundSource` act on the inspector's selection); `previewTilesNamesOn` in `/state`, `/ws` and OSC feedback.
  - C7b: `M/TilesLayerPayload.swift:92` sends the saved value; enable the switch; retire the "always false" tests (`M/ShellTestsTiles.swift:472-475,1764-1770`).
  - C7c: Swift twins of the resolver, plate templates/look, playout (group show/hide/cue/toggle, roster and name sync, armed, Update rule), hidden people, and the scene migration; row kind `tileNames` accepted by `M/GraphicsDocument.swift:38,88` (today an unknown kind fails `validRow`); rail row, People list, grouped chip; inspector switch rewired to the tie; C18 menu entries; candidates fed from Show Inputs and the roster, including the "is me" flag.
- **Contracts**: flip the 8 `TIL` actions and the field to `supported` in `control.platforms.json`, regenerate (`contracts/generate.mjs`), extend the Mac control fixtures; later flip the two `graphics.tileNames.*` ids. Add shared vectors for the resolver and junk flags beside C8's `contracts/graphics-shell/` vectors (additive Windows test work, as C8 decision 9 accepted).
- **Remote control**: Companion and OSC need no change; the ids already exist.

## 7. How it is verified

- **C7a**: control API tests per action (`ControlApiTests` pattern): each success mutates the Preview wall's wire payload as the Windows fixture expects (`contracts/tiles.fixtures.json`); each refusal returns the exact sentence and changes nothing; Program's scene payload is byte-identical before and after every action; OSC round trip for `previewTilesNamesOn`.
- **C7b pixels**: real Metal core, fake engine, Program read back: a 3x3 named wall has text-coloured pixels inside each tile's band and none outside; a 50-member wall has none (the suppression threshold); across a member leaving, no frame shows a band without text.
- **C7c logic**: shared vectors run by Swift and C#; migration fixture in, rows, backup and log out, second run changes nothing.
- **C7c pixels on Program**: plates sit inside their tiles on a 2-up and a wall; a 16-up uses compact; a tile under 90 px has none; a screen share has none; swapping two tiles moves the plates; a cut to a non-tied scene leaves no plate pixels on the first frame; a rename of a drawn plate does not change Program until Update.
- **Core on Mac**: `GraphicsTileNamesTest`, `TilesNameLine*`, `MetalCompositorTest` green on Apple Silicon after the merge; goldens for the 14 templates.
- **Needs a person or a live session**: readable-size judgement on a real 3x3 and 4x4 wall (also still open on Windows per `docs/reference/tiles-composed-source.md`); a real meeting for Zoom names, the own-video exclusion and a mid-show join; a Stream Deck run of the eight actions.

## 8. Size, dependencies, order

**M overall**: C7a S, C7b S, C7c M-L (about 1,400 C# lines to twin, plus UI that hangs on the C8 rail).

- C7a and C7b wait for nothing and can start now (lane B). C7a should land after or with C2 (16 slots) only in the sense that slot numbers in fixtures grow; no hard dependency.
- C7c waits for #1285 merged, and for C8's rail, Update on air, slots and scene ties (ties are how names are switched per scene). Its menu entries wait for C18; its row editing sits beside C9.
- Unblocks: C13 (the two `graphics.tileNames.*` ids), Windows show files with a Tile names row becoming usable rather than read-only (C8 section 5, C12), and the plate Designer entry in C10.
- Order: C7a, C7b, then inside C7c: row kind and resolver, playout and chip, People list and Fix name, per-scene switch and migration, remote ids.

## 9. Decisions for the owner

1. **Interim "Name each tile" (C7b).** (a) Turn it on now with the pixel proof, and convert to ties when smart names land [recommended: the core and Metal paths exist, the migration is needed anyway for Windows show files, and names would otherwise be absent on Mac until after C8]; (b) skip it and wait for smart names.
2. **`scene.tiles.names.set` before smart names exist.** (a) 1.2 meaning, Tiles scenes only [recommended, follows 1]; (b) keep it blocked until C7c. If 1(b) is chosen, this is (b).
3. **Fix name.** (a) Inline field in the People list and a popover from the right-click menu [recommended, never blocks Take]; (b) a dialog as on Windows.
4. **Where the People list lives.** (a) Under the Tile names row in the rail's Graphics mode [recommended, matches Windows]; (b) also badge junk names in the Room mode's participant list; (c) both now.
5. **Remote Tiles changes and the operator.** (a) Show each remote edit and refusal on the Studio status line [recommended]; (b) silent, as any other remote action.
6. **Migration notice.** (a) Fold the "Name each tile became a tie" lines into C8's one-time migration summary [recommended]; (b) a separate notice.
7. **1.2 name-line style on Mac.** (a) Core default style in brand colours, as the Mac has no lower-third appearance editor [recommended for an interim]; (b) build the appearance editor first.

## 10. Not verified

- Nothing was built or run: that the name line and the 1.3 plates render correctly on Metal is inferred from code and one existing test.
- Whether the "Metal G3 retention under load" test named in the Mac Tiles plan exists under another name; only the single-layer hold test was found.
- That the 1.3 D3D11 changes (210 lines) contain nothing plates need on Metal; a search of the added lines for "tile" and "compact" found none.
- How the Mac loads a document containing a row of unknown kind (dropped, refused or preserved); `validRow` rejects the kind, the caller was not read. C8 lists the same gap.
- The solo-shot plate rules ("S" rulings) were seen in code and words only; their plan document was not read.
- Whether the Mac exposes the Zoom "is me" flag and a Sources title per input to feed the resolver.
- The exact refusal for `scene.tiles.exclusion.set` with a blank id and for `override.set` out-of-range values (`TilesOverridePolicy.Create` text) on Windows; the Mac twin's text was not compared line by line.
- Windows' 1.3 Sources help text and scene-menu placement of "Name people on screen" were read from XAML only.
- Whether the Companion module needs a new feedback for `armed`; the module is outside this repo read.
- `ControlManifest.generated.swift` regeneration was inferred from `contracts/generate.mjs` and `contracts/README.md` being its only references.

## Routing

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| C7a eight control cases, by-id pin/crop/background, refusal text | Mac shell | sonnet | sonnet | Model functions exist; precise Windows behaviour to mirror with tests |
| C7a contract flip, regenerate, fixtures, `previewTilesNamesOn` feedback | Contracts | haiku | sonnet | Mechanical regeneration |
| C7b wire flag, switch, test retirement | Mac shell | sonnet | opus | Small, but it puts text on Program |
| C7b Metal name-line wall test under reflow, pixel harness | Metal tests | opus | opus, adversarial | Raster retention and resource lifetime on the render path |
| C7c resolver, junk flags, look/templates twins with shared vectors | Mac shell + contracts | sonnet | sonnet | Port of pure C# logic with vectors |
| C7c playout: group show/hide, sync, armed, Update rule, `whileUndrawn` | Mac shell | sonnet | opus | Port, but decides what reaches Program and when |
| C7c rail row, People list, inline Fix name, grouped chip, inspector switch | Mac shell | sonnet | sonnet | UI from this spec on the C8 rail |
| C7c scene migration with backup | Mac shell | sonnet | opus | Persistence migration |
| C7c Metal goldens for 14 templates, Program pixel proofs | Metal tests | opus | opus | On-air evidence; root-causing any raster difference |
| C7c `graphics.tileNames.*` ids, fixName input validation | Remote control | sonnet | opus | Unauthenticated loopback input that lands on Program |
| Live checks (readable size, real meeting, Stream Deck) | Measurement | opus | none (controller) | Hands-on runs |
| Plan for C7 and final whole-branch review | Design | fable | fable | Rubric |
