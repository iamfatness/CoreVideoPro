# C9 Graphics playlist and library on the Mac

Date 2026-12-02. Verified read-only against `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff
(PR #1285, unmerged). Nothing was built or run. Fits the approved C8 spec: the Studio rail and the pop-out Graphics
window run the show; this spec is the Graphics tab, which C8 said "C9 turns into Manage".
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `N/` = `native/src/`, `MC/` = `native-shell/CoreVideoPro.MediaCore/Services/`,
`W/` = `native-shell/CoreVideoPro.WinUI/`. "1.3" means the branch.

## 1. Capabilities to match

| ID | The operator must be able to | Windows 1.3 | Mac today (main) |
|---|---|---|---|
| GFX-15 | Add a row from any look, remove (asks first), duplicate, reorder, rename, set kind and slot | Manage mode of `W/Controls/GraphicsPlayoutControl.cs:922-966` (move up, move down, remove), row menu Duplicate (`:887`), `MC/GraphicsPlaylistRules.cs`, `MC/GraphicsWorkspaceLibrary.Playlist.cs` | Missing except rename and hotkey. Only "Add default rows" (`M/GraphicsPlaylistPane.swift:34`, `M/GraphicsModel+Playlist.swift:122`) |
| GFX-33 | Pick one of the seven style packs and one of its looks for a graphic | `MC/GraphicsBuilder.Packs.cs` (`PacksFor`, `Sibling`, `CarryFields`), cards in `W/Controls/GraphicsTemplateCard.cs` | Partial. Packs ship and load in the core (`scripts/make-macos-shell-bundle.sh:152-156`); the core catalog publishes `pack` and `thumbnail` per look (`N/graphics/GraphicsTemplateRegistry.cpp:116-119`) but `M/GraphicsState.swift` parses neither and no screen picks a look |
| GFX-34 | Start a show from Interview, Panel discussion, Webinar or Simple branded show, with "Use my logo…" and an accent colour | `MC/GraphicsShowStarters.cs:40-45`, `W/Controls/GraphicsWorkspaceControl.Starters.cs` | Partial. Interview rows only (`M/GraphicsDefaultRows.swift`), no logo step |
| GFX-35 | Import a graphics package (`.zip`, `.cvgraphics`) or a `template.json`; export a look as a package; refresh the library | `MC/GraphicsPackageReader.cs`, `GraphicsPackageWriter.cs`, `W/Controls/GraphicsWorkspaceControl.Library.cs:28-36`, `GraphicsWorkspaceControl.cs:429-441` | Missing in the shell. The gateway already carries `graphics.template.install/list/remove` (`M/GraphicsGateway.swift:136-138`) |
| GFX-41 | Put an image or logo into a graphic (PNG, JPEG) | `MC/GraphicsImageImport.cs`, `GraphicsWorkspaceSession.Logo.cs`, `AssignPlaylistImageAsync` (`Playlist.cs:246`) | Missing. Rows already carry `image` and `imagePath` (`M/GraphicsDocument.swift:103`, `M/GraphicsPlayout.swift:282`) |
| GFX-44 | Bind a look's fields to a source or to a Sources column | Per-field "… source" pickers (`GraphicsPlayoutControl.cs:1121-1143`), `MC/GraphicsMappedValues.cs`, "Graphics columns" editor (`W/Controls/SourcesWorkspaceControl.GraphicsColumns.cs`) | Partial. Guest rows follow Sources; `sourceMappings` is validated and preserved (`GraphicsDocument.swift:99`) but nothing edits or applies it ("out of scope, owner decision 6", `M/GraphicsLayouts.swift:182`) |
| STU-41 | Edit a source's lower-third text from its row: name, secondary line (source default, custom, hidden) | `W/Views/SourceLowerThirdFlyout.cs`, `W/ViewModels/StudioViewModel.SourceLowerThirdText.cs` | Missing. Guest lines use the roster name and an empty title (`M/GraphicsPlayout.swift:200-203`) |
| GFX-36 | Saved cues and the cue rack | `GraphicsWorkspaceControl.Library.cs:14-42` | **Not built, by owner decision 3.** See section 4 for what replaces it |

Found while verifying, not in the inventory: the Sources **Graphics columns** editor (extra per-guest columns such as
Location or Pronouns that GFX-44 maps to). It is included so it is not dropped; decision 3 below.

The Designer's Variables panel (`W/Controls/GraphicsVariablesPanel.cs`, defining a design's variables) is authoring and
stays in C10.

## 2. Operator jobs

1. The night before: start from a starter, drop in the client's logo, pick the pack that suits the show, delete the rows
   that are not needed, put the rest in running order.
2. A designer sends a `.cvgraphics` package or a PNG sponsor card ten minutes before air. Get it into the show without
   touching Program.
3. Mid-show, off air: a late panelist needs their own title. Duplicate a row, retype it, give it a key.
4. A guest's Zoom name is "iPhone (2)". Fix the name and title once, on the source, and every graphic that follows it is right.

## 3. macOS constraints and opportunities

- **No sandbox.** `scripts/macos-shell.entitlements` has device entitlements only, so `NSOpenPanel`, `NSSavePanel` and
  Finder drops give plain paths; no security-scoped bookmarks. Imported bytes are copied into the app's own cache, as on
  Windows, so the show never depends on the original file.
- **No zip API in Foundation** (Compression gives raw deflate). The C12 spec already calls for a small in-process zip
  reader and writer; C9 uses the same one. Whichever lands first builds it.
- **Imported files are untrusted.** The Windows reader's limits are the contract: 32 MiB compressed, 128 MiB expanded,
  256 entries, no links or special files, no `..`, a 512 MiB cache, images at most 16 MiB (`GraphicsPackageReader.cs:21,36-50`,
  `GraphicsImageImport.cs:17`). The core re-verifies hashes and paths independently (`N/graphics/GraphicsAssets.cpp:77-83`).
- **Mac operators expect drag and drop, a File menu, Cmd-D, Delete, drag to reorder and Cmd-Z** (HIG: Drag and drop,
  The menu bar, Undo and redo). Windows uses arrow buttons and has no undo.
- **Finder integration.** The app registers no document types today (only `onOpenURL` for OAuth, `M/ShellApp.swift:109`).
  Declaring `.cvgraphics` lets a double-click or a drop on the Dock icon import it.
- **Images.** Mac users hold HEIC and TIFF as often as PNG. ImageIO can convert on import; the stored bytes stay PNG so
  the show file and the core see nothing new. SVG is imported on Windows only inside the Designer; it stays in C10.
- **Look pictures cost nothing new.** `graphics-template-list` with `includeThumbnails` exists in the main core
  (`N/graphics/GraphicsInstances.cpp:382-439`).

## 4. Proposed Mac workflow

**Where it lives.** The Graphics tab's switch becomes **Manage | Library** (Design joins it with C10). The C8 rail stays
docked on the right of the tab, so what is on air is always in view while editing. Manage has no Show, Hide or Cue, as on
Windows: the rail runs the show.

```
┌ Graphics ─ [ Manage | Library ] ─────────── Broadcast pack ▾ ── Import… ┐ ┌ C8 rail ┐
│ SHOW GRAPHICS                         [+] [−]   │ GUEST                  │ │ ON AIR  │
│ ≡ F1 ▣ Guest · names from Sources   Lower third │ Name  [Guest         ] │ │ ● Guest │
│ ≡ F2 ▣ Title · Dr. Chen             Lower third │ Look  [▣ Two-line   ▾] │ │ …       │
│ ≡ F3 ▣ Sponsor card · no image yet  Full screen │ Kind  [Guest ▾]        │ │         │
│ ≡    ▣ Title · Dr. Chen copy        Lower third │ Slot  [Automatic ▾]    │ │         │
│ ≡ F5 ▣ LIVE bug                     Bug         │ Logo  [▣ acme.png] [×] │ │         │
│                                                  │ Location source        │ │         │
│   Drop a package, a look or an image here        │       [Use row value▾] │ │         │
│ SHOT LAYOUTS  Interview · Panel · Clean          │ Hides after · Key · …  │ │         │
│ Removed "Title 2".  Undo                         │ (C8: Scenes, Stack)    │ │         │
└──────────────────────────────────────────────────┴────────────────────────┘ └─────────┘
```

**Adding.** `+` (or Cmd-N in this tab) opens the **look picker**: a grid of core-rendered thumbnails, a kind filter
(Lower third, Title, Logo, Bug, Full screen, Clock), packs along the top in Windows' order (News, Sports, Worship,
Corporate, Esports, Talk, Minimal), then Classic and Imported. Double-click or Return adds a row after the selection, with
the look's default text, no hotkey, not on air. The Library surface is the same grid full size; dragging a card into the
list adds a row at the drop point. On Windows "Add graphic" opens the Builder; the Mac has no Builder until C10, so the
picker is the Mac's way to reach every look now, and it remains the quick path afterwards.

**Empty show.** The list shows the four starter cards with "Use my logo…" and an accent swatch. Choosing one adds its
five rows (F1 to F5) and the four preset shot layouts, as `DefaultPlaylistFor` and `DefaultShotLayouts` do. Starters stay
available in Library; on a show that already has rows they add only what is missing and never take a key in use
(today's `addDefaultRows` rule).

**Changing a look.** The inspector's **Look** control opens the picker narrowed to the row's kind. Typed text carries
over wherever the new look has the same field (`CarryFields`). The pack menu in the header switches every row to the
same-shaped look in another pack in one step, after a confirmation naming the rows that have no equivalent.

**Reorder, duplicate, remove.**
- Drag the grip to reorder; Option-Cmd-Up/Down moves the selected row (also in the row's menu as Move up / Move down).
- Cmd-D or Option-drag duplicates: the copy sits after the original, named "… copy", no hotkey, no feed.
- Delete or `−` removes after Windows' question. A row that is on air or cued cannot be removed: "On air: hide it first".
- Cmd-Z undoes add, duplicate, reorder, remove and a look change, one step each, through the window's `UndoManager`.
  Undo edits the playlist only; it never changes Program or Preview.

**Importing.** One verb, three routes: drop on the Graphics tab, File > Import Graphics… (Cmd-Shift-I), or open a
`.cvgraphics` from Finder. What happens depends on the file and where it lands:

| Dropped | On | Result |
|---|---|---|
| `.cvgraphics`, `.zip`, `template.json` | anywhere | Look installed, shown selected in Library > Imported. No row is added |
| PNG, JPEG (HEIC, TIFF converted) | a row with a logo slot, or the inspector's Logo well | That row's logo |
| image | a Sponsor or image row | That row's picture |
| image | the empty part of the list | New full-screen graphic row from that image |

A progress line shows while a package is checked; a second import while one runs is refused, as on Windows. Export is
Library > right-click a look > Export Package…, a save panel writing `.cvgraphics`. Library > Refresh re-reads the catalog.
Paste (Cmd-V) of template text in Library covers Windows' paste box.

**Binding (GFX-44).** A Guest row keeps "names from Sources". For each extra field the look has, the inspector shows
"<Field> source" with "Use row value" and the show's graphics columns. The columns are edited in the Sources tab as a
"Graphics columns" disclosure under the table: one column per label, one cell per guest slot.

**Source text (STU-41).** In the Sources tab each row gets an "Aa" button opening a popover: Name, "Reset name to source
default", Secondary line (Source default / Custom text / Hide secondary line), a text preview, Apply. The same popover
opens from a Guest line in the rail's EDIT ("Edit source text…"), so a wrong name seen on air is two clicks from its fix.
Applying follows the C8 rule: Preview changes at once, an on-air lower third turns amber until Update.

**Saved cues (GFX-36), not built.** What an operator used them for is covered: a configured graphic kept for later is a
row with no hotkey; Duplicate makes variations; the rail's Cue holds one ready. Saved cues in a Windows show file are
kept untouched and listed read-only in Library as "Saved on Windows", each with "Add as row".

**Errors.** Inline on the status line under the list, in Windows' words, never an alert except the remove question. A
refused import says why and changes nothing. A read-only document (newer schema) disables every edit with the reason.

**Differences from Windows, and why.** A look picker in place of "open the Builder" (no Builder yet, and a Mac operator
expects an add sheet). Drag, Cmd-D, Delete and undo beside the Windows buttons. One Import verb with drop targets in
place of four buttons. Finder opening. Saved cues folded into rows.

## 5. Behaviour that must be identical to Windows

- **Nothing here reaches air.** Add, duplicate, reorder, look change, import and starters never Cue or Show. An edit to
  a row on Program waits for Update or the next Show (C8).
- **Rules.** `GraphicsPlaylistRules`: one Caption row, one Tile names row, one row per feed, one Web page row per browser
  source; Duplicate refuses those kinds with "One row drives this graphic"; id and name derivation of the copy.
- **Remove.** One write takes the row out of the playlist and every shot layout that names it.
- **Words.** "Move up", "Move down", "Remove graphic", "Remove <name>?" with "This deletes the "<name>" row with its
  text, names list, source mappings and hotkey. … It cannot be undone." (the last sentence becomes "You can undo this."
  on Mac if undo is approved), "On air: hide it first", the starter names and descriptions, the reader's refusal texts.
- **Files.** Package format and limits; image packages content-addressed by SHA-256 with the manifest
  `GraphicsImageImport` writes; the show document schema, key for key. A show edited on the Mac opens on Windows.
- **Remote.** Results of `graphics.playlist.row.set/remove/default`, `graphics.template.install/remove/list`,
  `graphics.image.import`, `graphics.logo.import` match Windows; unblocking them is C13. `graphics.cue.save` and
  `graphics.saved.restore` become not applicable on Mac.

## 6. What must be built, by layer

- **Shared core, Metal, Mac Zoom engine.** Nothing. Install, list, thumbnails and image verification exist.
- **Mac shell, model.** Port `GraphicsPlaylistRules`, the four starters with logo and accent (`GraphicsShowStarters`,
  extending `M/GraphicsDefaultRows.swift`), pack and look decisions (`PacksFor`, `Sibling`, `CarryFields`), mapped values,
  remove-from-layouts; parse `pack`, `builtIn` and `thumbnail` in `M/GraphicsState.swift`; row operations and undo in
  `M/GraphicsModel+Playlist.swift` on the existing `setRows`.
- **Mac shell, import.** Package reader and writer (shared zip code with C12), image import with ImageIO conversion, the
  asset cache under `~/Library/Application Support/CoreVideoPro/graphics/`, reinstalling pinned looks after a core restart.
- **Mac shell, screens.** Manage list replacing the Operate columns (`M/GraphicsOperatePane.swift`,
  `GraphicsPlaylistPane.swift`), inspector additions (`M/GraphicsInspector.swift`), look picker and Library (replacing
  `M/GraphicsDesignPane.swift`'s note), drop handling, File menu items, Sources popover and Graphics columns, source text in
  `ShellPrefs`.
- **Packaging.** `.cvgraphics` document type and exported type in the bundle's Info.plist (`scripts/make-macos-shell-bundle.sh`).
- **Contracts.** Vectors for playlist rules, starters, look switching and mapped values under `contracts/graphics-shell/`,
  run by both shells (the C8 ruling). Additive Windows test work; no Windows product change.
- **Remote control.** C13.

## 7. How it is verified

- **Logic.** Swift tests on the shared vectors; undo round-trips; a document written by the Mac passes the Windows
  validator vectors (`document.vectors.json`).
- **Untrusted input.** One fixture per refusal: oversize, too many entries, link, `..` path, hash mismatch, zip bomb
  ratio, duplicate manifest keys, full cache. Each leaves the cache and document unchanged.
- **Round trip.** A package exported on Windows installs on the Mac and the reverse, with equal manifest hashes.
- **Pixels.** Headless core: an imported look and an imported PNG, shown, appear on Program read-back; a row added from
  each of the seven packs renders non-blank; while rows are added, reordered and removed, Program read-back is unchanged.
- **Source text.** A changed name reaches Preview at once and Program only after Update.
- **Screens.** Offscreen snapshots at 1360 and 1920: empty with starters, populated, picker, drop highlight, read-only.
- **Needs a person.** Drag feel, Finder double-click and Dock drop on a signed build, VoiceOver on the list and picker.

## 8. Size, dependencies, order

**L.** No core work, but six ports, an untrusted-file reader, three new screens and two Sources additions.

Waits for C8's rail and row model (kind, slot and thumbnails in the row), therefore for #1285. Shares the zip code with
C12b. Unblocks C10 (the Builder saves into this list and Library), C11 (feed rows), C13, and C12b's import planner,
which calls the same rules.

Suggested order, each shippable: row operations with undo; look picker with thumbnails and pack switch; starters with
logo; image and logo import; package import and export with Finder opening; source text; graphics columns and mapping.

## 9. Decisions for the owner

1. **Adding before the Builder exists.** (a) Look picker that adds a row directly [recommended]; (b) wait for C10 and
   offer starters only.
2. **Undo.** (a) Cmd-Z for playlist edits, remove still asks [recommended]; (b) undo and no question on remove (pure Mac
   convention); (c) no undo, as Windows.
3. **Graphics columns and field mapping.** The Mac code records an earlier ruling that these are out of scope.
   (a) Build them now, last in the order, for parity [recommended]; (b) keep them out and show mapped rows as
   "mapping set on Windows", preserved.
4. **Pack switch for the whole show.** (a) Offer it in the header with a confirmation [recommended, Mac addition];
   (b) per row only, as Windows.
5. **Saved cues from Windows files.** (a) Read-only list with "Add as row" [recommended]; (b) preserve silently.
6. **Extra image formats.** (a) Accept HEIC and TIFF, convert to PNG [recommended]; (b) PNG and JPEG only, as Windows.
7. **Finder opening of `.cvgraphics`.** (a) Register the type [recommended]; (b) in-app import only.
8. **Source text entry points.** (a) Sources row and the rail's EDIT [recommended]; (b) Sources row only, as Windows.

## 10. Routing

Per `ROUTING.md`. The final whole-branch review is fable.

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| Shared vectors for playlist rules, starters, look switching, mapped values, plus the C# tests that run them | contracts, Windows tests | sonnet | sonnet | Transcribing existing C# decisions into fixtures; no product code changes |
| Swift ports: playlist rules, starters with logo and accent, pack and look decisions, mapped values, remove-from-layouts | Mac shell model | sonnet | sonnet | Port of Windows logic against shared vectors |
| Row operations and undo on the document store | Mac shell model | sonnet | opus | Writes the show file and must never touch a row that is on air |
| Zip reader and writer, package reader and writer, asset cache | Mac shell import | opus | opus, plus a fable pass before release | Import of untrusted files: path, size and link checks |
| Image and logo import with format conversion | Mac shell import | opus | opus | Untrusted image bytes into a content-addressed cache |
| Catalog parsing (`pack`, `thumbnail`), look picker, Library, Manage list, inspector additions, drop targets, menu items | Mac shell screens | sonnet | sonnet | Shell feature from a precise plan with snapshot tests |
| Source text popover, persistence, and its effect on following graphics | Mac shell | sonnet | opus | Changes text bound to on-air graphics; must respect Update |
| Graphics columns editor and field mapping | Mac shell | sonnet | sonnet | Shell feature plus a vector-backed port |
| `.cvgraphics` document type, Finder open handling | packaging | sonnet | opus | Small bundle change, but it opens a new entry point for untrusted files |
| Program read-back checks (imported look on air, Program unchanged during edits) | verification | opus | none (controller reviews results) | Evidence run against a headless core |
| Snapshot fixtures, wording constants, contract regeneration | mechanical | haiku | sonnet | Mechanical |

## 11. Not verified

- Nothing was built: that template thumbnails render on the Apple raster path, and their cost for 50 looks.
- Whether the 1.3 Windows saved-cue and cue-rack panel is still reachable by an operator; the code is present
  (`GraphicsWorkspaceControl.Library.cs`) and the starter flow still saves cues (`MC/GraphicsStarterWorkflow.cs`).
- Where Windows keeps its package cache and per-source name and secondary-line settings, and whether those travel in a
  show export; the Mac locations above are proposals.
- Whether Windows' "Apply guest text" changes an on-air lower third immediately or waits for Update in 1.3. The spec
  assumes the C8 rule.
- How 1.3 Manage sets a row's kind (the inventory says it can; the control was not found), and the exact pack-switch
  rules for looks with no sibling.
- That `M/GraphicsDocument.swift` preserves the `cues` section byte for byte (its header says unknown sections are
  written back verbatim; not tested here).
- The Mac shortcuts proposed (Cmd-N, Cmd-D, Cmd-Shift-I, Option-Cmd-arrows) against existing shell bindings.
- HIG references are from memory, not fetched.
