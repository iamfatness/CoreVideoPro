# Graphics operate redesign: one Studio rail, slots, scene ties, smart tile names, portable show graphics, right-click and jump-to-edit

Date: 2026-11-28. Owner decisions are marked **(owner)**. Calls made by the design author are
marked **(design call)**, and the owner can overturn them.

## 1. Intent

The owner wants running graphics during a show to be streamlined. That means one place,
one vocabulary and few clicks, plus a stronger competitive position than vMix, Ecamm and
mimoLive. The owner also wants a show's graphics to be saveable and importable into another
CoreVideo Pro, such as a cloud instance.

Today, operating graphics is spread over five surfaces with different words for the same
actions:
- the Graphics tab's Operate view;
- the Studio compact panel;
- Design's Cues & automation;
- the footer Lower third button with its "Existing overlay controls" drawer;
- the OHG show tab's Question and Headline buttons.

There are several gaps:
- Operate has no Update on air.
- The Graphics tab shows no video.
- The Studio panel starts hidden on every launch and is a cut-down copy.
- The legacy lower-third keyer still runs beside the playlist, which causes #1166.
- No action has a confirmation.
- No hotkey hides a single row.

The full audit is in section 10.

The owner's headline idea is the **smart lower third**. In a multi-up scene, one action gives
every person on screen their own designed name plate. Competitor research (section 9) found
that no desktop switcher does this:
- vMix users have asked for Zoom names on titles since 2017.
- Ecamm (Mac) does plain per-camera titles.
- Browser studios do plain text labels.

CoreVideo already knows Zoom participant names, Sources names and which source sits in which
tile, so it can own this feature.

## 2. Goals, non-goals, anti-goals

**Goals**
- One operate surface: a right rail in Studio **(owner)**.
- One vocabulary everywhere: Cue (to Preview), Show and Hide (Program), Update on air.
- Every everyday graphics action takes at most 2 clicks or 1 key from the Studio screen. The
  existing acceptance (every task under 3 clicks and 15 s from a cold open; Hide found within
  5 s) must get easier, not just hold.
- Predictable rules for what can be on screen together **(owner)**.
- Graphics that travel with a scene **(owner)**.
- Smart tile names **(owner)**.
- A portable show graphics file **(owner)**.
- Full parity across the control API, OSC and Companion, with per-row tally **(owner)**.
- Right-click menus on every object, with an Edit… that jumps straight to that object
  **(owner)**.

**Non-goals for this programme**
- Account or cloud sync. The file comes first **(owner)**.
- A web or browser operate panel. It comes later and uses the same control API **(owner)**.
- Designer or authoring changes beyond what the new features need.
- Mac. The Mac has no Builder or Designer; it is a separate lane.

**Anti-goals: the work fails if any of these happens, even if the feature works**
- Anything changes on Program without an explicit operator or automation action. This covers
  palette and text edits, imports and scene ties, beyond what the operator configured.
- A smart name appears on a screen share, clip or empty tile, or shows a junk device name
  unreviewed.
- Two paths can drive the same lower third. The #1166 class of bug must not come back.
- Graphics state differs between UI, API, OSC and Companion. The core stays the one truth.
- Program output identity regresses. No tolerance is loosened, and parity fixtures pass.
- The rail introduces shell layout stutter during a show (see the operator-stutter memory:
  WinUI layout and heap).

## 3. Constraints and existing system

- **Core is the truth for instances.** `native/src/graphics/GraphicsInstances.*` holds one
  instance per playlist entry (`playlist-<rowId>` or
  `playlist-<rowId>-<sha256(sourceId)[:12]>`). It handles cue, `rideTake`,
  `promoteCuedForTake` and uncue. The On Air strip renders from core state only. Keep it that
  way.
- **Rows, entries and shot layouts** live in MediaCore `GraphicsPlayoutService` and
  `GraphicsPlaylist.cs` (`GraphicsPlaylistRow`, `ShotLayout`). They persist in the graphics
  show document (`GraphicsDocumentStore`, `%LOCALAPPDATA%\CoreVideoPro\graphics\default.json`,
  schema 2, additive).
- **Guest rows already resolve per source.** A Guest row's entries bind `name`/`title` to a
  source from Sources text (#593). A shot layout's Guest row cues the entries for the slots its
  scene routes. Smart tile names extend this; they don't replace it.
- **"Name each tile" already exists for Tiles scenes** (#1073,
  `docs/reference/tiles-composed-source.md`).
  - It is a per-scene option (`scene.tiles.names.set`, `DynamicGallerySettings.NameEachTile`).
  - The core emits one `tile-name:<memberId>` overlay layer per drawn tile, placed by
    `compositor/TilesNameLine.h` and drawn with the scene's legacy lower-third appearance.
  - It shows the top line only, with no title, no packs and no live show/hide from graphics.

  Smart tile names (6.4) are its successor. They reuse its tile geometry and
  follow-the-member logic and replace its legacy raster with pack templates.
- **Scenes** (`docs/reference/scenes.md`) are id, name, layout and routes, with
  catalog and custom ids and renames by id. CoreVideo Tiles is a composed source
  (`docs/reference/tiles-composed-source.md`).
- **Shot layouts** already pair a scene with rows, a hotkey and `PlayOutOthers`, and cue
  both. Scene ties (project 3) must reconcile with them; see section 6.3.
- **Control API ids never get renamed** (playout rules). Vocabulary changes are UI only.
- **Rulings that stand:**
  - Cue/Show/Hide vocabulary (2026-10-31).
  - Every Show has its Hide in the same place.
  - A palette change goes to Preview at once and to Program only on Update on air
    (2026-11-27).
  - Clocks never auto-start.
  - Routed sources only.
- **Acceptance bar.** `AI-Skills/skills/ui-quality` is the acceptance checklist **(owner
  pointed at the repo)**:
  - hierarchy, alignment, readable labels, contrast;
  - keyboard operation, with focus surviving a live state refresh;
  - populated, selected, empty, error and recovery states;
  - real screenshots reviewed;
  - anything unchecked recorded as unverified.

  "Phone width" reads as "narrow window and minimum rail width" for this desktop app.
- **Motion patterns** from Motion, anime.js and Konva (owner's `AI-UI-Skills`) apply as
  patterns, not libraries, because the shell is WinUI.
  - Rail UI transitions are interruptible (Hide during an entrance reverses cleanly).
  - The operator UI respects the OS reduced-motion setting.
  - On-air graphic motion is content: it never changes with UI motion settings.
- **Unsigned, Windows-first.** Mac is out of scope; the Mac core must keep compiling where
  shared native code changes.

## 4. Approaches considered

**Where the rail lives (owner chose A).** There were three layouts, mocked up in the visual
companion:
- **A: right rail** with an ON AIR stack, the playlist, and quick edit.
- **B: bottom dock** of big tally tiles.
- **C: a layer stack** grouped by screen region.

A keeps the switcher full-width on the left and suits long playlists and quick text fixes.
B is fastest to hit but holds fewer graphics and needs flyouts to edit. C prevents collisions
by grouping. C's one-per-region rule is kept as **slots** (project 2) inside A's layout.

**Native vs web UI (owner chose native now, web panel later).** A WebView2-hosted React,
Motion and Konva UI would give one UI for local and cloud. It would also be a large rewrite
and a new performance risk on air. A browser operate panel over the control API comes later.

**Where slot rules run (design call: core).**
- In the shell, rules are cheaper to write, but the API, OSC, Companion and automation would
  bypass them.
- In the core (`GraphicsInstances`), every path obeys one rule set, and the strip stays the
  truth.

The core is chosen. The shell only displays a row's slot and the would-replace hint.

**How smart tile names render (design call: N ordinary instances).**
- **One composite graphic** holding all plates: one instance to manage, but it needs a new
  multi-plate template type, and per-plate animation and replacement get awkward.
- **One instance per occupied tile**, each a normal lower-third instance placed at its tile's
  rectangle and bound to that tile's source. This reuses the existing instance, entry and
  binding model and the per-source entry ids. Joins and leaves are just add and remove.

The per-tile option is chosen. Placement comes from the scene's tile geometry, which the core
already computes for composition.

**Show graphics file format (design call: zip package).** A single `.cvpgraphics` file is a
zip containing:
- a `manifest.json` with format version, app version, show name, contents list and per-item
  hashes;
- the graphics show document subset (rows, slots, scene ties, shot layouts, palette);
- the referenced design templates;
- images, and bundled fonts with their licence files.

A single JSON with base64 assets was rejected: large and hard to diff. A folder was rejected:
not one file to move.

## 5. Project order (owner)

1. **Studio graphics rail.** One panel, one vocabulary, F-key toggles, Update on air, legacy
   path retired, Companion presets with tally.
2. **Slots.** Coexistence rules with a per-row "stack instead" override.
3. **Scene-tied graphics.** Follow the scene, with "except in" scenes.
4. **Smart tile names.**
5. **Show graphics export and import.**
6. **Right-click and jump-to-edit across the app** (owner, 2026-11-28; 6.6).
   - The graphics menus ship inside P1.
   - The app-wide part (sources, scenes, multiview tiles, Program and Preview monitors,
     audio strips) is its own lane. It can run in parallel with P2–P5 because it touches
     different code.
7. Later: a browser operate panel over the control API, then account sync.

Each project ships as its own PR or PR series with green CI, docs updated in the same change,
and the `ui-quality` acceptance evidence.

## 6. Design

### 6.1 Project 1: Studio graphics rail

**Placement.**
- The rail docks on the right of the Studio screen. It is expanded by default and its
  state is remembered (fixes `ShowGraphicsPanel` defaulting to false and not persisting).
- The width is resizable within a minimum and maximum. Collapsing leaves a slim ON AIR tally
  column, so live graphics are never invisible.
- The Graphics tab drops its Operate mode and becomes **Design and manage** (6.1.6).

**Sections, top to bottom (owner picked layout A):**
1. **ON AIR.** One chip per instance on Program or cued to Preview, rendered from core state.
   - An on-air chip shows: name and current text, time on air, auto-hide countdown when set,
     **Hide**, and an amber **Update** button when the row has unpublished edits.
   - A cued chip shows **Show** and ✕ (uncue).
   - Smart tile names appear as one grouped chip ("Tile names · 4 people") that expands.
   - **Clear all…** asks for confirmation; so does any multi-instance Hide from a hotkey.
2. **SHOW GRAPHICS.** The playlist rows, with the pack name in the header.
   - Each row shows: F-key badge, thumbnail (rendered by the core from the row's template and
     current fields, cached, refreshed on edit), name, current text or caption, slot badge,
     scene-tie badge, state dot (off, cued green, on air red), **Cue**, and **Show**/**Hide**.
   - Guest rows and names lists expand per person as today.
   - Countdown rows keep Start/Pause/Resume/Reset in the rail; the compact-panel losses are
     removed.
   - Q&A Question, Headline and Mukana become rows **(owner)**. The Q&A row carries the Mukana
     approval queue: approved count, next question, Approve/Skip in its expander.
3. **SHOT LAYOUTS.** The existing layout strip, compact. Clicking a card selects it; it does
   not cue until **Cue** is pressed. This fixes cueing on first click. The take button is
   always labelled **Cue and Take** or **Take**, never "Check Take".
4. **EDIT.** Quick fields for the selected row: the template's text variables, auto-hide and
   F-key.
   - Edits show on Preview immediately.
   - For an on-air row, Program changes only on **Update** **(owner)**. Update swaps content
     without replaying the entrance. It is the existing palette Update-on-air path, extended
     to field edits.
   - A dirty field is outlined amber with "edits not on air".

**Vocabulary (applied everywhere, UI only; API ids unchanged).**

| Action | Word |
|---|---|
| Send to Preview | Cue |
| Remove from Preview | Remove cue (✕) |
| Put on Program | Show |
| Take off Program | Hide |
| Push edits to an on-air graphic | Update (rail) / Update on air (menus) |
| Everything off | Clear all… |
| Section headers | ON AIR, SHOW GRAPHICS, SHOT LAYOUTS, EDIT |

Green means Preview and cued; red means Program and on air; amber means pending edits. The
`StudioBrushes.Program`-named amber used for Preview is renamed and fixed.

**Hotkeys (owner).**
- F1–F12 toggle Show/Hide for the row's graphic. A Guest row toggles the current Program
  subject's plate; a names list shows the next name on Show and hides on the second press.
- **Ctrl+F-key cues the row** to Preview **(owner)**.
- Shift+F1–F11 stays on shot layouts, unchanged **(owner)**.
- Clear all moves off Shift+F12 to Ctrl+Shift+F12, with confirmation.
- Keys work on Studio and Graphics tabs when no text box has focus, as today.

**Control parity (owner).**
- Every rail action has a control API action. New ids are added for the gaps:
  `graphics.row.update` (Update on air for a row), `graphics.row.toggle`,
  `graphics.palette.updateOnAir`, `graphics.layout.cancel`, `graphics.data.publish`.
- OSC gets matching addresses.
- Companion ships presets per playlist row:
  - a toggle with red on-air and green cued tally feedback, using the existing OSC
    `graphics/row/<id>/onProgram`, plus cued;
  - Cue;
  - Update, with amber feedback when there are unpublished edits;
  - Clear all;
  - each layout.

  Feedback refreshes when rows are added or renamed.

**Retire the legacy path (owner).**
- The legacy lower-third keyer, the "Existing overlay controls" drawer and the footer
  Lower third button go.
- The footer button becomes a shortcut that toggles the Guest row.
- **Drawer contents become rows (owner).**
  - Browser overlays (DSK) become a **Web page** row type, with slot, hotkey and scene ties.
  - Caption cues become a **Caption** row type. `graphics.caption.set` keeps its id and
    drives that row.
  - Brand kit is already migrated into the show palette (slice 1) and goes.
- **Lower-third commands.** `graphics.lowerThird.toggle/set` and `graphics.graphic.toggle`
  keep their ids. Routing to the Guest row is already half built: `ApplyLowerThirdIntentAsync`
  is behind the legacy-vs-instances authority switch (`graphics.authority.set`,
  `GraphicsPlayoutService.cs:139-168`). P1 finishes it: instances become the only authority,
  and the legacy branch and switch are removed.
- **Q&A, Headline and Mukana (design call, keeps one path).** The OHG show engine stays the
  source of question and headline *data* (approval queue, current text). The rail row owns
  *visibility* (Cue, Show, Hide, Update). The engine's `OverlayDirector` stops driving
  visibility directly: its show and hide intents become requests to the row, so an
  engine-driven show still appears in the strip as "auto". Nothing else can show those
  graphics.
- Migration converts any enabled legacy overlay configuration into playlist rows once, on
  first launch of the new version, and logs what it converted.
- #1166 is closed by construction.

**Errors and states.**
- A refused action (missing template, budget, unassigned source) shows inline on the row,
  with the reason, for 6 s, and in the rail footer. It never appears as a modal dialog.
- Only actions on the busy row are disabled; the one global busy flag goes.
- When the playlist is empty, the rail shows "Add graphics" with the pack picker, plus the
  existing starter install.
- When the core is reconnecting, the rail greys out with the reason and nothing is
  clickable.

**Graphics tab after the change (6.1.6).**
- Two modes: **Design** (Designer and Builder, unchanged) and **Manage**.
- Manage is the show graphics manager: rows (add, remove, reorder, rename), each row's slot,
  F-key, auto-hide, scene ties and "except in" scenes, shot layouts, palette, and
  Export/Import (project 5).
- The rail operates; Manage configures.

### 6.2 Project 2: Slots (owner: defaults plus override)

Every row has a **slot**. Showing an instance in an occupied slot hides the occupant first,
using the occupant's own exit, then shows the new one. This happens in the core, atomically
per Show.

| Slot | Capacity | Default for | Notes |
|---|---|---|---|
| Lower third | 1 | name, title, Q&A question, headline lower thirds | One at a time **(owner)** |
| Tile names | 1 group | smart tile names | The group replaces its own previous group. It is hidden while a Full screen is up and restored after |
| Corner bug: TL, TR, BL, BR | 1 each | logos, LIVE bugs | Corner chosen from the template's anchor |
| Scoreboard | 1 | sports scores | |
| Ticker | 1 | crawls | |
| Clock | 1 | clocks and countdowns | |
| Full screen | 1 | full-frame cards | While up, the Lower third and Tile names slots are hidden (instances suspended, not removed) and come back when it hides |
| Free | unlimited | anything set to "stack instead" | The override **(owner)** |

- **Lower third vs Tile names (design call).** Showing a regular lower third while tile names
  are up hides the tile names to avoid overlap, as LiveU does, and restores them when the
  lower third hides. This can be switched off per show.
- **Defaults** come from the template family; operators change a row's slot in Manage.
- **Multi-guest layouts become Tile names (owner).** A shot layout or scene tie that would put
  several guests' plates up at once (today, `CueLayout` cues one Guest entry per routed slot)
  migrates to the Tile names row. The Lower third slot stays strictly one at a time. The
  migration lists every layout it changed.
- **How the core learns slots (design call).** Instance create and update commands carry
  `slot` (an enum string) and `stack` (bool). The core owns slot occupancy and a new
  **suspended** visibility state, used by Full screen and by Lower third over Tile names.
- **Instances that aren't rows:**
  - Automation rules and social-review Shows use their template family's default slot.
  - Design workspace private previews are never slotted: they never touch Program.
  - Unknown kinds default to Free.
- **Replace timing (design call).** The new graphic's entrance starts when the occupant's
  exit starts. They overlap, which is the broadcast "wipe through" norm. A per-show setting
  can switch to waiting for the exit to finish.
- **Cue and Take.** A cued instance takes its slot when promoted by Take.
- **The rail shows the outcome before it happens.** A row whose Show would replace something
  shows "replaces Guest name" in its hint.
- **The API reports replacements.** It returns which instances were replaced.
- **Automation (design call).** Automation rules obey slots. A Rehearsal cue never displaces
  Program.

### 6.3 Project 3: Scene-tied graphics (owner: follows the scene)

- **Tying rows to scenes.** A row can be tied to one or more scenes. It does not need to be
  untied before tying it to another.
- **Cutting.** When Program cuts to a scene, its tied rows Show, respecting slots. When Program
  cuts away, tied rows that the new scene doesn't also tie Hide, with their own exit.
- **Global rows.** Untied rows (the LIVE bug, the clock) stay across cuts. Each can list
  "except in" scenes, where it hides on entry and returns on exit.
- **Smart tile names** tie to scenes like any row. They recompute per scene (6.4).
- **Shot layouts (design call).** Layouts remain the one-button "this scene plus these
  graphics plus a hotkey" shortcut. A layout's rows behave like a one-off tie when taken.
  Scene ties are the standing rule. Where both apply, the layout's `PlayOutOthers` wins for
  that Take. A migration offers to convert each existing layout into scene ties, but nothing
  converts silently.
- **Preview.** Cueing a scene to Preview shows its tied rows on Preview as cues, so the
  operator sees exactly what the Take will bring.
- **Manual Hide wins.** An operator Hide of a tied row stays hidden until the next cut into
  that scene.
- **Persistence.** Ties persist by scene id in the graphics document, with the scene name
  stored too for portability (project 5).
- **Build on the core's existing scene scope (design call).** Core instances already have
  `scope: "global" | "scene"` plus `sceneId` (`GraphicsInstances.cpp:557-561`). A
  scene-scoped instance is skipped while Program is on another scene (`:874-876`), and
  automation rules are scene-scoped (`:474`, `:1070`). P3 extends this in the core:
  - `sceneIds` becomes a set, keeping the single `sceneId` as a one-element set for
    compatibility;
  - `exceptSceneIds` is added for global rows;
  - leaving or entering a scene plays the instance's exit or entrance instead of skipping
    it;
  - a manual Hide sets a "hidden until next entry" flag.

  Existing scene-scoped cues and rules keep working with no data migration.
- **What counts as a cut.** Any change of Program's scene, whichever path makes it: Take,
  Auto, Fade-through, OHG `cut`, Magic Scene, multiview double-click solo, `scene.*` and
  `graphics.layout.take` API actions. The core reacts in `beginTakeTransition` and its
  equivalents, never in the shell, so every path behaves the same.

### 6.4 Project 4: Smart tile names (owner)

- **One row type,** "Tile names", that lives in the Tile names slot. Show puts one plate on
  each named person in Program's current multi-up scene: tiles, two-up, panel, CoreVideo
  Tiles. Hide removes all of them.
- **Who gets a plate:** every tile whose source is a person. That means Zoom participants, and
  cameras or NDI/SRT/RTMP sources with a Sources name set. Screen shares, clips, slides,
  browser and empty tiles never get one.
- **Name source (owner):**
  - the Sources name and title for that source first;
  - else the live Zoom display name;
  - else no plate.
- **Name changes while on air wait for Update (owner).** If a Zoom rename, a Sources edit or
  a Fix name changes the text of a plate that is on air, that plate keeps its text and the
  Tile names row (or Guest row) turns amber with Update. Plates not on air use the new name
  next time they show. The same rule applies to Guest rows.
- **Which scenes (owner).**
  - Any scene where two or more people are visible: Tiles, two-up, panel, smart grid,
    speaker + slides (the speaker gets a plate, the slides don't), and custom Scene Builder
    layouts.
  - Picture-in-picture windows below the minimum size get no plate.
  - On a one-up scene, Tile names stays armed and shows nothing. Plates appear on the next
    cut to a multi-up scene.
- **Placement runs in the core, every frame (design call).** Plate instances get a binding
  from instance to tile, `{sceneId, sourceId}`. The compositor resolves the tile's current
  rectangle from the render plan each frame and places the plate inside it, generalising
  `followTilesNameLine` from Tiles to every layout's tile rectangles. Moves animate with
  the tile. The shell never streams positions.
- **Junk names** ("iPhone", "Zoom user", emoji-only, an email address, over 40 characters)
  are flagged in the rail's tile-names expander. Flagged names still air if the operator
  shows them; nothing blocks the show (design call). Each person has a one-click "fix name",
  which writes the Sources name.
- **Following people.** Plates are bound to the source, not the tile index. When a person
  moves tiles, joins or leaves, their plate moves, appears or exits, all with animation.
  Plates come from the per-source entry ids that already exist.
- **Placement.** Each plate is anchored inside its tile's rectangle from the scene's tile
  geometry: bottom-left inset by default, or chosen per pack.
- **Tile size.**
  - Below a minimum tile height (design call: 180 px at 1080p), the pack's **compact** style
    is used.
  - Below a hard minimum (90 px), no plate is shown and the expander says why.
- **Packs.** Each style pack gains a "tile name" template and a compact variant. Wave 1 adds
  them to the seven shipped packs, with parity fixtures and Mac goldens to regenerate on the
  owner's Mac.
- **Zoom burned-in names.** If the Zoom feed carries Zoom's own name overlays, a one-time
  warning suggests turning them off so names don't show twice. Detection is best effort.
- **Interaction with slots.** See 6.2: a Full screen hides tile names, and a regular lower
  third hides them by default.
- **Upgrade from "Name each tile" (design call).**
  - Placement and member-following reuse `TilesNameLine.h` and `followTilesNameLine`,
    extended from Tiles to every multi-up layout's tile rectangles.
  - The scene option "Name each tile" migrates to a scene tie of the Tile names row with
    the scene's style mapped to the nearest pack, and the old option is retired.
  - `scene.tiles.names.set` keeps its id and toggles the tie.
- **OHG.** The OHG show engine's `setNameplates` (one per occupied box) is rerouted onto this
  feature. The location line becomes the plate's title, which closes the "no per-input title"
  note in `OhgHostAdapter`.

### 6.5 Project 5: Show graphics export and import (owner)

- **Export.** Manage → Export writes `<show name>.cvpgraphics`, the zip package in section 4.
  The default is the whole show's graphics, with an option to pick individual rows; picked
  rows bring their templates and assets.
- **Fonts and licences.**
  - Bundled pack fonts are not copied; the package references the pack id and version.
  - Fonts added by the user are copied only with their licence file.
  - Missing licences are listed, and the user chooses whether to export without the font.
- **Import.** Manage → Import opens a review screen.
  - It lists the file's items (rows, templates, palette, layouts, scene ties). Each item is
    marked new, same name, or same content; same content gets a default of Skip.
  - Each item can be set to **Add** (default; renames on name clash), **Replace** or **Skip**.
  - The palette is offered as Replace or Keep current.
  - Scene ties are matched by scene name. Unmatched ties are listed for the user to map to a
    scene or drop.
  - Before applying, the current show graphics are backed up to a timestamped `.cvpgraphics`
    in the graphics folder.
  - Nothing on air changes: on-air instances keep their current content until the operator
    acts.
  - A pack the target lacks, or a newer format version, is refused with the reason.
- **Integrity.** The manifest carries hashes. A corrupted or tampered file is refused whole.
- **API.** `graphics.show.export` (returns a path) and `graphics.show.import` (dry-run report,
  then apply with per-item choices). These let a cloud instance be provisioned by script.

### 6.6 Project 6: Right-click and jump-to-edit (owner)

Owner, 2026-11-28: "being able to right click on sources, scenes, graphics, etc and have
some options that make sense feels like something that is missing. There is no where to
jump to edit a specific thing you have to go to the tab you need and then find the source
and then click 3 more things."

**Rule: every on-screen object has a context menu, and every menu has "Edit…".** "Edit…"
lands on that exact object, already selected and scrolled into view, in the surface that
edits it. It is never just the tab.

- **Navigation (design call).** Edit uses one navigation service with deep links of the form
  `edit://source/<id>`, `edit://scene/<id>`, `edit://graphic-row/<id>`,
  `edit://design/<id>`, `edit://audio/<channel>`.
  - Each target surface implements "select and reveal this id".
  - A Back affordance returns to where the operator came from, keeping Studio's state.
  - The same deep links are control actions, so Companion, and later the web panel, can jump
    too.
- **Keyboard and focus.**
  - Context menus open from right-click and the Menu key. Shift+F10 is not a menu key here: it stays bound to shot layout 10 (owner key map). Ruling 2026-11-28: a key whose meaning depends on focus is a live hazard.
  - Every item has an access key.
  - Menus never steal F-key hotkeys, and close on Escape with focus returned.
- **Safety while live.**
  - Destructive items (Remove, Clear all) are separated, confirm, and are disabled with a
    reason when the object is on air. This follows the scene removal rule that an on-air
    scene can't be removed.
  - A menu action never changes Program unless its label says so ("Show on Program", "Take").
- **Existing menus.** `OverlayLayerMenuBuilder`, the scene rename menu and the
  Sources/Audio flyouts are folded into the same builder pattern, so wording is consistent.

**Menus (initial set; the builder may add items that obviously belong):**

| Object (where) | Items |
|---|---|
| Graphic row (rail, Manage) | Show/Hide · Cue · Update on air · Edit text… · Edit design… (opens the Designer on that design) · Slot ▸ · Tie to scene ▸ · Hotkey ▸ · Duplicate · Export… · Remove… |
| On-air chip (rail) | Hide · Update · Edit text… · Edit design… · Stop auto-hide |
| Source (Sources list, multiview tile, scene tile on Program or Preview) | Edit source… (name, title, grade, audio) · Send to Preview · Rename · Fix name (for tile names) · Show/Hide tile name · Grade… · Audio… · ISO record toggle · Remove from scene… |
| Scene (scene rail, Scene Builder list) | Cue to Preview · Take · Edit scene… (Scene Builder on that scene) · Rename · Duplicate · Graphics tied to this scene ▸ · Remove… |
| Program/Preview monitor | Take · Fade to black · Edit current scene… · Graphics on air ▸ · Snapshot |
| Multiview tile | Send to Preview · Edit source… · Solo (one-up) · Audio… |
| Audio strip | Edit processing… · Mute · Solo · Route ▸ |
| Shot layout card | Cue · Cue and Take · Edit layout… · Remove… |

## 7. Acceptance

Per project, on an installed build, owner at the keyboard. Every item needs evidence from the
`ui-quality` checklist; anything not checked is recorded as unverified.

**P1**
- From a cold Studio launch, the rail is visible.
- Show and Hide any row with 1 click or 1 F-key.
- Fix a typo on an on-air name plate and press Update. Program changes without the entrance
  replaying, and Program never showed the half-typed text.
- Every Companion row button shows the correct tally within 1 s of a UI action.
- The legacy drawer is gone, and #1166's repro no longer reproduces.

**P2**
- Showing a second lower third replaces the first.
- A bug and a clock coexist.
- A full-screen card hides and restores the lower third.
- The "replaces …" hint is right before every Show.

**P3**
- Cutting between two scenes brings and removes their tied graphics.
- The LIVE bug stays except in its excluded scene.
- Preview shows the tied graphics before the Take.

**P4**
- On a 4-up with 3 Zoom guests and a screen share, Show tile names gives 3 plates and none on
  the share.
- Swapping two guests' tiles moves their plates.
- A guest renaming in Zoom while plates are up turns the row amber, and Program only changes
  on Update.
- On a one-up scene, Tile names stays armed and appears on the next multi-up cut.
- A 16-up uses compact plates.

**P5**
- Export from this PC and import on a second CoreVideo (or a clean profile). The graphics,
  palette, hotkeys, slots and ties match after mapping scenes.
- An import while a graphic is on air changes nothing on Program.

**P6**
- From Studio, right-click a multiview tile and choose Edit source…. The Sources tab opens
  with that source selected and its inspector visible, in one click after the menu.
- Back returns to Studio unchanged.
- The same works for a scene button, a graphic row and an audio strip, by mouse and by
  keyboard (the Menu key).
- No menu action changes Program unless labelled.

## 8. Left to the builder

- Exact rail widths, row heights and density, within the `ui-quality` checks and the
  existing Studio theme tokens.
- Thumbnail rendering and caching mechanics, provided they come from the core's renderer.
- The internal representation of slots and ties in the graphics document (additive schema
  bump).
- How migration of legacy overlays and layouts is presented, provided nothing converts
  silently.
- The test strategy, including probes, provided Program identity and parity fixtures are
  untouched.

## 9. Competitor findings (research 2026-11-28)

- **Per-tile names.**
  - Ecamm Live has automatic host and guest titles, shown per scene, with one global style
    and left/right/centre placement only. Zoom names arrived in v4.3.3.
  - StreamYard, Riverside and Socialive have plain labels on every tile. Socialive drops them
    in small tiles.
  - LiveU Studio has "Show names", auto-hidden under a lower third.
  - vMix, mimoLive, Wirecast and OBS have none. vMix users requested Zoom names as a title
    data source in 2017 and again in Nov 2024, with no staff reply. vMix also keeps stale
    names after a rename.
- **Coexistence.**
  - Singular.live's logic layers: showing an overlay on a layer takes the other out.
  - mimoLive allows one live variant per layer.
  - Vizrt has front, main and back layers.
  - vMix and OBS are manual.
- **Scene-tied graphics.** Table stakes: Ecamm (per-scene, and Show In All Scenes with
  exclusions from v4.6), Wirecast shot layers, OBS scenes, mimoLive layer sets.
- **Assessment.** P4 is a differentiator. P2 is standard in broadcast tools and missing in
  prosumer ones. P3 is table stakes. The pitfalls are designed for in 6.4: stale names, junk
  names, small tiles, screen shares, overlap and burned-in names.

## 10. Today's operate audit (2026-11-28, main 09c99001)

| Problem | Where |
|---|---|
| No Update on air in Operate; an on-air row offers only Hide | `GraphicsPlayoutControl.cs:499`, `:617` |
| Palette Update on air hidden in Operate | `OverlaysPage.xaml.cs:66` |
| Graphics tab has no video | `OverlaysPage.xaml` |
| Studio panel hidden on every launch, not persisted | forced off at `StudioWorkspace.xaml.cs:92` (default in `StudioViewModel.GraphicsMode.cs:41`) |
| Compact panel lacks Cue, Clear cue, layouts, clocks, inspector | `GraphicsPlayoutControl.cs` |
| Layout card click cues immediately; take label changes | `GraphicsPlayoutControl.cs:208-285` |
| Five surfaces with different vocabulary | see section 1 |
| Legacy keyer runs beside rows (#1166) | `OverlaysPage.xaml:84-403`, footer `StudioWorkspace.xaml:747-830` |
| No confirmations; Shift+F12 Clear all | `GraphicsHotkeyRouter.cs` |
| One busy flag disables everything; jargon in tooltips (`r{Revision}`, instance ids) | `GraphicsOnAirStripControl.cs:123` |
| Companion: one lower-third preset, no per-row tally | `companion-module-corevideopro/src/presets.ts:62-68` |
