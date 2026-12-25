# Graphics playout (the Graphics tab's top level)

_Added 2026-10-31 for issue #1076 from the owner-approved mockups (NewBlue Titler
Live / Captivate playout model). This is the spec's Phase 0 plus the playlist half
of Phase 1 (`docs/titler-service-spec.md`); the designer, data binding beyond
Sources text, crawls and external key/fill are later phases._

## Reviewing layout captures

The compiled layout probe's PNGs include the opaque Studio backdrop so
translucent Fluent controls remain readable without depending on a viewer's
alpha handling. The builder is captured before a look is selected and with a
populated private fixture, including the scrolled lower inspector at 1360×768
and 1600×900, and with a style pack look (`graphics-builder-pack-*.png`,
slice 11). Fixed Save actions must fit the full captured page. Inspect the
images as well as the geometry report; these captures do not include native
video pixels or establish installed preview behavior. See
[Studio layout qualification](studio-layout-fit.md#opaque-review-images-1135).

## The operator model

Studio runs the show; the Graphics tab edits it. Nothing reaches Program until the operator says so.

- **Rows.** Every graphic in the show is a row in the playlist (Graphics → Manage; on the rail, a SHOW tile, a BRANDING switch, a DATA card or FOR THIS SHOT): Guest name (one row, one entry per
  show-input slot bound to a person or local source), Show title, Logo, LIVE bug, Sponsor card, a Names list, a countdown,
  Web page and Caption rows, the Q&A question row (fed by a connected Mukana source, else its local queue) and the operator-typed Headline row. Each row has a hotkey (F1..F12 by default, in
  row order) and a "hides after" of manual, 8 s or 15 s.
- **Vocabulary** (`GraphicsOperateWords`, one list for the rail, Manage, menus and refusals): **Cue** stages a graphic on
  Preview so it rides the next Take; **Show** puts it on Program now; **Hide** takes it off Program; **Remove cue** (the X beside
  the cued row: its tile, BRANDING switch, DATA card or FOR THIS SHOT names line, and the row menu) takes it off Preview; **Update** carries edited text to Program without replaying the entrance; **Clear all** hides
  everything on Program. "Play In / To Preview / Play Out" is not operator wording; those are control-API ids only (below).
  Hide always sits beside the thing it removes, in the row and in the ON AIR section.
- **Colours** (`StudioBrushes`): red `#E5433F` (`StudioAirBrush`) = on Program, green `#22C86E` = cued / on Preview, amber
  `#E8A41F` = pending Update. Green never marks selection (selection is a neutral outline), and the Show button is a neutral
  button, never green, red or amber (green next to a cued dot would read as cued).
- **The Studio graphics rail** (`GraphicsRailControl`, spec 6.1; rebuilt in W4 as **Direction A, picture tiles**, the recorded
  default while the owner has not picked) docks on the right of Studio. One scroller, top to bottom (probe order
  `ON AIR, FOR THIS SHOT, SHOW, BRANDING, DATA, SHOT LAYOUTS, EDIT`; empty BRANDING, DATA and EDIT are omitted, and FOR THIS SHOT
  shows only when the show has a Tile names or Guest row):
  - **ON AIR** (`GraphicsOnAirStripControl`, hosted by `GraphicsRailOnAir`): the header line "N on air - N cued" and Hide all...,
    then the leased live key preview (see "Rail ON AIR" below; always 16:9, capped at 96 px tall, about 171x96, `AspectGrid`) at the
    left with one compact **pill** per core instance wrapping to its right (`RailWrapPanel`; below a 300 px body, a rail narrower than
    about 340 px, the pills go under the preview), on air first. A pill's name trims before its time or buttons (`PillLine`). Round 0c: the pills are only what is on
    Program (on air, held, armed); cued graphics are counted in the header ("3 on air · 2 cued") and act from their green SHOW tile
    (click = Show, X = Remove cue, automation name "…, cued, …"); a tie preview's tile says "with <scene>" and has no X. An on-air, held or armed pill is one line (dot, name, **time
    on air** m:ss or "held", **"hides in Ns"** when an auto-hide is armed, an amber **UPDATE** mark when edited, "!" for a refusal);
    click or Enter opens its flyout with the current text, the held reason, the refusal, the Tile names people and the actions
    (Update when edited, Hide). Right-click and the Menu key still open the chip menu. Cued graphics get no pill (round 0c): each cued
    row shows green with its X = Remove cue where it lives (the SHOW tile, the BRANDING switch, the DATA card, FOR THIS SHOT's names line;
    fix round 1), and its row menu offers Remove cue in Cue's place. A row the core cues only by its scene tie has no X and a disabled
    "Remove cue — Cued by the scene tie; change the tie in Manage." (fix round 2). Built only from what the core is compositing (`NativeGraphicsState.Instances`),
    never from button state; pills are keyed and written in place (`ChipBuildsForProbe`).
  - **FOR THIS SHOT** (`GraphicsRailShot`): follows Program. The people on the Program shot with their state ("name on the
    tile", "too small", "steps aside for Headline"…) and one-click Show name / Hide (Fix name… when they have none); the scene's
    **Name people on screen** switch (the document's Tile names tie; a second flick while the save runs is ignored) with its note
    and **Show names / Hide names** for the Tile names row, under which the press's failure or the core's refusal is written. A
    person row is one keyboard stop: Enter or Space presses its button, and UI Automation Invoke does the same. Fold ruling (fix round
    0b): a person is one line of about 32 px (initial badge, name, a state word or the action button; title and full state in the
    tooltip), at most three show and "+N more" expands the rest; the switch, its label and Show / Hide names share one line and the
    "Changes apply to <scene> on Program at once." note is their tooltip (owner defect 2026-12-02: the switch is live for the Program scene). The section's summary ("Name people on screen is off for this scene.",
    "Nobody on screen to name.") is the switch row's tooltip and help text, not a line of its own (round 0c).
  - **SHOW**: one `GraphicsRailTile` per SHOW row (`GraphicsRailSections.SectionOf`: not Tile names, branding or data), in
    `GraphicsRailLayout.TileColumns` columns (two at 300 and 380 px, three from about 560). A tile is the core-rendered thumbnail
    (an honest WEB / CC / TILES or empty placeholder; "Sample" when the picture uses a sample name), the F-key tag, a red / green
    border for on air / cued (amber while armed or held), the time on air on the picture, the name and state, the slot or tie note
    ("will replace Guest name · Ada", "hidden until the next cut into its scenes") and the purple scene badge. Click = Show / Hide,
    Ctrl+click or Ctrl+F = Cue, Enter / Space = Show / Hide, F2 or the ✎ = edit the first text field in place (saved through
    EDIT's save path: Preview follows, Program waits for Update), the amber Update on an edited on-air tile, X = Remove cue on a
    cued tile (every cued instance; a later id never wipes an earlier failure). Every gesture goes through
    `GraphicsPlayoutActions.InvokeFromOperatorAsync` after EDIT's typed text is committed; a press while the row is pending (an
    operation already in flight from a hotkey, Companion or the menu) blocks only a repeat of the same intent: a click during a pending
    Show goes out as the toggle and hides once the Show settles (the F-key's "hide after show"); a press while the tile's own press is still
    in flight as a Show is queued and sent once it settles as a Hide (`DirectionHide`, no source), so it can never show anyone (fix
    round 2). **A press the tile cannot act on now is never silent** (final review I4; the tile line shows the notice until the row's
    next action):
    - a toggle during the tile's own Hide (the row was on Program at the press, `GraphicsRailTileBehavior.OnProgram`) is not queued: a
      queued Hide would do nothing after the Hide, and a queued Show could name a different person after a cut. The tile says "Still
      hiding: press again to show.", then "Hidden. Your second press was not sent: press again to show." once the Hide is accepted;
    - a press queued behind a refused Show is not sent; the line reads the refusal followed by " Your second press was not sent.";
    - a third press behind a queued Hide, a Cue, Update or Remove cue during the tile's own action, and any press while another action
      is pending on the row (an F-key, Companion or the menu; `GraphicsRailTileBehavior.PendingIntent`) send nothing and say "Still
      applying the last press: press again when it finishes.".

    The rail and the console differ on purpose after a refusal (final review M7, written down): Fade to black computes a toggle against
    the confirmed state its button shows, so a press after a refused "go black" is a retry (ruling R2-1); a tile never replays a press
    after a refusal, because a Show resolved later can name a different person, and it says so instead. Right-click and the Menu key open the row menu
    (`ContextMenuRenderer`; Shift+F10 is never a menu). Tiles are keyed by row id and written in place, so focus survives a live
    refresh (probe check `rail-focus-survives-state-refresh`). ＋ Add installs the starter rows on an empty show (whose SHOW
    shows the "Your graphics will live here" card), otherwise opens Design.
  - **BRANDING** (`GraphicsRailBranding`) and **DATA** (`GraphicsRailData`): see "Rail BRANDING switches and DATA cards" below.
    DATA's Publish / Load first commit EDIT's typed text (`GraphicsRailData.FlushRowText`).
  - **SHOT LAYOUTS**: Cue and Cue and Take above the layout cards; a card click selects without cueing.
  - **EDIT** (`GraphicsPlayoutControl Mode="Rail"`, which draws no row list any more): collapsed until a row is selected (the row
    menu's Edit text…, an ON AIR chip's edit); quick fields for the selected row (its text variables, Hides after, Hotkey, live data
    actions for data rows, "edits not on air" outlines), **More in Manage** and **Done**, which closes it again. The Tile names
    people list with Fix name… for every routed person, slot choice and Scenes column are Manage's.
  - **Step key** (`graphics.show.next`, `GraphicsShowStepper`): the rail title's options menu holds **Step through Show with
    Ctrl+Space** (`GraphicsRailStepKeyEnabled`, off by default, persisted). Each press is one operator action: it hides the tile
    the last step showed if that tile is still up, then shows the next SHOW tile in playlist order; after the last tile it hides
    that tile and the footer reads "End of the Show list."; the next press starts at the first tile again. A refusal stops the
    step at that tile (the next press retries it). Every Show / Hide carries its direction, so a row that changed state meanwhile
    is never inverted. Refused while the core reconnects. The control action works whether or not the key is on.

  Default 380 px, resizable by its left edge (300..560, `GraphicsRailLayout.ClampWidth`, saved on release), collapsible (its
  chevron or the multiviewer header's Graphics toggle) to a **44 px tally column**: an AIR label and a red dot per on-air
  graphic, a green ring per cued one. Width and collapsed state persist; a fresh profile opens expanded at 380 px. While the
  core is reconnecting (`StudioViewModel.GraphicsRailBlockedReason`, from bridge health; cleared by the next core handshake
  profile) every rail control is disabled, the tiles stay listed and the footer names the reason; otherwise the footer shows
  the latest refusal or status, never a raw core code (`GraphicsCoreReasons.Describe`: a known code becomes its sentence, an unknown
  one a plain fallback; the slot-settings notice reads "Graphics slot settings were not applied. The graphics engine is not running
  yet. Retrying."). A 1 Hz tick (only while something is on Program and the rail is expanded) rewrites only the time
  strings (`GraphicsAirClock`, `GraphicsRailText`) on the chips, tiles and DATA cards, never the chip or tile list. At 1360 px and below the multiviewer header buttons drop their labels to keep the Graphics toggle visible.
- **Design | Manage.** The Graphics tab header toggle (was Operate | Design). **Design** is the graphics workspace (builder,
  Designer, Palette, Cues & automation), unchanged. **Manage** (`GraphicsPlayoutControl Mode="Manage"`, the default; a saved
  `"playout"` restores as `"manage"`) edits the playlist: rows with move up, move down and remove, beside the full inspector,
  plus Add graphic, Web page, Caption, Social review and Edit layouts. Remove asks first and is refused while the row is on
  Program or cued. Manage has no Show, Hide, Cue, Take or transport button: the rail runs the show. The Graphics tab has no
  On Air strip and no "Existing overlay controls" drawer (retired in P1).
- **Retired.** The legacy lower-third keyer, the footer's lower-third flyout, the "Use in Studio" look assignment and the
  Graphics page's legacy overlay drawer are gone (see "One truth for Preview and Program"). Use the **Guest name** row in the Studio graphics rail for a guest lower third.
  Its Show and Hide actions use the same row, design and tally as the rest of the playlist.

### Per-row busy, refusals, confirmation

Row buttons gate on `GraphicsPlayoutService.IsPending(instanceId)`, not the global
`Busy` (kept for compatibility), so one slow row never greys out the others; the core still runs operations one at a time
behind one gate. A refused operation records the core's reason verbatim for 6 s (`Refusal(rowId)`, `NewestRefusal()`,
`RefusalChanged`); it shows under its row or chip and in the rail footer, and clears on expiry or when a later operation on
the row is accepted. **Clear all** from the button or Ctrl+Shift+F12 asks first (only when something is on Program; it never clears cues) (`GraphicsConfirm`,
`GraphicsPlayoutActions.InvokeFromOperatorAsync`; Cancel is the default button); control API calls (`InvokeAsync`) never confirm.

Control-API ids keep their shape so Companion manifests stay stable: `graphics.playIn` = Show, `graphics.toPreview` = Cue,
`graphics.playOut` = Hide, `graphics.preview.remove` = Remove cue; `graphics.row.toggle` is the hotkey/button toggle.

## Update on air (rows)

Saving a row edit re-cues any ordinary cue
of that row (`RefreshRowCueAsync`; Shot Layout cues are left alone), so Preview shows the edit at once. Program never
changes on save: an instance with a Show or any operator Program update still pending is skipped (row Update, palette
Update on air and data publish all mark it through `Send` until Program adopts the revision; a cue-target update
cancels them in the core), and the shared clock of an instance on Program is not reconfigured.
**Dirty means "the row was edited since this airing"**: every draft revision the service sends records the row-resolved
fields at that moment (`RecordAired`; a Shot Layout's overrides are what is sent, never the baseline), and
`RowDirtyOnAir` / `InstanceDirtyOnAir` / `DirtyFieldsOnAir` compare the fields `Ensure` would send now (`RowFields`;
Guest text from `AirEntries`, the shell's projected Sources entries, so a Sources rename waits for Update too) with the
record for the instance's Program revision, falling back to native `programFields` for an airing this shell did not
send. A stale `programPalette` also counts. Records and pending-Update marks are dropped on a core epoch change.
The ON AIR chip of a dirty instance shows an amber **Update**; EDIT shows "edits not on air" and outlines each edited field.
`UpdateRowOnAirAsync(rowId)` sends `graphics.instance.update {instanceId, expectedRevision: Revision, target:"program",
fields, palette}` for every dirty on-Program instance (one per Guest source) and nothing else: no trigger, so the
entrance never replays, and a waiting cue is not shown, uncued or re-cued. `fields` is Program's own text for every
template field with only the keys edited since the airing swapped in (`ProgramUpdateFields`; the clock-owned `time` is
left out), so a Shot Layout override the operator did not edit stays on air and the draft's other values never ride along.
**The core builds the Program copy from the whole draft**, so when the draft's design differs from Program's
(`templateVersion`/`programTemplateVersion`, animations, style, placement, image) Update is refused with "Design changed:
Show again to put it on air" (`GraphicsOperateWords.DesignChangedShowAgain`), no amber Update is offered and EDIT shows that
note (`RowDesignChangedOnAir`). Refusals (that one, `required-field-empty`, `revision-conflict`) leave Program as it was
and show on the row through `Refusal(rowId)`. A Guest plate whose source left the roster never reads text-dirty (the
core would refuse it with `source-identity-changed`).

Update is its own button (the amber chip Update, the context menu, `graphics.row.update`, Companion's UPDATE preset); the F-keys
never send it. Typo-fix flow: edit the text in EDIT or Manage, the chip turns amber, press Update; Program changes with no
replay. Owner acceptance still has to confirm that Update never restarts the entrance on a live core and that a layout's guarded
Take still passes after an Update.

Data rows follow the same rule (W6 ruling: amber = changed, for every kind). While a data table or crawl is on air and its loaded
dataset revision differs from the revision it published, the row is amber (`RowDirtyOnAir`, `GraphicsPlayoutService.DataPendingOnAir`).
Its Update is **Publish data**: `graphics.row.update` on such a row runs `PublishDataAsync`, which clears the amber. A loop crawl
adopts the new list at its next boundary. Program text never changes before that action.

## Add a graphic

First open: the Graphics tab shows the dashed "Your graphics will live here" card.
The card is keyed on "no operator-made rows" (`GraphicsWorkspaceLibrary.HasOperatorRows`), not on an empty playlist. The Tile names
row that "Name people on screen" adds to every new show does not count: Manage lists the card above it, the rail shows the card under
SHOW, and + Add installs the starter rows. `graphics.playlist.default` on such a show adds the starter rows beside the Tile names row
(`WithStarterRows`: an existing row keeps its id and F-key) instead of refusing.
"Add starter graphics" installs the default playlist for the first show starter:
Guest name (F1, plays out after 8 s), Show title (F2), Logo (F3), LIVE bug (F4)
and Sponsor card (F5, 15 s, no image until you pick one), plus the four preset
shot layouts below. With a playlist in place, new graphics are built in Design
(below) and land as rows. Rows are edited in the inspector: name, title line,
one box for each other text variable of the row's graphic (a design's
`location`, say; header = the variable's label, limit = its max length, or
512 characters, the core's limit, when it has none; Enter or leaving the box
saves it on the row, and Show, Cue and Take first save text still being typed,
so there is no need to press Enter before Show). Saving does not rebuild the
inspector, so the box keeps focus. A later **Save to playlist** from the
Designer re-pins the row but keeps every non-empty text value typed on it for
variables the new version still has; empty values and new variables take the
Designer draft's value, and variables the design dropped are removed. From
Sources, hides-after and hotkey. Those boxes appear on a Guest row that follows
Sources too: Sources fills only name and title, so a typed location goes on air
beside the Sources text. Not offered: name, title, time and label (handled
elsewhere) and variables with a fixed choice list. "Open in Design" reopens that row: a
design's row opens the design in the Designer (below), any other row opens in
the builder with its look and fields (also the fallback when the design cannot
be opened). Nothing is created in the core until a row is shown or cued.

## Build a graphic (Design)

Design opens on the **builder** (slice 3; the spec's "basic designer"), five
numbered steps left to right:

1. **What are you making**: Lower third, Title, Logo or bug, Clock or countdown,
   Sponsor card. The choice narrows the looks to one template family and decides
   the row kind it saves as (a lower third saves as a Guest row when "Names from
   Sources" is on, otherwise as a fixed-text Title-kind row; a clock template turns
   the row clock on).
2. **Pick a style**: a style strip (the installed style packs in launch order,
   plus **Classic** for every look that is not in a pack) and the chosen style's
   looks of that family as cards, newest version of each, each card a thumbnail
   the core renders in the current show palette (see
   [Style packs in the Builder](#style-packs-in-the-builder-graphics-styles-slice-11)).
   Your own designs are not repeated
   here; they are listed once, under Your designs (#1087 N3). A sponsor card is an image you choose
   instead (PNG/JPG, full frame), pinned through `AssignPlaylistImageAsync`.
   The kind tiles are one line each (the description is the tooltip) so the
   strip is in view at 1360×768.
3. **Preview**: the workspace session's private draft on the native authoring
   canvas, with **▶ Play in**, **▶ Play out** and **⟲ Loop** in its header. The 16:9 picture fits the available center panel while the look shelf and form scroll independently. Save to show and Save & Cue stay visible below the form. It is never on air.
4. **Fill it in**: the template's own fields (text, choices, numbers, colors,
   bundled images), a logo slot with "Use the brand kit logo", and four color
   swatches (accent, background, name, second line) with "Use brand kit colors".
   Text commits 350 ms after you stop typing, or on focus loss. **Motion** picks
   how the graphic comes in and goes out on air (Fade default, Cut, Slide from
   left/right/up/down) at Quick/Normal/Slow (150/300/600 ms); it is stored on the
   row as `motion` (the core's `{in,out}` transition shape, whitelisted at save)
   and sent with the instance on Show/Cue. Rows without one keep the playout
   default fade. **Position / Size** (nine anchors, 50–150 %) and dragging the
   preview set the row's `placement`; it is stored only when it differs from the
   template default and is sent with the instance ("Template default" clears it).
   **Text** offers a typeface (safe Windows families only; a package font shows
   as unset and is left alone) and name / second-line sizes, written to the
   row's style. A style pack look replaces the four swatches, the nine anchors
   and the motion list with the pack knobs (next section).
5. **Save to playlist**: name, hotkey (defaults to the lowest free F-key; taken
   keys say who owns them), hides after (stays / 8 s / 15 s), then **Save to
   show** (the November 1 quick path's old "Add to playlist") or, for a row opened from Manage or the "Your graphics" chips,
   **Save changes** (the id is kept so shot layouts still find it). **Save &
   Cue** saves the same way, then cues the row on Preview
   (`GraphicsPlayoutActions.ResolveEntry` + `GraphicsPlayoutService.ToPreviewAsync`;
   a Guest row cues the current Program subject's entry, and says so when no guest
   is assigned). Program never changes there. "Open in Manage →" appears after a save.

The builder has separate actions for the graphic in preview and the saved design library.

- **Shape & layers**, beside the preview transport, opens the current declarative draft in Designer. Text, placement and custom colours carry into the editor. Saving a pack look creates a personal design.
- **Open design** opens the selected item under **Your designs**. **Data sources** groups local table and crawl imports with remote feeds.
- **Cues & automation** is the previous workspace without its layer editor and
  design actions: show templates, saved cues and styles, package import and
  export, the Automation drawer, and Cue / Show / Hide of private cues (the
  "Existing overlay controls" drawer was retired in P1, see below). Probes, the control API and scripts still rely on it;
  its actions run on `GraphicsWorkspaceSession` / `GraphicsWorkspaceLibrary`.
  **← Build a graphic** (beside the title) returns to the builder.

Exactly one Design surface (builder, Designer or Cues & automation) shows and
holds the private preview lease at a time (`GraphicsDesignSurfaces`). The pure decisions
(`GraphicsBuilder`: kinds, template filter, slug ids, free hotkey, row shape,
upsert order) are unit-tested; the control is `GraphicsBuilderControl`, hosted by
`OverlaysPage` beside the workspace and the playlist.

## Show palette (graphics styles slice 1)

Spec: [graphics styles, colour system and packs](graphics-styles-color-lower-thirds-spec.md)
sections 4.1 and 10 (owner rulings 2026-11-27).

- **Where.** Graphics → Design → **Palette**, a button beside the Design | Manage
  toggle that opens a flyout (`GraphicsPaletteControl`). It is a flyout, not a
  row above the builder, so the Design canvas keeps its height: the compiled
  Graphics probe requires the builder preview to stay at least 630 px wide at
  1360×768. Tokens: `brand.primary`, `brand.secondary`,
  `brand.accent`, `brand.surface`, `brand.onPrimary`, `brand.onPrimaryMuted`,
  `brand.onSecondary`, `brand.onAccent`, optional `brand.teamA` / `brand.teamB`.
  Values are `#RRGGBBAA`. The four on-colours may be `auto` (white or `#111111`,
  whichever contrasts more with the resolved plate; the second line on a dark
  plate is `#E1E9F2`). The editor uses the stock WinUI `ColorPicker` with alpha;
  `CvColorField` replaces it in slice 2.
- **Storage.** `palette` on the show document (`GraphicsShowDocument.Palette`,
  additive in schema 3, omitted when null) as `{version:1, colors:{token:value}}`.
  The app default for new shows is `palette-default.json` beside the show
  document (`GraphicsPaletteDefaultsStore`), seeded once from the legacy brand
  kit: a never-edited kit seeds the stock look (`#172433` plate at 90 %, white
  name, `#E1E9F2` second line, `#44C1A1` accent); an edited kit maps Background
  to primary (90 %) and surface (70 %), Brand to secondary, Accent to accent.
  `brand.secondary` defaults to `#E1E9F2`, its pre-palette value, so a template
  that already used it draws unchanged.
- **Resolution.** Row override (`GraphicsPlaylistRow.BrandOverrides`, also on the
  draft) → show palette → pack default. The shell resolves the first two
  (`GraphicsPalette.Resolve`) and sends the map as `palette` on
  `graphics.instance.create` / `update` and on the private authoring preview. The
  core lays it over the row-appearance derivation (`graphicsBrand` in
  `GraphicsCompatibility.h`), which stands in for the pack default until packs
  ship; `brand.background` / `brand.foreground` follow the palette's primary and
  onPrimary when set. Compatibility looks (`compact-solid`, `minimal-accent`,
  `broadcast`) ignore the palette and keep reading their appearance. The core
  reports `palette`, `cuePalette` and `programPalette` per instance and refuses a
  malformed map with `invalid-graphics-palette`.
- **Live re-theme.** Saving the palette re-cues every ordinary playlist cue whose
  `cuePalette` differs (`GraphicsPlayoutService.RefreshPaletteAsync`), so Preview
  recolours at once. Program never changes there. The palette surface shows
  "N graphics on air use an older palette — Update on air" when native
  `programPalette` differs from what a playlist row would get now; the button
  sends `graphics.instance.update target=program` with only the palette. A
  graphic whose draft has moved past Program (a newer cue with other edits) is
  skipped and named: Show it from Preview instead. Layout-owned cues, Design and
  automation instances are not re-themed; they take the palette on their next
  Show.
- **Builder.** For a declarative look the four COLORS swatches show the resolved
  palette colour and write a per-graphic override (the plate's alpha is kept);
  **Use show palette** clears the overrides. Compatibility looks keep **Use brand
  kit colors**. The legacy brand kit's colour editors are replaced by a link to
  the Palette.
- **Migration.** A show written before the palette loads on the app default, in
  memory, and each declarative row keeps every appearance colour that differs
  from that palette as a row override, so nothing already built changes colour.
  The next save of anything persists it. The Mac applies the same rule on read
  (`GraphicsDocument.resolvedPalette(for:)`) and never rewrites the file.
- **Mac.** Model only: `GraphicsPalette.swift` parses, validates, resolves and
  round-trips the same section, and Mac playout sends the same resolved map.
  `contracts/graphics-shell/palette.vectors.json` (written by
  `GraphicsShellVectorTests.PaletteVectors`) pins both. There is no Mac palette
  UI yet.

## Pack motion style on instances (#1420, Task 9)

The shell names the pack whose motion style a graphic plays, the same way it
sends `palette`; the core never picks one itself (a shell that sends nothing
gets no style).

Shows saved before pack motion reach it through the one-time **Pack motion upgrade (O1)** (see Smart tile names,
beside the Tile names migrations): built-in pack rows are re-pinned to the new versions, deliberate motions kept.

- **Wire key.** `motionStyle`: a pack id string, or `null` for none, on
  `graphics.instance.create` / `update` (absent on update keeps the current
  one), on the private authoring preview draft and on
  `graphics-template-thumbnail`. A value that is not a string or null is refused
  `invalid-motion-style`; an id that names no installed pack (built-in or
  operator-installed) is refused `graphics-motion-style-unknown`. An installed
  pack with no `motion` block is accepted and means no style (ruling 1).
- **When it applies.** Only under `animations.layers: "own"` (the default), when
  the pack has a `motion` block and the resolver moves something (the rules in
  "Pack motion style resolution" below). Then the revision draws the styled
  definition, its template-level in/out become `none` (spec 8.1.7: the
  choreography alone carries the graphic, and it leaves air when the last unit
  finishes, divided by `animations.speed`), and its content hash gains
  `motionStyle: "<packId>@<packVersion>"`. `templateId` and `templateVersion`
  are unchanged. In every other case (`layers: "whole"`, no style, a pack without
  `motion`, a legacy template with layer motion and no roles, ruling 2) the
  revision, its in/out and its hash are exactly today's. The in/out the shell
  sent are kept beside the styled revision (an edit to them is a change, not
  "unchanged"), so switching the row to `whole` plays the latest ones.
- **Same identity everywhere.** A row thumbnail with the same `motionStyle` has
  the same key as Program's content hash. A Tile names plate's compact copy is
  styled with the same pack (the `tile-name` family). The thumbnail request has
  no `animations`, so it assumes `own`, as it already does for layer motion: a
  `whole` row's shell should not send `motionStyle` on its thumbnail.
- **Authoring preview.** An installed template is styled when the draft is
  admitted; a scratch (unsaved Designer) revision is styled by the private
  compiler thread, and the style is part of its key. For a scratch the
  overlay keeps the in/out the draft sent (whether the resolver applies is known
  only after the compile), which matters only for a top-level layer left
  without its own motion.
- **Where it runs.** Never under coreMutex (review T9-I2). A styled definition
  costs a full `GraphicsTemplate::load`: on the largest shipped template (oh2
  `qa-question`, 31.6 KB, Release) `styleTemplate` measured median 1.48 ms, worst
  1.70 ms (resolver 45 µs, load 1.32 ms), far over the resource pump's ~0.1 ms
  budget. So the command owner only looks styled definitions up in a cache keyed
  by (base definition hash, `<pack>@<version>`), 64 entries, least recently
  used out (a reinstalled template or reloaded pack resolves again). A miss is
  queued on `GraphicsMotionStyleResolver`, a worker thread that runs
  `styleTemplate` and its log lines; its mutex guards only the queues. Until the
  result arrives the revision is admitted but waits: the snapshot row reports
  `motionStylePending: true`, it is never offered for preparation, its hash
  carries `motionStylePending` (so it matches no prepared resource) and a ready
  fact for it is ignored. A Show, Cue or Update sent meanwhile waits like any
  preparation. When the result arrives (the next `apply`, `observe` or draft
  admission), every waiting revision (the draft and a pending Cue, also one an
  update or a clock tick split from the draft) is replaced by its styled (or,
  ruling 2, unstyled) form with the same revision number, and preparation
  starts. A wait longer than 2 s is logged once (`[graphics-motion-style] <id>:
  waiting N ms for <pack>`) and the row reports `motionStyleWarning:
  "motion-style-slow"` until it finishes; `motionStylePending` covers the draft
  and the pending Cue. The worker thread starts with `GraphicsInstances`, never
  on a miss. A
  thumbnail on a miss is refused `graphics-motion-style-preparing`, which the
  shell retries like its other transient thumbnail refusals. A draft miss is
  styled by the private compiler thread (and queued, so the next admission is
  exact). Measured on the control path (`MissCostOnTheLargestShippedTemplate`):
  `apply(create)` on that template takes 149 µs with no style, 170 µs on a miss
  (queued) and 153 µs on a hit; before this change a miss added the full
  ~1.5 ms. `GraphicsInstances::motionStyleResolutions()` counts worker
  resolutions.
- **Snapshot.** Each instance reports `motionStyle`, `cueMotionStyle` and
  `programMotionStyle`: the pack id that revision was sent with, or null.
- **Operator packs.** A pack installed with `graphics-template-install packRoot`
  is a known pack, and its `motion` block styles its rows like a built-in
  pack's. A built-in pack keeps the style of its own id.

### Which pack the Windows shell names (#1420, Task 10)

`GraphicsMotionStyleChoice.For(template, showRows, catalog)` is the one rule
(shared with the Mac through `contracts/graphics-shell/motion-style.vectors.json`):
a pack look names its own pack; a design names its manifest's `metadata.pack`
(a design made from a look keeps its look's) when that pack is installed, else
the show's pack by the Tile names rule (`GraphicsTileNames.ShowPack`: the pack
most guest / lower third rows use, packs with a tile name pair only, ties to the
smaller id); a curated, imported or compatibility look names none. Never a pack
the catalog does not list.

- **Rail (`GraphicsPlayoutService`).** Create sends `motionStyle` when there is
  one (a curated row's body is unchanged). A cue update that changes the motion
  sends `animations` and `motionStyle` together (`null` = none). It is sent under
  `whole` too; the core ignores it there. Update on air sends Program's
  `motionStyle` back unchanged.
- **Styled rows read in/out none (review carry T9-c1).** The shell compares its
  motion through `GraphicsMotionStyleChoice.SameMotion`: a styled report matches
  a sent `own` motion with the same style, layers and speed, whatever in/out was
  sent, so a styled row never reads as changed for ever. A different
  `motionStyle` from Program's is a design change (Show again), like a template
  version (`DesignDiffers`, Tile names `TileLookChangedOnAir`).
- **Row thumbnails** send the same `motionStyle` as the row's instance, so the key
  equals Program's content hash, but only for a row playing its own motion (no
  row Slide / Fade / Cut): the request has no `animations`.
  `graphics-motion-style-preparing` is a transient refusal, retried with the
  other busy reasons.
- **Private preview.** `GraphicsWorkspaceSession.Preview` stamps the draft's
  `MotionStyle` (show rows from `GraphicsWorkspaceLibrary`), and
  `NativeGraphicsPreview` sends it, so the
  Builder and Designer previews play what Program will. It is never stored with
  a draft or a saved cue. `Preview` is read several times per Designer pointer
  move, so the style is cached on its inputs (template id/version, the catalog
  lists, the show rows) and no manifest is parsed: a Designer scratch keeps its
  installed design's `metadata.pack` (the Designer never edits it). A design
  whose full catalog row has not arrived previews with no style until it does;
  a pack look's summary row already names its pack, so it is styled at once.
- **Cues & automation (Task 13, carry T10-c1).** The Design workspace's own
  commands name the same style through the same session path
  (`GraphicsWorkspaceSession.MotionStyleFor`, also behind `Preview` and
  `DraftMotionStyle`): create, restore / duplicate and the starter graphics send
  `motionStyle` when there is one; Cue and Update on air (`graphics.instance.update`
  with the draft's `animations`) always send it, `null` = none, as the rail does.
- **Slow styles.** A Cue that times out while the row reports
  `motionStyleWarning: "motion-style-slow"` says so on the row ("The graphic's
  pack motion is taking longer than usual to prepare. Retry when ready.")
  instead of the generic "still preparing".
- **Gateway.** `motionStyle` is a known key on create, update and thumbnail: a
  lowercase id or null, else `invalid-motion-style`. The gateway and playlist
  rows accept the whole-graphic easings `expo-out`, `quint-out` and `back-out`
  (a playlist row takes back-out only on a slide, as the core does; the
  gateway leaves that refusal to the core).

### The Mac shell (#1420, Task 11)

`GraphicsMotionStyleChoice.swift` ports the same rule
(`GraphicsPlayout.motionStyle(for:rows:catalog:)`, with `showPack` ported from
`GraphicsTileNames.ShowPack`); `ShellTestsGraphicsPlayout`
`graphics-playout/motion-style-vectors` replays every row of
`motion-style.vectors.json` by name. `GraphicsTemplate` reads the catalog row's
`pack` (id, name), `tileName` and the document's `metadata.pack`;
`GraphicsInstance` reads `motionStyle`, `cueMotionStyle`, `programMotionStyle`,
`motionStylePending` and `motionStyleWarning`. `GraphicsPlayout.ensureCore` sends
`motionStyle` on create and, with `animations`, on a motion-changing cue update
(`null` = none), comparing through the style-aware `sameMotion` (T9-c1). A Cue
that times out on `motion-style-slow` says so. The gateway knows `motionStyle`
on create and update (id or null, else `invalid-motion-style`), and playlist rows
accept `expo-out`, `quint-out` and `back-out` (back-out only on a slide). The Mac
has no row thumbnails, Update on air for designs or private preview yet, so it
sends `motionStyle` nowhere else.

**Pack motion and speed (Task 15, spec 6.5).** `GraphicsPlayout.effectiveMotion`
ports `GraphicsBuilder.EffectiveMotion`, so the Mac sends the same instance
request as Windows for the same row: a row motion (Fade, Cut, Slide) plays
`whole`; else a pack look (`packId`) or a design plays its template's own
authored `animations` under `own`; else the playout default fade. The row's
`motionSpeed` (`GraphicsRow.motionSpeed`, 0.25 to 4 as `ValidSpeed`, else the
row is refused) is sent as `animations.speed` when it is not 1, and
`normalizedMotion` keeps it so a speed change is a change.
`graphics-playout/motion-style-vectors` now also judges every vector's
`animations` (pack rows at 0.5x, 1.5x and 2x and a Slide row at 2x included),
and `graphics-playout/pack-look-plays-its-authored-motion` is the regression
for the old defect (pack looks sent the default fade and no speed).

## One colour field (graphics styles slice 2)

`CvColorField` (`WinUI/Controls/CvColorField.cs`, model in
`MediaCore/Models/GraphicsColorField.cs`) is the only colour control in
Graphics. It replaces the seven entry points listed in spec 2.3 plus the
Palette's own picker:

- the builder COLORS roles and template colour fields;
- the Designer Colour and Fill;
- the Designer stroke, outline and shadow;
- the Cues & automation colour fields;
- the show-starter accent;
- the legacy lower-third designer.

The legacy brand kit is a link to the Palette (slice 1).

- **Inline:** a swatch and a hex box. The hex box accepts `#RGB`, `#RRGGBB`
  and `#RRGGBBAA`; Enter or leaving the box commits. Targets that store opaque
  colours set `AllowAlpha=false` and always write `#RRGGBB`: row appearances,
  the starter accent, 7-character template fields and the legacy designer.
- **Picker (the swatch's flyout):** spectrum, hue and alpha; R, G, B and
  Alpha % fields; a second hex box; the show palette's swatches
  (`CvColorField.PaletteProvider`, set by `OverlaysPage`); and the last 12
  colours (`GraphicsColorRecents`, in memory for the session). Picker edits are
  staged and commit once when the flyout closes. A swatch click commits at once.
- **Tokens:** where a target can link a token, a chip shows `● token` with a
  menu to pick a token or **Detach (keep this colour)**. These targets are the
  Designer Colour and Fill (all brand tokens, now including the palette
  tokens) and the builder roles (their own palette token). Editing a linked
  colour asks **Change for the whole show**, which saves the palette and
  re-cues Preview, or **Detach just this**. Closing the picker without
  choosing keeps the link.
- **Checks (`GraphicsColorChecks`, never blocking):**
  - Text below 4.5:1 against its plate. Hosts pass the plate.
  - Plate-less text: "legibility depends on the video behind it".
  - Saturated red or blue text under 28 px (chroma bleed after 4:2:0).
  - Pure white over a large area, with a **Cap at 235** (`#EBEBEB`, alpha
    kept) fix.
  - Strokes under 2 px.
- **Unchanged:** the Designer's stroke, outline and shadow still apply on
  their Apply buttons.
- **Probe:** the compiled Graphics probe checks that the builder's colour
  fields fit the inspector.
- **Not built:** the Mac `ColorField`.

## Eyedropper (graphics styles slice 3)

In any colour field's picker, **Pick from Program** freezes the Program
thumbnail. This is the bounded BGRA preview, at most 320×180, that the core
already reads back. The picker shows exactly those frozen bytes; click a pixel
and its colour is staged, then committed when the picker closes, like any
other picker edit. Nothing on air changes. There is no OS screen picker and no
input injection.

- **Core:** `colour-sample` with `action` `freeze` | `pick` | `release`.
  - `freeze`: `source` must be `program`.
  - `pick`: normalized `x`/`y` in 0..1, the frozen `frameNumber`, and a
    `requestId`.
  - Implemented by `core/ColourSample.h` and `MediaCore::applyColourSample`.
  - Freeze copies the encoded preview when the preview pump runs, else the
    last frame's preview, and encodes it once.
  - The snapshot's `colourSample` node carries `state`, `revision`,
    `frameNumber`, `width`, `height`, `lastPick` (`requestId`, `x`, `y`, `r`,
    `g`, `b`, `hex`) and `lastError`. While frozen it also carries the frozen
    `bgraBase64`.
  - A pick refuses a different `frameNumber` (`colour-sample-frame-changed`).
- **Shell:** `GraphicsColourSampler` (`IColourSampler`) sends the command and
  trusts only the answering snapshot, correlated by `requestId` and frame.
  `CvColorField.Sampler` is set by `OverlaysPage`. Closing the picker releases
  the frozen copy.
- **Limits:**
  - The thumbnail is at most 320×180, so a pick is one thumbnail pixel
    (nearest-neighbour downscale), not a full-resolution sample.
  - The colour is the compositor's BGRA output. No limited-range check was done
    (spec 4.2).
  - **Pick from source…** is not built: sources have no CPU thumbnail; their
    previews are GPU shared textures.
  - There is no control-API action and no Mac eyedropper.

## Style packs in the Builder (graphics styles slice 11)

Spec: [graphics styles](graphics-styles-color-lower-thirds-spec.md) section 5 and
8 row 11. Pack format, lint and fonts: [graphics-packs.md](graphics-packs.md).
The five steps stay the quick path (November 1 ruling); step 2 becomes the style
strip and a pack look brings the pack knobs. Code: `GraphicsBuilder.Packs.cs`
(pure, unit-tested in `GraphicsBuilderPacksTests`) and
`GraphicsBuilderControl.Packs.cs`.

- **Built-in packs in the catalog.** The production core
  (`main.cpp` → `MediaCore::loadBuiltInGraphicsPacks`) queues one template-worker
  job at startup that lints every folder under `graphicsPacksDirectory()` and
  publishes each passing pack's templates as **built-in** catalog rows with
  `pack: {id, name, genre}` and `builtIn: true`. They never spend the imported
  library's 16 versions or 256 KiB and cannot be removed (`template-built-in`).
  A pack with any lint or loader problem publishes nothing; `templatePacks` in
  the graphics snapshot lists every pack as `ready` or `invalid` with its first
  problem, and the Builder names invalid ones under the cards. Tests and other
  `MediaCore` hosts do not load packs unless they call it.
- **Style strip.** `GraphicsBuilder.PacksFor(kind, state)`: installed packs with
  at least one look of that family, in launch order (News, Sports, Worship,
  Corporate, Esports, Talk, Minimal, then any other genre), labelled by the part
  of the pack name before the colon. **Classic** lists every other look. A look
  chosen elsewhere (a reopened row, the probe) brings its style with it. A new
  lower third starts on the first pack's two-line look.
- **Live thumbnails, never static art.** The Builder lists the catalog with
  `graphics.template.list {includeThumbnails, palette}` where `palette` is the
  resolved show palette (`GraphicsPalette.Resolve()`), keyed on core epoch and
  palette, so a palette change (Palette flyout, "change for the whole show" from
  a colour field) re-lists. The core re-renders every declarative thumbnail in
  the new palette (`renderGraphicsThumbnail(id, definition, palette)`), bumps
  `templateThumbnailPalette.revision` and stamps each thumbnail with the
  `paletteRevision` it was drawn under; a render overtaken by a newer palette is
  dropped. The request never takes the registry mutex once the package worker
  runs (`requestThumbnails` posts the palette to a mailbox the worker applies,
  newest wins), so it is not refused as `template-library-busy` while packs load
  or thumbnails publish; the revision moves when the worker applies it, not when
  the command returns (2026-12-02 flake: the old try-lock refused it under load).
  `GraphicsBuilder.ThumbnailCurrent` decides whether a card is current;
  until it is, the card keeps the old image dimmed and says "Recolouring in your
  show palette…". Compatibility presets ignore the palette.
- **Row thumbnails (core, P2).** `graphics-template-thumbnail {subjectId,
  templateId, templateVersion, fields?, style?, palette?, image?}` needs no
  instance. It resolves the template and refuses exactly like
  `graphics-instance-create`, plus `invalid-thumbnail-subject`. It builds the
  same `Revision` and returns `thumbnailKey`, the lowercase hex of Program's
  `contentHash`. `GraphicsInstanceThumbnails` (passive, thread-safe) queues the
  render (at most 8 outstanding, otherwise `thumbnail-queue-full`) or answers
  `thumbnail-cached`. The template registry's package worker renders the job
  after library thumbnails, off every lock and never on the render thread or
  under coreMutex (`renderGraphicsInstanceThumbnail`, 256×144 max since W5
  Task 5.1, the library thumbnail's raster path). The snapshot's
  `graphics.thumbnails` lists at most 32 subjects (rows `row-<rowId>` and
  people `person-<rowId>-<12 hex>`, opaque strings to the core), newest first, **metadata only** (P2 Task 12): `{subjectId, key,
  state: pending | ready | unavailable | unsupported | budget-refused, reason,
  width, height, pngBytes, revision}`, plus one `graphics.thumbnailsRevision`
  that moves whenever any entry changes. A ready entry's `revision` is its
  picture's (shared by every subject showing it; a new render is a new
  revision). The pixels come only from `graphics-template-thumbnail-fetch`
  (below). The cache holds 48 entries (LRU, never evicting a published
  subject's entry while another can go). Each PNG is capped at 32 KiB (W5;
  16 KiB before): a render over the cap at 256×144 is redrawn at 160×90, then 120×68
  (`GraphicsInstanceThumbnails::renderWithinCap`, PNG is lossless so a smaller
  picture is the only smaller encoding), and one still over the cap publishes
  `unavailable` / `thumbnail-too-large`. The budget is charged the base64 bytes
  the cache holds (`tryRetain`); a refusal caches nothing. Every snapshot and
  sync reply carries the metadata rows: 32 ready max-size thumbnails add
  6,972 bytes and about 75 µs of serialization (native bench
  `WorstCaseSnapshotWithSixteenMaxSizeThumbnailsIsBounded`, bound 8 KB; before Task 12 the
  pixels rode every reply, 352,454 bytes and 8.7 ms). **Pixels:**
  `graphics-template-thumbnail-fetch {keys: [1..16 tokens]}` is a top-level
  request (not a graphics command) that the RPC loop answers without coreMutex
  and without a response-assembly slot: `MediaCore::graphicsThumbnailsUnlocked`
  copies the cached base64 strings (shared leases) under the thumbnail cache's
  own lock, and the reply `{type, thumbnails: [{key, revision, width, height,
  backend, pngBase64}], missing: [keys]}` lists ready keys only; anything else
  (malformed, more than 16, an empty key) is `invalid-thumbnail-fetch`. The
  fetch stays at 16 keys: 16 × base64(32 KiB) = 699,072 bytes of pixels, and
  the whole reply at the cap with 128-character keys serializes to 702,974 bytes,
  bounded below 768 KiB (`static_assert` in `JsonRpcServer.cpp`, native test
  `FetchReplyOfSixteenMaxSizePicturesStaysUnder768KiB`; about 1.4 ms to serialize). Pruning: `graphics-template-thumbnail {retainSubjects: [ids]}`
  (no `subjectId`/`templateId`, at most 32 ids, else `invalid-thumbnail-retain`)
  keeps only those subjects, drops their queued renders and releases cached
  pictures no kept subject shows, answering `thumbnail-subjects-retained`; the
  shell sends it when the snapshot carries a row it no longer shows. Lock order:
  registry mutex, then thumbnails mutex. Library thumbnails stay 320×180 via
  `graphicsThumbnailSize`.
- **Template catalog by revision (finish task F.0).** The core no longer sends the ~184 KB template catalog in every snapshot and
  graphics reply to a client that opts in at the handshake (`graphicsCatalog: "fetch"`). `MediaCoreSupervisor` sends the opt-in only
  in its explicit handshake, and the real core announces itself first (an unsolicited bootstrap `handshake` line the supervisor
  adopts), so in the app today the WinUI shell does **not** opt in and gets the full catalog; the opt-in reaches only a core that
  sends no bootstrap line (the explicit-handshake fallback after `HandshakeRequestTimeoutMs`). A trial's launch handshake (platform
  phase 2) deliberately leaves it out, so trial and licensed run the same catalog mode. With the opt-in, the snapshot then
  carries `templatesRevision`, `templatesByFetch` and a summary row per template (`{templateId, templateVersion, revision,
  tileName?, plateAdmissionBytes?}`). A summary row never says `builtIn: true` (Task 8.2: about 15 B a pack row on every reply): a row
  whose id a ready pack in `templatePacks` lists is built in, and only another version of a pack template's id (an operator import)
  says `builtIn: false`. `GraphicsTemplateCatalogCache.SummaryRow` applies that rule; full rows still carry `builtIn: true`. `GraphicsTemplateCatalogCache` (MediaCore, owned by `MediaCoreBridgeService`) puts the full rows back into
  `NativeGraphicsState.Templates` in `SyncCoreAsync`, before `PublishSnapshot` and before the reply reaches the caller, and consumers that
  need template documents (Designer, Builder, packs, export/import, row fields, thumbnails) read them there. A tile-name row (`tileName` full or compact) also carries `plateAdmissionBytes`: what the preparation cache admits that plate with at its own bounds (`overlayAdmissionBytes`, measured by the core), which the shell's 16 full + 16 compact budget check uses; 0 or absent means unknown, and the key never appears in an exported document. **Existence is the summary (fix I1):** `NativeGraphicsState.TemplateSummary` lists
  every template the core lists in that snapshot (the fetched full row, or a summary-only row with id, version, revision, runtime,
  builtIn, tileName and the pack from `templatePacks`), and "is it installed / built in / a tile-name template / which pack" reads it,
  never `Templates`: the gateway's create check, Cue's installed check, tile names and the default tile-name style. `Templates` is
  published as a whole: rows added since the last complete fill (cold start, respawn, install, pack load) join together once all have
  arrived, so no consumer sees half a pack; `TemplatesComplete` says every listed row is fetched at its current revision. An operator
  Cue never waits for the fetch and never reinstalls a template the summary lists: it uses the show's pin (or a compatibility preset's
  known shape) and the core validates; with neither it says "Graphics are still loading. Try again in a moment." P5 export, import
  preview and import apply wait up to 2 s for `TemplatesComplete`, then refuse with that same sentence, never "template gone", a
  silent pin copy or a false "needs pack". Rows whose summary revision moved are fetched with `graphics-template-catalog-fetch` (8 per request, see
  `volt-native-instances.md`) on a background loop that never sends while an operator command is waiting or in flight
  (`MediaCoreSyncScheduler.CommandActive`); operator commands never wait for it. A moved row keeps its previous full row until the new
  one arrives; a row never fetched yet (cold start, new epoch, a fresh install) stays out of `Templates` until its whole added set
  arrives, never shown without its fields and layers; a row the summary drops is gone at once. Arrival triggers one immediate poll so the rows show without waiting for
  the timer (once per fill, not per page). A failed fetch is logged to `media-core.log`, then retried after 1, 4 and 16 s and every
  16 s after that. A new core epoch, or the core stopping, drops the cache and cancels any retry wait. The **Mac shell does not opt in** and still reads the full catalog from every snapshot (option (b)
  of F.0; the Swift catalog readers and their scripted-core tests were left untouched). The control API's raw `native.graphics`
  observation shows the summary rows for an opted-in core.
- **Row thumbnails (shell, P2).** `GraphicsRowThumbnails` (MediaCore) asks for each playlist row's picture and
  `GraphicsThumbnailImageCache` (WinUI, 32 `BitmapImage`s, UI thread only) turns the PNG into a bitmap. The rail and Manage
  rows carry a fixed 64x36 box (F-key badge, thumbnail, name); the `Image` inside it is written in place and only when the
  row's thumbnail key changes (never a rebuilt card or list; no layout jump). Pixels (P2 Task 12): the snapshot carries only
  metadata; when `thumbnailsRevision` moves and a shown row's accepted key is `ready` with a revision the shell has not decoded,
  the background loop fetches the PNGs (`GraphicsCommandGateway.FetchThumbnailsAsync`, batches of at most 16 distinct keys per call (32 pictures take two), on
  the same cosmetic lane as the render request: it yields to an operator command with `thumbnail-yielded` and an operator
  command never sees it). Decoded pictures are cached by key and revision, so rows sharing a look are fetched and decoded once.
  A key the fetch does not return, or whose PNG fails its header check, keeps the placeholder until the core publishes a new
  revision (no re-fetch storm); a busy fetch uses the same 1 s / 4 s / 16 s backoff, parks, logs once and is re-armed by a new
  epoch or the library becoming ready; a fetch that timed out or failed in transit (`thumbnail-fetch-failed: ...`) is the same kind of retry and keeps the picture on screen meanwhile (it is never written down as "no picture for this revision"). A new epoch drops the cached pictures (the new core numbers revisions afresh). Request: `graphics.template.thumbnail`
  through the gateway with `subjectId = "row-" + rowId`, the row's template, the same fields Show would send (Sources text,
  mappings, row values, for a Guest row its first routed entry, for a names list its first line), `style` for a compatibility
  look and the resolved `palette` for a declarative one, `image` when set. A **Tile names** row (P4 Task 9) thumbnails its full tile
  name template (its own, or its pack's pair, ruling 9) with the first plate's name (`FirstTilePlate`), else the sample name "Ada Otieno":
  one representative picture, not one per person, because a plate's content hash includes its compact copy and would never match what
  Program draws. No request for Web page, Caption, a row with no template yet, or a template this core has not installed: those rows keep an
  empty box (a short WEB / CC / TILES label for the first two and Tile names until its picture is ready). **Per row and per person (W5 Task 5.2):** a Guest row thumbnails `ProgramSubject` when that entry belongs to the row (else its first routed entry, else the row itself), the entry that lower-third shortcuts and `graphics.playIn` without a source use, so a rename of the Program subject is a new key. `RequestPeople` asks for one picture per person on air, subject `person-<rowId>-<first 12 hex of sha256(sourceId)>`, body = the row design with that person's name and title (a Tile names row sends its full plate); `PersonBytes(rowId, sourceId)` and `PersonThumbnailChanged` mirror `Bytes`/`ThumbnailChanged`, and people who leave are pruned. Rows and people share the decoded-picture cache by key, so equal pictures are fetched once; `retainSubjects` names both (at most 32). `IsSample(rowId)` is true for a Tile names row drawn with the sample name because nobody is named; the rail labels it "Sample". Rules: the request is debounced 300 ms and runs on a background loop, so no UI call waits on the
  core; a body the core accepted is never re-sent (fields are sorted, so order cannot make a new key); at most 16 rows
  are asked (the core carries 32 subjects: those 16 rows plus up to 16 people, `MaxPeople`); a new `coreEpoch` forgets accepted bodies and every refusal and re-asks every row once;
  rows that leave the list (or lose their template) are pruned from the core's snapshot with `retainSubjects`. Busy refusals
  (`template-library-busy`, `graphics-command-overloaded`, `thumbnail-queue-full`, `thumbnail-yielded`; final review I5) are
  never remembered as refused: the body is re-sent after 1 s, 4 s and 16 s (`TransientBackoff`, a real wait on the background
  loop that new work cuts short), then parked and logged once; a parked body is re-armed once when the core reports a new epoch
  or its template library becomes ready (an install or pack job finishing, or the template or pack count changing), so rows
  9-16 refused as queue-full while the built-in packs load on a cold start still get their picture. Permanent refusals (budget,
  unavailable, unsupported, invalid, template not installed) are not re-asked until the row's content changes or the core
  restarts. Tests drive the backoff with an injected delay and clock. A refusal is logged once in `launch.log` as
  `graphics: no thumbnail for row '<id>': <reason>`, drops the row's
  old picture (it is no longer that content) and leaves the placeholder; nothing is drawn that the core did not render. The
  shell shows the PNG of the key the core accepted and nothing else: an entry with another key, a `pending`,
  `unavailable` or `budget-refused` entry, or a PNG whose header disagrees with its size shows no picture. It fetches and
  decodes once per key and revision and keeps the decoded picture when the core drops the entry from its carried 32. Probe checks:
  `rail-row-shows-core-thumbnail`, `manage-row-shows-core-thumbnail` (a probe fixture stands in for the core and its
  pictures are synthetic mock-ups, not renders).
- **Colours by role.** A pack look shows one `CvColorField` per palette colour
  role it draws with (`GraphicsBuilder.ColourRoles`: its `brandTokens` plus every
  `{"token": ...}` in its layers, labelled Plate, Second plate, Accent, Surface,
  Name text, Second line text, Title text, Tag text, Team A/B). Linked to the
  token; editing asks whole show (writes the palette) or detach (a row override),
  exactly as slice 2. **Use show palette** clears overrides.
- **Position, safe area, size.** Position **Left / Centre / Right** and Size
  **S / M / L** (0.85 / 1 / 1.15) replace the nine anchors and the scale slider.
  `PlaceInSafeArea` puts a lower third on the band's bottom edge (y 1000;
  band y 820–1000) at the graphics-safe left or right edge (x 96 / 1824) or
  centred; other families keep their default row and take the safe edge. With
  **Safe area 90 %** on (default) the scaled box is kept inside graphics-safe
  (x 96–1824, y 54–1026; scale shrinks first if it cannot fit); a drag that
  leaves it is pulled back when the drag ends, and Save clamps the stored
  placement. Full-width bars (bounds 1920 wide: the News ticker and title) run
  edge to edge by design and are never snapped. Placement follows the compositor rule (the anchor point of the box
  sits at the frame's anchor point plus x, y).
- **Motion and speed (#1420 Task 13, spec 6.5).** Whenever the graphic plays a
  pack's motion style (`GraphicsWorkspaceSession.DraftMotionStyle`, the same
  `GraphicsMotionStyleChoice.For` answer the rail sends: a pack look, or a design
  that plays its look's or the show's pack), the Motion list starts with
  **"<Pack> motion"**, named for the pack (`GraphicsBuilder.PackMotionLabel`, e.g.
  "Studio Hour motion"). It is the default: the row's `motion` stays null and the
  instance plays the pack's layered style, `layers: "own"`. Then Fade
  (`GraphicsBuilder.PackFade`), Cut and the four slides (`GraphicsBuilder.MotionChoices`).
  Tooltip: "Plays the <Pack> style's choreography. Fade, Cut and Slide replace it
  for this graphic." **The design rule:** Fade, Cut and Slide are explicit choices
  and always play `whole` (they flatten the layer choreography), at every speed;
  only "<Pack> motion" plays the style. **Speed** is 0.5× / 0.75× / 1.0× / 1.5× / 2.0×
  and applies to "<Pack> motion" too, saved as the row's `motionSpeed` (omitted
  at 1) and sent as the core's `animations.speed`
  ([native instances](volt-native-instances.md)). A graphic with no pack style
  (a curated or classic look, a blank design in a show with no pack) keeps the
  classic list (Fade (default), Cut, slides; Quick / Normal / Slow). The list is
  swapped only when the pack's name changes (a design's style can arrive with its
  full catalog row after it opened), and the operator's choice is carried across
  the swap. A row's own motion is kept exactly while its preset stays picked
  (`GraphicsBuilder.PackListMotion`): a design row saved from the classic list
  with a Quick slide keeps its 150 ms when re-saved from the pack list. `GraphicsBuilder.EffectiveMotion` is shared by playout and the Builder
  preview, so Play in shows what Show will play.
- **Optional elements.** Second line and Tag switch to the sibling look in the
  same pack (`GraphicsBuilder.Sibling`: one-line, two-line, name + tag lower
  thirds; a tag rides with the second line), carrying every typed text field
  across (`CarryFields`). Logo stays the existing logo slot for looks that have
  one. Choose **Shape & layers** to edit the graphic itself.
- **Private preview.** Play in / Play out / Loop set the draft's animations to
  `EffectiveMotion` and use the existing private preview play
  (`GraphicsWorkspaceSession.PlayPreview`, the Designer's lease); nothing is
  created in the core.
- **Variants.** **+ Add speaker** appends the name, title (and tag, in a `tag`
  column) typed above as one more line of the row's names list (#1079): one
  design, one row, the hotkey steps through the speakers. The speakers show
  under the list.
- **Layout qualification.** The compiled Graphics probe adds two News-shaped
  pack looks to its fixture and checks, at 1360×768, 1600×900 and 1080p: News
  selected with its 2 cards, preview at least 630 / 840 / 950 px wide, 5 colour
  roles inside the inspector, Position / Size / Safe area, optional elements,
  "News: Signal motion" as the Motion default, Add speaker, and Play in / Play out / Loop / Save to show /
  Save & Cue on the captured page (`graphics-builder-pack-*.png`). It renders no
  native pixels (the probe has no core), so its cards say "preparing".
- **Not done here.** The Mac Builder (slice 13, blocked on the Metal private
  preview); pack default palettes as a third resolution layer (the show palette
  always carries every required token); a per-pack "apply this pack's palette".

## Local data crawls

From Graphics → Design, select **Data crawl…** and open a local CSV or JSON file.
Choose a text column, review the items in file order and set the speed, gap,
direction and playback mode. The crawl takes up to 64 nonempty single-line items
and fits the existing 4 KiB graphics field limit. The Designer exposes the crawl's
settings, text styling and window geometry. Save to playlist when ready.

On the Studio rail, use **Cue** and Take, or use **Show** directly. A Cue pins
its data and runs on its own clock. Program starts from the edge on Take. Select
the on-air row to pause, resume or restart it. **Hide** is available throughout,
including after a single pass finishes.

**Load CSV / JSON…** stages a new revision. The inspector shows its item count
and first items. **Publish data** selects it for the
next Cue or Show. A playing loop adopts prepared data at its next boundary.
A paused loop holds its current picture until it resumes and reaches a boundary.
A single pass keeps its original list through Restart. Enable **Live follow local
reloads** on a row to publish future successful reloads automatically. The
inspector shows loaded, selected, Program and pending revisions. Failed
preparation leaves the accepted Program list playing.

Preparation budget (W6 fix round 1): the crawl atlas is admitted to the shared 256 MiB overlay preparation cache with a bound
(`overlayAdmissionBytes`) that counts the items the crawl holds, not the 64-item maximum. Before the fix, a short crawl on a
3840x2160 canvas asked for the whole 256 MiB. The cache worker refuses any job that does not fit beside the resident graphics,
so with any other graphic prepared (Tile names plates are on by default) the crawl stayed "Graphics preparation pending" forever.
Native test: `D3D11OverlayRaster.DataCrawlPreparesOnA4KCanvas`.

A crawl whose bound is at or above the whole 256 MiB budget can never be admitted beside a resident graphic (W6 ruling I5); a crawl
near 64 long items on a 4K canvas is one. Its preparation fails at once with the core code `crawl-exceeds-preparation-space:N:MiB`.
`GraphicsCoreReasons.Describe` words it as "This crawl is too long for a 4K canvas: N items need X MiB of the 256 MiB preparation
space. Shorten it or use a 1080p canvas." Show and Cue refuse with those words straight away and never answer "still preparing".
Any failed cue preparation now refuses at once with its plain reason (`GraphicsPlayoutService.PreparationFailure`). The Designer's
private preview of such a crawl fails at once too (the raster refuses it), but the Designer has no channel that shows a
preparation reason yet, so it shows no picture rather than the words. Native test:
`D3D11OverlayRaster.CrawlBeyondThePreparationBudgetFailsAtOnceWithItsReason`. The Metal raster (CoreTextOverlayRaster) does not
have this check yet (docs/BACKLOG.md). Tiling the strip would remove the limit and is not built.

A crawl already on Program never stops drawing because of this check (final review I3; Program changes only through an operator
action). When a resize, an output-resolution change or a re-prepare asks an on-air crawl for more than the budget, the raster keeps
drawing the prepared picture it has, reports `failed` for the new size, and the warning is the refusal followed by "Retaining the
accepted raster." (the same retaining path as a failed scale). Only a crawl with nothing prepared yet is refused outright. The check
compares the whole charge the request would make: an image crawl is charged its atlas plus 128 MiB, so one whose atlas fits but
whose atlas plus image does not is refused at once instead of waiting forever. The refusal text is built once per (items, bytes,
retained) and reused on every frame the refusal holds, so the render thread does not allocate or format it per frame. Native tests:
`D3D11OverlayRaster.AnOnAirCrawlResizedBeyondTheBudgetKeepsItsPictureAndRefusesLoudly` (prepared at 1080p, re-planned at 4K: the
old picture stays drawn for 120 frames, the warning object stays the same, nothing is queued) and
`D3D11OverlayRaster.AnImageCrawlIsRefusedOnItsWholeCharge`.

## Remote graphics feeds

### Custom APIs

In **Remote feeds…**, choose **Custom API (pull)** for an HTTPS GET or
**Custom API (push)** for a WSS producer. New feeds start disabled. Both
require a public port 443 endpoint and a stable row key. Custom endpoints
refuse redirects, URL credentials, query strings and fragments.

For a pull feed, leave **Rows JSON Pointer** blank for a top-level array,
or enter a path such as `/data/results`. Enter optional column mappings
one per line, for example `team = /team/name`. Paths use JSON Pointer,
including `~1` for a literal slash and `~0` for a literal tilde. The mapping
preview shows values from the last accepted revision. Save and refresh
to preview a new mapping before creating a table or crawl.

For a push feed, the producer sends complete JSON text snapshots containing
`schemaVersion` (1), a monotonically increasing `sequence`, and `rows`.
The last accepted sequence is saved with the dataset. An identical replay
confirms freshness, older data is ignored, and a sequence with conflicting
data is rejected. A producer should repeat its current snapshot at least
every 10 seconds. Four push feeds may be enabled in a show. the rail displays
read, validated, accepted, loaded, published, and Program progress.
**Reconnect now** uses the five-second connection floor. No accepted check
for 30 seconds marks a feed stale, and 60 seconds on an idle connection
triggers a retry.

Custom endpoints can use an optional bearer token. Windows DPAPI protects
the local credential, and the graphics document saves only its reference.
Editing the endpoint clears the old binding. If a copied show needs
authorization on this computer, enter a new token. The last accepted
dataset and Program content remain available while a feed is unavailable.

On the rail, use **Publish data** to apply a staged revision or opt the row
into **Live follow feed updates**. A cued revision stays pinned through Take.
Looping crawls adopt prepared content at their loop boundary, and single-pass
crawls use the next published revision on their next Show or Cue.

### Published Sheets, RSS and flat JSON

Open **Graphics → Design → Remote feeds…**. Add a published Google Sheets CSV
tab, an RSS 2.0 feed or an HTTPS JSON endpoint returning a flat array of objects.
For Sheets, publish only a dedicated tab containing public data and use the CSV
link for that tab. Select a stable ID column for Sheets and JSON. RSS uses item
GUIDs or links. The initial RSS and JSON paths use public URLs without query
parameters.

Feed polling starts off. Save the configuration, enable polling and use
**Refresh now** when you want an early check. It respects the five-second
minimum between requests. The default interval is 15 seconds. The settings
dialog shows available columns and their types once a valid dataset lands.
Use **Create table…** or **Create crawl…** to bind that feed to a design.

Manage shows feed health, last successful check, accepted data age and loaded,
published and Program revisions. **Publish data** is manual by default. Enable
**Live follow feed updates** on a row to publish successful changes automatically.
Tables and crawls use their existing native preparation and publication rules.
An invalid or unavailable feed retains the last accepted data and Program
content. Disabling polling keeps the saved dataset available for the next show.

## Social review

In **Graphics → Manage → Social review**, enter the 11-character video ID
of one public YouTube livestream and a YouTube Data API key restricted to
that API. Connect explicitly. The console stores the key locally with Windows
data protection. **Clear local data** disconnects and removes the saved key and
review session from this workstation.

Select a message and read its author and text in the private review panel.
**Approve** makes that version eligible. **Show approved** is the separate
action that puts it on Program. Use **Reject** to keep an item out, **Withdraw**
to remove a reviewed item from eligibility, or **Hide social graphic** to take
the current card off air. The native card expires after 15 seconds. Provider
edits need a fresh review. Deletion, retraction, bans and disconnect clear the
affected eligibility and retire the card. Reconnect starts with fresh decisions.

The social queue is session-only. The card uses the native graphics renderer.
Ordinary Take, Shot Layouts, playlist hotkeys and generic graphics commands
cannot put a social message on air. Each social item uses individual review
and an explicit Show.

## Designs (Graphics Designer slice 1)

A **design** is a graphic the operator authored, stored in the show's graphics
document (`GraphicsShowDocument.Designs`, schema 3; a v2 file loads with none and
is kept as `<name>.v2.bak` on the first v3 save). It survives restarts and
belongs to that show. Spec: [2026-11-01-graphics-designer-phase2-design.md](../superpowers/specs/2026-11-01-graphics-designer-phase2-design.md).

- **Your designs** (a bar under the builder's header) lists the show's designs
  (at most 32). Click a design to select it; **Open design** (or double-click the
  design) installs the design's current
  version if the core lacks it and opens it in the **Designer** as the
  workspace's *private draft*. **Duplicate** makes a new design (new id, same
  definition, "<name> copy"). **Delete** asks first and is refused while a
  playlist row uses the design ("Used by: <row names>") and while the design is
  open in the editor ("Open another design or look first"); otherwise it removes
  the design, its template pins and every installed version no saved cue or live
  instance uses. Duplicate and Delete work while the core is down (Delete then
  skips the native tidy; a restarted core starts without the design).
- **New design** opens on **Blank graphic**, with Lower third selected. Title, Bug or corner, and Full screen use the other seeds in `contracts/graphics-seeds`. **From a look** searches installed templates and personal designs by name or pack. Enter a name (1–80 characters) and choose **Create design**. Changing starting points keeps a name the operator has typed. A refusal keeps the dialog open with the reason.
- **Variables** (mockup D3, the Designer inspector's Variables tab): each
  variable with its kind, limit and **Used by** (the layers bound to it); add
  (Text with max length, Number, Colour, On/off, Image), rename (every binding
  follows), delete (refused while a layer uses it), max length, sample value and
  **If empty: hide its layer / show the sample**. **Apply** with a new sample
  value also sets the draft's value while that value still equals the previous
  sample (always true for a just-added variable, whose value starts empty), so
  the Typical preview shows the line and Save to playlist carries it to the
  row. A value typed elsewhere (the builder form) is kept. Native limits stay: 32
  variables, ids `[a-z][a-z0-9-]{0,63}`. Edits change the private draft only
  (the template scratch plus draft values kept in step, since the core refuses
  unknown or missing fields). The Designer's **Shows** and **Image…** lists offer
  the edited variables, so a new variable can be bound before saving.
- **Save** (Save design) and **Save to playlist · F-key** sit in the Designer's
  header, with its status line; editing is paused while a save runs. **Save design** installs the edited manifest as the design's next template
  version (`design-<slug>-<6 hex>`, never a built-in id), stores it as the
  design's definition, removes superseded versions nothing references, and
  re-opens the draft on the new version. Saving a look that is not a design
  first makes it a new design "<look> copy". The values typed into the draft,
  its style, position and motion carry onto the re-opened version as its new
  baseline (Undo right after Save does not revert them), and remembered drafts
  of the design's older versions are forgotten so they never hold an old (even
  once on-air) version against eviction. **Save to
  playlist** saves, then adds (or re-pins) one playlist row for the design on
  the next free F-key, carrying those values; the version the row pinned before
  is uninstalled when nothing else uses it.
- **Native library slots**: the core holds 16 definitions, 6 of them the curated
  templates (the 3 compatibility looks `compact-solid`, `minimal-accent` and
  `broadcast` are outside the registry), so designs share 10 slots. A design
  version is installed when it is created or opened; moving the editor to
  another design or look uninstalls the previous design's versions nothing
  references (unless its draft holds unsaved template edits). The draft's typed
  values, style, position and motion are remembered without holding a slot and
  come back when the design is opened again (a core restart clears them). When
  an install meets a full library, every installed design version that is not
  referenced (playlist row, saved cue, Studio lower third, live instance), not
  the open draft and holds no unsaved edits is removed and the install retried
  once. The design lifecycle and the playlist's pin reinstall (Show / To
  Preview of a row whose design is not installed) share this one evictor
  (`GraphicsDesignEviction`). Only then is "The graphics library is full.
  Delete designs you no longer use, or remove graphics from the playlist." shown.
- **Template pins**: every graphics-document save keeps only the pins a playlist
  row (template or image), a saved cue (draft or image) or the Studio lower
  third still references (`GraphicsWorkspaceLibrary.ReferencedTemplates`), so
  repeated Save to playlist never reaches the 16-pin document limit.
- **Core restart**: designs nobody uses stay uninstalled (the native registry
  holds 16 definitions incl. the 6 curated templates). On a new core generation
  the shell reinstalls the design versions that playlist rows, saved cues and the
  Studio lower third pin
  (`EnsureInstalledForPlaylistAsync`, armed from `OnBridgeProfileChanged` and run
  once per new core epoch when its graphics state arrives; `GraphicsDesignResync`).
  `OnBridgeProfileChanged` also fires on the first handshake, so the graphics
  document now loads at app launch even if the Graphics tab is never opened.

One `GraphicsDesignService` (MediaCore) owns the lifecycle and one
`GraphicsDesignWorkflow` (MediaCore, unit-tested) the operator steps: open =
install + browse as the private draft; Save on a look creates the copy, moves the
draft (with its edits) onto it and then saves, so a failed save is retried into
the same copy; a stored design is reported as stored even if the editor was busy;
`PlaylistRow` re-pins the design's existing row or takes the next free F-key. The
ViewModel seam is `StudioViewModel.GraphicsDesigns.cs`; the UI is `GraphicsBuilderControl` (Your
designs), `GraphicsDesignStartDialog`, `GraphicsVariablesPanel` and
`GraphicsDesignerControl` (Save / Save to playlist). The builder's
logo picker offers PNG and JPEG only; SVG returns with rasterised import
(slice 4).

**Layer structure edits (slice 2).**
`GraphicsTemplateEditor.Structure.cs` holds the pure edits the Designer's layers panel
calls: `SetLabel` (layer name = `metadata.label`, 1–64 characters; allowed on locked
layers), `SetVisible` (hide = native `"visible": false`, show removes it; allowed on locked
layers; refused when a variable drives visibility), `MoveTo` (reorder or reparent; front
index 0 = frontmost; a parent change keeps the canvas position and grows a free-layout
group to fit inside its padding, never past its parent's origin), `Group` / `Ungroup` (positions, flow steps,
opacity and hidden state carried over; refused when a variable-driven opacity or visibility cannot be), `AddLayer` (text / shape / clock, readable ids `text-1`…, brand tokens; clocks only
in clock and countdown designs) and `AddImage` (an image variable, a declared asset or a
new optional image variable); `Duplicate` names the copy "… copy". Every edit keeps the
native limits (64 layers, nesting 8, literal x/y 0–8192) and keeps required variables on a layer. Names and
locks are shell-only metadata; native round-trips them untouched, pinned by the
`designer-structure` fixture (`GraphicsTemplate.HiddenGroupDrawsNoChildrenAndKeepsEditorMetadata`).

## The Designer (Graphics Designer slice 2)

The Designer is where a design's layers are edited (mockup D1). It opens from
**Shape & layers** beside the preview, **Open design** / double-click under Your designs, New
design, and the "Open in Design" button on a design's row. A design that is
already the private draft is shown as is (unsaved edits kept, no core needed);
one open runs at a time ("Graphics is busy. Try Open design again in a
moment."). When the "Open in Design" button cannot open the design, the builder
opens the row instead and its design status says why. It replaces the old
workspace's layer pane. Everything you do here edits the private draft;
nothing reaches Preview or Program until you Show or Cue the row on the Studio rail.

To widen a question card, change **Width** under **Graphic size (px)** or turn on **Edit frame** and drag the side handle in the preview. Drag the horizontal handle or set **Height** for another line. The card and question box grow around the placement anchor, keeping their margins and type size. The corner handle changes on-air scale. Turn **Edit frame** off to select individual layers again.

A text layer bound to a variable has an **Edit sample text** action. It opens that variable and focuses its sample. **Apply** updates the draft. **Ctrl+S** saves the design. With focus on the canvas, **Ctrl+D** duplicates the selected layer, **Delete** removes it, and **Ctrl+Z** undoes the last change.

**Header.** `LOWER THIRD · DRAFT` and the design name; **← Your designs** (back
to the builder; unsaved edits stay in the draft); **Undo**; **Save** ("Save as
new design" when the draft is a look, not a design); **Save to playlist · F6**
(the key it will use: the design's existing row's key, else the next free one);
and a two-line status (full text in its tooltip). Editing is paused while a save
runs; afterwards the inspector stays on the tab you were on, with the same layer
selected (when the saved version still has it).

**Use for Zoom lower thirds** (lower-third designs only) saves the design and puts
it on the playlist's **first Guest row**, the row that
lower-third hotkeys and automation always use (a later Guest row is never used
for them). The row keeps its name, hotkey, "Hides after" and Sources link; a
Guest row is added when the playlist has none. After further edits, **Save to
playlist** re-pins that same row, so the Zoom lower thirds follow the design.

**Layers panel (left).** One row per layer, front to back: "Top of the list is
in front. Drag to reorder, double-click to rename." Each row shows the layer's
name and what it shows (`{name}` for a variable, or its kind).

- **Eye** hides or shows the layer. **A hidden layer is hidden on air too**:
  the hide is saved in the design (native `"visible": false`), not just in the
  editor. A layer whose visibility a variable drives cannot be hidden here (the
  eye is disabled and says why).
- **Lock**: a locked layer cannot be moved, resized, edited in the inspector or
  dragged elsewhere; it can still be renamed and hidden.
- **Rename**: double-click, type, Enter (Esc or clicking away cancels).
- **Drag** a row onto the upper or lower half of another to put it before or
  after it, onto the middle of a group to put it inside, or to the end of the
  list to send it to the back. A layer moved into a group may shift so it fits
  inside the group; the status then says "Moved to fit inside the group."
- **Duplicate** (the copy goes just in front, named "… copy"), **Delete** (Undo
  brings it back), **Group** (wraps the selected layer in a new group) and
  **Ungroup** (replaces the selected group with its layers; positions are kept).
- **Add**: **Text**, **Shape**, **Image…** (an image variable, an image already
  in the design, or a new image variable chosen when the graphic is used) and
  **Clock** (only in clock and countdown designs; elsewhere the button says
  "Clocks tick in clock and countdown designs. Start one from the Clock look.").
  The new layer is selected. A new text layer goes 8 px under the lowest text
  layer (same x and width) when it fits inside the graphic's bounds; otherwise
  (the Lower third blank: 168 px tall, its title line ends at 136) it lands at
  40,40 over the other lines. Drag it into place (snapping helps) and shrink the
  name and title lines to make room: the graphic is drawn at its bounds, so
  anything below them is cut off.

**Canvas (centre).** The native preview of the draft. Click a layer to select
it, drag to move it, drag its corner to resize it. The private canvas holds the last
native frame during preparation and shows completed edits while you drag. Cue
and Program keep their accepted revisions. Moves and edge resizes
**snap** to the safe area and the centre lines (within 8 px), and the guide is
drawn while they hold; **hold Ctrl to place freely**. Resizes that keep the
aspect ratio (image layers, or Shift held), scaling the whole graphic, and
keyboard nudges do not snap.

**Live canvas cadence (perf/designer-live-preview).** The canvas is the core's
own render of the draft (same renderer and prepare path as air), so it must
follow the pointer without a second renderer in the shell. The path is a
latest-value mailbox end to end; nothing queues stale revisions:

- Shell: `GradePreviewCoordinator` sends an edit as soon as no command is in
  flight and 16 ms have passed since the last send; newer edits replace the
  pending draft. No wait for a native frame. An unchanged draft renews its
  lease every 500 ms and the timer sleeps in between.
  `ColorGradeEditorViewModel.ObserveNativePreview` accepts forward progress only.
- Core: `GradePreviewController` keeps one authored revision in the render
  pipeline (private template compile, overlay raster, render, decoupled export).
  Newer drafts wait unprepared in one slot (`next`, newest wins). The RPC
  resource pump (every ~8 ms, under its opportunistic core lock, never the
  render thread) publishes a revision that settled on the worker (`observe`)
  and admits the waiting draft (`promote`); a set-grade-preview that finds
  nothing in flight admits directly. A revision not settled within 500 ms is
  replaced anyway. While a revision is in flight the controller submits every
  render tick; a settled canvas idles at 100 ms (33 ms while playing).
- Worker: a grade-preview result that is still `preparing` sets `retrySoon`,
  and `MonitorRenderWorker` re-runs the same request every 2 ms (at most 120
  times) instead of waiting a render tick per asynchronous hop.
- Designer chrome: mid-drag, `RefreshAll` only refreshes the selected layer's
  inspector numbers; rows, motion bars and the motion panel (keyed on the
  document hash, which every move changes) rebuild once when the drag ends.

Measure it with the headless probe `CoreVideoPro.WinUI.exe
--verify-designer-preview <corevideo-native.exe> <report.json>`: it owns its own
core, opens two corporate-clarity lower thirds (plain and glass) in the real
workspace session and drives a 120 Hz, 2 s `SetLayerNumbers` drag through the
real editor and coordinator. "Frame" = the shell received a ready native texture;
on-screen presentation (one vsync later at most) is not measured. The core also
reports `gradePreview.authoring` in the snapshot (admitted / ready / coalesced
revisions, admitted-to-ready p50/p95/max, last prepare and compile ms) and a
`timing` object on each authored observation. Numbers on the owner's box,
2026-11-28, Release core:

| | frames/s during drag | edit to frame p50 / p95 | core admitted to ready p50 |
|---|---|---|---|
| Before, plain | 2.0 | 397 / 630 ms | 385 ms |
| Before, glass | 2.0 | 398 / 607 ms | 371 ms |
| After, plain | 44.5-46.5 | 34-35 / 49-51 ms | 18 ms |
| After, glass | 59-60 | 26-27 / 35-37 ms | 17 ms |

Draft preparation on the command path is ~0.1 ms and the worker's render pass
~0.2 ms; what remains is the asynchronous compile and raster of the whole
graphic per revision (per-layer caching and delta edits are the next steps).

**Handles, undo and typing (perf/designer-handles).** Patterns studied from OBS
(patterns only, no code): handles drawn at pointer rate and held until the
compositor shows the edit, and undo taken at press and release, not per move.

- *Selection outline* (`GraphicsHandleHold`, `GraphicsAuthoringCanvas`). During a
  drag the outline is the pointer's rectangle, snapping included. Otherwise it is
  the canvas's *reference* native layout, moved and resized by how far the
  draft's own x / y / width / height differ from the document that layout
  described. So after a release, a nudge, an inspector number or an Undo, the
  outline is at the draft's position at once: it never trails the pointer and
  never snaps back. A newer validated layout becomes the reference only when no
  gesture runs and the private preview shows the newest revision sent
  (`ColorGradeEditorViewModel.DisplayedGraphicsRevision` ≥ `Revision`, fed by
  `ObservePreview`). A layout that arrives before its frame, or a late frame for
  an older revision (the editor accepts forward progress only), moves nothing.
  If the pixels stay behind for 120 ms outside a gesture, the outline turns
  dashed and the corner handle dims until they catch up. Snap guides show only
  during a drag. Whole-graphic moves and scales draw from the draft's placement,
  which is always current.
- *One undo step per gesture.* A pointer drag already was one step (BeginGesture
  at press, EndGesture at release). A held arrow key is now one step too: the
  burst opens on the first arrow press and closes when the last arrow is
  released, focus leaves the canvas, or Escape cancels it (restoring the state
  before the burst). Mid-gesture, the Designer refreshes only the inspector
  numbers; rows and motion rebuild once at the end (`GestureEnded`).
- *Typing.* Each keystroke in a text layer's **Fixed text** box previews at once
  through `GraphicsWorkspaceSession.PreviewWithTemplateEdit` (no draft edit, no
  undo step, no Changed fan-out), sent through the coordinator's newest-wins
  mailbox with the last frame held. The text is committed by the box's own
  commit (same validation as before) as one undo step when a word ends, after
  500 ms without typing (`GraphicsTypingUndo`), and at Enter, focus loss, a layer
  change or a save, as before. A text the commit would refuse (fixed text on the
  only layer showing a required variable) is not previewed either. The Cues &
  automation inspector's text fields (`GraphicsTextFieldBinding`) keep editing
  the draft per keystroke, and their focus-long gesture is now cut into one undo
  step per word or pause.
- *Hidden surfaces* (`GraphicsHiddenRefresh`). The builder and the Cues &
  automation workspace share the session with the Designer. While collapsed and
  not holding the preview lease, they skip their session refreshes and refresh
  once when shown. Before this they rebuilt cards, forms and inspectors on every
  pointer move: about 3.5 of the 4 ms a move cost in the shell. The builder's
  safe-area clamp still runs, because it edits the draft.

Shell time per pointer move is measured by the graphics layout probe
(`--verify-graphics-workspace`, a 241-move drag of the seed's accent layer
through the real canvas and every session subscriber, no core):

| Shell ms per move (3 runs) | p50 | p95 |
|---|---|---|
| Before | 3.7-4.1 | 5.1-7.7 |
| After | 0.38-0.48 | 0.63-0.74 |

What remains per move is the Designer's inspector refresh (~0.2 ms) and
`SetLayerNumbers` itself (~0.16 ms, which re-parses and re-hashes the document).
Typing, measured by `--verify-designer-preview` (21 keystrokes at 8 per second,
same box, Release core): every keystroke produced its own native frame, with
keystroke to frame p50 16-31 ms and p95 26-38 ms over two runs of two templates
(the plain lower third first gets a text layer added, as its only text layer
shows a required variable). Before this change the canvas
did not show typed text until Enter or focus loss.

**Primitive raster cache (perf/designer-layer-cache, step 3).** Measured first
(`timing.compileMs` / `timing.rasterMs` on each authored observation, read by
the probe): the private compile is 0.5-2 ms; the raster was 9 ms for the plain
corporate-clarity lower third, 6.5 ms of it the plate's 24 px shape shadow,
and 2.5-3 ms for the glass one. What changed, all byte-identical to the
uncached raster:

- `compositor/PrimitiveRasterCache.h`: the overlay raster (`CompositorOverlayRaster`,
  shared by Program and the private preview) keeps the pixels of single draw
  calls, keyed on the exact inputs of that call: a plain text primitive (no
  outline or shadow) and every shape shadow. A hit is drawn as one 1:1
  nearest-neighbour bitmap at an integer offset, which on the D2D software target
  equals the draw call itself byte for byte. Two overlapping draws merged into
  one bitmap do not (they differ by up to 1 LSB; measured), so the unit is one
  draw call, never a layer. Shapes, lines, images and text with outline or
  shadow keep drawing directly (cheap, or several draw calls). **Text DirectWrite
  draws as outlines is drawn directly too** (Task 8.2 fix round 1,
  `CompositorOverlayRaster::textDrawsAsOutline`): from about 100 px, per face,
  DirectWrite's recommended rendering mode is `OUTLINE`, whose coverage D2D does
  not quantize to 8 bits before blending, so the kept premultiplied pixels,
  composited later onto an opaque plate, were 1 LSB off at a few edge pixels
  (found on Studio Hour's 180 px countdown digits; proof
  `PrimitiveRasterCache.LargePlainTextIsByteIdenticalColdAndWarm`, 40-240 px, two
  families, on a plate and on nothing). Ordinary sizes are glyph bitmaps and
  still hit.
- The key is absolute (device transform, box, clip and every style input), not
  position-relative: D2D maps template coordinates to pixels in float, so reusing
  a raster at another sub-pixel phase could differ. Policy: a primitive whose own
  inputs changed (including a fractional or integer move) re-rasterises; every
  untouched primitive hits. Dragging one layer re-rasterises that layer only;
  typing re-rasterises the text that changed, and the shadow hits.
- Bounds: 64 entries and 16 MiB per raster, least recently used first, every kept
  byte charged to `GraphicsResourceBudget::tryRetain` (a refusal just skips
  caching). The private preview's raster dies with its grade backend when the
  Designer's demand ends; Program's raster keeps its bounded cache.
- `ShapeShadowRaster.h` `blurValues`: column passes in memory order and an exact
  multiply-high division instead of a divide per sample, bit-identical to the
  reference box passes (6.5 to 4.2 ms for that shadow; shared with the Mac).
- An admitted authored revision is submitted to the grade worker at once
  (`GradePreviewController::submitAuthored`, from the pump and the command path)
  instead of at the next render tick; request sequences stay strictly increasing.

| change | re-rasterised | from the cache |
|---|---|---|
| move or resize a shape layer | that shape and its shadow | every text primitive, other shadows |
| move a text layer, resize its box (wrap) | that text | other text, all shadows |
| type in a field | text bound to it | other text, every shadow whose shape did not change |
| palette / colour | primitives using the changed colour | the rest |
| whole-graphic placement x/y | nothing (texture reused, rect moves) | everything |
| placement scale, output size | everything (new device transform) | nothing |
| glass plate | its fill like any shape; the backdrop blur is a compositor pass every frame over what is behind it, never cached | |

Proof: `PrimitiveRasterCache.EveryParityFixtureIsByteIdenticalColdAndWarm` and
`DesignerEditsStayByteIdenticalToAFreshRaster` (moves, a fractional move, resize,
typing, palette, glass) compare bytes exactly against the cache turned off;
regenerating the Windows parity reference with the cache on changed nothing but
the `commit` field. Probe, same box, before (main e1af690f) / after:

| | frames/s | edit to frame p50 / p95 | raster p50 |
|---|---|---|---|
| Drag, plain | 39.0 -> 55.0-59.0 | 38.9 / 54.0 -> 26.8-29.3 / 38.3-43.2 ms | 9.0 -> 5.4 ms |
| Drag, glass | 53.5 -> 62.0 | 32.0 / 43.9 -> 17.7-18.1 / 25.8-27.1 ms | 3.2 -> 1.9-2.0 ms |
| Typing 15 Hz, plain | 15 -> 15 | 31.2 / 39.4 -> 13.3-15.4 / 19.0-25.1 ms | 9.4 -> 2.9-3.0 ms |
| Typing 15 Hz, glass | 15 -> 15 | 12.8 / 17.3 -> 11.8-14.8 / 17.6-20.1 ms | 2.5 -> 2.5 ms |

Fixed-text typing (the perf/designer-handles phase, 21 keystrokes at 8 per
second through `PreviewWithTemplateEdit`, so every keystroke is a manifest edit:
compile plus raster): every keystroke still gets its own frame; keystroke to
frame p50 / p95 was 16-31 / 26-38 ms on main and is 13.0-14.5 / 17.5-20.3 ms
with this change (two runs, plain and glass).

62 frames/s is the shell's 16 ms send pacing. The compile path (whole-manifest
parse and layout, 0.5-2 ms) was not split for geometry-only revisions.
**Sample text** buttons under the canvas change only the preview: **Typical**
(your draft's values; drags work on this one), **Longest name** (the first
text variable filled to its limit, to check the layout; the other variables keep
their draft values) and **Empty title** (the second line left blank).

**Inspector (right), Layer tab.** `NAME · KIND LAYER` and the selected layer's
properties; a locked layer shows them disabled.

| Layer | Fields |
|---|---|
| Text, Clock | **Shows** (a variable, or Fixed text with its box), Typeface (brand fonts plus the layer's own), Size, Colour (brand colours, or type `#RRGGBB`), Weight, Lines, Overflow, Align |
| Shape | Fill (same colour box; a gradient fill says choosing a colour replaces it), Corner radius |
| Image | Source, Fit, Align, Vertical align |
| Every layer | X, Y, W, H, Opacity |

The **Variables tab** is the Variables panel (above).

**Not in this slice.** Slice 3: per-layer motion (each layer's own in / out)
and a Play preview of it. Slice 4: stroke, ellipse and line shapes, text
outline and shadow, size to content, text that shrinks to fit, and image
import into the design.

**#1087** (Slice 1 review follow-ups): N1, N2, N4, N5 and (c) were fixed at the
start of this slice, and N3 (designs listed twice in the builder) with the
Designer; (b) (a design's own asset folder after a core restart) moves to
Slice 4.

Code: `GraphicsDesignerControl` (+ `.Layers` / `.Inspector`) over MediaCore
`GraphicsDesignerModel` (rows, drop targets, inspector), `GraphicsSnap`,
`GraphicsPreviewSamples` and the `GraphicsTemplateEditor` structure edits;
`GraphicsDesignWorkflow.OpenInDesignerAsync` / `OpenForRowAsync` (over `DesignForRow` / `IsEditing`) decide what Open in
Designer and the "Open in Design" button do.

## Motion (Graphics Designer slice 3)

Select a layer and open **Motion**. Use **In** and **Out** in the strip beneath the
canvas to choose which move you are editing. **Show motion** opens the strip below the preview. It starts collapsed so the 16:9 preview can grow with the window. The strip lists layers in paint order, back to
front. Select a bar to select its layer. Drag the bar to change its start or drag an
end to change its length. Timing snaps to 50 ms, or 10 ms while holding Ctrl. The arrow
keys move the selected bar by 50 ms and Shift+arrow changes its duration.

| Move | What you see |
|---|---|
| Cut | The layer switches at its start time. |
| Fade | The layer changes opacity in place. |
| Fade + rise | The layer fades as it rises into place. |
| Slide | The layer enters from the chosen side. |
| Wipe | The layer is revealed from the chosen edge. |
| Grow | The layer scales from one edge. |
| Pop | The layer grows from its centre, overshoots slightly, and settles. |
| Reveal | Like Wipe, but the leading edge is soft. **Edge** sets the feather (hard, or 16 to 128 px). |
| Push | The layer fades in while it scales to its size from just larger (**Push in**) or smaller (**Pull in**). **Scale** picks 1.04×, 1.06× (default), 1.12× or 0.92× (`from`). |
| Focus pull | The layer fades in while it sharpens from a blur. **Blur** picks 4 to 24 px (default 12 px, `radius`). |

**Starts at**, **Takes**, and **Feel** set the delay, duration and easing.
**Snap, then settle** (`expo-out`) and **Quick, then settle** (`quint-out`) are
the pack conventions for reveals and text moves.
**Overshoot** (`back-out`) passes the resting place and settles back; **Amount** picks
Light, Medium (default) or Strong (`overshoot` 0.25, 0.5, 1). The Feel list offers it
only for moves that travel or scale (Slide, Fade + rise, Wipe, Grow, Push, Pop); the
editor refuses it elsewhere, as the core does (`template-motion-overshoot`). A
mirrored Out turns an Overshoot into **Ease in**.
Slide, Wipe, Reveal, and Grow have direction controls. Fade + rise and Slide have a
travel-distance control. The Designer offers a centred Push only; a push that holds an
edge still (`direction`, from a pack layer) keeps that edge when edited.

**Build** (text layers with their own move) repeats the move **Line by line**
or **Word by word**, each piece a **Gap** later (0.04 to 0.15 s). Out uses
the same build. A word build splits at most 12 pieces; the 12th carries the
rest of the words. Wrapping text builds line by line only. With its build,
the last possible piece must still finish within 3.0 s. A preset clears every
build.

**Loop** puts a looping accent on any layer: **Shine sweep** crosses the
layer's area once at the start of every period (8 s by default), **Pulse**
dims it to 40% and back, **Drift** sways it 6 px. Loops start when the
graphic starts entering and run on Program, on a cued graphic in Preview, and
in this canvas while **Loop** plays. A loop counts toward the 16 layers with
their own motion. Loops need the layer motion: a row whose own Motion moves
the whole graphic shows the layer still. **Moves with the graphic** restores the layer's
inherited motion. Per-layer moves are masked by their parent's area. Each
phase must finish within 3.0 seconds, and up to 16 layers can have their own
motion.

**Out mirrors In** starts on and makes the Out view read-only. Turn it off to
edit Out separately. **Build left to right**, **Everything fades**, and
**Bar first, words after** fill the strip. You can retime individual bars after
applying a preset.

**Play preview** plays In, holds one second, and plays Out. **Play In** and
**Play Out** rehearse one phase. These one-shot previews stop on an edit,
sample switch, or Undo. **Loop** keeps playing and restarts on edits. All
four controls use the private Designer canvas. Program and the Studio Preview
bus stay as they were.

**Save to playlist** pins the design version on its row. **Show** on the Studio rail
uses the latest saved pin even if the row already has an instance. A row's own
**Motion** makes the whole graphic move as one. With row Motion unset, a
design row uses its saved motion and a built-in row uses the default fade.
The instance leaves air when its last layer finishes. Show during Out and
Play Out during In reverse the current move from its current position.

### Layer roles (pack motion style, #1420)

A layer may carry an optional `role` key naming what it is for. The vocabulary
is closed: `plate`, `accent`, `primary`, `secondary`, `label`, `media`,
`decoration`, `crawl`. Any other value (or a non-string) fails the template load
with `template-layer-role`. Roles do nothing visible by themselves; the pack
motion style (later tasks) moves layers by role.

When `role` is absent the core infers one, in this order (`GraphicsMotionStyle.cpp`,
`resolveLayerRoles`): the explicit key; the text field binding (`name`,
`question`, `asker` primary; `title`, `location`, `topic` secondary; `label`
label); the layer kind (image media, crawl crawl); a rect or ellipse whose box
contains a text layer's box, 0.5 px tolerance, plate; any other shape accent. A
group with no role takes the role of its largest descendant rect or ellipse when
that shape contains a descendant text layer, otherwise it has none. Unbound
text has no role.

Inference runs once, at template load, on `GraphicsTemplate::defaultLayout()`:
the layout with the template's default field values and every flow child
placed. `resolve()` copies each node's `role` and `roleInferred` from it, and the
Designer's private layout (`GraphicsTemplateDraft`) reports both on every
node. So the Designer's "(auto)" and the core always agree, whatever text a cue
carries. `native/tests/fixtures/graphics-editor/layer-roles.json` pins the
expected roles. A group never takes the role of a `decoration` shape: the
largest non-decoration shape decides.

**Role in the Designer (#1420 Task 14).** The layer inspector shows **Role** under
Opacity: **Auto (Main text)** names the role the core inferred on the draft layout,
then the eight roles (Plate, Accent, Main text, Supporting text, Label, Media,
Decoration, Crawl). Choosing one writes `role`; **Auto** removes it. Plain **Auto**
means the layout has not arrived yet or the core infers no role; the Designer never
guesses one. It reads the core's last layout for the previewed template, even one
edit behind (`GraphicsWorkspaceSession.RoleLayout`).

**Role stamping on the first motion edit.** A design with layer motion and no roles
counts as legacy and the style leaves it alone (resolution rule 1 below). So the first
move given to a design that has **no layer motion and no roles yet** first writes every
layer's inferred role explicitly (`GraphicsTemplateEditor.SetLayerMotion` with the
layout), and the pack style keeps moving the other layers. A design that already has
layer motion and no roles is never stamped: an unrelated edit must not re-animate an
old design (spec §5). It joins the pack style only when the operator sets a Role.
A layer the layout does not know yet stays unstamped and the core infers it.

If that first move comes before the core has reported any layout for the draft (a new
or just-opened design, or right after Save changes the version), the stamp is deferred,
never skipped (T14-I1): the editor marks the document `metadata.motionRolesPending:
true`, and `GraphicsWorkspaceSession` writes the inferred roles to every layer without
an explicit role, and removes the mark, as soon as `RoleLayout` arrives (no extra undo
step; an Undo back to a still-pending draft completes the same way). A motion edit that
arrives with the layout completes it too. While the mark is there,
`GraphicsDesignService.SaveAsync` refuses with "The preview is still working out the
layer roles. Save again in a moment.", so a pending design is never saved as a legacy
one. The core ignores the mark. A design that was already legacy is never marked.

**Motion presets do not stamp roles.** Build left to right, Everything fades and Bar
first, words after give every top-level layer its own move, an explicit whole-graphic
choice, so a preset opts the design out of the pack style (legacy) until the operator
sets a Role (`MotionPresetsWriteNoRolesAndNoPendingStamp`).

### Pack motion style resolution (#1420)

`applyGraphicsMotionStyle` (`GraphicsMotionStyle.cpp`) turns a pack's motion
style (`graphics-packs.md`, `motion`) into ordinary per-layer `animations` on a
copy of the template document; `styleTemplate` loads that copy with the base's
assets. The sampler, atlas, renderers and every cap then run unchanged on the
result. Resolution is per instance (spec §8.1.1), never at template load; the
`motionStyle` wire key is in "Pack motion style on instances" above. Rules, each pinned by a
`GraphicsMotionStyle.*` test:

1. **Legacy skip.** A template with layer `animations` and no explicit `role`
   on any layer gets no style; the document stays byte-identical and
   `styleTemplate` returns the base pointer. This keeps v1 designs and imported
   shows exactly as authored, and the shipped Office Hours looks (version 1,
   listed in their `pack.json` `metadata.authoredMotion`, owner ruling
   2026-12-17: they replicate the owner's show), so a row on Pack motion plays
   OH2's own reveal-and-ride; the pack motion upgrade leaves their rows as they
   are because version 1 is the newest built-in version.
2. **Unit owner.** Role motion goes on the highest node carrying a role.
   Descendants with the same role or no role ride it; a child with another role
   nests its own unit on top. A role-less group without motion of its own whose
   two or more role-bearing children all share one role carries that role (one
   unit). `decoration` rides its parent; `crawl` rides too (its band's move
   carries it, the scroll is untouched) unless the template's family is `crawl`
   and the pack's `crawl` family names a `crawl` move.
3. **Timing.** A role is present in a phase when a unit owner carries it, the
   phase has a move for it and it is in `order`. Each present role starts
   `gapMs` after the previous present role; absent roles close up and same-role
   owners start together. A layer's `startMs` is its slot plus the move's own
   `startMs`. A role listed in `order` with no move gets no motion and takes no
   slot; a role with a move but not in `order` is ignored.
4. **Per-phase fill.** A layer's own `in` or `out` is kept byte-identical; only
   the missing phase is filled.
5. **Mirrored out.** The present in roles reversed with the same gaps; start and
   duration divided by `speed` (duration at least 1 ms); `ease-in`/`ease-out`
   swap, `back-out` becomes `ease-in`, other easings stay. A pack `out` with its
   own `roles` replaces the mirror.
6. **Stagger.** A role `stagger` goes only on a `text` unit owner with no
   motion or stagger of its own (the loader needs a stagger's own
   `animations`); `word` on a `wrap-then-ellipsis` text becomes `line` with the
   same ms. A stagger whose role is carried by a group (or by a text with its
   own motion) is skipped and logged.
7. **Unit cap.** Authored units (explicit, loop-only and new) above 16 (5 for the
   `tile-name` family) fold the lowest-priority role (last in `order`) that adds
   a new unit, repeatedly; its nodes ride their parent and the gaps close up.
   Explicit units are never dropped, so a template that loads today still loads.
8. **Transition.** Applied, the template-level `animations` become
   `{"in":{"type":"none"},"out":{"type":"none"}}`.
9. **Identity.** `metadata.motionStyle` = `"<packId>@<packVersion>"`, so the
   styled definition hashes differently; id and version are the base's.

Ruling T3-cv1: a top-level layer the style leaves without an in or out (no role,
`decoration`, a moveless or folded role) gets a synthesized graphic fade for that
phase instead of cutting at the `none` transition; the timing and its fold-first
cap priority are in `graphics-packs.md`. When no layer carries a role the style
moves, nothing is applied and the base is used. Log lines (media-core.log): `[graphics-motion-style] <id>@<v> <pack>: not
applied: <reason>` when the styled copy fails to load (the base plays),
`... folded <roles> (cap N)`, and `... stagger skipped on <node> (...)`.
Goldens: `native/tests/fixtures/graphics-motion-style/*.json` (`template`,
`style`, `expected`; regenerate with `UPDATE_GRAPHICS_FIXTURES=1`).

### Acceptance 3

1. Open a lower-third design. On **Plate**, choose **Wipe**, set **From left**, and set **Takes** to 0.35 s.
2. On **Name**, choose **Fade + rise** and set **Starts at** to 0.20 s.
3. Press **Play preview**. The plate begins before the name in the private canvas.
4. Press **Save to playlist**. Go to Studio and press **Show** on the rail on that row.
5. Confirm the plate wipes in first on Program and the name starts 0.20 s later. Confirm the instance leaves air after its last layer finishes Out.

### Motion polish: reveal, build, loop (graphics styles slice 8, P5-P7)

Template schema (core `GraphicsTemplate` validates; `GraphicsMotion` samples):

- `animations.in|out` `{type:"reveal", direction, feather}`: `feather` 0-512 template px
  (default 32; only on `reveal`). Easings add `expo-out` and `quint-out`.
- `animations.in|out` `{type:"push", from, direction?}`: scales the layer from `from`
  (0.80-1.25, default 1.06; under 1 is a pull-in) to 1 while it fades in; the out phase
  runs it backwards. Without `direction` it scales about its centre; with one, that edge
  (`left|right|up|down`) stays put. Same sx/sy path as pop and grow, no new GPU work.
  A `from` outside the range is refused (`template-motion-push-from`).
- `animations.in|out` `{type:"focus", radius}` (focus pull, #1420): the layer starts blurred
  by `radius` template px (2-24, default 12; Gaussian sigma = radius / 2) and sharpens to 0
  while it fades in; the out phase blurs back up as it fades. `radius` is only on `focus`, and
  one outside the range is refused (`template-motion-focus-radius`); `back-out` is refused on it.
  The sample and the shared run placement carry `blurPx` (`placeRun`); a parent's blur and a
  child's (scaled by the parent) add in quadrature. The GPU pass is a per-run, alpha-preserving
  blur of the run's own atlas slice, skipped below 1.5 drawing px (`compositor/FocusBlur.h`, see
  [backdrop-blur.md](backdrop-blur.md), "Focus pull"). Windows (D3D11) and Mac (Metal) both draw
  it. If the pass cannot run, the run draws sharp and the frame says `graphics-focus-unavailable`. Tile-name styles never focus
  (`pack-motion-tile-name-focus`).
- Easing `back-out` with `overshoot` 0-1 (default 0.5; 0.5 peaks near 1.10 of the way, 1
  near 1.30): valid only on slide, rise, wipe, grow, push and pop; any other move, or an
  `overshoot` without `back-out`, is refused (`template-motion-overshoot`). Opacity and
  clips are clamped, so only travel and scale overshoot. Pop keeps its own fixed curve.
- Text `stagger: {by:"line"|"word", ms}`: `ms` 10-1000; needs the layer's own
  `animations`; `word` refuses `overflow:"wrap-then-ellipsis"`
  (`template-stagger-word-wrap`). The bound piece count (word 12, line `maxLines`)
  times `ms` must keep every phase within 3000 ms (`template-motion-too-long`).
- Any layer `loop: {type:"sweep"|"pulse"|"drift", periodMs, durationMs?, direction?, distance?}`:
  `periodMs` 250-60000; `durationMs` (sweep only) 50-period, default min(1000, period);
  `direction` (sweep, drift); `distance` (drift only) 1-256, default 6. A loop makes
  the layer a motion unit, counted in the 16.

How it renders, with nothing new on the render thread that allocates or blocks:

- **Reveal** is the wipe clip plus a feather. `sampleUnit` emits a
  `GraphicsRevealEdge` (axis, side, lead, width) that a parent transform scales
  like a clip. The overlay pixel shader (D3D11 `kCompositorOverlayPixelShader`,
  Metal `compositorOverlay`, the same expression) multiplies coverage by
  `saturate((z - dot(n, pixel)) * w)` from `LayerShaderConstants::revealEdge`
  (now 208 bytes). The innermost reveal's edge wins in a nested chain; a parent
  reveal still clips at its lead.
- **Build** splits at resolve (raster owner, never per frame): each piece is
  the same text primitive clipped to its line band (line pitch from the top of
  the box) or word band (word boundaries mid-space, measured with the
  platform shaper), each its own unit with its start moved `k * ms`. Pieces are
  separate runs, so separate atlas slices, and the settled frame is
  pixel-identical to the unbuilt layer. `GraphicsMotionSummary::staggerUnits`
  bounds the extra units, and `overlayAdmissionBytes` counts them
  (`OverlayRasterContract.StaggeredWordsPrepareWithinTheirAdmission`).
- **Loops** are a per-frame transform or opacity of the layer's pre-rastered
  slice (`sampleLoop`), applied in every phase including Settled. Their clock
  is `GraphicsMotionState::loopMs`: from `GraphicsLayerClock` (time since the
  entrance began) on Program, monotonic time for a cued Preview, play time in
  the Designer canvas.
- Both compositors place every run through `graphics::placeRun` and
  `graphics::revealEdgeConstants`, so motion, reveal, loops and crawl share one
  implementation on Windows and Mac.

## Show vs Cue

**Show** puts the graphic on Program now: the row's native instance is created or refreshed, cued, and shown from that cue in
one step. **Cue** stops after the cue: the graphic appears in the Preview composite and rides the next Take, so the operator can
stage a lower third with the next scene and have both land together. A graphic on Preview offers Show (now) or **Remove cue**
(X); a graphic on Program offers Hide. The F-key toggles Show/Hide (never Cue); Ctrl+F cues. The ON AIR section shows which is
which from core truth. Edited text never goes to Program by a Show-or-Cue accident: Program changes only on Show, Take or Update.

## Slots

A slot is a place on screen that holds one graphic at a time. Showing a graphic claims its slot and the core replaces whoever
held it, so a second Lower third no longer stacks under the first (owner ruling, graphics operate P2). The rules live in the
core only (`GraphicsSlots.h`, `GraphicsInstances`); the shell sends `slot` / `stack` and shows what the core reports.
Full wire rules: [`volt-native-instances.md`](volt-native-instances.md) ("Slots").

| Slot | Short label | Default for | Holds |
|---|---|---|---|
| `lower-third` | LT | Guest rows, Q&A and Headline rows, lower-third family (no crawl), title anchored lower | one |
| `tile-names` | TN | Tile names row (P4 shows it) | one group |
| `corner-tl`, `corner-tr`, `corner-bl`, `corner-br` | TL, TR, BL, BR | bug family and small images, by anchor (default top right) | one each |
| `scoreboard` | SB | none by default; pick it on a row | one |
| `ticker` | TK | lower-third family with a crawl | one |
| `clock` | CLK | clock and countdown families | one |
| `full-screen` | FS | Sponsor card, title or image covering half the frame or more | one |
| `free` | none | Web page, Caption, any other family, no template | any number |

Defaults come from `GraphicsSlotDefaults` (row kind, then template family, crawl, placement anchor, area). The operator can
override a row's slot in Manage (slot column) or the row menu (Slot ▸). **Stack instead** makes a row behave as `free`:
it neither replaces nor is replaced.

- **Full screen and Lower third suspend.** A Full screen Show suspends every Lower third and Tile names occupant; they keep
  their slot, play their exit, show as held chips ("hidden under <suspender>"), and replay their entrance when the Full screen
  leaves. A Lower third suspends Tile names while "Lower third hides tile names" is on (default); a Tile names Show replaces a
  Lower third under the same setting. A Lower third or Tile names shown under an on-air Full screen presents suspended.
- **Replace timing** (show setting "When replacing"): `overlap` (default) starts the new entrance as the old exit starts;
  `wait` holds the new entrance (visibility `waiting-for-slot`, chip "waiting for <graphic> to leave") until the blocking exit
  has finished. Hide or Clear on a waiting graphic cancels it.
- **Take arbitration.** An ordinary Take shows eligible cues newest first by the order Cue was accepted; a cue rides unless it
  interacts with a newer riding cue. The losers stay cued for a later Take. A Rehearsal cue never rides.
- **Layout conflicts.** A guarded Shot Layout Take whose own cues interact is refused whole (`layout-slot-conflict:<id>`). The
  shell refuses (and the rail disables, `LayoutBlockedReason`) any layout with two interacting rows before any side effect, using
  the core's own rule (final review I2): `GraphicsSlots.Interact` mirrors `graphicsSlotsInteract` in GraphicsSlots.h, and both
  are tested against `contracts/graphics-slot-interactions.fixtures.json` (same capacity-one slot; Full screen with Lower third
  or Tile names; Lower third with Tile names while the core's `lowerThirdSuspendsTileNames` is on). So the rail never says two
  graphics ride the Take when the core would carry one, and no scene is staged for a layout the core would refuse.
- **What the API reports.** `graphics.playIn`, `graphics.row.toggle` and `graphics.layout.take` answer
  `data = {"replaced":[...],"suspended":[...]}`. Control and OSC rows carry `Held` (`graphics/row/<id>/held`); Companion has
  `graphicsRowHeld`. Held graphics are in `Strip.Held`, never in `OnProgram`, so tally, LT-on-air and ControlState do not count them.
- **Operator view.** Each rail row shows its slot badge and, before every Show, a hint from the core's own occupancy
  ("will replace <graphic>", "hides <graphic> until it ends", "stays hidden under <graphic>"). Shell details are under
  "Shell slots" and "Slots in the operator surfaces" in "One truth for Preview and Program".

## Scene ties (P3)

A graphic can be tied to scenes so a cut between scenes brings it and takes it away. The core decides (see "Rules to keep");
the shell only saves the tie and shows it.

- **Operator model.** Right-click a row (or the Menu key) and choose **Tie to scene ▸**: *All scenes* (untied), or a scene to toggle
  it into the row's "Only in" set. Manage Scenes has the same picker, with the mode **Only in** (Shows when Program cuts into one of
  its scenes, Hides when Program cuts to a scene it does not tie) or **All except** (a global row that is held down in the listed
  scenes). **Graphics tied to this scene ▸** on a scene button lists the rows tied only there and opens one in Manage. On an
  All except row the one-click scene items are disabled with the reason; use the picker.
- **Badge.** A tied row shows a purple scene badge (`#A78BFA`, 6.85:1 on `StudioPanelBrush`) with the scene name, "n scenes" or
  "except <scene>". Ties are stored by scene id plus name; a removed scene stays listed as "(scene removed)".
- **Preview "with" chips.** Preview shows what the next cut will bring: a chip "with <scene>" on each row the cut will enter,
  and the same chip on a tied row that stays. The shell reads the core's per-instance `tiePreview` and `tieStays`; it computes
  nothing.
- **Preview never blinks silently (owner show 2026-12-25).** On that show the tied Q&A vanished from the multiview
  Preview tile for a frame or two every 2 s while the host's camera kept stalling. Two cheap diagnostics now count it:
  - `[graphics-preview-tie] row=<id> entered|refused reason=<r> was=<before> frame=<n> program=<scene> preview=<scene>
    changes=<n> dropped=<n>` in `media-core.log` when a tied row's Preview projection (planCut's enter set) changes while
    Program and Preview keep the same scenes. A new scene pair is a new baseline, not a change. At most 6 lines per
    10 s; `dropped` counts the lines it skipped. The total is published as `sceneTies.previewTieChanges` (graphics
    snapshot).
  - `[graphics-undrawn] backend=monitor|program layer=<id> reason=raster-unavailable|gpu-lease-refused state=<s>
    frame=<n> count=<n>` when a graphics instance in a plan was not drawn. At most one line per 10 s per compositor,
    `count` is the total since the previous line. The isolated monitor backend (the production default) has its own
    D3D11 device. It rasters every Preview and multiview graphic itself and cannot fall back to Program's prepared
    picture, so a missing monitor raster is a missing graphic on that frame.
  - Ruled out by tests (`GraphicsSceneTiesTest` "Preview Q&A blink"): the projection stays put while a Program
    plate's source leaves and returns to the catalog, the plate is re-prepared and re-shown, and Tile names is toggled.
    A Take at any instant of that cycle enters the tied row.
- **Hidden until the next cut.** An operator Hide (or Clear all) on a tied row inside its scenes holds it down: it stays hidden on
  cuts between its scenes and shows again on the next entry. The rail says "hidden in this scene" for an instance the core holds
  with the `"@scene"` token.
- **A Tile names Hide holds the group, not its plates** (W6 Task 6.2 fix rounds 1-2). The core keeps the hold as group state
  (`groupHolds_`, published as `sceneTies.groupHolds`).
  - Set by: the operator's group Hide or Clear all while Program is in the row's scenes.
  - Cleared only by: the group Show, or a cut out of the row's scenes.
  - Survives: plate removal and re-creation, a re-pinned design (Save to Tile names while hidden), title changes, and people joining
    or leaving.
  - Respawn: a respawned core starts without it, so the shell re-asserts each hold with `graphics.group.trigger {action:"hold"}`
    (`GraphicsPlayoutService.ReassertGroupHolds`, at most 3 tries per epoch, until the new core lists it).
    - Each re-assert runs under the playout gate that serializes operator commands, and only while it is still owed.
    - The operator's Show or Hide of the row drops the owed re-assert under that gate before it sends (fix round 3), so a `hold`
      never lands after the operator's Show. A Show the core then refuses still dropped it: the operator's last intent was Show,
      so the respawned core is left without the hold (review M13).
  - A cut that enters the row's scenes from outside them ends the hold (fix round 4). This covers a hold set while the scenes were
    unknown: a respawned core's `hold` before any scene, or a Hide with no plates.
  - A `hold` from the control API obeys the Hide's rule: it is refused outside the row's scenes (`graphics-hold-outside-scenes`).
    It is accepted while no scene is loaded (a respawned core) or the group's ties are not known yet.
  - Each hold keeps the group's ties as last seen on a member. A cut out of the row's scenes clears it even while the group has no
    plates (the re-pin window).
  - A Hide of a group with no plates still sets the hold (`graphics-group-held`), so plates created later stay down until Show.
  - Bounds: at most 64 holds, and never read in `append()`.
    - A `static_assert` keeps 64 above the 32-instance cap, so every group with a plate fits.
    - A full table refuses loudly (`graphics-group-holds-full`, the whole Hide refused before any plate changes; Clear all still
      clears and answers `cleared-group-holds-full`) and never evicts.
  - `sceneTies.lastCut.heldDown` lists what each cut held down.
  - Before this, a plate created after the Hide entered at the next cut. The shell then saw the group up and showed every other plate
    as a joiner, so names came back with no Show.
  - The group Show also clears a refused member's own hold. An excluded member (a hidden person) keeps its own hold.
- **Take riders win.** The graphics a Take presents (the ordinary Take's cued rows, or a layout's rows) beat entering ties in
  interacting slots and are exempt from that cut's exit rule. `PlayOutOthers` on a layout suppresses ties for that one Take. A
  Design workspace cue scoped to a scene keeps its meaning when it rides a Take: it shows if the Take goes into its scene and is
  held otherwise, and Preview draws it on exactly those scenes.
- **Smart move (#1421).** With the Smart move Take transition the look carries its graphics:
  - Exits go first. Rows the cut takes away play their own exit at the cut, as with any Take, and the tiles wait for
    them. This is the Clear phase: Program holds the outgoing look for the longest remaining exit, capped at 1200 ms.
  - Entrances go last. Tied rows the cut enters, the Take's riders and a Shot Layout's own rows are on Program but not
    drawn until the move settles. Their entrance then plays on the first settled frame.
  - Untouched: rows on air in both looks (stays, logos, Tile names plates riding their tiles), including a graphic
    Program is already drawing that the Take shows again (a Shot Layout that lists the on-air logo, a rider cued from
    an on-air row): it is never held, stays drawn on every frame and does not re-enter. A manual Show during a move is
    never held either.
  - Gate safety: a held entrance is never stranded. Settle, any Take that is not Smart move (it opens the gate at
    `begin-take-transition`, before the scene load) or the core's watchdog (Clear cap + Take time + 250 ms, logged as a defect) starts it. Clear all clears held
    rows, which never appear; the gate itself stays up until Settle. A later cut re-judges a held row: a row that stays
    remains held until the new Settle, and a row that exits, is hidden or is replaced leaves at once with no exit,
    because it was never seen. A respawned core starts with the gate down. Core API: `docs/reference/volt-native-instances.md`
    "Scene ties"; timing: `docs/reference/take-tracing.md` "Smart move".
- **Rail order decides.** Among tied rows that would enter the same slot, the one higher in the rail enters. The shell sends each
  "Only in" row's playlist position as `tieOrder` on create and with every tie update; a rail move re-sends it on the next arm, so
  Manage's conflict line and the layout hint name the row the core will enter.
- **Armed rows stay current.** An armed "Only in" row's hidden instance is what the next cut enters, so an edit, a palette change or a
  design re-pin while it is off air reaches that instance on the next arm (the arm key includes a hash of the row and its palette;
  `Ensure` sends a cue-target update). An instance on Program or cued is never touched by the arm. An edit typed while the row is
  drawn (on Program without Update on air, still exiting, held by a layout cue) marks that instance stale and keeps the arm open; the
  first snapshot that shows it undrawn again asks for one arm, which refreshes it, so a cut away and back enters the edit
  (`ReArmWhenStaleGoesOffAir`). While on air nothing is sent: the row stays amber and Program changes only on Update on air or Show. A refresh the core refuses is tried once per (instance, row content, core epoch): the row keeps a lasting
  note ("The next cut into its scene shows the previous version; it could not be updated: <reason>") and is retried only after the
  row's content or the core changes. A row that stops being armable (untied, names list, Guest) drops its stale mark and note.
- **Edits keep ties.** Saving a tied row in the Builder or re-saving its design keeps its scene ties and slot settings. Adding a names
  list to an "Only in" row (or making it a Guest row) is refused before saving: "Rows with a names list can only use All except.
  Change the scenes first." (`GraphicsSceneTieRules.SaveRefusal`).
- **ties.set reply.** `graphics.playlist.ties.set` answers "Saved, but not ready: <row>: <reason>" when the saved row failed to arm for
  a reason other than capacity, even while another row is capacity-unarmed.
- **Limits.** Web page, Caption and Guest rows cannot be tied (they have per-show or per-person content); automation
  triggers are refused on a row tied to more than one scene, with the reason. A tied row is armed as a hidden instance, inside
  the core instance cap per bus (32 since P4, `kMaxGraphicsInstances`). When the cap is full the row stays saved and shows a lasting "Not armed" note; the shell
  re-arms it (bounded) when capacity changes.
- **Layouts.** A layout that names a scene still works; see "Shot layouts and scene ties (P3)". Manage offers, never forces,
  converting layout rows into scene ties.

## Show graphics file (.cvpgraphics) (P5)

**Manage → Export… / Import…** (and the row menu's **Export…**) move a show's graphics between PCs as one `.cvpgraphics` file.
Code: `GraphicsShowPackageWriter` / `GraphicsShowPackageReader` (format, `GraphicsShowPackageFormat`), `GraphicsShowExport` (what goes in),
`GraphicsShowImportPlanner` (the review), `GraphicsShowFileService` (preview, apply, backup), `GraphicsShowControl` (control API).
Words live in `GraphicsShowFileWords`. The older single-template `.cvgraphics` package is a different format and is unchanged.

- **Format 1.** A zip, `format: "cvpgraphics"`, `formatVersion: 1`. Entries, and nothing else (no directory entries):
  `manifest.json` (1 MiB), `show.json` (2 MiB, the document limit), `templates/<id>-v<n>.json` (256 KiB each),
  `assets/<64 hex>.png|.jpg|.jpeg` (16 MiB each; the real extension is kept). The manifest lists every entry with its SHA-256 and byte
  count and is written last. The file is written to a temporary name and moved into place, so a failure leaves an existing file alone.
- **Limits** (one set, `GraphicsShowPackageFormat`, used by writer and reader): 64 MiB compressed, 256 MiB expanded, 512 entries,
  256 assets; an entry over 64 KiB declared and over 200 times its compressed size is refused. The writer reopens its own output and
  refuses anything the reader would refuse. A newer `formatVersion` is refused whole.
- **The reader treats the file as hostile.** Only `GraphicsShowPackageReader` opens one. Bytes are counted while reading (a header size is
  never trusted); every entry must be in the manifest with a matching hash and every declared entry present; JSON depth is 32, duplicate
  keys and unknown members are refused; no archive path is ever used as a filesystem path (assets are stored by their verified hash
  under the image folder, without following links). Only `GraphicsShowPackageException` leaves the reader; the real inner exception is
  logged and kept as `InnerException` so a reader bug is not hidden as "damaged".
- **Honest integrity.** The hashes detect damage and partial edits. They do not say who made the file. Nothing in the app or these
  docs calls it signed or authored; import only a file from someone you trust.
- **Never in a file:** feed bearer tokens and their `CredentialReference`, a feed's `Enabled`, `ImagePath` (a local path), row
  thumbnails, the built-in packs and curated built-ins (referenced by template id, version and pack id/version, never copied), font
  files, saved cues, the Studio lower-third assignment, style presets, brand, source overrides, automation rules, social review state.
- **Which templates are built-ins (`GraphicsBuiltInTemplates`, the one predicate export, the import backup and the planner share).**
  The real core marks only style pack templates (`pack`, `builtIn: true`). The curated looks (`corporate-lower-third`, `logo-accent`,
  `transparent-name`, `centered-title`, `corner-logo`, `clock-panel`) carry a definition but no flag, and the compatibility presets
  (`compact-solid`, `minimal-accent`, `broadcast`) carry `runtime: "compatibility"` and no definition. The shell's id lists mirror the
  core's `GraphicsTemplateRegistry::builtIn` (the core reserves those ids); a MediaCore test reads the native sources and fails on drift.
  Built-ins are checked before pins: an ordinary playlist save pins every installed template it sees, so a pinned curated look or pack
  template is still referenced (with its pack id and version), never copied. Follow-up: the core could mark curated and compatibility
  templates `builtIn` itself (native change, not done here).
- **What is in it.** Rows (with slot, stack, hotkey, scene ties), designs and pinned templates the rows use with their images, the
  datasets, feeds and Sources columns they bind, palette and slot settings, and a `{sceneId, sceneName}` table. Whole show also carries
  every shot layout; picked graphics carry none. Row kinds pass through `GraphicsShowPackageRows` (export and import hooks): that is
  where P4's Tile names row strips or remaps anything that names this PC's sources or scenes.
- **Fonts (format 1 = references).** Export lists each literal font family in the exported designs as `pack`, `windows` or
  `left-out`. A left-out family needs **Export without these fonts** (API `withoutFonts:true`); no font file is ever copied.
- **Feeds.** The export summary lists every feed address. An address that looks like it holds a secret (key, token, secret, sig, auth,
  password, apikey, access_token in the query or user info) gets **Leave out address** ticked by default; the feed then imports
  disabled with "address needed". Every imported feed is disabled. A feed that had a sign-in imports with "Authorize {Feed} on this PC.".
- **Import review.** Items are matched by name (trimmed, case-insensitive), never by id: status **New**, **Same name**, **Same content**
  or **Same graphic** (below);
  choice **Add**, **Replace**, **Skip** (**Keep current** for palette and slots). Add renames on a clash ("Name (2)"); Replace keeps
  the target's id so layouts and hotkeys stay valid; Same content defaults to Skip. Datasets, feeds and columns follow the rows that need
  them, by id, and are never replaced (different content arrives as a renamed copy). Designs are listed under Templates; a replaced
  design re-pins the target rows to a new version. A missing pack refuses only the items that need it. Palette and slot settings
  default to Replace only when this show has none saved, otherwise Keep current. A hotkey held by another row or layout here keeps the
  target's key and the incoming one is dropped with a note. Importing the same file twice changes nothing ("Nothing to import", no backup).
  A show near its limits (rows, designs, pins, layouts, "The image store holds 256 files; this import needs {total}.", or the image
  store's 512 MiB byte limit, "The image store holds 512 MiB of images; this import needs {n} MiB.") is refused before any write.
- **One row drives one graphic on import too (`GraphicsPlaylistRules`, shared with `SavePlaylistAsync`).** An incoming Caption row, Tile
  names row, Web page row on a browser source a row here already uses, or row carrying a feed a row here already carries is
  matched to that row whatever its name: **Same graphic** (or Same content), with only **Replace** or **Skip** (default Skip) and the note
  "{Row}: this show already has {a Caption row} ({Other}). Only one row can drive this graphic, …". Asking for Add blocks the plan with
  that sentence. A second such row brought by the same file is refused in place. The planner's final check runs the same rules, so an
  import can never save a playlist the next ordinary save would refuse.
- **The media core.** Export (the dialog's plan and `graphics.show.export`) and import both need the media core when a row uses a
  template that is not one of the show's own designs: only the live catalog tells a pin from a style pack template. With the core
  stopped, export says "Start the media core so CoreVideo Pro can check which templates ship with it and which style packs the show
  uses. Nothing was exported." (never a false "template gone"); import says "Start the media core so CoreVideo Pro can check the
  file's style packs." A show of designs only exports and imports with the core down.
- **Scene mapping.** Package scenes are matched to this PC's scenes by unique name. An unmatched scene defaults to **Drop tie**; the
  list shows every row and layout that uses it. Dropping a row's last scene unties it; a dropped layout scene becomes "no scene change".
- **Backup before apply.** The current graphics are written first to
  `<graphics folder>\backups\before-import-<yyyyMMdd-HHmmss>.cvpgraphics` (the whole show, same writer) and the raw document is
  copied beside the document as `<document>.import-<yyyyMMdd-HHmmss>.bak` (`<graphics folder>` is the folder of the graphics document).
  If either fails, nothing is imported. The success line names the backup. Rollback: Import the backup file and choose Replace for
  what you want back, or copy the `.bak` over the document with the app closed.
- **Stale show and one save.** Preview returns the show's revision; apply refuses with "The show changed while you were reviewing this
  import. Preview again." if the document moved. Apply stages images, saves the document once, then installs designs. A design
  installs with its own package root (an imported design's images are in the graphics image folder), so it installs on a clean PC whose
  core has never seen its images (`GraphicsDesignService.EnsureInstalledForPlaylistAsync`). A failed image write says "Couldn't write
  the images to the graphics image folder (…)". Nothing after the save can undo it or escape as an exception: a failure there (a core
  restart mid-install, say) is appended to the success line as "The import is saved, but a follow-up step failed: …". Counts are
  pluralised ("Imported 1 item").
- **Program never changes.** Import never triggers, never updates with `target: "program"` and never sends Update on air for the palette.
  A replaced row on air turns amber and a changed design needs **Show** again (P1); a replaced palette reaches Program only on
  **Update on air**. Tied rows are armed hidden (P3). While an import applies, Cancel, Close and Escape are held.
- **Control API confinement.** The control paths (HTTP, OSC) accept no free file paths. Export takes a plain `fileName` and always
  writes into `<graphics folder>\exports\`, never overwriting (" (2)", " (3)"). Import reads only a file inside `exports\` (a bare name or
  a full path that resolves inside it, no junction or symlink on the way). A file elsewhere is refused with "Put the file in {exports}
  to import it remotely." The in-app dialogs keep full file pickers.

## Tile names row

The show's one Tile names row (`GraphicsPlaylistRow.TileNames`) puts one designed name plate on each named person on Program: inside
their tile in a multi-up scene, and as the full lower third in the frame for a solo shot (see "Solo shots" under "Smart tile names (P4)").
It is no longer a stub: see "Smart tile names (P4)" below for who gets a plate, the name source, Update, compact plates, layouts,
ties and the Source menu items.

**A Tile names row stays one through every edit (owner bug 2026-11-30, 1.3.0 test build).** Opening the row in the builder
and saving used to turn it into a plain Title lower third (`GraphicsBuilder.RowFrom` recomputed the kind from the builder's
lower-third shelf), dropping its plates, slot and hidden people. Now `GraphicsTileNamesEdits.Keep` puts back the kind, id,
`HiddenSourceIds`, slot and scene ties in `RowFrom` (builder and design re-pin); the builder and `GraphicsDesignWorkflow` refuse a
look that is not a full tile name style (`tileName: "full"`, else a `-tile-name` id) with "Tile names can only use a tile name
style…", never converting; Duplicate refuses (`DuplicateRefusal`); an import row of another kind never replaces the Tile names
row by name (it arrives as new); and `SavePlaylistAsync` refuses any save that changes the saved Tile names row's kind or moves
it to a non-tile-name template (`GraphicsTileNamesEdits.SaveRefusal`), whatever path built the rows.

**Editing the look of tile names (owner requirement 2026-11-30, "edit tile names and the look of those").** Edit on the Tile
names row (rail EDIT, row menu "Edit design…", Manage, an `edit://` jump, or its chip under YOUR GRAPHICS) opens the Builder's
**Tile names editor** (`GraphicsBuilder.TileNamesKind`, title "Edit tile names"; its kind tile is shown only then, never offered for a
new graphic). Pure decisions are `GraphicsTileNamesLook`:
- **Looks:** only the catalog's full tile name templates, one per pack, all eight at once (Studio Hour last) (`GraphicsTileNamesLook.Looks`, via
  `TemplatesFor(TileNamesKind)`); ordinary Lower third / Title shelves no longer list tile name plates. Picking another pack keeps the
  plate's place, size and colour overrides. Nothing is refused after the fact (`TemplateRefusal`/`SaveRefusal` stay as backstops).
- **Controls a plate honours:** colours by role (row `BrandOverrides` over the show palette; the core copies the palette to the compact);
  **Place in the tile** (Top/Bottom × Left/Centre/Right; the core reads a plate's placement anchor inside the person's tile and |x|, |y| as
  insets of at least 16 px, so `GraphicsTileNamesLook.Placement` saves ±16 and `RowFrom` normalizes any drag or safe-area placement,
  the default saving as no override); **Size** S/M/L (placement scale, applied by the core to the full AND the compact plate:
  `buildCompactRevision` copies the full revision's placement since this change); **Motion** ("<Pack> motion", the default, at most 5 motion units by
  the pack lint, or a whole-graphic preset, 0 node units, at a speed). Not offered: Typeface / name and second-line sizes (a declarative
  look takes no `nameSize`; the core ignores `fontFamily` for it), names list, Names from Sources, Second line / Tag (they would leave
  the tile name looks), Safe area, Hides after (plates stay until Hide), Save & Cue. The fields area says where names come from and
  points at Fix name.
- **Saving** keeps kind `tileNames`, id, slot, ties, hidden people and hotkey, and clears typed text (`Keep` now empties `Fields`, Sources
  mappings and auto-hide: a typed title would otherwise show on a person who has none). GPU budget: 16 full + 16 compact plates of the
  heaviest pack take 31,623,040 B at size M (native `PlateRastersFitTheGpuBudget`); `BudgetRefusal(scale)` refuses before saving above
  64 MiB, which no offered size reaches (L = 1.15 → 39.9 MiB at a 1080p canvas).
- **How plates follow:** the view model's Tile names signature includes `GraphicsTileNamesLook.Signature` (template + version, colour
  overrides, placement, motion, speed), so a save re-syncs the plates. Not on air: a new look replaces each hidden plate (remove + create
  with the new pack's full and compact pair); colours, place, size and motion update in place (`Ensure` now sends `placement` for a
  plate). On air: **colours** go to the drafts and the row turns amber; **Update** carries them to every plate (P1 rule). A **new look,
  place, size or motion** never goes out on Update (the core keeps a drawn plate's template, and Update never carries a design without
  its entrance): `RowDesignChangedOnAir` reports it (`TileLookChangedOnAir`), Manage reads "New tile names look: Hide the tile names and
  Show them again to put it on air" (`GraphicsOperateWords.TileNamesLookShowAgain`), Update is refused with those words, and the next
  Show after a Hide recreates the plates in the new look. Renames keep their rule: a drawn plate's new name waits for Update; an armed
  (undrawn) plate takes it at once (ruling 6). Probe: `tile-names-editor` in the graphics layout probe.
- **A person gaining or losing a title is a name change, not a look change** (review fix round 1). A drawn plate keeps its template
  (full or compact) until the next Show; while it is either of the row's current pair, `TileLookChangedOnAir` is false, the row turns
  amber and Update carries the name (a lost title goes out as `""` and its band collapses). A title gained on a compact plate appears from
  the next Show (the compact look has no title line). Only a template outside the row's pair (another pack) is a look change. Ruling (review fix round 2): Update never swaps that plate compact for full (a new instance's Show replays the entrance in a still scene; the 200 ms presence fade is only for a tile appearing), so it is reported instead: the person's line in the People list reads "new title appears at the next Show (compact plate)" (amber, `GraphicsTilePerson.PendingText`), the row's edit note reads "New title waits for the next Show: <names>" (`RowPendingNote`, so the row never reads as up to date), and Update answers "<Name>'s new title appears the next time Tile names are shown (their plate is compact)." until a Hide and Show brings the full plate.
- **Placement the core gets = placement the editor shows.** `Ensure` sends a plate `GraphicsTileNamesLook.Normalize(row.Placement ??
  template default)`, so a row stored with a frame placement by an earlier 1.3.0 test build no longer insets every plate 96 px. A one-time
  startup step (`GraphicsTileNamesRepair.ApplyPlacementAsync`, flag `TileNamesPlacementNormalized`, run after the Tile names repair in the
  same task) rewrites the stored row, writes `<doc>.tile-names-placement-<stamp>.bak` first, logs "graphics: Tile names placement: …", and
  waits for the next launch while the row is on air or cued (its plates on Program keep their place until the next Show).

**Designed plates: the linked full and compact pair (1.3.0, W3 Task 3.4; owner ruling: the Tile names plate, full AND compact, is
designed in the Designer like any graphic).** `GraphicsTileNamesDesigns` owns the pair; every refusal names its reason.
- **Open** (`OpenAsync(rowId, variant)`): the designs the row pins, else the show's linked pair, else a new pair copied from the row's
  current pack pair (`GraphicsTileNames.Templates`) by `GraphicsDesignService.CreateTileNamesPairAsync`: "<row> plate" and "<row> plate
  (compact)", each manifest stamped `metadata.tileName` (`GraphicsTileNamesDesign.Stamp`) and each design's `TileName` linked to the other,
  both stored in ONE document write. Opening never changes the row. `CurrentVariant` is the open draft's design variant (null otherwise).
- **Switch** (`SwitchAsync(variant)`) opens the partner through `GraphicsDesignWorkflow.OpenInDesignerAsync`; the session keeps the unsaved
  edits of the design left (browse edits), so switching back restores them.
- **Save to Tile names** (`SaveToRowAsync(rowId)`): the partner must meet its own contract and is installed first when the core lacks it.
  The open plate is saved with `accept` = `ContractRefusal(manifest, variant, row scale)` then `BudgetRefusal` (this version's
  `PlateAdmissionBytes` and the partner's); a refusal removes the just-installed version and stores nothing (the edits stay in the
  Designer). An unedited plate is checked as stored. Then the row pins `TemplateId/Version` = the full design's and `TileCompact` = the
  compact design's current versions (`GraphicsTileNamesEdits.Keep`, `SavePlaylistAsync`), the old versions are released, and the message
  is "Saved. Tile names use the new design now." (`SavedNotOnAir`), or `TileNamesLookShowAgain` while a plate of the row is up (on
  Program, held or armed). No Program command is sent.
- **The Designer's Save to playlist and Use for Zoom lower thirds refuse a linked design** (`GraphicsDesignWorkflow.TileNamesPlateRefusal`,
  "Use Save to Tile names…"), and never re-pin a Tile names row with a design: the row changes only through Save to Tile names.
- **Every place that collects a row's templates uses `GraphicsPlaylistRow.TemplateRefs()`**, so the compact pin counts like the row
  template: `GraphicsWorkspaceLibrary.ReferencedTemplates` (core-restart reinstall `EnsureInstalledForPlaylistAsync`, version tidy,
  library eviction `GraphicsDesignEviction.InUse`, document pin pruning), the playlist save's template pins, Delete's "Used by: Tile
  names", show export, and the import planner (refs, re-pin, remap). A `.cvpgraphics` design carries its `tileName` link only with its
  partner in the file; import writes the link only when both plates are added or replaced, mapped to their new ids. An imported Tile names row keeps its compact pin only when that design is in the result as the compact plate linked both ways to the row's full design, at an installable version (`CompactVouched`); otherwise (compact skipped, missing from the file, or replaced/skipped onto an unlinked design) the pin is dropped, the row falls back to the pack's compact look, and the import notes "Tile names: the compact plate design was skipped, so the row uses its look's own compact plate." (`TileCompactNotImported`; `TileCompactMissing` when the file lacks the design). A plate design that arrives without its partner is imported as a plain design with its own note (`TileLinkNotImported`), so a dropped link is never silent. The compact pin never refuses the row and never blocks a later playlist save.
- **Format version (ruling 2026-12-01, W3 Task 3.6).** The `.cvpgraphics` file has never shipped before 1.3.0, so there is one format, `formatVersion: 1`, always written, and it includes design `tileName` and row `tileCompact`. The reader accepts 1 and says "made by a newer CoreVideo Pro (format N)" for any higher number. No conditional stamping.
- **Delete** of a linked design the row does not pin clears the partner's link in the same write; **Duplicate** drops the link and the
  `metadata.tileName` stamp, so a duplicate is a free design.

**Designing tile names (W3).** "Design tile names…" on the Tile names row opens the Designer on the row's plate through
`GraphicsTileNamesDesigns.OpenAsync` (`StudioViewModel.OpenTileNamesDesignAsync`). The plate is **two linked designs**, full and
compact, switched with `SwitchAsync`, both seeded from the row's current pack look. Save to Tile names checks the open plate, then pins
both (`TemplateId/Version` = full, `TileCompact` = compact).
- **Entry points (Task 3.7).** The row menu (rail and Manage) item "Design tile names…" (`ui.graphics.tileNames.design`, run through
  the dispatcher's operator path like any control action); the "Design tile names…" button in the Manage inspector of the Tile names row (automation id
  `TileNamesDesignButton`); the same button at the top of the Tile names look editor (`BuilderTileNamesDesignButton`; refused with the
  way out while the editor holds unsaved look changes, because the Designer takes the private draft). The control action
  `ui.graphics.tileNames.design [variant]` (full by default, or compact; UI only, never changes Program; Mac blocked, STU) opens the
  same thing from Companion, OSC or HTTP. It **opens first and moves to the Graphics tab only when the plates opened** (review I1,
  fix round 1): a refusal (no Tile names row, "There is no Tile names row yet. …"; an install the core refused; a busy editor) leaves
  the operator where they are, the Studio rail say, and is reported there: on the graphics status line every rail and Manage view
  mirrors (`GraphicsPlayoutService.ReportStatus`), on the invoking row's own status line (the dispatcher's report) and in the command
  status. Probe: the refused and the opened row-menu runs from the Studio tab in `tile-names-designer`.
- **Edit design… stays the look editor.** On the Tile names row, Edit design…, the rail's EDIT and an edit link open the look editor
  even when the row pins designs (`OpenGraphicInDesign` skips the design jump for Tile names; the row menu's Edit design… never carries
  an `edit://design` link for it). The plates themselves are Design tile names….
- **The Designer in tile mode.** While the draft is a linked plate (`GraphicsTileNamesDesigns.CurrentVariant` not null) a tab strip
  under the header shows **Full plate** / **Compact plate** (`DesignerTileVariantFull` / `DesignerTileVariantCompact`; the open one has
  accent text and border and UI Automation item status "Selected"; built once, visibility toggled). A tab opens the partner design;
  the plate left keeps its unsaved edits. The save action reads **Save to Tile names** (`DesignerSaveToTileNames`) and calls
  `SaveToRowAsync`; Save, Save to playlist and Use for Zoom lower thirds are hidden, because a plate reaches the row only this way. The
  status line shows **only the final result** (coordinator carry-over, review of Task 3.4): nothing is written while the save runs (the
  button reads "Saving…"), so "No design changes to save." or a "Saving…" line never flickers before a refusal. Success reads "Saved.
  Tile names use the new design now." (or `TileNamesLookShowAgain` while a plate is up); every refusal below lands there.
- **The look editor on a designed row.** The looks heading reads "Start from a look" (`StartFromLookHeading`, shown in the step
  heading's capitals) and, on a row with designed plates (`HasDesignedPlates`), `StartFromLookNote` sits under it. A save goes through
  `GraphicsTileNamesLook.EditorSave`: the same look (colours, place, size, motion edited) keeps the compact pin; a picked look is
  `FromLook` and replaces the pair. Its size check is `EditorBudgetRefusal`: a designed row uses the designs' measured
  `plateAdmissionBytes` with `GraphicsTileNamesDesign.BudgetRefusal` (unmeasured or unlisted refuses honestly); a pack row keeps the
  heaviest pack's measured figure. Manage's "Tile name style" picker on a designed row reads "Your designed plates", shows the same note,
  and a pick there is `FromLook` too.
- **Probe:** `tile-names-designer` in the graphics layout probe (a stand-in core answers the template installs through
  `StudioViewModel.GraphicsDesignCoreForProbe`). Captures `tile-names-designer-{full,compact,refusal}-{1360x768,1600x900,1080p}.png`,
  `tile-names-look-editor-start-from-a-look-{1360x768,1080p}.png` and `tile-names-designer-manage-entry.png`.
- **Contract and budget refusals** (`GraphicsTileNamesDesign`, Task 3.3, nothing saved on any of them): not a lower third, "Tile names: a
  name plate must be a lower third design. Nothing was saved."; no `name` text variable, "Tile names: the plate needs a text variable
  called name (each person's name goes there). Add it under Variables, then save again."; a required `title`, "Tile names: title must be
  optional, because some people have no title. Untick Required on title, then save again."; any other required variable without a
  default; too tall, "Tile names: the compact plate is N px tall at this size; it must be at most 58 px to fit a 90 px tile. …" (full: at
  most 148 px for a 180 px tile); over budget, "Tile names: these plates would need N MiB of graphics memory for 16 people (full and
  compact plates); the limit is 64 MiB. Simplify the design or pick a smaller size. Nothing was saved." The budget is 16 × (full +
  compact) × scale² of the core's measured `plateAdmissionBytes`. **An unmeasured plate never passes it** (absent or 0 means the core
  has not measured it): Save refuses with "Tile names: the core has not measured this plate yet. Try Save again in a moment. Nothing was
  saved." (tested for either plate of the pair, `SaveToRowRefusesAnUnmeasuredPlateAndPinsNothing`).
- **Install refusals read as sentences** (fix round 2). Every install the core refuses (a design opened, created or saved, a playlist
  pin, the social card) goes through `GraphicsInstallReasons.Describe` inside `GraphicsTemplateInstall`, whether the core refuses at
  once or the queued install fails: `template-library-capacity` "The graphics library is full. Remove an unused design or graphic, then
  try again." (and the eviction retry keys on that sentence); `template-library-busy` / `template-import-busy` /
  `graphics-command-overloaded` "The graphics engine is busy. Try again in a moment." (only after the install path's own bounded
  retry: those three transient codes are retried, at most 3 tries 300 ms then 700 ms apart, 1 s in all, `GraphicsTemplateInstall.
  BusyTries` / `BusyRetryWaits`, final review I7; a refused list after an accepted install is never re-sent, and the acceptance probe
  presses "Design tile names…" once and fails the case on any refusal); manifest size, image store full, too many images,
  immutable version, reserved id and a reused request id each have their own sentence; image, package, pack, damaged-file
  (`template-json-*`) and other validation codes (`template-*`) read by family with the code in brackets; anything else is "The
  graphics engine could not install this design (code: X)." A test reads every code from the native install sources, so a new code
  cannot reach the operator raw. The Cues & automation workspace (`GraphicsWorkspaceSession`) reads its own operations the same way
  (final review M2): an install refusal through `GraphicsInstallReasons.Describe`, any other refusal through
  `GraphicsCoreReasons.Describe`, so its status line never shows a raw code such as `template-library-busy` or `revision-conflict`.
- **On air every plate is the pinned pair.** `Ensure` creates each person's plate on the pinned full design (the compact design when
  they have no title) and sends the compact design as the plate's `tile`; the sync and the tie arm (`ArmTiedRowsAsync`) both go through
  it, so hidden and armed plates are recreated on the pinned pair at once (remove + create). `GraphicsTileNamesLook.Signature` includes the
  compact pin, so a save that only moves the compact re-syncs the plates. A plate drawn with the compact design gets no `title` field on a
  guarded rename (`PlateFields` treats the plate's own `tile` template as compact, not only a pack's `-compact` id).
- **The Update rule for designs.** A new design, or a new version of either pinned design, is a look change: `TileLookChangedOnAir` is true
  when a drawn plate's template version differs from the pair's version for that template, or its `tile` compact version differs from the
  pair's. `RowDesignChangedOnAir` reports it, and Update is refused with `TileNamesLookShowAgain` (checked before the generic pin-moved
  refusal, so the words are the tile names ones). An aired plate (on Program, held, armed, Show pending, or cued by a Shot Layout's guarded
  cue) keeps both its template and its compact copy: the core rebuilds Program's compact from the draft on any Update, so moving the
  draft's `tile` would put the new compact design on air without its entrance. The new design arrives at the next Show after a Hide.
  **A plate that is only cued follows at once** (review ruling, task 3.5; the service rule that edits reach Preview at once): it is not on
  air, so `Ensure` re-creates it on the pinned pair like a hidden plate, and the tile sync (`SyncPlate`) or `RefreshRowCueAsync` cues it
  again with its own `rideTake`. Preview shows the new design and the next Take carries it; Program is untouched. This matches
  `GraphicsTileNamesLook.SavedNote` ("Tile names not on air take the new look now"). A Shot Layout's guarded cue is the exception: it
  keeps the design it was cued with (re-creating it would break the layout Take's revision guard). Instead `IsPreparedLayoutCurrent`
  turns false while any of its Tile names plates is off the row's pinned pair (`PlateOffPinnedPair`), so the Take is refused ("The Shot
  Layout cue changed. Cancel and cue it again."), never a silent Take of the old design. Cueing the layout again re-creates the plates on
  the new design. **Colours and text still follow
  Update**: a palette or `BrandOverrides` change on a designed plate goes to the drafts, the row turns amber, and Update carries
  `palette` and the names to Program.
- **Start from a look.** Picking a pack look for a designed row is `GraphicsTileNamesLook.FromLook(row, packFull)`: the pack's full
  template, `TileCompact = null` (the plates follow that pack's own pair), with colours, place, size, motion and the row's identity kept.
  The editor says so with `StartFromLookNote`: "Picking a look replaces the designed plates on this row. Your designs stay under Your
  designs." The designs are not deleted.

**No row leaves silently; no layout dangles.** `GraphicsWorkspaceLibrary.Log` (the shell sets `LaunchLog.Write`) gets a
`graphics: playlist: …` line for every removed row, kind change, layout that lost a graphic and newly dangling layout reference
(`GraphicsLayoutReferences.ChangeLog`, run after every successful save). A playlist save that drops a row takes it out of every
shot layout in the same write (`WithoutRows`); Remove graphic is `RemovePlaylistRowAsync` and its confirm names the layouts it
leaves. A layout that already names a missing graphic (older shows) is refused at Cue and Take before any side effect, with the
graphics named (`GraphicsLayoutReferences.CueRefusal`, also `LayoutBlockedReason`), and Manage shows a flag
(`ManageNotice`) with **Recreate Tile names** when the missing id is `tile-names*` and the show has no Tile names row: an explicit
operator action that adds a fresh, untied Tile names row under that id (`RecreateTileNamesRowAsync`); nothing is shown.
`SaveShotLayoutsAsync` still refuses any layout list naming a missing row (shared Mac vector
"missing-row-in-another-layout-blocks-save"), now naming each layout and the way out: "Shot layouts name graphics that are no
longer in the playlist: 'Panel' names logo. Open each named layout in Edit layouts and remove or replace the missing graphics, then
save again." (`GraphicsLayoutReferences.SaveRefusal`; the Mac `GraphicsLayouts.saveRefusal` uses the same words). The layout
editor shows "No longer in the playlist: …" before Save (`EditorNote`, beside the missing-scene note), and a Save that dropped them
says so in the status line (`SavedNote`). The repair never drops a layout reference itself.

**Startup repair (once per show, `TileNamesRepaired`).** `GraphicsTileNamesRepair` runs strictly after the P2 and P4 migrations
have finished (`GraphicsTileNamesRepair.Waits`: the P4 task must be complete, never two playlist saves at once) and once the
template catalog is known; it re-reads the document after its backup. A row whose id is `tile-names*` on a tile name template
whose kind is not Tile names gets its kind back (any other row on a tile name style is the operator's choice and untouched) (id, name, hotkey, style
kept; fields, placement, Sources mappings cleared), and if the show still has no Tile names row but a layout names a missing
`tile-names*` id, a Tile names row is recreated on the default pack's tile name template. One copy is written first
(`<doc>.tile-names-repair-<stamp>.bak`; a failed copy stops it), rows and the flag are saved in one write, every line goes to
launch.log ("graphics: Tile names repair: …") and the notice to Manage. A row that is on Program, Preview, armed or held is left
for the next launch (flag stays false). It never shows anything and never touches Program; a read-only hosted console skips it.

## Row thumbnails

Rail and Manage rows show a 64x36 picture of what Show would draw. The core renders it (`graphics-template-thumbnail`, at most
256x144 PNG, 32 KiB, cached by Program's content hash, budget-charged, 8 queued, 32 subjects, 48 cached) and the shell asks over its own gateway lane,
so a thumbnail can be late or refused but never makes an operator command refuse. The snapshot carries only thumbnail metadata
and `thumbnailsRevision`; the pixels come from the lock-free `graphics-template-thumbnail-fetch`, fetched only when a row's key
becomes ready with a new revision, so no operator reply or snapshot poll pays for pictures (P2 Task 12). A refused or missing picture is an honest
empty box (WEB / CC / TILES labels for rows with no template render), never a stale picture of other content. Wire and shell
detail are in the "Row thumbnails (core, P2)" and "Row thumbnails (shell, P2)" bullets under "One truth for Preview and Program".

## Shot Layouts

A shot layout is one button that cues a scene and the graphics that belong with
it, so a single Take changes the picture and the graphics together (that is what
the core-side "cued graphics ride the Take" work exists for). The SHOT LAYOUTS
row sits under the On Air strip in the Graphics tab and in the Studio rail. Click a
layout to select it (it does not cue on first click, spec 6.1); the selected
layout offers **Cue** and "Cue and Take" (or "Take" for a guarded layout once prepared). The outlined card is always what those buttons act on (`GraphicsLayoutSelection`); if a different layout is prepared, acting on the selected one cancels it first. "Edit layouts" opens
the editor to name it, pick the scene, tick the playlist rows, set its Shift+F
key and choose whether it plays out other graphics.

`ShotLayout { Id, Name, SceneId, RowIds[], Hotkey ("Shift+F1".."Shift+F11" or
blank), PlayOutOthers }` persists on the graphics document as `ShotLayouts`
(older documents load it empty). The default playlist installs
four presets:

| Layout | Scene | Rows | Hotkey | Notes |
|---|---|---|---|---|
| Open | `intro` | Show title, Logo | Shift+F1 | |
| Two-up | `interview` | Guest name | Shift+F2 | |
| Panel | `panel` | Guest name, Logo | Shift+F3 | |
| Clean | none | none | Shift+F11 | `PlayOutOthers`: plays every Program graphic out; Ctrl+Shift+F12 is Clear all |

Cue (`graphics.layout.cue`) selects the scene to Preview through the same
`SelectScene` path as the Scenes page and `scene.select`, then does Cue for
each row. A Guest row cues the entries bound to the slots that scene routes (Show
Input slot routes and fixed Zoom participant routes); when none resolve it cues
the current Program subject. `PlayOutOthers` plays out Program graphics the layout
does not carry. The scene and playlist references are checked before cueing. A layout
whose scene is no longer in the show, or that names a playlist row that no longer
exists, is refused whole with the reason, never silently skipped. Cue and Take
(`graphics.layout.take`) runs the ordinary Take afterwards (a layout with no scene
and no rows only plays out).

Control API: `graphics.layout.list` (read; layouts, the show's scenes, preview
and active scene ids), `graphics.layout.set` (`layoutJson`, upsert by id; refused
when the scene or a row does not exist; a hotkey held by another layout moves),
`graphics.layout.remove` (`layoutId`), `graphics.layout.cue` (`layoutId`),
`graphics.layout.take` (`layoutId`). `ControlState.GraphicsLayouts` carries id,
name, sceneId and hotkey; OSC feedback adds
`graphics/layout/<id>/name|scene|hotkey|onPreview`.

### Shot layouts and scene ties (P3)

A layout that names a scene sends `graphics.cut.ties {sceneId, suppressEntries}` right after it selects that scene to Preview and before it cues any row (the plain path and the guarded `PrepareLayout` path). `suppressEntries` is the layout's `PlayOutOthers`. A refusal refuses the layout: `"{layout}: could not set the scene's tied graphics for this Take: {reason}"`. A layout with no scene sends nothing. Cancelling a prepared layout (`graphics.layout.cancel`) sends `{sceneId:"", suppressEntries:false}`; the core also drops the arm when Preview moves to another scene.

Reconciliation, in the core:

- The layout's own rows are the Take's riders. They win over entering ties in interacting slots (P2's one slot table), and a rider is exempt from that cut's exit rule. The same cut still brings the scene's other tied graphics: the Take is the one-off tie plus the scene's ties.
- `PlayOutOthers` wins: that Take brings no tied graphic that the layout does not carry. Ties come back on the next ordinary cut into the scene.
- An ordinary Take (Cue then Take) arms with `suppressEntries:false`; a guarded Take reaches the same rule through `commitLayoutTake`.

Manage's layout editor shows a hint under each layout: "Also brings {names}, tied to {scene}." or, with `PlayOutOthers`, "Taking this layout keeps {names} (tied to {scene}) off for that Take." (`GraphicsSceneTieRules.LayoutHint`).

**The migration offer is never silent.** `GraphicsSceneTieMigration.Offers` lists each layout with a row that could travel with its scene (single-instance, no layout `RowSettings`, not hidden in that scene, not already tied to it). Manage shows a dismissible notice, "Shot layouts can travel as scene ties.", with Review, once the one-time Tile names migration has run and until "Don't ask again" (`SceneTieOfferDismissed` on the document, additive). Review opens "Scene ties from shot layouts": one UNCHECKED box per layout with its notes, and the buttons "Convert selected", "Don't ask again" and "Not now" (Escape is "Not now"). Nothing converts until "Convert selected", which saves rows, layouts and the flag in one `SavePlaylistAsync`, logs each line to `launch.log` ("graphics: scene tie migration: ..."), then arms the tied rows. Converting never touches Program or Preview. Each accepted layout keeps its scene, hotkey, `PlayOutOthers` and the rows that stay (with the reason in the note). A layout with `PlayOutOthers` is never offered (its own Take suppresses every tie entry, so a converted row would vanish from that very Take); the dialog lists it as "<layout> (<scene>): not offered: this layout plays out other graphics." (`GraphicsSceneTieMigration.NotOffered`).

### Data-aware Shot Layouts

In **Graphics → Manage → Edit layouts**, tick the playlist rows to carry and
expand **Values and data** on a selected row. Use the playlist's published data
or pin one of the available revisions. You can also override declared text,
number, Boolean and color variables for this layout. The editor uses the
row's current template
schema. A pin that has aged out or a field that has changed type blocks Cue
until you correct the layout.

Select the layout card to Cue it. The status lists the selected scene, each
graphic, and its captured dataset revision. **Cancel layout** releases its
private cues. When the status says **Ready for Take**, use **Take** in Graphics
or Studio. A Shift+F1 through Shift+F11 layout hotkey still cues the layout.
A data refresh after Cue leaves the captured values intact. Explicit
publication and live follow apply to the Program row after Take.

The core validates the prepared scene and all cue revisions together. A failed
check holds Program. **Play out other graphics** takes effect when the guarded
Take commits. **No scene change** keeps the current Program scene and routes.
A cold cut holds the outgoing picture and graphics while the incoming media
warms. If the Take reply is interrupted, **Check Take** reads the original
operation receipt. A refused attempt needs a fresh Cue.

The optional Shot Layout row settings use the existing document and
`graphics.layout.*` actions. Older layouts without row settings retain their
existing Cue, Take, and Clean behavior. A pin references the row's published
copy or the latest accepted source data. Available revisions can show their
load time.

## Guest names from Sources

The Guest row is one row with one entry per Show Input slot bound to a source
(Zoom participant, capture device, media). With "From Sources" on (the default)
each entry's name and title line come from the Sources page text for that source
(`SourceLowerThirdText`), so renaming a person in Sources renames their lower
third; the inspector shows the title read-only and offers "Edit names in
Sources". A bare F1 or "LT in" plays in the entry for the source currently on
Program. Entries are re-projected whenever the roster or the Sources text
changes; nothing is pre-created in the core.

## Names list (one row, many people)

A lower third built in Design can carry a **names list**: one line per person,
`Name, Title` (a two-column CSV pastes or imports straight in; a `name,title`
header is skipped; quotes are stripped). The row saves as a Title-kind row with
`variants[] { id, name, title }`; Names from Sources is off for a list because
the list is the binding. On the rail the row expands like a Guest row, one entry
per line with its own Show / Cue / Hide, and the row's bare hotkey (or
`graphics.playIn <rowId>` with no sourceId) shows the line **after** whichever
line is on Program, wrapping to the first. `sourceId` for a line is
`variant:<id>`; ids are slugs of the name and survive a re-save so a line on air
keeps its instance. Hide on the row with no sourceId takes every line of that
row off Program.

## Rail BRANDING switches and DATA cards (W4 Task 4.8)

The new rail's BRANDING section is `GraphicsRailBranding`: one row per Logo, Live bug and Sponsor row (`GraphicsRailSections.SectionOf`): the row's 64x36 picture (the SHOW tiles' thumbnail source; the kind label LOGO / BUG / SPONSOR when the core has none) with the F-key tag on it, a 2 px tally ring on the row (red on air, green cued, hairline off), the row name over a second line ("on air 0:13" with live time, "held", "cued", "off") and a ToggleSwitch whose on-fill is the tally red (no theme blue anywhere in the rail; `GraphicsRailLook.TallySwitch`). The switch shows the core's state only (on = `TallyOf.Kind` is on air or held, `GraphicsRailSwitchModel`); a click sends `graphics.row.toggle` through the operator path and changes nothing locally, so a refusal or an ignored toggle snaps the switch back and the core's reason shows under it.

The DATA section is `GraphicsRailData`: a card per Data row with Show / Hide and the amber Update, the Q&A approval queue with a Mukana source connected (collapsed by default, its header carries "N waiting") or the Q&A row's local question queue without one (Task 8.3, see "Q&A without a Mukana source"), Load / Publish data (quiet secondary buttons beside each other, in the rail type scale: 11 px muted lines, plain words such as "Loaded revision 2 · published revision 1") with the crawl transport, and the countdown transport (disabled buttons stay readable, 3:1 or better). The data UI was moved, not copied: `GraphicsRailData.QuestionQueue` and `GraphicsRailData.DataActions` (formerly `GraphicsPlayoutControl.Data.cs` and `.Feeds.cs`) are the one implementation the old rail's EDIT and the new cards both call, and the crawl and countdown enabled rules and words live in `GraphicsRailDataBehavior`. Both controls take a `Studio` property, write in place, replace a card body only when its content signature changes, and detach on `Studio = null`.

**Picture-rail polish (W4 Task 4.10 fix round 1).** A changed on-air tile keeps its picture clean: the amber "Changed · Update" strip sits under the caption in the state line's place (the tile keeps its height; a refusal or notice keeps the line), and the time chip stays on the picture over its scrim. The ON AIR pill for Tile names reads "Names · N"; a pill that cannot fit beside the 16:9 key preview wraps to a full-width line under it (at the 300 px minimum every pill sits under the preview and the name may squeeze). The collapsed 44 px column has one entry per row (Tile names appears once) and an amber ring for a changed graphic. FOR THIS SHOT's switch label is "Name people" (the full phrase and the state sentence are the tooltip and help text; with no Program scene the switch is disabled and the tooltip says so).

## Rail ON AIR: the live key preview (W4 Task 4.5)

The rail's ON AIR section is `GraphicsRailOnAir` (AutomationId `RailKeyPreview`): a 16:9 picture over a checkerboard, then the existing `GraphicsOnAirStripControl` (the "N on air · N held · N cued · N armed" count, Hide all with its Ctrl+Shift+F12 confirm through `GraphicsPlayoutActions.InvokeFromOperatorAsync`, and the on-air chips). The picture is the core's graphics-only key of Program (the "KEY · PGM" corner label), not a picture of Program: the core renders it only while leased (`docs/reference/ndi-graphics-key.md`, "Studio key preview") and it follows Fade to black as the key does.

- **The lease** is `GraphicsKeyPreviewLease`. It sends the core's top-level request `set-graphics-key-preview-demand {leaseMs:3000}` (`IGraphicsKeyPreviewTransport`, like `set-source-preview-demand`; never a `media-core-sync`, so a renewal builds no snapshot and raises no shell snapshot apply) once a second while all four conditions hold (`GraphicsKeyPreviewConditions`: a Studio is attached, the rail is expanded, the Studio tab is active, the window is visible) and `leaseMs:0` once when any stops. A new core epoch (`GraphicsCoreEpoch`) stops the lease and starts it again on the new core only if it is still active. Sends are chained on the thread pool and never run on the UI thread; a failed send is logged and the next renewal is the retry; `Dispose` sends nothing, so a crashed shell is covered by the core's own 3 s expiry. It sends no Program-targeted command. Tests: `GraphicsKeyPreviewLeaseTests` (`KeyPreviewLeaseStopsWhenRailCollapsesOrTabLeaves` pins review focus 5).
- **The picture** is a `VideoSurfaceHost` (transparent backdrop, key `graphics-key-preview:<epoch>`) bound to the `graphics-key-preview-shared-texture` fact (`StudioViewModel.GraphicsKeyPreviewChanged`, UI-thread). It exists only while the core has a texture and the lease is active, so a stopped lease leaves no swap chain behind.
- **Honest states** (`GraphicsKeyPreviewWords`): `unsupported` (Metal, stub) says "Live key preview is not available on this computer."; nothing on Program says "Nothing on air" over the checkerboard; no texture yet says "Starting the key preview…". `GraphicsKeyPreviewFeed` keeps the texture monotonic: a snapshot (which can be captured before the fact and arrive after it) never erases a texture; only a newer fact replaces it, the rail stopping the lease retires it (a new lease always re-announces), a core respawn takes the dead core's frozen picture away ("Starting the key preview…" until the new core's fact), and `unsupported` clears it. Every fact carries `CoreGeneration` (`CoreGenerationCounter`: a local supervisor takes the next one at each spawn, a hosted one sees a new pid); the supervisor drops a fact whose process is no longer current and the feed drops a late or host-replayed fact from an older generation. The Companion preset "Hide all graphics" (HIDE ALL) and the Mac Operate pane button follow the rename; preset id, action id and Mac method names are unchanged. Minimize rests on `XamlRoot.IsHostVisible` + `XamlRoot.Changed`, the pair `VideoSurfaceHost` already gates its CPU preview on; that a real minimize flips it, the checkerboard/alpha look and native ContractParity are owner-gated / CI checks.
- **Hide all.** The rail button is "Hide all…" (renamed from "Clear all…", coordinator ruling 2026-12-01, fix round 1): `GraphicsOperateWords.ClearAll` / `ClearAllTitle` ("Hide all graphics?") / `ClearAllConfirm`, the refusal "Hide all needs the window open to ask first." and the blocked reason "Close the open dialog to hide all." The constant names, the `PlayOutAll` action id, Ctrl+Shift+F12 and the confirm behaviour are unchanged; older sections of this file that say "Clear all" mean this button.

## Clocks and countdowns

A "Clock or countdown" graphic built in Design stores its settings on the row
as `clock` (`mode` wall|countdown, `format` hms|hm or ms for countdowns, `finish` hold-zero|hide,
`durationSeconds`; zone is the computer's local time). When the row is cued or
shown the service sends `graphics.clock.control configure` to its instance
(with the instance revision and its current clock revision, 1 on a fresh instance;
the saved settings change; a template without a clock refuses harmlessly). A
countdown starts from the Data section of the rail. Start, Stop and Reset call
`graphics.playlist.clock <rowId> <action>`. Start prepares a saved countdown
off air and resumes it after a stop. Show and Hide control its visibility.
See [sports scoreboards and external game clocks](sports-scoreboard.md).

## One truth for Preview and Program (#1072)

Before this change a lower third could show in Preview and vanish on Take:
Preview rendered the cued scene's graphics while Program keyed a separate legacy
overlay (`key:lower-third`) under its own enabled/suppressed flags, and the Take
copied routes, overlays and captions but never graphics.

Now Cue / Show / Hide drive native **graphics instances** only
(`native/src/graphics/GraphicsInstances.cpp`), one instance per playlist entry
(`playlist-<rowId>` or `playlist-<rowId>-<sha256(sourceId)[:12]>`), and the core
makes the Take carry them:

- `graphics-instance-cue` accepts `rideTake` (default true). A Rehearsal
  automation cue sends `rideTake=false`.
- The Take calls `GraphicsInstances::promoteCuedForTake()` at its cut
  (`MediaCore::promoteTakeRidersIfDue`: in the Take's scene load when nothing is
  cold, at a cold-media hold's release otherwise, so a rider never draws over the
  held shot; lossless cold cut Task 6, `docs/reference/take-tracing.md`):
  every cued, ready, `rideTake` instance is shown from its cue and its cue is
  cleared, so it leaves Preview and does not ride the next Take. Slots (P2):
  the most recently cued wins against every cue it would hide or be hidden by
  (same slot; Lower third and Tile names while Lower third suspends Tile names;
  Full screen with either). A Tile names winner brings its whole group; each
  winner replaces the Program occupant with its exit; the losing cues stay on Preview
  for a later Take, so one Take never shows a graphic and evicts it. A Rehearsal
  cue never displaces Program. A guarded Shot Layout Take with two such cues is
  refused whole (`layout-slot-conflict:<id>`). Full rules, including wait
  timing and the Full screen exit hold, are in
  [`volt-native-instances.md`](volt-native-instances.md) ("Slots").
- **Shell slots (P2 Task 6, `GraphicsPlayoutService.Slots.cs`).** Production playout (`slotsEnabled: true`; Design creates
  and restores and the social card pass `SlotsEnabled`, the preview probe and vector hosts do not) sends each row's `slot`
  (its choice or `GraphicsSlotDefaults` family default) and `stack` on create. A changed slot on an existing instance is
  sent alone first (`graphics.instance.update {target:"cue", slot, stack}`), then the ordinary cue refresh. When the core
  reports `slots.configured:false`, playout sends the show's `SlotSettings` once per core epoch
  (`graphics.slots.configure`; a refusal is not retried within that epoch). When a configured core's settings differ
  from the loaded show's (another show, a reload, a save), playout reconfigures once per (epoch, settings); the
  explicit `graphics.slots.settings.set` reuses an identical send already in flight or accepted. A held graphic (`suspendedBy` non-empty,
  including its `exiting` phase, or visibility `suspended` / `waiting-for-slot`) is in `Strip.Held` with `Held` /
  `HeldBy`, never in `OnProgram` (tally, `LowerThirdOnAir`, ControlState, OSC, Companion). Hide, Clear all, LT out,
  layout play-out and the row toggle all reach held graphics (Hide cancels a wait), in `HideOrder`: held graphics first
  and every graphic before its suspenders, because a suspender releases as its exit starts and the held graphic would
  replay its entrance on Program before its own hide.
  Owner rulings (round 2): a toggle on a held graphic is Hide, it ends the hold and the graphic does not come back
  (`RowUp` = OnProgram + Held for the row toggle, F-key and row menu; `GuestLowerThirdOnProgram` counts held for the
  compatibility lower-third commands; "set on" for a held subject replays nothing). Update on air works on a held row with a Program
  copy (`IsPresented`): only edited keys reach the Program copy, so the restored graphic shows the edit, and the amber
  Update state shows as for on-air rows. A held chip's air clock reads "held" (`GraphicsRailText.AirTime`); the clock
  keeps running while held, so time on air resumes from the original Show. A failed auto-configure that is not
  `invalid-slot-settings` is retried on the next snapshot after a backoff (1 s doubling to 30 s), with "Retrying" in
  the playout status. `OutcomeOf` / `HintOf` predict a
  Show from core occupancy and the strip: "will replace …", "hides … until it ends", "stays hidden under …".
- **Slots in the operator surfaces (P2 Task 7).** The rail shows a short slot badge beside each row name (`GraphicsSlots.ShortLabel`:
  LT, TN, TL, TR, BL, BR, SB, TK, CLK, FS; none for Free, from `EffectiveSlot`, so Stack instead hides it) and, under the row (or under
  each guest line), a one-line hint from `HintOf(entry)`; a cued ON AIR chip shows the same hint. Badge and hint are written in place by
  the refresh (`Text` and `Visibility` only when they changed), so a strip tick rebuilds no row card
  (`rail-hint-refresh-does-not-rebuild-rows`). Held chips follow the on-air chips in ON AIR: dimmed, the clock reads "held", and a second line
  reads "hidden under <suspender>" or, waiting for a slot, "waiting for <graphic> to leave" in amber (pending, never the red of Program);
  each keeps Hide, Update on air and the chip menu, and the count reads "1 on air · 1 held". Graphics → Manage adds a slot column per row
  (picker: "Automatic (<family default>)" then every slot but Tile names, plus a "Stack instead" check box; a Web page or Caption row shows a
  disabled "Free", a Tile names row a disabled "Tile names") and, under the header, "When replacing" (Overlap (wipe through) / Wait for
  exit) and "Lower third hides tile names". Both save the show (`SaveRowSlotAsync` / `SaveSlotSettingsAsync`) and the settings then go to
  the core (`ConfigureSlotsAsync`); Program and Preview never change. Saves run one at a time and a refresh leaves the pickers alone
  while any is pending. The row menu has Slot ▸ (Automatic, each slot, Stack instead; `graphics.playlist.slot.set`, a harmless action, so no
  Program label rule applies). Companion/OSC: `ControlGraphicsPlaylistRow.Held`, OSC `graphics/row/<id>/held`, feedback
  `graphicsRowHeld<id>` in the app's dim grey `#5C656B` (listed before Preview and Program on the toggle preset, so green and red win).
- `graphics-instance-trigger action=show target=cue` (Show from Preview) also
  clears the cue. `action=uncue` (Remove) clears exactly that instance's cue and
  touches nothing on Program.
- **Instances are the only lower-third authority (P1; #1166 is fixed in code, pending owner verification on an installed build).**
  The legacy keyer was retired in 1.3. On core ready (the first native graphics
  state of each core epoch) the shell sends `graphics.authority.set
  lower-third instances` unconditionally, retrying every 5 s while the core
  still reports legacy (`StudioViewModel.EnsureInstancesLowerThirdAuthority`).
  `graphics.authority.set` keeps its id but refuses `"legacy"` with "The legacy
  lower third was retired in 1.3." (`GraphicsCommandGateway.LegacyAuthorityRetired`,
  before any core check). The shell never enables `key:lower-third`: every
  production sync sends it hidden (`RetiredLegacyLowerThirdKey` is null) and
  `UpdateProgramLowerThirdKey` only ever drives `ProgramLowerThirdKey` hidden,
  so a key an older session left enabled is cleared on the first sync.
- The compatibility commands `graphics.lowerThird.toggle/set`
  always drive the Guest row for the current Program subject
  (`GraphicsPlayoutService.ApplyLowerThirdIntentAsync`); the toggle state is
  `GuestLowerThirdOnProgram` (strip truth). Without a Guest row Show is refused
  with `NoGuestRowReason`; there is no assigned-look, managed-cue or legacy
  fallback. The footer's legacy flyout (position, build in/out, timing, Rebuild)
  is gone. `ControlState.LowerThirdOnAir` is `GraphicsLowerThirdOnAir` only.
  `automation.lowerThirds.set` always drives the native automation rules, whose
  cues and shows appear in the strip as "auto".
- `graphics.graphic.toggle` keeps its id and `graphicId` parameter but is
  `graphics.row.toggle`: the id is a playlist row id
  (`StudioControlSurface.RouteActionId`), and an unknown id is refused with
  graphics.playIn's "Playlist row '<id>' does not exist.". The retired overlay
  list is not reachable from the control API.
- The workspace's Studio-look assignment UI (Use in Studio, Studio look caption,
  follow-source checkbox, Remove Studio assignment) is gone; its guidance reads
  "Add it to Show graphics, then Show it from the rail in Studio." A stored
  assignment is ignored. `graphics.studio.assign` keeps its id but always refuses
  with "Studio look assignment was retired in 1.3. Add the design to Show
  graphics instead." `GraphicsStarterWorkflow.AddAsync` (Save graphics) never
  assigns; its success message points to the Studio rail.
- The Graphics page's "Existing overlay controls" drawer (Live keyer, legacy
  lower-third designer, Brand kit) is gone. Browser overlays (DSK) and captions are Web page and Caption rows (below).
- Once per profile (`ProductionOutputPreferences.LegacyOverlaysMigrated`, an
  additive field, no version bump) `LegacyOverlayMigration.Migrate` turns each
  enabled legacy graphic (lower third, bug, image; not `automation-*` or
  captions) into a Title, LiveBug or Logo row (`legacy-<id>`, curated
  `compact-solid` / `clock-panel` / `corner-logo` v1, no hotkey, not on air) and
  writes one `legacy-overlays:` line per conversion to `launch.log`. Legacy
  graphics are session-only (`ProductionCatalog.DefaultGraphics` is empty), so in
  practice the startup run converts nothing and only records the flag.

## Where things live

| Thing | Code |
|---|---|
| Rows, entries, strip model, Show/Out sequence, auto-out timer, shot layout cue | `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.cs`, `Models/GraphicsPlaylist.cs` (`GraphicsPlaylistRow`, `ShotLayout`) |
| Persistence (additive `Playlist` and `ShotLayouts` on the show document, schema 2) | `Services/GraphicsDocumentStore.cs`, `%LOCALAPPDATA%\CoreVideoPro\graphics\default.json` |
| Default playlist and preset layouts from the curated templates | `Services/GraphicsWorkspaceLibrary.Playlist.cs` (`DefaultPlaylistFor`, `DefaultShotLayouts`, `SaveShotLayoutsAsync`) |
| ViewModel seam (strangler partial; scene select + routed guests for layouts) | `ViewModels/StudioViewModel.GraphicsPlayout.cs`, routing in `StudioViewModel.StudioLowerThird.cs` |
| Control API and state | `CoreVideoPro.Control/ControlActionRegistry.cs`, `ControlState.cs` (`GraphicsStrip`, `GraphicsPlaylist`, `GraphicsLayouts`, `LowerThirdOnAir`), `WinUI/Services/StudioControlSurface.cs` |
| Design surfaces | `Controls/GraphicsBuilderControl.cs` (builder, Your designs, Shape & layers, Cues & automation), `Controls/GraphicsDesignerControl*.cs` (Designer), `Controls/GraphicsWorkspaceControl*.cs` (Cues & automation), `Services/GraphicsDesignSurfaces.cs` (one surface at a time); decisions in MediaCore `GraphicsBuilder`, `GraphicsDesignWorkflow`, `GraphicsDesignerModel`, `GraphicsSnap`, `GraphicsPreviewSamples` |
| Motion | `GraphicsDesignerControl.Motion*.cs`, `GraphicsTemplateEditor.Motion.cs`, `GraphicsMotionModel.cs`; native units, phase clock and atlas layout in `GraphicsMotion.*`, drawn by the Windows D3D11 compositor |
| Rail and Manage UI | `Controls/GraphicsRailControl.cs` (Studio rail), `Controls/GraphicsOnAirStripControl.cs` (ON AIR chips), `Controls/GraphicsPlayoutControl.cs` (`Mode` Full / Rail / Manage), `Views/OverlaysPage.xaml` (Design / Manage toggle), `Views/StudioWorkspace.xaml` (rail column, header compaction), `GraphicsRailLayout`, `GraphicsAirClock`, `GraphicsRailText`, `GraphicsOperateWords`, `StudioBrushes` (Air / Preview / Pending) |
| Hotkeys, confirms, menus | `Services/GraphicsHotkeyRouter.cs`, `GraphicsPlayoutActions.InvokeFromOperatorAsync`, `GraphicsConfirm`, `GraphicsRowMenuBuilder` |
| Update, feeds, non-instance rows | `MediaCore/Services/GraphicsPlayoutService.Update.cs`, `.Feeds.cs` (Q&A / Headline), `.Questions.cs` (Q&A local queue, Task 8.3), `.NonInstance.cs` (Web page, Caption), `.Palette.cs` |
| Companion presets | `companion-module-corevideopro/src/graphicsPresets.ts` |
| Legacy migration | `WinUI/Services/LegacyOverlayMigration.cs` (once per profile) |
| Core | `native/src/graphics/GraphicsInstances.*` (`rideTake`, `promoteCuedForTake`, `uncue`), `native/src/core/MediaCore.cpp` (`beginTakeTransition`) |
| Show palette | `MediaCore/Models/GraphicsPalette.cs` (model, resolve, migration), `GraphicsWorkspaceLibrary.Palette.cs` (app default, save), `GraphicsPlayoutService.Palette.cs` (re-cue, Update on air), `WinUI/Controls/GraphicsPaletteControl.cs`; core `graphicsBrand` in `native/src/graphics/GraphicsCompatibility.h`; Mac `GraphicsPalette.swift` |

Entries are binding-shaped: a row's `Fields` are the template's variables and a
guest entry is `Bindings` of those variables to a source (today `name` and
`title` from Sources text, #593). Phase 1 data sources slot in without renaming.

## Control API

| Action | Arguments |
|---|---|
| `graphics.playlist.list` | read; `data` = rows, guest entries, `programSubjectSourceId` |
| `graphics.playlist.row.set` | `rowJson` (one row, upsert by id) |
| `graphics.playlist.row.remove` | `rowId` |
| `graphics.playlist.hotkey.set` | `rowId`, `key` (F1..F12 or blank; a key held by another row moves) |
| `graphics.playlist.slot.set` | `rowId`, `slot` (blank = automatic, or any slot but `tile-names`), `stack` (optional bool); saves the row, Program unchanged |
| `graphics.slots.settings.set` | `replaceTiming` (`overlap`/`wait`), `lowerThirdSuspendsTileNames` (bool); saves `SlotSettings` and sends `graphics.slots.configure` |
| `graphics.playlist.default` | `starterId` (optional; refused when a playlist exists) |
| `graphics.playIn` | `rowId`, `sourceId` (optional; a Guest row defaults to the Program subject). `graphics.playIn`, `graphics.row.toggle` and `graphics.layout.take` answer `data = {"replaced":[…],"suspended":[…]}` when the Show replaced or suspended graphics. A layout Take (like the ordinary Take) is not a graphics command, so the core writes no result and `graphics.layout.take` never carries this data; its evictions are on the evicted rows (`replacedBy`, `replacedVia`) |
| `graphics.toPreview` | `rowId`, `sourceId` (optional) |
| `graphics.playOut` | `instanceId`, or `rowId` + `sourceId` (a Guest row with no source plays out every entry on Program) |
| `graphics.preview.remove` | `instanceId` |
| `graphics.playOutAll`, `graphics.preview.clear` | none (never confirm; confirmation is UI-only) |
| `graphics.row.toggle` | `rowId`, `sourceId` (optional): Hide when any instance of the row is on Program, else Show; a names list hides the visible name and the next toggle shows the next name; a named-guest toggle touches only its own instance |
| `graphics.row.update` | `rowId`: Update on air; up-to-date succeeds, refused when not on Program or the design changed |
| `graphics.show.next` | (none): one step through the rail's SHOW tiles (hide the last stepped one if still up, show the next; "End of the Show list." after the last); refused while the core reconnects. Mac: blocked (GFX) |
| `graphics.palette.updateOnAir` | none: carry the show palette to every graphic on Program |
| `graphics.layout.cancel` | none: cancel the shot layout that is cueing or preparing; Program unchanged |
| `graphics.data.publish` | `rowId`: publish the row's staged local data revision |
| `graphics.graphic.toggle` | same as `graphics.row.toggle` (`graphicId` is a row id; unknown ids refused) |
| `graphics.authority.set`, `graphics.studio.assign` | retired: `legacy` and Studio-look assignment are refused with retired messages |
| `graphics.strip` | read; `data` = the strip |
| `graphics.layout.list` | read; `data` = layouts (with `sceneExists`), scenes, `previewSceneId`, `activeSceneId` |
| `graphics.layout.set` | `layoutJson` (one layout, upsert by id) |
| `graphics.layout.remove` | `layoutId` |
| `graphics.layout.cue` | `layoutId` (scene to Preview + rows to Preview; refused whole when a scene or row is missing) |
| `graphics.layout.take` | `layoutId` (cue, then Take) |
| `graphics.playlist.ties.set` | `rowId`, `mode` (`only` / `except`, blank = untie), `sceneIds` (comma-separated, 1 to 16); saves the row's ties and arms them; Program unchanged, ties apply from the next cut, except a Tile names change that alters whether the scene on Program is named, which Program follows at once (owner defect 2026-12-02; a refused follow is the reply's error). Replies "Saved, but not armed (name)" when the core could not arm |
| `graphics.cut.ties` | `sceneId`, `suppressEntries` (what a layout sends before its Take; blank scene clears) |
| `graphics.show.export` | `fileName` (plain name, optional; `.cvpgraphics` added; written to `<graphics folder>\exports`, never overwrites), `showName` (1 to 80, default "Show graphics"), `rowIds` (comma-separated; blank = whole show), `withoutFonts` (bool); replies the path and item count; Program unchanged |
| `graphics.show.import` | `path` (a file name in `exports\`), `apply` (bool; default dry run), `packageSha256` (required with `apply`, from the preview), `choicesJson` (`{"items":{key:add\|replace\|skip},"palette":replace\|keep,"slotSettings":replace\|keep,"scenes":{packageSceneId:targetSceneId\|drop}}`); a dry run returns the plan and `packageSha256`; apply backs up first and never changes Program |

Read actions return `{"ok":true,"data":...}` over HTTP. OSC feedback adds
`graphics/onProgramCount`, `graphics/onPreviewCount`, `graphics/automationMode`,
`graphics/automationArmed` and per row `graphics/row/<id>/onProgram|onPreview|hotkey|name`.

Show graphics file over the API (the file must be in `<graphics folder>\exports`; arguments are positional, in the table's order).
Preview first; apply carries the `packageSha256` the preview returned, and the shell refuses an apply if the show changed since:

```powershell
function Cvp($action, $argv) { Invoke-RestMethod http://127.0.0.1:8011/invoke -Method Post -ContentType 'application/json' -Body (@{action=$action; args=$argv} | ConvertTo-Json -Compress) }
$p = Cvp 'graphics.show.import' @('night-show.cvpgraphics')                        # dry run: the plan and packageSha256
$p.data.packageSha256                                                               # read the plan; adjust choicesJson if needed
Cvp 'graphics.show.import' @('night-show.cvpgraphics', 'true', $p.data.packageSha256)   # apply
```

### OSC and Stream Deck

Every action above is reachable over OSC with no extra wiring: the OSC router
maps `/cvp/<action with dots as slashes>` to the registry id, so a Stream Deck
running Bitfocus Companion (or any OSC sender) gets:

| Button | OSC address | Arguments |
|---|---|---|
| Show the guest lower third for whoever is on Program | `/cvp/graphics/playIn` | `guest` |
| Show a specific guest | `/cvp/graphics/playIn` | `guest` `zoom:<id>` (or `media:` / `capture:`) |
| Cue the title to ride the next Take | `/cvp/graphics/toPreview` | `title` |
| Hide one row | `/cvp/graphics/playOut` | `title` (or an instance id) |
| Next name in a names list | `/cvp/graphics/playIn` | `panelists` (the list row's id) |
| Start the break countdown | `/cvp/graphics/playlist/clock` | `live-bug` `start` |
| Hide everything | `/cvp/graphics/playOutAll` | |
| Fire a shot layout | `/cvp/graphics/layout/cue` | `<layoutId>` |

Feedback arrives under `/cvp/state/graphics/onProgramCount`, `/cvp/state/graphics/onPreviewCount`, `/cvp/state/graphics/automationMode` and `/cvp/state/graphics/automationArmed`. Actions are
loopback-only by default unless the OSC exposure policy opens them to the LAN.

## Hotkeys

Active only on the Studio and Graphics tabs (`GraphicsHotkeyRouter`, pure and unit-tested). Keys do nothing while a text input
has focus.

| Keys | Action |
|---|---|
| F1..F12 | Toggle the row with that hotkey (`graphics.row.toggle`: Show, or Hide when on air; a Guest row uses the current Program subject). |
| Ctrl+F1..F12 | Cue the row (`graphics.toPreview`). |
| Shift+F1..F11 | Cue the shot layout with that hotkey (`graphics.layout.cue`), always. |
| Ctrl+Shift+F12 | Clear all (`graphics.playOutAll`), asking first when something is on Program. |
| Menu key | Opens the focused row's or chip's context menu. |
| Ctrl+Space | Only with "Step through Show with Ctrl+Space" on (rail options, off by default): show the next SHOW tile and hide the one the last step showed (`graphics.show.next`). Off, Ctrl+Space is not handled. |

Shift+F12 is unbound. **Every Shift+F1..F12 press is marked handled** (even when typing or unbound), so the OS never turns
**Shift+F10 into a context menu**: Shift+F10 is shot layout 10 and is never a menu key. It has no accelerator; the main window's
root `PreviewKeyDown` (`StudioWorkspace.ShiftF10.cs`) handles it before any `ContextRequested`, anywhere in the window
([context-menus-and-edit-links.md](context-menus-and-edit-links.md#menus-as-built)).
Confirmation lives only in the operator path (`GraphicsPlayoutActions.InvokeFromOperatorAsync`): Clear all, and an F-key hide
that would hide more than one instance of a row (a Guest row with several names on air), ask first with Cancel as default.
When another dialog is open the question can't be asked: Clear all is then refused with "Close the open dialog to clear all."
on the rail footer and the command status, never a silent no-op (`GraphicsConfirm.AskAsync` answers `Blocked`; probe check
`clear-all-blocked-says-so`).
**Hide after show.** A toggle (F-key, Companion, control API, row menu) that arrives while the same row's Show is still pending
means Hide once that Show settles, never a second Show (`GraphicsPlayoutService.ShowsPending` / `HideAfterShowAsync`, called by
`graphics.row.toggle`). An accepted Show keeps counting as pending until the core reports the instance on Program, held or
slot-refused (at most `HideAfterShowWait`), so a press in the one-snapshot window after acceptance also hides (P2 Task 6).
A third press while that hide is queued is refused on the row ("still changing"). A plain row ignores a
stray `sourceId` (`GraphicsRowToggle.UsesSource`), so it still hides.
Control-API calls never confirm. Assign keys from EDIT or Manage (rows) or the Edit layouts flyout (layouts); one key belongs
to one row or layout and moves when reassigned.

## Companion

The module builds per-row presets from the control state (`companion-module-corevideopro/src/graphicsPresets.ts`): for each row
a toggle button (`graphics.row.toggle`), CUE and UPDATE buttons, plus CLEAR ALL and one button per shot layout. Tally colours
match the app: red `#E5433F` = on Program, green `#22C86E` = on Preview, amber `#E8A41F` = update pending, grey `#5C656B` = held off air (P2). Program is the last
feedback on the toggle button, so red wins over green when both apply. Feedback ids are `graphicsRowOnProgram<id>`,
`graphicsRowOnPreview<id>`, `graphicsRowUpdatePending<id>` and `graphicsRowHeld<id>`; presets rebuild only when row ids, names or hotkeys change.
Target: the tally follows the app within 1 s (owner acceptance, unmeasured).

## Rules to keep

- Never add a Show or toggle on the Studio rail or Manage without its Hide / Remove cue in the same place while the graphic is
  live (owner, 2026-10-31).
- The ON AIR section derives from the core's instance state only. A chip that is not there is a bug in the mapping, not a
  reason to add local state. Time on air and "hides in Ns" are shell-observed and say so.
- Program changes only on Show, Take, Hide, Clear all and Update. Row saves, palette edits, data arrival and Sources renames
  never touch Program (`RefreshRowCueAsync` must never reconfigure a live instance).
- Update carries only the keys edited since the airing and is refused when the design changed; never widen it.
- Hotkeys never act while a text box has focus, always consume Shift+F1..F12, and never open a Shift+F10 menu.
- Never re-enable the legacy `key:lower-third` from the shell or accept `graphics.authority.set legacy`; lower thirds are
  Guest-row instances only. `graphics.studio.assign` stays refused (retired).
- Apply a saved row's pinned version and motion to the cue copy before Show. Keep the previous Program revision until the new
  cue is ready.
- Keep the private Play preview request and its clock out of the Program render plan and instance state.
- Slot rules (replace, suspend, wait, Take arbitration, layout conflicts) live in the core only. The shell sends `slot` / `stack` and
  predicts hints from core state; it never evicts, suspends or reorders graphics itself, and a held graphic is never counted on air.
- Instance capacity is 32 per bus (P4, `kMaxGraphicsInstances` in `GraphicsInstances.h`; raised from eight so a 16-plate Tile names
  group fits beside 16 ordinary graphics). The same header caps distinct resident revision content keys at 96 (`kMaxRevisionKeys`,
  3 per instance) and total template nodes at 1024 (`kMaxTemplateNodes`); `GraphicsResourceBudget` holds 96 residents and the GPU
  limit stays 256 MiB, so a preparation that does not fit is refused with its capacity reason, never admitted over the limit. Every
  graphics reply carries the full snapshot: at 32 compact-solid rows it measured about 102 KB and
  about 0.8 ms per stringify (8 rows: about 41 KB, 0.4 ms; P4 Task 1). Entries are created lazily on
  Show / Cue and hidden ones are removed; a 10-guest roster never pre-creates.
- Tile plates (P4 Task 3) are placed by the core every frame, in `GraphicsInstances::append` (Program and Preview alike), with
  the pure functions of `graphics/GraphicsTileNames.h`. A plate (a revision with a `compact` copy) draws only when the plan is
  multi-up (`isMultiUp`: two or more tiles, a tile being a visible video layer with a participant or media id, at least 90 px
  tall and under 0.95 of the canvas; no overlay, fill or glow pass), and only on its person's `participant-video` layer
  (`resolvePersonTile` / `personTile`: never a screen share; among several copies of the person, the most opaque wins, where a
  fill above a tile that covers it, such as a dip's colour, multiplies its opacity by (1 - fill opacity); ties go to the larger
  area, then the topmost layer. The plate is drawn at that copy's effective opacity less a fading runner-up's, so during a fade
  or dip Take it fades out on the old tile and in on the new one and changes copy at zero opacity, never floating over the dip
  colour; in a wipe it rides the incoming tile and is wiped in with its reveal clip; in steady state it is opaque). `placeTileName` picks full (tile at least 180 px tall and the full width plus 2 x inset fits), else compact (at
  least 90 px and the compact fits), else nothing (`too-small`), with the inset per axis
  `max(16, |placement.x| or |placement.y|, tilesNameInsetPx(0, border, radius))`, and anchors the plate at the revision's
  placement anchor inside the tile. The plate keeps its prepared size (only x/y change), carries the tile's `clipRect`, names
  the tile in `graphicsTileLayerId` and its anchor in `overlay.keyPosition`; on a Tiles wall `TilesPlanAnimation::applyLatest`
  moves it with the sampled tile (`followTilePlate`, never resized, ruling 3) and multiplies its opacity by the tile's alpha.
  The tiles are scanned once per pass into a fixed index array (no allocation). Measured (Release, owner dev box, P4 Task 3):
  the whole Program `append()` with 32 plates on a 16-up took 47-51 us per frame against 36-39 us for 32 ordinary bound lower
  thirds on the same plan, so placement adds about 11-13 us (`[tile-names-placement]` in
  `GraphicsTileNames.ThirtyTwoPlatesOnASixteenUpPlaceWithinTheFrameBudget`). Tile presence (P4 Task 4,
  `observeTiles`, once per Program tick): each plate's `tile.state` (`shown`, `not-in-scene`, `one-up`, `too-small`,
  `not-bound`), `variant` and `drawn`; joins, leaves and one-up/multi-up cuts fade the plate over 200 ms without touching
  its Program revision, and only Show and Hide play the pack's entrance and exit. `graphics-group-trigger` shows or hides a
  whole group in one apply, and `whileUndrawn` renames reach Program only while the plate is not drawn. Wire and rules:
  `volt-native-instances.md`, "Tile plates (P4)".
- Tie decisions live in the core only: one funnel (`observeProgramScene`, fed from `loadSceneGraph` on every cut path) and one
  decision function (`planCut`). The shell never enters, exits or holds a tied graphic and never infers a cut; it saves ties
  and renders `tiePreview` / `tieStays` / `sceneTies` from the snapshot.
- Outputs drill: unaffected (it reads `graphics.coreEpoch` only); never rename an action id, the Companion manifest is
  generated from the registry.

## Acceptance (headless probe, W6)

`powershell -NoProfile -File scripts/qa/graphics-acceptance.ps1 -NativeExe native/build-dev/corevideo-native.exe -ReportDirectory artifacts/test-results/gfx-acceptance-<stamp>`
runs the Release shell as `--verify-graphics-acceptance <corevideo-native.exe> <report.json>` (`GraphicsAcceptanceProbe`,
`.Kinds.cs`). The script needs a fresh report folder, a 600 s deadline, and exits 1 on any failed case. The probe:

- starts its **own** core with `corevideo-zoom-engine-fake.exe` from beside the core. It refuses to run without it: "Synthetic engine
  required; this probe must never join real Zoom". The fake engine runs with 12 participants (10 before Task 6.2), no churn and 1080p video.
  The core's `LOCALAPPDATA` points at the report folder, because the browser host keeps its WebView2 profile under
  `%LOCALAPPDATA%\CoreVideoPro\browser-host`. The shell side is isolated by `VerificationIsolation`.
  It never launches, closes or drives the operator's app;
- builds a real `StudioViewModel` (`allowMediaCore: true`: the Program scene, caption cue and Web page key reach the core only
  through the production sync) and drives it through `StudioControlSurface.InvokeAsync`, the HTTP `/invoke` method. Paths the
  control surface does not offer use the view-model entry the rail or builder uses, and each case says which: Edit design…
  (`OpenGraphicInDesign`), the builder's Save changes (`GraphicsBuilder.RowFrom` / `SponsorRow` / `GraphicsTileNamesLook.EditorSave`
  and the library save), and the rail tile's inline EDIT (row save plus `RefreshRowCueAsync`);
- sets up a show: the synthetic join, Engine on, people on Show Inputs 1 and 2, the starter rows (`graphics.playlist.default`), the
  Interview scene on Program (Take). It then waits until Program's graphics stop changing after the cut;
- runs six cases for each of the 14 kinds (Guest, Title, Logo, LIVE bug, Sponsor with image, Names list, Countdown, Web page, Caption,
  Q&A question, Headline, Tile names, Data table, Data crawl): `{kind}:open`, `:edit-save` (kind, id, hotkey, slot, ties and the
  kind's own binding kept), `:show` (on Program with the edited text in `programFields`), `:edit-on-air` (`RowDirtyOnAir`, Program
  text unchanged), `:update` (new text on Program, sampled every 50 ms for at least 1 s, no replayed entrance) and `:hide`. Web page is
  judged by the browser key in the core's `programFrame.videoSources`, and Caption by the core's caption cue. A row a scene tie
  already put on Program (Tile names, All except) is hidden first. A data row's Update (`graphics.row.update`) is Publish data;
- writes `{passed, core, fakeEngine, setup, cases:[{id, passed, detail}], unverified:[{id, reason}]}`. A step it cannot judge without
  a screen goes into `unverified` with the reason and is never a pass. Examples: a Web page has no text to edit on air, Web page and Caption
  have no design editor, and the builder form itself is XAML (the workspace probe's `edit-round-trip` renders it);
- records a listing of `%LOCALAPPDATA%\CoreVideoPro` before and after the run, with relative path, size and last-write time only;
  contents are never read. Any change fails the run;
- takes two optional settings for focused reruns, both recorded in the report: `COREVIDEO_GRAPHICS_ACCEPTANCE_KINDS=title,data-crawl`
  and `COREVIDEO_GRAPHICS_ACCEPTANCE_CANVAS=1920x1080`.

Entrance judgement (fix round 2): the core reports a monotonic per-instance `entrances` count. Every entrance that starts on
Program adds one, and an Update without a trigger never does. `update` records each instance's count before the command and fails if
any count moves, however short the replay, and also on the brief's `building-in`. `harness:entrance-detector` proves the detector
works: a Hide then Show of the Title moves the count, read 1 s after the entrance ended. Native test:
`GraphicsInstances.EntranceCounterCountsEntrancesNotProgramUpdates`. Polls take fresh snapshots back to back, with no delay, and each
case reports the cadence it achieved.

`rail:branding-thumbnails` (final review row 17; `GraphicsAcceptanceProbe.Branding.cs`, "branding" in the focused list runs it alone):
every BRANDING row (Logo, Live bug, Sponsor; `GraphicsRailSwitchModel.SwitchRows`) must get a picture through the shell's own thumbnail
path within 30 s, the core's snapshot entry for the row's subject must be `ready` with a revision above 0 and the same key, and the PNG
must decode to a picture with painted (non-transparent) pixels. The PNGs are saved as `branding-thumbnail-<row>.png` in the report
folder. This proves the real core renders the rail's Branding pictures, which the layout fixture (kind labels only) cannot.

`edit-on-air` and `update` (fix round 2):
- the row must not be amber before the edit;
- the edit turns it amber;
- Program's fingerprint (instance id, Program revision and content) is recorded, then sampled throughout a hold of at least 2 s after
  the amber appears (25 s for a looping crawl), and must not change;
- right before Update, Program must still match the fingerprint;
- after the explicit Update, Program carries the edit and the amber clears.

Logo and Sponsor, which have no text, are judged through a row colour override on `programPalette`. `edit-save` reads every kind's
edit back from the saved document or the view model.

What stays the owner's: pixels on a real output, the compiled builder, Designer and rail at the keyboard, real Zoom names and
renames, and everything in the list below.

Owner-data guard (W6 fix round 1): before the core starts, `OwnerDataGuard.Refusal` refuses the run, naming the path, unless the
core's `LOCALAPPDATA` and `APPDATA` and the browser host's WebView2 user-data folder (`WEBVIEW2_USER_DATA_FOLDER`, and the host's
own `%LOCALAPPDATA%\CoreVideoPro\browser-host` rule) all resolve inside the evidence folder. Every child process inherits them: the
browser host and its msedgewebview2 processes, and the synthetic Zoom engine. The report's `setup` lists them.

Automatic names (W6 Task 6.2, `GraphicsAcceptanceProbe.Names.cs`; `COREVIDEO_GRAPHICS_ACCEPTANCE_KINDS=names` runs them alone). They
run after the kinds. Show Inputs 3 to 12 get the other fake people, and every person gets a Sources name and title (Fix name and the
Sources title box). A person with no title is drawn on the compact look as their full plate, so without titles a 12-up would read
`full`. Program truth is the core's per-plate `tile` (`state`, `variant`, `drawn`, `asideFor`), the plate's Program template and text,
and the `entrances` count. The cases:
- `names:solo-full`: Take to Intro brings the plate with the cut, then Hide and Show: one drawn plate, shown/full.
- `names:two-up-full`: two drawn full plates.
- `names:rename-waits-for-update`: Fix name turns the row amber, Program text is held 2 s, and Update carries the name with no entrance.
- `names:no-double-names` (S10, the default): a Guest lower third for a person makes their plate step aside (`lower-third`, `asideFor`
  the Guest instance) while the other plate stays drawn.
- `names:lower-third-suspends`: with "Lower third hides tile names" on (`graphics.slots.settings.set`, put back off afterwards), the
  Guest suspends the whole group.
- `names:designed-plates`: with the row hidden, `GraphicsTileNamesDesigns.OpenAsync` then `SaveToRowAsync` pin the pair, and the next
  Show draws the full design with the compact design as `tile.compactTemplateId`. A refused first Open fails the case, as Show does
  in the kinds.
- `names:designed-on-air-show-again`: a new version saved while drawn says `TileNamesLookShowAgain`. Update is refused with those
  words, and the row shows a plain sentence. Program's template version and entrances hold for 2 s, and Hide plus Show airs the new version.
- `names:nine-up-full` and `names:twelve-up-compact`: Tiles walls (`scene.dynamicGallery.create`, `scene.tiles.exclusion.set`): every
  member drawn, all full on 9 and all compact on 12.
- `names:speaker-handover`: Closing's layer is set to Active speaker in the Scene Builder, then Take. The fake engine's scripted
  speaker (`COREVIDEO_FAKE_ACTIVE_SPEAKER_FILE`: the probe writes a participant id, polled every 50 ms; the roster stays frozen) changes
  101 to 102 with no Take. The old plate stops drawing and the new one is drawn within 1 s, with no entrance.
- `names:cut-takes-names`: a Take to Speaker + Slides with its person route cleared (`scene.cueWithRoutes`) draws nothing, and
  `RowArmed` holds.
- `names:hide-holds-through-cuts`: after an operator Hide, a Take to Interview and then to a new Tiles wall bring no plate up (core
  `tieHold` `hidden-until-entry`, "Hidden until the next cut"). A case that needs the cut to bring plates first shows the row when an
  earlier case left it hidden, and logs that in `setup`.

- `names:hide-holds-stress` (fix rounds 1-2): Hide, then two cuts, in a loop. No plate may come up. Each iteration varies:
  - the timing: the cut right away, after 100 ms, or after a snapshot shows every plate down;
  - what is in flight: nothing; a title change that re-creates one plate on its other look; Hide/Show tile name for a person; a
    re-pin of the Tile names design; or every title cleared or given back, which replaces every plate;
  - the order: Intro then a new Tiles wall, or the reverse.

  The normal run does 15 iterations. `-HoldStressIterations 30 -DeadlineSeconds 1500` on the script runs both orders. Every iteration
  goes to `names-hold-stress.jsonl`, with each plate's `tieHold`, `lastCut.entered`, `lastCut.heldDown` and `groupHolds`. Before fix
  round 1, 8 of 30 failed, all of them title changes.

`names:plate-pixels` is unverified: where a plate sits and the 200 ms cross-fade are not in the snapshot.

**Fade to black with graphics on air** (`GraphicsAcceptanceProbe.Ftb.cs`, Task 6.3; owner ruling: "the fade to black needs to be over
everything, the graphics are over it"). The black draws above every graphic and the graphics keep running under it. Each case records its
before state, then waits for the change, so no wait accepts the starting state. `RunFtbAsync` runs after the names cases (`ftb` in
`COREVIDEO_GRAPHICS_ACCEPTANCE_KINDS` runs it alone), puts the Title and the two-up Tile names plates on Program, and always puts FTB
back off:

- `ftb:graphics-under-black`: FTB off before; `transport.ftb.set true`; `programBlackout` true and `programBlackoutOpacity` 1 within
  500 ms (measured about 330 ms for the 300 ms fade). The Title and every drawn plate keep the same `programRevision` (above 0),
  visibility and `entrances` for 1 s after the black is full.
- `ftb:preview-not-blacked`: with FTB on, `graphics.layout.cue` prepares graphics (`cueRevision` above 0, newly changed); they keep their
  `cueRevision` for 1 s under FTB and FTB is still on. The snapshot has no Preview blackout field (the black layer is added to the
  Program plan alone), so the Preview picture itself is `ftb:preview-pixels`, unverified.
- `ftb:release-keeps-graphics`: FTB on and full before; `transport.ftb.set false`; blackout false and opacity 0; every graphic has the same
  `programRevision`, visibility and `entrances` as before for 1.5 s, so nothing re-entered.
- `ftb:press-never-dropped` (fix round 1): with graphics on air, a graphics command (the layout cue, left un-awaited) is in flight
  when FTB is pressed, then again for the release, over 12 delays from 0 to 300 ms (24 presses). Every press goes once through the
  button's own path (`transport.ftb.set` to `SetProgramBlackoutAsync`) and must be accepted and take full effect within 500 ms. Any
  refusal, such as "media-core sync in flight; skipped for backpressure", fails the case with its text; the report gives the count
  of refused presses. No judged press is ever retried; only setup and cleanup presses are, and each refusal there is logged.
  A press proves the rule only when it is contended: the graphics sync is still running, and Ok, at the press. The case needs at
  least 8 contended presses, covering both on and off (at least one of each); a first pass with fewer and no refusal runs a second
  pass with a heavier sync. With fewer than 8, or none on one side, the case is `unverified` (no press dropped, but not proven),
  never a pass.
  Program continuity: the marks taken before FTB in the first case are checked again during the cue under FTB and at the start and
  end of the release, so Program is proven unchanged from before FTB to after its release.
- `ftb:ndi-key-faded`: turns NDI and the graphics key on, checks the `ndi-graphics` sender, and turns both off. It is always `unverified`:
  commit 9e2a4324 changed the compositor key pass only, and no sender or snapshot field reports the key alpha. The reason also names the
  core's `ndi-graphics-output` capability when the key cannot start. The key alpha under FTB is judged on received NDI pixels by the
  Task 6.5 capture.

CI: the Windows job runs the probe after the layout regression step (`timeout-minutes: 10`) only when `native/build-dev/corevideo-native.exe`
and the fake engine exist. That job builds the stub core, not the real core or the fake engine (those compile in
`native-production-windows`, which has no shell), so today the step writes `MISSING_EVIDENCE` to the log and the step summary and passes
without running. It is not a gate until one job builds all three.

## Acceptance (owner at the keyboard, installed build)

Designer acceptance 1 (spec §4): Design → New design → Lower third blank →
Edit layers; Variables tab: add `location` (Text, 40), optionally set its
Sample value and Apply (the preview then shows it); Layer tab: Add Text, then
Shows: Variable `location`, drag it into place; **Save to playlist · F-key**.
In Manage or the rail select the row: the inspector has a **Location** box; type the
location, then Show (no Enter needed): name and title come from Sources (Guest
row; a source must be assigned on the Sources page for the row to offer Show)
and the location is the typed text. The Lower third blank has no room under its
title line (168 px tall, the title ends at 136), so place the location line on
the title row, e.g. X 628, Y 94, W 400, H 42, Size 28, Align right; give
`location` a Sample value first so the Designer preview shows it. Saving to the
playlist again keeps the location typed on the row.

Smart tile names acceptance (P4; evidence `.superpowers/sdd/2026-11-28-graphics-operate-p4-tile-names/p4-evidence.md`, fake engine, 2026-11-30):

- Show tile names on a multi-up scene gives one plate per person: verified with 3 fake people (3 plates, `tile.state "shown"`, `drawn true`). UNVERIFIED with a real screen share in a 4-up (the fake wall could not hold the share; the share exclusion is core unit-tested).
- Swapping two guests' tiles moves their plates: UNVERIFIED live (core-tested with byte-identical hand-over frames).
- A rename while plates are up turns the row amber and Program changes only on Update: verified through the Sources name (draft changed, `programFields` unchanged, `updatePending true`, then Update on air). UNVERIFIED with a real Zoom-side rename.
- On a one-up scene Tile names stays armed and appears on the next multi-up cut: verified (Intro: `one-up`, `drawn false`; the Tiles scene again: `shown`).
- A 16-up uses compact plates: UNVERIFIED with real feeds (unit-tested; 16 + 16 plates admitted, 30.16 MiB of 64 MiB).
- Mac goldens for the 14 tile-name fixtures: UNVERIFIED, owner's Mac.
- Follow-up: the shell's rail chip and Tile names sync lagged the core in the headless run until another graphics action. Root cause (final review I1): the run had Engine off and `ApplySnapshotChanged` observed graphics only with Zoom capture on. Fixed: graphics are observed on every snapshot. A live re-run of the headless check is UNVERIFIED.

Each from a cold open in under 3 clicks and 15 s: name a person on Program,
edit a lower third's text, add a logo or title, see what is live versus staged
and clear it. For every Show on the tab, find and use its Hide within 5 s
while it is on Program.

Outputs drill with graphics (W6 Task 6.5): `scripts\qa\outputs-drill.ps1 -GraphicsFtb` (see `docs/qa/outputs-drill.md`) puts a
news-signal title on air and fades to black over it, then judges every output per frame:
- the Program recording, the stream and NDI Program: black outside the counter rows under FTB;
- the NDI graphics key: alpha follows the title and goes to 0 under FTB;
- NDI Program also gets a zero-tolerance identity row.

The drill reads and writes its own graphics document under the evidence folder, never the owner's. No full-frame capture of the
virtual camera exists, so its FTB row is judged SAMPLED, not full-frame: the luma at 256 fixed points per frame, at least 96 of them
in the title's box. A SAMPLED PASS counts toward the overall PASS, but a leak between the points is not seen. Its first live run is
Task 7.2, on the owner's go.

Owner-only, never done by a probe or the drill:
- **A real show with real guests:** names, Tile names, lower thirds, Update on air and Fade to black over them, on the owner's
  outputs and downstream receivers.
- **The stutter check:** Studio and the rail at the owner's real mixed-refresh desk while graphics play and FTB runs. This is the
  Studio tolerance metric, not the outputs gate.
- **The soak:** the installed 1.3.0 build through a long session with graphics in use. Claims stay bounded by the window soaked.

## Designer content (Slice 4)

Use **Shape** to add a rectangle, ellipse or line. In the **Layer** inspector,
set the stroke on rectangles and ellipses or choose the line's stroke and
diagonal. Text layers can use an outline and shadow. The shadow is drawn
behind the outline and fill. Set a minimum font size to let long values
shrink before the selected overflow behavior applies.

Enable **Auto width** for a group or plate and set its minimum and maximum
widths. The renderer measures the resolved text and other content each time
the graphic is prepared. A plate follows the content around it and is excluded
from its own measurement. The Designer's sample values are useful for checking
how a long name will fit.

Use **Image…** to import PNG, JPEG or SVG into a design. The builder logo
picker also accepts SVG. Static SVG artwork becomes a transparent PNG at
twice the layer dimensions, capped at 4096 pixels per side. Files with active
content or external references are rejected. Save to playlist pins the
revision and its assets. the rail installs that revision before showing it,
including after a core restart.

For Acceptance 4, import a transparent SVG logo into a lower third and
inspect it on the private canvas. Save to playlist, reopen the design, then
show the row from the Studio rail. Check the logo's size and transparent edges at
1080p on Program.

## Sources columns and names lists

In the Designer's **Variables** tab, select an extra variable such as
`location` and choose **Add Sources column**. In Sources, expand **Graphics
columns** to see the values by slot. Inspect an assigned slot, choose
**Graphics columns…**, enter its values and select **Save values**. Values
stay with the slot when its source changes.

Save the design to the playlist. In Manage, enable **From Sources** on the
Guest row and choose the column under **Location source**. The typed Location
on the row remains the fallback for a missing or invalid slot value. Show
uses the value for the selected guest. The next Show picks up saved changes.

In Manage, open **Names list…** on the Guest row to enter or import its list.
A names list can use a CSV header such as `name,title,location`. Use the
variable ID for each extra column. Quote cells containing commas and double
any quotes inside a quoted cell. A missing or bare empty cell falls back to
the row value. A quoted empty string clears a text variable. Supported
extra values are text, numbers, colours and on/off. Enter `true` or `false`
for on/off. The old one- and two-column lists still work.

## Local data tables and leaderboards

In Design, choose **Data table…** and open a UTF-8 CSV or JSON file. CSV
uses a header row. JSON uses an array of objects with the same columns in
every row. Choose a unique row key or keep file order, select the columns
to display, and set the visible row count. Selecting a numeric sort column
adds a rank and sorts high to low. Equal scores use the row key for order.

Create the design, check it on the private canvas, and use **Save to playlist**.
On the rail, Cue or Show the saved table as you would a title. **Load CSV /
JSON…** stages a new revision. **Publish data** saves that revision for the
next Cue or Show and asks an on-air instance of the same design version to
update in place. A cue already on Preview keeps the revision it captured.
If preparation fails, Program keeps the last accepted pixels. Use the
existing Hide action to take the table out.

A table displays up to 12 rows and eight columns, including the rank column
on a leaderboard. The first layout uses equal-width data columns, a narrower
rank column, one line per cell and ellipsis. An encoded display row is capped
at 4096 UTF-8 bytes. The show stores the latest staged source and the
materialized rows pinned to each playlist entry. Loading a file has no
effect on Program by itself.

## Twitch social review

Open **Social review** in Manage and select **Twitch**. Enter one channel
name and the public Client ID of a registered public Twitch app. Connect,
then follow **Open Twitch activation** and enter the displayed code. This
requests read-only chat access. Leave Client ID blank on a later connection
to reuse the locally protected sign-in. No client secret or Zoom broker is
used. **Clear local data** disconnects and erases that provider's stored
credentials and session content.

The list and selected text show their provider. Read the complete author and
message, approve that exact version, then choose **Show approved** separately.
Approval alone leaves Program unchanged. The native card contains fixed
**Twitch live chat** attribution and ends after 15 seconds. Ordinary Take,
Shot Layouts and generic controls cannot show these reserved social instances.
Changing providers or shows clears the queue and its approvals.

`TwitchSocialFeed` resolves the selected broadcaster and confirms four
EventSub subscriptions against the authorized user and socket session before
review opens: room clear, user clear, message deletion and messages.
`TwitchEventSubSession` validates identities and bounds delivery deduplication.
Nanosecond ordering fences reject delayed pre-clear messages, including IDs
not seen before a clear. A user clear permits later messages from that user;
it differs from YouTube's session-long author ban. The shared review owns
200 messages, 15-minute item expiry and a 4096-entry removal/fence budget.
Budget exhaustion clears eligibility instead of forgetting a removal.

Every connection gap clears approvals and retires its card. This includes a
planned Twitch server move: the adapter reconnects to the canonical endpoint
and establishes fresh subscriptions. It does not claim migration continuity.
Reconnect attempts are bounded to three. Revocation and identity mismatch stop
review. The socket bounds each complete UTF-8 text message to 64 KiB and uses
the negotiated keepalive deadline. Credential maintenance runs independently
so an hourly validation cannot pause moderation delivery.

`TwitchAuthorization` serializes refresh and commits the complete rotated
access/refresh pair atomically before reuse. Startup and hourly validation
check the public app, authorized user and `user:read:chat` scope. Credentials
are DPAPI protected in the local provider store, outside the show document.
Content, cursors and approval decisions are session-only. The bundled Twitch
card is a separate trusted template; the existing YouTube v1 card is unchanged.

[Provider qualification](graphics-twitch-live-check.md) still requires a registered public app and a controlled
channel: verify real message deletion, user clear, room clear and authorization
revocation, and inspect the resulting Program output. Fixture and native GPU
checks alone do not establish that live qualification.

## Later (the spec's phases)

Per-tile names in Tiles (#1073, native placement per tile rect), clocks and
sheets as data sources, in/out transition choices in the builder, the full visual
designer (Graphics Designer slices 2–5: Designer surface, per-layer motion,
shapes/outline/size-to-content/SVG import, Sources columns; slice 1 "Designs"
above), crawls, SDI
key/fill. Shot layouts landed in slice 2, the template-first builder in slice 3
(above). NDI fill+key landed as a second NDI source carrying the On Air graphics
alone, straight alpha: [ndi-graphics-key.md](ndi-graphics-key.md).

## Web page and Caption rows

Browser overlays (DSK) and the caption cue are playlist rows, not native graphics instances (`GraphicsPlayoutService.NonInstance.cs`).
`webPage` rows carry a `browserSourceId` (additive; omitted from the document on every other kind) and `caption` rows keep their
`text` / `speaker` in `Fields`. Show / Hide go through `IBrowserOverlayAir` (StudioViewModel's `_onAirBrowserOverlayIds`, which
`BuildProductionSyncContext` sends as the DSK key; one key at a time) and `ICaptionAir` (`CaptionText` -> `push-caption-cue`). Strip
chips use owner `web` / `caption` and the id `playlist-<rowId>`, so Hide, the row toggle and Clear all need no special case. A Web page row has a
Preview stage (Cue stages the DSK key on Preview, Remove cue clears it, Show consumes it); a Caption row has none (Cue refuses). A Shot Layout containing either is refused. A Caption edit typed into the row while on air waits
for Update; `graphics.caption.set` updates the on-air caption at once. Hide only clears a caption the row pushed, and it clears
it for real: empty `CaptionText` makes the production sync send `push-caption-cue {"clear": true}` (the core ignores an empty
push), the adapter syncs at once, and the live-production patch no longer copies the core's caption back into `CaptionText`.
The Caption row's on-air state is the core's caption track (`ICaptionAir.ProgramText`, the snapshot's `captionTrack.currentCue`):
the chip appears once the core shows the row's text and stays, after Hide, until the core reports the caption gone; a caption
another writer replaced is no longer the row's. One row drives one graphic: Duplicate is disabled on Web page and Caption rows
("Only one row can drive this graphic") and a playlist save with two Web page rows on one browser source, or two Caption rows,
is refused. DSK in/out in the
`ToggleBrowserOverlayOnAir` / `ToggleBrowserOverlayPreview` (and the control API) create the Web page row on first use and run through it. Adding a page from a URL adds the row and stages nothing.

## Q&A and Headline rows

A show can carry two Title rows marked by `GraphicsPlaylistRow.Feed` (`"ohg.question"` / `"ohg.headline"`; additive, omitted from
the document on every other row; one row per feed). The ids are persisted and never change, although the OHG show engine that named
them is retired (#1424): show files and `.cvpgraphics` exports with these rows load and save byte-for-byte as before
(`GraphicsFeedRowsSurviveRetirementTests`). `DefaultPlaylistFor(starter, state)` adds neither row. Manage's **＋ Q&A question** adds the
Q&A row, and an `ohg.gfx.*.in` press adds its own row when it is missing, never the other feed's, through
`GraphicsPlayoutService.EnsureFeedRowsAsync(feed)` (newest `compact-solid`, else any lower third). An "out" press adds nothing, and
nothing else re-adds them, so deleting a feed row in Manage sticks (`StudioControlSurfaceFeedRowTests`). The Headline row's text is
typed by the operator (the builder says "The Headline row's text is typed here…"); only the Q&A row has a feed. Question: `name` = the
question, `title` = "from {asker}", plus `asker`, `location`, `flag` (a `flag-xx` asset id from `GraphicsQuestionFlags`, `""` for none)
and `topic`, all six written on every question (OH2 pack Plan 2; absent values `""`); Headline: the operator's text in `name`. Text is
clipped to 256 UTF-8 bytes with an ellipsis (the compatibility lower third's field limit; Mukana questions run to 279 characters).
A new Q&A row starts with every question key `""`. When fields are sent for a row (Show, Cue, Update, Shot Layouts, row thumbnails;
`GraphicsQuestionFlags.FinishSentFields`): a Q&A row sends `""` for any question key the template declares and the row lacks, so a
template's sample asker, location or flag never airs; the flag is recomputed from the location actually sent when the template
declares `location` and an image `flag` (an EDIT box or a layout override of the location); and a non-empty image `flag` the template
does not declare as an asset is sent as `""`. A Designer save to a Q&A row keeps the row's current question in all six keys.

To receive Mukana questions, open Studio graphics, add a **Q&A question** row if needed, then select **Connect Mukana…** on its DATA card. Paste the event link and select **Connect**. The connection starts immediately and is remembered on this computer. In **Question approval**, select **Approve**, then **Show**. For a question already on Program, approve the next one and select **Update**. **Disconnect** returns the row to its saved local queue. Any page link on `mukana.pxclabs.com` (the root or `full.html`) maps to the REST question feed `hoka.pxclabs.com/phpsdk/php-panel-rest.php?event=<event>&req=question`. That server answers only inside its own UTC window (12:00–19:00 UTC as of 2026-12-07; owner ruling: widen it on the server for nightly shows, the app keeps the sign-in-free feed); outside it the row reads "Mukana feed closed: <Mukana's reason>", never a bare idle.

**Two kinds of Mukana source (owner ruling 2026-12-08).** The Connect Mukana… box takes either a Mukana page link (above: the legacy hoka PHP feed, kept as is) or the address of the owner's **MukanaAPI** server (`ohglobal/MukanaAPI`, Node, default port 3001, one event per server instance, the event set in the server's own env), for example `http://192.168.1.20:3001`, `ws://host:3001` or `https://mukana-api.example.com`. `MukanaQuestionSource.Resolve` classifies: any http/https/ws/wss address whose host is not `mukana.pxclabs.com` or `hoka.pxclabs.com` is a MukanaAPI server, except an explicit PHP-panel feed URL carrying `req=question` (self-hosted feeds and the acceptance probe's loopback fixture stay legacy). A server address is saved canonically in `mukana-question-source.json` as http(s) with a trailing `/` (a pasted `/api/...` path is dropped back to the root); the rail button reads "Mukana · MukanaAPI host:port". Pure logic lives in `MukanaApi` (addresses, message parsing, statuses) and `MukanaApiFallback` (the transport plan), tested without a network plus a loopback HttpListener server (`MukanaApiProtocolTests`, `MukanaApiFallbackTests`, `MukanaApiLoopbackTests`).

- **WebSocket (primary).** On open the client sends `{"type":"subscribe","event":"question-cleared","enabled":true}` (the server sends a null `question-changed` only to opted-in clients), subscribes to `hands-state-all`, and requests `active-question` once (the server broadcasts only on change, so the current question would otherwise wait for the next one). `question-changed` data `{id,name,question,location,tag,timestamp}` becomes the same offer as the legacy feed via `GraphicsPlayoutService.QuestionFields`; null withdraws the offer. Both sources carry the asker, location and topic (`location`/`tag` here, `l`/`tag` in the PHP feed; a missing or non-string value is "") on `GraphicsFeedQuestion`, and Studio offers `GraphicsFeedQuestion.Fields()`, so approval writes asker, location, flag and topic to the Q&A row (Plan 2 Task 5). The operator still approves every question. The server's ws-lib pings are answered by `ClientWebSocket`; the client also runs a 15 s keep-alive with a 10 s timeout. Status: "Connected to MukanaAPI (live)".
- **Long-poll (fallback).** After 3 socket attempts that fail or last under 30 s (1 s, 2 s backoff between them) the client polls `GET /api/poll/question?lastId=<id>&timeout=25000&sendUnchanged=true` (lastId omitted, never empty, when no question is known) and retries the WebSocket every 60 s; a socket that then stays up 30 s returns to live. Status: "Connected to MukanaAPI (polling)". **A cleared question shows up to 25 s late in polling mode:** the server does not wake a waiting poll when the question clears, so the clear only arrives in the timeout reply (`changed:false, data:null`). A new question still arrives at once.
- **Failure.** "MukanaAPI unreachable, retrying in Ns" (doubling backoff, capped at 30 s). A server-side error reply (for example "Not authenticated with Firebase") reads "MukanaAPI server error: <reason>".
- **Hands.** `MukanaQuestionSource.Hands` holds the typed `hands-state-all` list (`MukanaHand(Name, Pin, Location, Status)`: Active/Queued/Called/Raised, host's order, raised-only last). It is **kept when the socket ends**, with `HandsLive` false until new data arrives (null only for the legacy feed, before the first read, or after a new endpoint or stop). **Polling-mode hands are queued-only** (`HandsIncludeRaised` false: the REST read has no raised-only hands). `Panelists` is the server's logged-in panelist list (`/api/panelist`, refreshed about every 30 s): `MukanaPanelist(Pin, Name, Location, Online)`. `Panelists` is **online-only**: a guest who closes Mukana drops off it. `Registry` (#1425) is everyone who registered for the event, online or not, from the server's `all-hands` list (`MukanaApi.RegistryRequest` `{"type":"request","id":"cvp-registry","endpoint":"all-hands"}` on open and every 60 s on the socket; REST `api/all-hands` every 60 s when polling; `MukanaApi.ParseRegistry` reads `PanelName`/`PanelPIN`/`PanelLoc`, skipping rows without an integer PIN). It is kept when the socket ends or a read fails (one `mukana-names: registry read failed` Trace line per failure streak) and cleared with `Panelists` (new endpoint, Disconnect, stop); identical rows raise no change. `TryRegistration(pin)` looks in `Registry` first, then `Panelists`. A Tiles scene in **Mukana raised hands** mode consumes hands and panelists (see `tiles-composed-source.md`); no hands-table graphic does yet. On-air names use the registry (see "Clean names from Mukana (#1425)" below); the hands wall keeps raw Zoom names.
- **No auth.** MukanaAPI has no client authentication and serves its whole event (including `/api/dump-all`) to anyone who can reach it. Keep it on a trusted network or behind a proxy the operator controls; never expose it to the public internet.


**Mukana supplies questions; the row owns visibility** (`GraphicsPlayoutService.Feeds.cs`). Typed Headline text is a row edit; on
air it waits for Update like any edit. A new Mukana question is NOT written: it waits as `NextQuestion` (owner ruling 2026-11-14: the
operator approves each question). With a Mukana source connected, the rail's Q&A row has a **Question approval** expander: approved
count (this session, counted by the shell, reset on restart and not reported to Mukana; Mukana reports no queue), the waiting question,
**Approve** (fills the row; never shows it), **Skip** (remembered for the newest 32 skipped questions) and **Sync** (asks the connected
Mukana source to poll now, `MukanaQuestionSource.Refresh`). An approved question on an on-air row turns it amber; Program changes only
on Update.

**Show / Hide only on an explicit action, against the row's real state (fix round 1).** Data arriving, changing or clearing never
shows or hides anything, and nothing keeps a separate visibility state. `ohg.gfx.question.in`/`.out` and `ohg.gfx.headline.in`/`.out`
(the ids are kept for existing Companion buttons; they reach Companion, OSC and the control API as static registry actions, and the
in-app callers through `GraphicsPlayoutActions.Surface`) are routed by `StudioControlSurface` to
`GraphicsPlayoutService.FeedActionAsync` on the UI thread (strip owner `auto`); an "in" press first adds its own row if missing
(`StudioControlSurface.PrepareFeedActionAsync`). "In" while
on Program and "out" while off Program are no-op successes. A Show never approves: an empty Q&A row refuses with "no approved
question". A refusal shows inline on the rail row and on the command status line, and the next press simply retries. The question
never touches the caption track. The OHG show engine, its tab and `showEngine.restart` are retired (#1424).

### Q&A without a Mukana source (Task 8.3, owner ruling 2026-12-03)

One path: with a Mukana source connected (`StudioViewModel.UsesQuestionFeed`, which is
`ProbeUsesQuestionFeed ?? _mukanaQuestions?.Endpoint is not null`; never tied to OHG) the approval queue above applies. Without one,
the Q&A row uses a **local question queue saved on the row in the show file** and the operator types or pastes the questions. The
branch is one predicate, `GraphicsRailQuestions.UsesLocalQueue(row, feedConnected)` (WinUI), used by the rail's DATA card and by the
control surface's row toggle.

- **Adding the row.** Manage has **＋ Q&A question** (always offered; off with the reason while the show has its Q&A row) and
  **＋ Data crawl…** (opens Design's Data crawl… import through `GraphicsBuilderControl.RequestCrawlImport`). The starter adds no
  Q&A row. `GraphicsPlayoutService.AddQuestionRowAsync` puts the row on
  `QuestionTemplate(catalog, show)`: the show pack's (`GraphicsTileNames.ShowPack`) `{pack}-qa-question` template when the pack ships one
  (Studio Hour does), else the lower third the feed rows use (newest `compact-solid`, else the first lower third). No core = refused out
  loud ("needs a lower-third template").
- **The queue** (`GraphicsPlaylistRow.Questions`, `GraphicsQuestionQueue`; additive, omitted when null, valid only on the
  `ohg.question` row, so older show files load and save unchanged): ordered `items` of `{id, asker?, text, answered}` plus `currentId`
  (the question on the row). **The question limit is the on-air clip's** (fix round 0, coordinator ruling: the operator never types
  what will not go on air): `GraphicsQuestionQueue.MaxQuestionBytes` is `GraphicsPlayoutService.FeedTextLimitBytes` by reference (256
  UTF-8 bytes of the trimmed text, the clip `QuestionFields` applies), so a question at the limit goes on air whole and one byte over is
  refused by Add, flagged by paste and invalid in any saved queue (`GraphicsQuestionItem.IsValid`, so an import or a hand-edited file
  meets it too). Asker 60 characters ("from " + 60 four-byte characters is 245 bytes, under the clip), at most 200 items (a full queue drops its
  oldest answered questions first, never the current one, then refuses). Value equality. It travels through export/import, the builder
  and a design re-pin (`GraphicsBuilder.KeepBindings`); Duplicate drops it with the feed (a copy is a plain Title).
- **Paste** (`GraphicsQuestionQueue.Parse`): one question per line, blank lines skipped; "Name: question" splits on the first ": " only
  when the part before it is at most 40 characters and has no "?", otherwise the whole line is the question. A line whose question is
  longer than fits on air is left out and named ("Line 3 is longer than fits on air (256 bytes)."), never cut.
- **Show and Cue: one funnel** (fix round 1). Every Show and Cue of the Q&A row goes through the playout service's `PlayInAsync` /
  `ToPreviewAsync`, and a shot layout through `CueLayoutAsync`. With the local queue in use (`GraphicsPlayoutService.LocalQuestions`,
  bound by the shell to `!UsesQuestionFeed`), each passes `QuestionGuardAsync` first. That covers the rail toggle and F-key
  (`graphics.row.toggle`), Manage's Show (`graphics.playIn`), Cue (`graphics.toPreview`, the rail's Ctrl+click and Ctrl+F), the
  hosts without a control surface (`GraphicsPlayoutActions.DirectAsync`), and a shot layout naming the row (refused whole before anything
  is staged).
  - The guard (`PrepareQuestionShowAsync`; fix round 1c, corrected ruling) always shows the question the pointer is on, aired or not, so a
    Hide then a Show brings the same question back. Only with no pointer, or with the pointer's question gone (deleted by hand or by an
    import), does it load the first unanswered question in the list (`ForShow`, a passed-over one included). Only Next advances.
  - With nothing to show (no question loaded or waiting, and no text on the row), the Show or Cue is refused on the row ("has no questions
    waiting. Add one in its DATA card."), so an empty plate never goes up.
  - **A tied Q&A row with no question is not armed** (any Take mode). An "Only in" tie arms the row's hidden instance with the row's current
    text, so a cut shows it without passing the funnel; `GraphicsSceneTieRules.ArmRefusal` therefore refuses to arm a Q&A row whose question
    text (the `name` field) is empty. Its existing armed instance is withdrawn the way an untied row is (the ties sync as global, no follow),
    none is created, and the cut enters nothing for it; the look still moves. The row's lasting rail note (operator only; nothing is ever drawn
    on Program or Preview) reads "No question loaded; the question stays off on the next cut." Loading or approving a question changes the row's
    content, so the arm key refreshes and the next arm re-arms it (see "Armed rows stay current").
- **Next** (`NextQuestionAsync`; fix round 1b, corrected ruling). The list keeps its order, and "loaded" (`currentId`) is a pointer into it,
  not a removal.
  - Next moves the pointer to the next unanswered question after the current one, in list order (`GraphicsQuestionQueue.Advance`,
    `Upcoming`), and loads it onto the row. Off air and on air behave the same.
  - On air, the row's text changes and Program waits for Update (amber, no entrance replay), like every row edit; a cued copy follows at
    once.
  - A question passed over stays waiting in its original place and is not answered (`Skipped` counts them).
  - At the end of the list Next is disabled. The card says "End of list: N skipped", or "No more questions waiting." when none were passed
    over, and the service refuses with "is at the end of its list: N skipped." It never loops.
  - Reorder and delete work on the whole waiting list (passed-over questions included), so a passed-over question can be moved after the
    pointer for Next to reach it again.
  - The pointer is saved in the show file, so a reload keeps the position.
- **Answered** (fix round 1, coordinator ruling). A question is `answered` only when it reaches Program:
  - an accepted Show of the row carrying it;
  - an accepted `graphics.row.update` that carries it on air;
  - or Program showing its text, seen in a snapshot (`ObserveQuestionAir`), which covers a Take of its cue and a tie entry.
  `currentId` is the pointer ("loaded"). An answered question leaves the waiting list and stays in the show file, so a reload never brings
  it back; a loaded, unaired one is still there after a reload. There is no answered-history UI.
- **Text on the row** is written as the Mukana path writes it (`QuestionFields`: `name` = the question, `title` = "from {asker}", `asker`,
  and `""` for `location`, `flag` and `topic`, so a local question clears a Mukana question's location); the
  queue's limits keep both under that clip, so it never cuts a local question. The Mukana path and its clip are unchanged.
- **The DATA card** (`GraphicsRailData.Questions.cs`, words and rules in `GraphicsRailQuestions`): the line for the row ("On the row: …"),
  **Next**, and an expander headed "Questions · N waiting" with the waiting list (↑ / ↓ / ✕, automation names "Move up: …",
  "Move down: …", "Delete question: …"), the add form (Asker (optional) with 0/60, Question with a UTF-8 byte counter against the clip, "0/256 bytes", which turns amber with
  "· too long to go on air" past it and Add refuses, **Add question**) and
  **Paste several…** (a flyout, **Add all**). Built once per card and written in place; only the waiting list is rebuilt, when the queue
  changes, so typed text survives refreshes. With a Mukana source connected the card is the Question approval expander with its approval signature.
- **Probes.** The layout probe runs the approval check with `studio.ProbeUsesQuestionFeed = true` (no network source) and then, with it
  back to `null`, `qa-local-data-card` (captures
  `rail/rail-qa-local-300/380/560.png`, `rail-qa-local-over-limit.png` and `rail-qa-local-after-next.png`); the graphics layout probe checks `qa-and-crawl-add-in-manage`;
  the acceptance probe's `qa-local:show-first-and-next` adds the row on a real core, Shows the first question, and Next + Update carries
  the second with no entrance.

## Context menus

Right-click or the Menu key on a row card (the rail and Graphics → Manage, same items and guards) or an on-air chip opens a menu. The shared model, renderer, safety check and Edit… navigation are in [context-menus-and-edit-links.md](context-menus-and-edit-links.md). Shift+F10 never does: it is shot layout 10, handled window-wide before any context request. `GraphicsRowMenuBuilder.BuildItems` (row) and `BuildChipItems` (chip) return plain `GraphicsMenuItem` data (text, action id, enabled, reason, separator, access key, submenu), which P6 reuses for app-wide menus; `ContextMenuRenderer.Attach` / `Render` turn it into a `MenuFlyout` rebuilt on every Opening. In Manage, Edit text… selects the row so the inspector shows its fields, and an `edit://graphic-row` jump focuses the card itself (never its ▲/▼ or ✕ buttons). WinUI shows no tooltip on a disabled item, so the reason is part of its text ("Remove… — On air: hide it first"). Row: Show or Hide, Cue, Update on air (only when dirty), Edit text… (selects the row in EDIT), Edit design… (opens the Designer for a design row, the builder otherwise; disabled for Web page and Caption), Hotkey (F1-F12, None), Duplicate (disabled for Web page and Caption: "Only one row can drive this graphic"), Remove…. Chip: Hide, Update, Edit text…, Edit design…, Stop auto-hide (`GraphicsPlayoutService.StopAutoHide`: cancels the row's auto-out timer, the graphic stays on Program). Only Show, Hide and Update change Program. The probe check is `row-menu-opens-on-menu-key`; it does not inject keys.

**Audio strip menu** (P6 task 13): right-click or Menu key on an Audio channel button or strip opens Edit processing… (reveals in place, no return point), Mute (Program audio), Solo (Program audio) and Route ▸ (one toggle per bus through `AudioRoutingMatrixViewModel.SetRouted`, which keeps the isolated-bus rule). Mute and Solo change the mix that feeds Program, so their labels say so. `AudioStripMenuBuilder` / `AudioStripMenuActions`; `AudioPage` re-registers as the reveal surface when its ViewModel is set after Loaded.

**Shot layout card menu (P6 Task 14).** Right-click or Menu key on a SHOT LAYOUTS card (rail and Manage) opens `ShotLayoutMenuBuilder`: Cue, Cue and Take (the Program change), Edit layout…, then Remove… (confirm; disabled "Take in progress" or "Cued: cancel it first"). Cue / Cue and Take select the card and cancel a different prepared layout first, same guards as the buttons; Edit layout… opens the editor with its picker on that layout. Probe: `shot-layout-edit-opens-the-editor-on-that-layout`.

## Smart tile names (P4)

**The row.** `GraphicsPlaylistRow.TileNames` (`"tileNames"`): one per show, slot fixed to `tile-names`, no stack, names list or data
binding. Its template is the pack's full tile-name plate (`<pack>-tile-name`); the compact plate is `<pack>-tile-name-compact` from the
same pack. Show, Hide, Cue, the F-key, `graphics.row.toggle` and the row menu all act on the whole group.

**Who gets a plate.** People only (assigned Show Inputs and routed Zoom participants of the Program and Preview scenes), at most 16.
The CoreVideo user's own Zoom video (the SDK's `is_me`, carried as `Participant.IsMe`) never gets a plate even when routed; the
People list says "your own video never gets a tile name" (`self-view`). Names are cleaned first: C0/C1 control characters and bidi
embeddings, overrides and isolates (U+202A-U+202E, U+2066-U+2069) are removed (`GraphicsTileNames.Clean`); right-to-left text stays.
Every person on Program is named. The person whose camera is the main picture gets the full plate in the frame's lower third (solo
shots, below). Everyone else gets a plate inside their own picture: in a multi-up scene (2+ non-background video tiles of 90 px or
more) and also beside a full-canvas host or a full-frame share. A "tile" is any non-fill video layer (a share, a clip, a capture), so
one person beside slides counts as multi-up (ruling 4, final review M2). A screen share never gets a plate. With nobody to name on
Program (only a share or clip, or the named people off screen) the row is **armed**: up but not drawn, and not on air. It appears at
the next cut that shows a named person. A camera with no frame hides its plate.

**Solo shots (owner ruling 2026-11-30, "Tile names covers solo shots"; design note
`.superpowers/sdd/programme-final/solo-names-design.md`, rulings S1-S9 and fix round 1 S10-S15).** There is one automatic names
system: every person on Program gets a plate, solo or multi-up, in one look with one per-scene switch that is on by default.
- **Solo (core, per frame, `GraphicsTileNames.h`).** The person's participant-video layer is visible and at least 90 px tall, and it
  is the **main picture**: no visible picture layer (`tileNameMainPictureCandidate`: a camera, share or clip; never a
  `media-background`, fill, glow or overlay) is larger by more than 1 % (`kTileNameDominanceSlack`). In a plan that is not multi-up
  that covers a full-frame person and a one-up host beside a small picture-in-picture. In a multi-up plan it covers only a
  full-canvas person: a host behind two or more picture-in-picture guests (S13).
- **Everyone else (S13).** Each other person of 90 px or more is named inside their own picture, compact or full by its size, whether
  the plan is multi-up or not. So a full-frame host with one guest picture-in-picture names both: the host in the frame's lower
  third, the guest in their picture. A picture-in-picture over a full-frame share or clip is named inside it when the compact plate
  fits, or shrunk to fit (see "Compact and too small"). Under 90 px, or too narrow even for the shrunk compact plate: none
  (`too-small`). Tile state `one-up` is gone.
- **Where (`placeSoloName`, `GraphicsInstances::placeSoloPlate`).** The full plate goes in the frame (the compact plate only if the
  full plate is wider than the safe width, which no shipped size is). It sits at the row's anchor (Top/Bottom x Left/Centre/Right) and
  Size, inset by the 5 % action-safe margin (`kTileNameSafeShare`: 96 x 54 px at 1080 lines, the default spot of an ordinary lower
  third). An anchor offset larger than that widens its own axis. A solo plate has no `graphicsTileLayerId` (no wall animation). It
  carries its layer's clip only when the layer fills the frame (a wipe reveal). Its tile state is `shown`, variant `full`.
- **Hand-overs.** An Active speaker or Spotlight change in a solo scene swaps the person without a cut. The old plate fades out where
  it was and the new one fades in over the 200 ms presence fade, a cross-fade in the lower third. A solo fade-out
  (`TileState::lastSolo`) is never ended early by another layer and is not clipped to its old layer. When one person becomes two
  inside a scene (or back), the plate moves between the frame's lower third and the tile with a dip, never a snap (S14,
  `TileState::moveMs`): it fades out where it was over 100 ms and in at its new place over 100 ms. Cuts take names with the picture,
  as before. A Take mix from a multi-up into a solo shot shows the solo plate when the mix ends (the plan is multi-up until then),
  with the 200 ms fade.
- **Who (shell, `SoloNames.FollowRoutePeople`, `SoloNames.OnProgramSourceIds`).** Candidates add the people an Active speaker or
  Spotlight route of the Program or Preview scene can show: the spotlight person, and for Active speaker every video-on Zoom
  participant in room order. People the Program scene shows now carry `Priority` (S15). Past the 16-plate cap they always get a
  plate; then the most recently visible people (the service stamps each person whose plate is drawn), then slot order. So the least
  recently visible pre-created plate is the one given up. A given-up plate that is up but not drawn is taken down with its own exit
  and removed on a later pass (S16), so plates never pile up toward the 32-instance cap. A drawn plate is never pulled while drawn. The self view, Hide tile name, renames and Update, the compact pending note,
  the 32-instance cap and the GPU budget are unchanged.
- **No double names (S10).** A Lower third-slot graphic bound to a person (a Guest row, a row following Sources) makes that person's
  plate step aside, in any scene. An unbound one (a Headline, a Q&A, a topic strap) makes a plate step aside only where it overlaps
  it: the solo plate in the frame's lower third, while plates inside tiles stay. The plate fades out and reports tile state
  `lower-third` with `tile.asideFor` = that instance (`GraphicsInstances::stepsAsideFor`). The People list says "steps aside for
  <row name>" (`GraphicsOperateWords.StepsAsideFor`). The plate returns over 200 ms when the graphic leaves. "Lower third hides tile
  names" (the old rule: any Lower third suspends the whole group) is kept for back-compat and is **off by default** in the shell
  (`GraphicsSlotSettings`). The core keeps it on only for a shell that never configures slots. The upgrade turns a stored "on" off
  (S11).
- **The switch (S5, S12).** "Name people on screen" (formerly "Name each tile") means "a cut into this scene enters the Tile names
  row". It is **on by default for every scene**, including new, duplicated and route-built scenes and new shows. The row is "All
  except" the scenes where the operator turned names off. The core lets a global row follow scenes (`scope: global, followScene: true,
  exceptSceneIds`, `GraphicsSceneTies::follows`), so a scene made tomorrow is named with no tie edit. The shell sends that for a Tile
  names row with Mode Except (`GraphicsSceneTieRules.Wire`/`Follows`). Such a row is always in use and armed, and its Except list may
  be empty. For other rows All except keeps P3's meaning. The switch is on the Sources Tiles members tab (AutomationId
  `NameEachTileSwitch`). For every scene it is also a check item on the Scene menu (`SceneMenuBuilder.Names`, `local.scene.names
  [sceneId, on]`, `StudioViewModel.SetSceneNames`): on takes the scene out of the exceptions and off adds it. With no row, on adds one
  "All except" nothing. `scene.tiles.names.set` keeps its id, is titled "Name people on screen", and acts on any Preview scene.
  `previewTilesNamesOn` reads the tie for any scene.
- **Live for the Program scene (owner defect 2026-12-02, coordinator ruling 2).** A change to the Tile names row's ties that alters
  whether the scene **on Program** is named takes effect at once, with no cut: the rail's Name people switch, the Scene menu, the
  Sources switch, `scene.tiles.names.set` (when Preview is the Program scene), Manage's tie picker and `graphics.playlist.ties.set` all
  end in `StudioViewModel.AfterTileNamesTiesEditAsync` -> `GraphicsPlayoutService.ApplyTileNamesTiesToProgramAsync`
  (`GraphicsSceneTieRules.EntersOn` before vs after). It arms the new ties first (every plate gets them; a new row gets its plates),
  then sends ONE `graphics.group.trigger {slotGroup, action:"follow"}`. The core (`GraphicsInstances::applyGroupFollow`) judges every
  member against the scene on Program by the cut's own rules: a member that now follows the scene and is not up enters as a scene
  entry (slot arbitration and step-aside as for any Show), unless the operator's Hide holds it (`tieHiddenUntilEntry` or the group
  hold, reported in `heldDown`), which it keeps; a member that no longer follows and is up plays its own exit and its hold ends; a
  member already up is left alone (no replayed entrance). With no scene loaded it refuses `graphics-group-no-program-scene`. Every
  other scene keeps "enter at cut", and the solo names upgrade and repair never send it (they are not operator changes). A refused
  follow is an error on the switch ("... Program did not follow the change at once (...); it applies at the next cut."), never silent.
- **Operator log (ruling 3).** launch.log gets one line per graphics press (`graphics: press show|hide|toggle-<dir>|hide-all|step row=
  kind= source= scene=<Program> -> ok|refused: <reason>`, written by `StudioControlSurface.LogGraphicsPress` for every caller of the
  surface) and per Tile names tie change (`graphics: Tile names ties (<via>): <old> -> <new>; Program <scene>: <what Program did>`,
  `GraphicsOperatorLog`). The upgrade and repair log `graphics: solo names: decision: ...`. No per-frame lines.
- **Upgrade (S12, S11, S17, S18).** `SoloNames.RunAsync` runs once per show, new shows included (flag `SoloNamesMigrated2`, so a show
  that ran the first build's step under `SoloNamesMigrated` runs it once more, idempotently), after the Name each tile
  migration and the Tile names repair. It backs up first (`<doc>.pre-solo-names-<stamp>.bak`), logs `graphics: solo names: ...` and
  posts a Manage notice:
  - no Tile names row: one is added, "All except" nothing;
  - an "Only in" row becomes "All except" the Tiles walls it did not list (their switch read off: the row's own meaning);
  - an untied row becomes "All except" nothing: names on in every scene, Tiles walls included (owner defect 2026-12-02: the first
    1.3.0 build made it "All except" every Tiles wall and said so only in launch.log, so the owner's custom wall lost its names);
  - an "All except" row is kept.

  At most 16 exceptions are kept, and the rest are named in the notice. Any scene the upgrade leaves with names off is named in the
  Manage notice ("Name people on screen stays off in: ..."), never only in launch.log, and the decision is logged (`decision: Tile
  names <old> -> <new>`). A stored "Lower third hides tile names" that is on is turned off. The notice always ends "To hide every name
  under any lower third again, check 'Lower third hides tile names' in Graphics > Manage." The upgrade itself never changes Program
  before the next cut (an operator's own tie change for the Program scene does: see "Live for the Program scene"), and a row the
  operator deletes later is not recreated. The upgrade sets `SoloNamesUntiedRepaired` with `SoloNamesMigrated2`.
- **Repair (owner defect 2026-12-02).** `SoloNames.RepairAsync` runs once for a show that ran the first upgrade (`SoloNamesMigrated2`
  set, `SoloNamesUntiedRepaired` not), after the upgrade task. It reads the earliest `<doc>.pre-solo-names-*.bak` (read only):
  - the backup's Tile names row was untied: every listed exception that is a Tiles wall goes back on; a listed solo or route scene was
    turned off by hand later and is kept;
  - the backup's row was tied, or there was no row: nothing changes (the upgrade made no wrong exception);
  - the backup is missing or unreadable: the conservative rule, said in the notice: names go back on only when every listed scene is
    a Tiles wall with Name each tile off (exactly what the upgrade did); a mixed list is left alone.

  A wall turned off by hand after the upgrade cannot be told apart from one the upgrade turned off, so the notice names every scene it
  turned back on ("Name people on screen is back on in: ..."). Backed up first (`<doc>.pre-names-on-repair-<stamp>.bak`; neither tag
  is a prefix of the other), one write of rows and the flag, decision logged. Program is unchanged until the next cut.

**Name source.** The Sources name and title first (operator-typed); then, with "Use Mukana names on screen" on, the person's
Mukana registration (#1425: `GraphicsTileNameCandidate.RegisteredName`, origin `mukana`, "from Mukana" in the People list) with the
registered location as the title unless a secondary line was typed or hidden (owner answer 2, 2026-12-12: the location is the plate's
second line); last the cleaned Zoom name (`NameOnly(Clean(raw))`, the part before the first `|`) with no title (Zoom role labels
such as "Host" are never titles, and a location is never parsed from Zoom text). A person with no title gets the compact plate so
there is no empty band. See "Clean names from Mukana (#1425)". Junk flags
(`device-name`, `generic-name`, `emoji-only`, `email`, `too-long`) show as amber chips in the People list. **Fix name** (people list,
Source menu, `graphics.tileNames.fixName`) writes the Sources name. **Hide tile name** (`graphics.tileNames.person.set`) puts the source
in the row's `HiddenSourceIds` (bounded to the 64 most recent).

**Update rule.** A rename of a plate that is drawn on Program waits: the row turns amber and Program changes only on Update on air
(`graphics.row.update`). A plate that is armed and undrawn takes the rename straight to Program through the guarded `whileUndrawn` path,
so it never appears with a stale name.

**Compact and too small.** In a multi-up tile the core picks the compact plate when the tile is under 180 px tall or the full plate does not fit the tile
width (so a 12-up and 16-up are compact, a 9-up is full) and draws none under 90 px. A solo plate is the full plate.
**Shrink to fit (round 2, owner defect 2026-12-02).** When neither the full nor the compact plate fits the tile's width at its designed size
(`placeTileName`), the compact plate is scaled uniformly, width and height together, so its width plus 2 x inset fits; it is drawn at that
scale, anchored as before. The scale is quantized down to 1/256 (`kTileNameScaleStep`), so one wall geometry is one raster. It is allowed only
while the tile is at least 90 px tall and the scaled name text stays at least 16 px at the 1080 reference (`kTileNameScaledMinTextPx`: the
compact design's name text layer font size, `Revision::nameTextPx`, times the row's Size and the scale); a design with no text layer bound to
`name` needs the scaled plate height at least 24 px (`kTileNameScaledMinPlatePx`). Below that it stays `too-small`. Never stretched or
upscaled; full and compact keep priority when they fit as they are. The variant is `compact-scaled` and the snapshot's `tile.scale` says by
how much (absent for full and compact). The scaled copy (`GraphicsInstances::scaledCompact`) has its own content identity, so the compositor
prepares its raster once at the scaled size and keeps it in its cache; the instance adopts that resource from the compositor's fact without
publishing, and every later frame draws the same resource (no per-frame allocation; one cached copy per pass per plate, Program and
Preview, so a Preview change never evicts Program's copy, round 3). When both passes show the same geometry their two copies share one
identity, and the compositor's ready fact is adopted by both (round 4). A fact for a copy that already left the cache (its geometry
changed before its raster finished), whether it names the copy by its resource or only by its requested identity, is ignored, never
read as the draft failing: the last four replaced identities are remembered. A
tile -> solo move fades out at the scale it is leaving, from the first frame of the move. The cache is mutated from the const
`append()`; every caller (render tick, Preview and multiview plans, isolated monitors, Take record, status capture) holds the core's
exclusive `coreMutex`, as does `observe()`, so it is never shared between threads (round 3 audit).
Clip, step-aside, hold and fade rules are unchanged. The rail reads a scaled plate as "name on the tile". Example, the owner's CoreVideo
Tiles 2 (8 people, 9:16, gutter 1.23 %, margin 4.32 %, 1920x1080): the Tiles grid is two rows of four, tiles 273.8 x 486.7 px; the
compact plates (400 px wide) fit at 154/256 = 0.6016, a 240.6 x 31.3 px plate; the owner's talk-studio name (28 px) draws at 16.84 px (Task 8.1; minimal-line's 32 px at 19.25 px). Placement is per frame in the core, so a swap of
two guests' tiles moves their plates. Names leave with the picture on any scene change; the 200 ms fade is only for joins and leaves
inside one scene (a coordinator ruling, owner to confirm).

**Group commands.** Show is `Ensure` of every plate then ONE `graphics.group.trigger {slotGroup, action, excludeIds}` (operator lane);
Hide is one group trigger. Plates are created ahead only while the row is in use: on air, cued, or tied. An "Only in" row is always
in use (final review I2): the core enters tied graphics only at a cut and only if they already exist, so a cut that never passes
Preview (Magic Scene, multiview solo, `scene.*`, a quick Preview then Take) must find the plates hidden and ready. An "All except" Tile names row
follows every scene but its exceptions (S12) and is always in use too; an untied row holds no hidden plates. All within the core's
32-instance cap; a person who does not fit is skipped with `no-room` or `video-off` and the reason is shown.
Syncs are coalesced and run off the press path; a failed sync is logged and retried on the next snapshot. A Hide holds until the next
Show. Graphics state is observed on every snapshot, Zoom capture or not (final review I1: `ApplySnapshotChanged` used to skip it
while Engine was off, so the chip, tally and sync went stale until an operator graphics action).

**Layouts and ties.** A Tile names row can be a Shot Layout row (one entry per person with room; over-room plates are trimmed at cue with
a named reason; the core's guarded layout limit is 32 cues) and takes scene ties (Only in, All except). A Lower third plus Tile names
layout is refused while "Lower third hides tile names" is on. "Name each tile" is now the row: a one-time migration (backup
`pre-name-each-tile`) ties the row to the scenes that had it on, repaired on every launch, and the Program scene keeps its legacy line
until a cut away or an operator Tile names action retires it in the same action. The switch means "a cut into this scene enters the row".

**Source menu and rail.** Fix name (for tile names)... and Hide / Show tile name are on the Source menu; the rail shows a People list
and one grouped ON AIR chip ("Tile names . N people", armed is not on air).

**Rulings 1-13 (one line each).**
1. Compact also when the full plate is too wide.
2. Joins and leaves fade 200 ms; only Show and Hide play the pack entrance and exit.
3. Plates follow an animating Tiles wall but do not resize.
4. Multi-up = 2+ non-background tiles of 90 px or more; plates only on person tiles.
5. Armed is not on Program (tally, `onProgram` and the ON AIR count read drawn plates).
6. Undrawn plates take renames directly (`whileUndrawn`); drawn plates wait for Update.
7. Zoom fallback has an empty title.
8. A layout with a Lower third and Tile names stays refused while the suspend switch is on.
9. Plate style is the row template's pack pair. Task 8.1 (owner, 2026-12-03): a row with no look follows the show's look, then its customised
   style, and only last minimal-line in the show palette; the band is never under 25 %; never bare text (see "Tile names look" below).
10. "Name each tile" becomes a Tile names scene tie (one-time migration with backup).
11. (Retired, #1424: a title-writing path that existed only through the removed show engine. Number kept so rulings 12-14 stay citable.)
12. Burned-in Zoom names: a one-time best-effort rail warning.
13. Per-person exclusion persists in `HiddenSourceIds`.
14. (Solo names, 2026-11-30) A solo shot's person gets the full plate in the frame's lower third, and every other person of 90 px or
    more is named in their own picture (rulings S1-S15 above); names are on for every scene by default (S12).

**Capacity.** 32 instances, 96 revision keys, 1024 nodes, 96 residents, raster cache 128, D3D11 read-lease cap removed; 16 full + 16
compact plates are 30.16 MiB of the 64 MiB tile-plate budget. Mac goldens for the 14 tile-name fixtures are pending (owner's Mac).

**Earlier P2 notes kept.**

- `GraphicsPlaylistRow.TileNames` (`"tileNames"`): one per show, slot fixed to `tile-names`, no stack, names list or data binding; a template is optional (lower-third family in the Manage picker). P4 Task 7 replaced the P2 stub refusals with the per-tile Show (`GraphicsTileNamesStub` is deleted).
- Shot layouts: a Tile names row contributes no entry (reason ends " Tile names: not available yet."); a Guest row cues exactly one plate (Program subject if routed, else first routed guest, else the subject); two layout rows whose slots interact (the shared table above) are refused, and the layout disabled, before any side effect (slots-enabled hosts only). Exception until P4 (Task 12): the Tile names stub is never refused against a Full screen row, because the stub puts nothing on air; its pair with a Lower third (while "Lower third hides tile names" is on) is still refused, and P4 testing should expect the Full screen pair to be refused again once the stub shows plates.
- `GraphicsTileNamesMigration.Migrate` (pure) moves layouts with a Guest row on a scene routing 2+ people to the Tile names row, once per show (`GraphicsShowDocument.TileNamesMigrated`), logging each change to launch.log and showing a session-only Manage notice. It waits while the show has no playlist or layouts. `ApplyAsync` runs it: when it changes anything, it first copies the document once to `<name>.pre-tile-names-<yyyyMMddHHmmss>.bak` beside it (`GraphicsDocumentStore.BackupOnceAsync`, never replacing an earlier copy), logs the path and names the file in the notice; a backup that cannot be written stops the migration with the show unchanged (final review I3). A `tileNames` row fails v1.2.0's playlist validation; rolling back uses the earlier `pre-1.3.0` copies (below and CHANGELOG "Upgrade notes").

**Pack motion upgrade (O1, #1420; spec 8 "Upgrade, keep deliberate choices").** `GraphicsPackMotionMigration` (MediaCore; pure `Migrate`, `ApplyAsync`), run once per show by `StudioViewModel.MaybeMigratePackMotion` with the guards of the Tile names migration; the decision is the pure, tested `GraphicsPackMotionMigration.Gate` (`PackMotionGate`: Done, WaitEarlierSteps, WaitCatalog, WaitPacks, NotRunHostedReadOnly, Run; the 30 s pack wait is timed with a `Stopwatch`). It runs strictly after the Tile names repair and the solo names steps (never two playlist saves at once), and only once the catalog lists a built-in pack template at version 2 or later (`CatalogReady`) with full rows (`TemplatesComplete`, so the save pins the shipped documents) and lists every pack the show's rows were saved on (`PacksNotLoaded`, read from each pin's `metadata.pack`), waiting at most 30 s for those. The core loads its built-in packs one at a time and publishes after each: the first real-app run on a copy of the owner's show upgraded only the News: Signal rows and set the flag, leaving the Studio Hour and Office Hours rows on v1 for good. A row whose pack is still not listed when it runs waits for the next launch (`waits for next launch: <name> (pack <id> not loaded)`, flag false); so does a row with no pin whose template the catalog lists at no version (`(template <id> not listed)`). A pack missing from the build for good therefore leaves the flag false: every launch waits 30 s, re-saves the playlist and logs the same waits line, until the row is changed or removed. Rules: a row whose `TemplateId` (or `Image.TemplateId`) is a built-in pack template (`BuiltIn` and `Pack`; the old versions the shell reinstalled from show pins list as imports and never count) at a lower version is re-pinned to the highest built-in version of that id, the Tile names row included; `SavePlaylistAsync`'s pin loop then pins the new version's shipped document and the save prunes the old pins no row uses (the backup keeps them). A row whose Motion is the Builder's old default (`GraphicsBuilder.PackFade`, Fade in 300 ms ease-out / out 200 ms ease-in on `own` layers; direction is not compared, v1.4.0 wrote `"left"`) at Normal speed becomes Pack motion (`Motion = null`); the same timing on `whole` layers is kept (`Fade, whole graphic`). Every other motion (Slide, Cut, Fade at another duration) and every speed is kept. Curated looks, imports and designs are untouched, and so is a row already on the newest version (a choice made in this build). A row on Program, Preview, armed or held waits: the other rows are saved, `PackMotionMigrated` stays false and the next launch retries. The plan is made after the backup, from the document and the on-air set as they are then, and handed to the save with no await in between, so an operator save during the backup survives and a row taken to air meanwhile waits. The flag is set in a second write only when nothing waits and every row on a built-in pack version has its pin; otherwise the line ends `; not pinned yet: <id>@<v> (retries next launch)`. A row change backs the show up first (`<doc>.pre-pack-motion-<yyyyMMddHHmmss>.bak`, once per show); a backup that cannot be written stops the upgrade with nothing saved. launch.log gets the backup line and exactly one summary line, both prefixed `graphics: pack motion upgrade: `, e.g. `changed: Guest (v1→v2, Fade→Pack motion), Tile names (v1→v2), Slide row (v1→v2); kept: Slide row (Slide), Clock (speed 1.5×); waits for next launch: Live (on air or cued)`. Manage shows a session notice. `PackMotionMigrated` is additive in schema 3, omitted while false and not carried by show files (an import keeps this show's flag). Tested on a sanitized copy of the owner's show (`MediaCore.Tests/Fixtures/owner-show-2026-12.json`; the owner's own rows all had Motion null, so three rows with deliberate motions were added): `GraphicsPackMotionMigrationTests.UpgradeOnTheOwnerShapedShowKeepsDeliberateChoices`.

**Tile names resolver (P4 Task 6):** `GraphicsTileNames` (MediaCore, pure) decides who gets a plate: people only, Sources name, then the Mukana registered name (#1425, title = the effective line), then Zoom name (Zoom fallback has an empty title), junk flags (`device-name`, `generic-name`, `emoji-only`, `email`, `too-long`), at most 16 plates, `HiddenSourceIds` on the Tile names row (ruling 13, round-trips through the show file via `GraphicsShowPackageRows`), and the row's pack pair for full and compact templates (ruling 9). A Tile names row now takes scene ties (Only in and All except); the P3 layout offer still leaves it in its layout.

**Tile names look (Task 8.1, owner ruling 2026-12-03; fix round 1).** The owner's Tile names row had `templateId ""` and a saved `style`; ruling 9's fallback picked minimal-line, whose plates were bare type and a 2 px rule, so names drew as white text with no plate. `GraphicsTileNames.Templates(row, catalog, show)` (MediaCore, pure; every caller passes the show's playlist) resolves, in order: (a) **row**: a designed pair, a full tile name template (`Chosen`), or any template of a pack that has a tile name pair; (b) **show**: `ShowPack`, the one rule for "the show's pack" (fix round 1, I3): among the show's guest rows and rows whose template is a lower third, the pack most of them use, counting only packs with a tile name pair, ties to the smaller pack id; row order never matters (a design or curated look has no pack and is not counted); (c) **style**: the row's style only when it is *customised* (`IsCustomStyle`: valid and different from `new LowerThirdAppearance()`, the style every row deserializes to; fix round 1, I2), on the fallback pack's plates, its colours as palette overrides (`Overrides`/`StyleOverrides`: background with its opacity as `brand.primary` and `brand.surface`, name colour `brand.onPrimary`, title colour `brand.onPrimaryMuted`, accent `brand.accent`; the row's own `BrandOverrides` win); (d) **fallback**: minimal-line in the show palette (a default style never overrides the per-show palette, ruling 2026-11-27). The result carries `Pack` and `Look` (`LookRow/LookShow/LookStyle/LookFallback`). **The band is never under 25 %** (fix round 1, I1): every plate's palette is `GraphicsTileNames.PlatePalette` (row override -> show palette, the customised style beneath the row override), then `ClampPlate` raises every plate colour (every token but the on-colours) under 0x40 to 0x40, keeping its RGB, whatever the style (minimal-accent's opacity 0), the show palette or the row override. The create, `DesiredPalette` (stale check and Update on air), the arm content key and the row thumbnail all use it. **Gap:** a pack plate takes colours but not a font or text sizes (pack looks draw their own), so (c) applies colours only. **New rows** the app creates (Name each tile migration, solo names upgrade, `scene.tiles.names.set`, the shot-layout recreate) get `templateId ""` (`TileNamesSceneMigration.NewRowTemplate`, fix round 1, M5), so they follow the show's look (the look editor opens such a row on the look it resolves to, `GraphicsTileNamesLook.EditorLook`, and saving that same look keeps `templateId ""`, `EditorSave(..., followed)`; picking another look pins it); they used to be pinned to the most-used pack's `-tile-name`, else minimal-line. The owner's show resolves to (b), talk-studio (guest row `talk-studio-lower-third`), on the show palette. Manage's "Tile name style" picker says which look a row with none follows (`GraphicsTileNames.LookText`, e.g. "Following the show's look: Talk: Studio"). **Re-sync:** the view model's Tile names signature includes the row's style, `GraphicsTileNamesLook.ShowSignature` (every other row's kind and template, sorted, so a reorder is not a change) and the catalog's `templatesRevision` and completeness (fix round 1, M3: summary rows carry no `family` until fetched). A change to another row's look that changes the show's pack is a Tile names look change: hidden and armed plates take it at once; **drawn plates keep their look until Hide then Show** (Update does not swap a plate's template; `TileLookChangedOnAir` reports it and the Tile names row turns amber; fix round 1, M8). **A band always (native):** the band rule (`lintGraphicsPackTileNames`, `docs/reference/graphics-packs.md`) requires every pack tile name template to draw a rect under its name text that covers it, at least 25 % opaque in the pack's default palette where the name sits; a failing pack loses only its tile name pair (fix round 1, M1). minimal-line's plates gained a `brand.surface` band (templateVersion 2, pack 1.1.0). On the owner's wall (273.8 px tiles, compact shrunk to 154/256) the compact names are: corporate-clarity 15.6 px (under the 16 px floor: too small, unchanged), talk-studio 16.8, esports-neon 18.0, minimal-line and news-signal 19.25, worship-grace 20.5, sports-kinetic 21.7 px; every pack but corporate-clarity draws its band there (`GraphicsCompositionPixel.EveryPacksTileNameDrawsABandBehindTheNameOnTheOwnersWall`, real D3D11 pixels).

**Tile names on air (P4 Task 7):** `GraphicsPlayoutService.TileNames.cs`. `ObserveTileNames(candidates)` (the view model's `TileNameCandidates()`: assigned person Show Inputs by slot, then Fixed-route Zoom participants of the Program and Preview scenes) resolves `TilePlates` and `TileSkipped`. One plate instance per person (`playlist-<rowId>-<sha256(sourceId)[:12]>`) is created with `slot:"tile-names"`, `slotGroup` = the row id, the source `binding` and `tile` = the pack's compact template; the full template is the pack's `<pack>-tile-name`, or the compact one when the person has no title (no empty band). **Show** = `Ensure` every plate, then ONE `graphics.group.trigger {slotGroup, action:"show"}`; **Hide** = one group trigger `hide` (both operator-lane commands, never the thumbnail lane); **Cue** = `graphics.instance.cue` per plate (rideTake). With nobody named, Show/Cue refuse with "Tile names: nobody on the show has a name yet. Fix names in the Tile names list." and send nothing. Plates stay within the core's 32-instance cap: those that fit are shown, each person left out is listed in `TileSkipped` with `no-room` ("not enough room for more tile names") or the core's own refusal. `ToggleTileNamesAsync` (F-key, `graphics.row.toggle`, row menu; `graphics.playIn/playOut/toPreview` route to the same group methods): up = on Program, held or **armed** (`GraphicsStripState.Armed`, `ToggleUp`), then Hide, else Show. Armed (group up, `Tile.Drawn == false`) is not on Program: `IsOnProgram` of a plate also needs `Tile.Drawn`, so tally and the ON AIR count read drawn plates only. `SyncTileNamesAsync` (run off the press path behind the playout gate by `StudioViewModel.RefreshTileNames`, signature-gated): a new plate while the group is up is created and shown alone (`graphics.instance.trigger show`, no group trigger); a rename of a drawn plate is a draft update only (the row turns amber, Update puts it on air); a rename of an armed undrawn plate goes straight to Program as `graphics.instance.update {target:"program", whileUndrawn:true}` and falls back to the draft when the core answers `graphics-plate-drawn`; a person who left is removed once their plate is not presented; a hidden person's plate is hidden with its own exit; a rejoin (new source generation) rebinds the same plate id. Program never changes without an operator action.

**Tile names in layouts, ties and controls (P4 Task 8):** a Shot Layout's Tile names row stages one entry per person who can have a plate now (`StageTilePlates`; video-off and no-room people are named in the cue note, nobody named is "Tile names: nobody is named yet."); a layout whose only rows are Tile names rows and stages nothing is refused with the nobody-named reason, and the rail disables it with `LayoutBlockedReason`. The P2 stub exemption is gone: the normal `GraphicsSlots.Interact` table applies, and a Lower third plus Tile names while "Lower third hides tile names" is on is refused before staging with `GraphicsOperateWords.LayoutLowerThirdWithTileNames` (ruling 8). `ArmTiedRowsAsync` arms a tied Tile names row as hidden plates (one per current person, each create carrying the row's tie fields) while the row is in use. A group Show first sweeps leavers and hidden people under the playout gate, so a person whose tile name is hidden never airs. A failed background sync is logged (`TileSyncFailureLog`, default `media-core.log`) and retried on the next snapshot. Control: `graphics.tileNames.fixName(sourceId, name)` (`FixNameRefusal`; sets the Sources name, name 1-128 characters, source must be a routed person) and `graphics.tileNames.person.set(rowId, sourceId, shown)` (`WithPersonShown` edits `HiddenSourceIds`, then a sync); both are unauthenticated-API safe (no client-supplied paths, strict ids, they persist only the Sources name or the row HiddenSourceIds, Program untouched). The core refuses a guarded layout Take above 32 cues (the instance cap); a layout stages only as many plates as fit. A group Show carries optional `excludeIds` (up to 32 ids): hidden people and leavers still in the core, even mid-exit, are never presented. `ControlGraphicsPlaylistRow.Armed` (`GraphicsPlayoutService.RowArmed`) feeds OSC `graphics/row/<id>/armed` and the Companion `armed` flag; the Tile names toggle preset lights a dim red `graphicsRowArmed<id>` feedback beneath Preview and Program, and `onProgram` stays false while only armed. Mac ids are blocked on GFX in `control.platforms.json`.

**Tile names in the rail and Manage (P4 Task 9):**
- **People list.** A Tile names row's card has a "People" expander (`GraphicsPlayoutControl.TilePeople.cs`, rail and Manage) that lists every routed person in slot order (`GraphicsPlayoutService.TilePeople`, pure `GraphicsTileNames.People`): the name and "from Sources" / "from Zoom", one amber chip per junk flag (`FlagText`), the core's tile state ("tile too small", "not in this scene", nothing when shown), and the honest reason a person has no plate: "no name", "tile name hidden", "more than 16 people", "its video is off, so it has no tile to name yet", "not enough room for more tile names". Each person has **Fix name…** (a `ContentDialog` with the `TileNameFixField` text box, prefilled, saving through `graphics.tileNames.fixName` so the control API and the dialog agree; it changes the Sources name only, a plate on air takes it with Update) and **Hide tile name** / **Show tile name** (`graphics.tileNames.person.set`). Rows are keyed by source id and written in place: a snapshot tick never rebuilds the list or moves focus, a join inserts one row and a leave removes one. The header counts people, flagged and nameless.
- **Row state.** A Tile names row's dot and button read the group (`TileRowState`): drawn = red Hide; **armed** (up, nothing drawn, ruling 5) = a hollow red dot and Hide (a press hides it); cued = green. The row kind text is "Tile names". Manage's "Tile name style" picker lists only the full tile name templates (`tileName: "full"`) grouped by pack headings (disabled items) and reads "Choose a tile name style" until the row has one (`GraphicsTileNames.Templates(...).Chosen`). Open in Design works for the row's template.
- **Grouped ON AIR chip.** The plates of one Tile names row are ONE chip (`GraphicsTileNamesChip.Group`): "Tile names · {drawn} people" (1 reads "1 person"), red, keyed by the row so a count change rewrites its text in place, with an expandable names list and a group Hide (`graphics.row.toggle` hide, also the chip menu's Hide). An armed group reads "Tile names · armed (nobody on screen)" (solo names; it was "no multi-up scene") with the red outline only, a hollow dot and Hide; the ON AIR count says "N armed" apart from "on air", and Clear all is enabled for armed plates.
- **Source menu.** After Rename: **Fix name (for tile names)…** (`local.source.fixTileName [SourceId]`) and **Hide tile name** / **Show tile name** (`graphics.tileNames.person.set [rowId, SourceId, shown]`, which is why the id is in `ContextMenuSafety.ProgramChangingIds`). Both are disabled with "No Tile names row" when the show has none, the no-source reason when there is no source, and "Not a person with a tile name" for a source that is not a person. `SourceMenuContext` carries `TileNamesRow`, `TileNameHidden`, `TileNamesRowId` and `TileNamesReason`; every context goes through `SourceMenuActions.WithTileNames`.
- **Burned-in names (ruling 12, best effort).** On the first successful Tile names Show where Program routes a Screen source whose name contains "Zoom" (`GraphicsTileNames.ProgramShowsZoomWindow`, asked by `ProgramShowsZoomWindow` until it has warned once per session), the row's refusal line and the rail footer say `GraphicsOperateWords.BurnedInZoomNames` for 6 s (the P1 refusal path). It changes nothing.
- **Probe.** `scripts/test-studio-layout.ps1` (studio probe, `CheckGraphicsRailAsync`): the people list, grouped chip, minimum rail width (300), keyed refresh and focus, contrast (4.5:1), armed state and the Source menu items are `rail-tile-names-*` and `source-menu-tile-names`; screenshots `rail-tile-names-300.png`, `-380.png`, `-armed-380.png` and `source-menu-tile-names.png` land in the report's `rail/` folder.

## Clean names from Mukana (#1425)

Spec: `docs/superpowers/specs/2026-12-12-mukana-clean-names-design.md` (approved by the owner 2026-12-12). Guests join Zoom as
`Bill Davis | 1685 | Austin`; on screen they read "Bill Davis" with the line "Austin", taken from their Mukana registration.

**Layers.** Each input has an on-air default name and line, held in memory by the on-air name book (`OnAirNameBook`,
`StudioViewModel.MukanaNames.cs`; pure rules in `Services/MukanaNames.cs` and `Services/OnAirNames.cs`). Operator-typed Sources text
layers over it per field and is the only thing stored: Mukana values are never written into `_sourceDisplayNames`,
`_sourceSecondaryLines` or `ProductionOutputPreferences.SourceDisplayNames/SourceSecondaryLines`, and nothing of the book is saved.
Readers use the effective layer: Guest rows (`GraphicsSourceText`), Tile names candidates, multiview labels, the slate name in the
source policy wire, the Sources rows and `ShowInputSlotViewModel` defaults. The hands wall keeps raw Zoom names.

**Rules (spec §5.2).** Candidates are the Zoom participants in `RoomParticipantsForInputs` (raw Zoom name) and the local video inputs.
1. **PIN link.** A link (`MukanaPanelistLinks`: the hands panel's Link to… or the Sources flyout's Mukana PIN) gives the input its PIN.
   A linked PIN belongs only to its linked input. An input linked twice takes the lowest PIN and logs a warning.
2. **PIN in the Zoom name** (Zoom participants only; local inputs match only by link). A token is a standalone run of 3 or more ASCII
   digits, optionally led by `#`. It counts only if it is a registered PIN (registry or online list). One distinct registered PIN is a
   match; two or more is ambiguous (no match, one log line). Two inputs with the same PIN both match (one person, two devices).
3. **Default name.** Switch on and matched with a non-blank name (the server's placeholder "Unknown" counts as blank): the registered
   name, origin `mukana`. Else, for Zoom, `GraphicsTileNames.NameOnly(GraphicsTileNames.Clean(raw))`, origin `zoom` (owner answer 1:
   the `| PIN | Town` decoration is dropped even with no match or with the switch off). Else the raw device name.
4. **Default line.** Switch on, matched, non-blank location: the location. Otherwise today's default (the Zoom title or role label for
   Guest rows, nothing for Tile names). Never parsed from Zoom text.
5. **Operator layer.** A typed name beats the default name; a stored line (custom or hidden) beats the default line, separately.

Lookup is `MukanaQuestionSource.TryRegistration(pin)`: `Registry` (from `all-hands`) first, then `Panelists` (online).

**Cases (spec §5.3, short form).**

| Zoom name / situation | On screen |
|---|---|
| `Bill Davis \| 1685 \| Austin`, 1685 registered "Bill Davis" / "Austin" | "Bill Davis" / "Austin", origin Mukana |
| Registered "William Davis" / "Austin, TX" | "William Davis" / "Austin, TX": the registration wins |
| `J.J. Mc Kenna \| 1383 \| Santa Venetia, CA`, 1383 not registered | "J.J. Mc Kenna", no line (cleaned Zoom) |
| `Bill Davis 1685` or `1685` alone, registered | Matched |
| `Ann 1383 Bee 4242`, both registered | Ambiguous: cleaned fallback, one log line |
| `Room 12`, `Bill \| 555-1234` | No match; the fallback keeps the part before the first `\|` |
| PIN linked to X, Y's name carries it | X matches, Y falls back |
| Linked to 1685, name carries 4242 | The link wins: 1685 |
| Operator typed "Dr. Bill Davis" | "Dr. Bill Davis" plus the Mukana location unless a line was typed or hidden |
| Socket drops or a polling read fails | Last registry kept; names do not change |
| Disconnect or a different server | Registry cleared; cleaned Zoom names; a drawn plate goes amber |
| Legacy hoka PHP feed | No registration; cleaned fallback only |
| Identical registry refresh | No change, no re-resolve, no amber |
| Self view (`IsMe`) | Resolved like anyone; still never gets a Tile names plate |
| Switch off | Cleaned Zoom name and today's line; typed text unchanged |

**Update.** No new path to Program. The book is recomputed on the UI thread (deferred one dispatcher turn, signature-gated) on a
roster change (a Zoom rename included), a Mukana change, a PIN link change and a switch change, then refreshes the way a typed rename
does (`ScheduleShowInputRefresh`, `RefreshGuestEntries`, `RefreshTileNames`). An on-air Guest row and a drawn Tile names plate turn
amber and Program changes only on Update on air (`graphics.row.update`); an armed, undrawn plate follows the existing `whileUndrawn`
rule. The slate name and multiview labels are not graphics: they take the new name at the next sync, like a typed rename.

**Operator surfaces.** The Sources Text flyout shows the origin under the name ("From Mukana · PIN {pin} (in Zoom name)" or
"(linked)", "Typed in Sources (Mukana: {name})", "Zoom name: {raw}"), names the secondary mode "Mukana location" when it applies, and
has a **Mukana PIN** field (Apply links the PIN to this input through `MukanaPanelistLinks`, clearing it unlinks; disabled with
"Join the Zoom meeting to link panelists." or "Connect Mukana to use registered names."; a failed save reads "Could not save the
link."). The People list says "from Mukana". The switch **Use Mukana names on screen** (default on,
`ProductionOutputPreferences.MukanaNamesEnabled`, absent = on) is in the Mukana connection dialog on the Q&A DATA card, and the status
line there adds " · names for N inputs".

**Control.** `mukana.names.set {enabled: bool}` replies `{message}`. `mukana.names.state` replies `{enabled, connected,
registryCount, inputs:[{sourceId, slot, zoomName, name, title, origin: "typed"|"mukana"|"zoom", pin, how: "linked"|"pin-in-name"|null}]}`,
computed fresh from the live inputs, links and registry. An input with no match (a local input with no link) reports origin `zoom`; its `name` is its device or typed name. Neither changes Program. The Mac manifest lists both ids; the Mac shell does
not implement them (`control.platforms.json`).

**Log.** `launch.log` lines start `mukana-names: `: one per input that gained, changed or lost a match (`zoom:<pid> -> PIN 1685
(pin-in-name) "Bill Davis" / "Austin"`, `... lost PIN 1685`, `... ambiguous PINs 1383,4242`), the switch (`Use Mukana names on
screen on|off`), a double link, `PIN link failed` and `resolve failed` (the previous book is kept; names never blank).
The registry-read-failed line is a Trace line, not a `launch.log` line.

## Programme final review fixes (F.2)

- **Pre-1.3.0 backup (I2).** `PreUpgradeBackup.Run` (MediaCore), called by `StudioViewModel.BackUpBeforeTheFirst130Launch` before
  preferences are applied or any migration runs (the preferences file was already re-saved once by its loader in the startup bootstrap, with
  only additive v19 fields that v1.2.0 ignores, so that copy carries them), copies `graphics\default.json` and `production-output-preferences.json`
  (`FileProductionOutputPreferencesStore.FilePath`) once to `<name>.pre-1.3.0-<yyyyMMddHHmmss>.bak` beside each (byte for byte, never
  replacing an earlier copy) and writes the one-time flag `graphics\pre-1.3.0-backup.json`. Paths go to launch.log
  (`upgrade: pre-1.3.0 backup:`); the first Tile names / Name each tile notice names them (`WithPreUpgradeBackupNote`). If a copy fails,
  the P1 legacy-overlay, P2 Tile names and P4 Name each tile migrations wait (`PreUpgradeBackupReady`) and the next launch retries.
  Web page and Caption rows created this session are not blocked by a failed copy (logged; residual). A verification run
  (`--verify-*` probes: `StartInteractiveServices` false) skips the copy and the flag. Probe isolation: `Program.Main` calls
  `VerificationIsolation.Apply` for every `--verify-*` run, pointing the graphics document (`COREVIDEO_GRAPHICS_DOCUMENT_PATH`), the
  graphics asset cache (`COREVIDEO_GRAPHICS_ASSET_ROOT`), the production output preferences folder (`COREVIDEO_OUTPUT_PREFS_DIR`), the
  Studio layout and the sources workspace at the report folder, so no migration, flag or write reaches the real `%LOCALAPPDATA%` data.
  Rolling back also means deleting `graphics\pre-1.3.0-backup.json`.
- **Capacity (I3).** `GraphicsPlayoutService.Capacity.cs`. An operator Cue or Show (`Ensure(releaseIdle: true)`: `Cue`,
  `EnsureInstanceAsync`) refused with `instance-capacity` releases ONE releasable row graphic (`Releasable`: hidden, not presented,
  armed, held, cued, pending, tie-held or tie-preview; no automation rule; not tied to the Program or Preview scene; not a plate of a
  Tile names row in use) with untied rows first, then least recently used (`_lastUsed`, stamped by `Run`), and retries the create once.
  A released tied row gets `NotArmed` and re-arms when the count drops. A Hide of an ordinary row (not tied, not Tile names, no rule)
  watches the graphic and releases it once its exit is over while fewer than `CapacityPressureFree` (4) core graphics are free
  (`ReleaseExitedUnderPressure`, background `Step`s). The raw code never reaches a reply: `GraphicsCommandGateway` and `Run` map it to
  `GraphicsOperateWords.CapacityFull`; internal checks use `IsCapacity` (raw code or words). The arm and the tile sync never release.
- **Arm gate (I4).** `ArmTiedRowsAsync` takes the playout gate per instance step (`ArmStep`, re-reading the instance inside the step) so
  a waiting operator press runs between two steps (the gate's waiters are FIFO). One arm runs at a time; requests that arrive while it
  runs set `_armAgain` and share the outcome of one more pass. A pass whose rows or ties changed under it does not record its key.
- **Pin-built rows (I1).** `Playable(templateId, version, state)`: the full catalog row, else (while it is being fetched) the pin built by
  `NativeGraphicsTemplateCatalogConverter.FromDocument(..., summary)` with `Pack`, `BuiltIn`, `TileName` (and `Family` when the document
  has none) from `SummaryOf`, else a compatibility preset's shape. Used by `Ensure`, Update on air (`Installed`) and the slot default
  (`RowTemplate`, which falls back to the summary row). `NativeGraphicsTemplate.Definition` is published atomically.
