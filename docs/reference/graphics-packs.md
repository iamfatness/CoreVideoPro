# Graphics style packs and bundled pack fonts

Read before touching a pack (`native/resources/graphics-packs/`), the pack lint, pack install, or how
graphics text picks a font. Spec: `graphics-styles-color-lower-thirds-spec.md` 6.1 P8, 6.2, 6.3, 7
(font rule) and 8 row 7. Code: `native/src/graphics/GraphicsPack.{h,cpp}` (reader, lint, font
registry, portable), `GraphicsFontsDirectWrite.{h,cpp}` (Windows), `GraphicsTextCoreText.cpp` (Mac).

## Designing a show look

Each of the eight packs includes a segment opener, a compact question sidebar, a larger audience question, and a scrolling bulletin sidebar. Use the opener for a segment title and optional presenter credit. Choose the question size for the amount of copy and space in the shot. Use the bulletin for short updates in sequence. Each treatment follows the selected pack palette and ships with its fonts.

The template placement is a starting point. The show operator sets the size and position of the camera wall and graphics for each look, including any intentional overlap. Preview the composition at Program size with representative names and question text.

## The format

```
packs/<id>/
  pack.json    {id, name, genre, version, palettes:[...], fonts:[...], templates:[...], metadata?}
  palettes/    <name>.json  {"brand.primary": "#RRGGBBAA", ...}
  templates/   <name>.json  ordinary declarative template documents
  fonts/       OFL .ttf/.otf + OFL.txt
  assets/      PNG only, <= 2 MB per pack (template assets: assets/<sha256>.png)
```

- `id` = folder name: lowercase letters, digits, hyphens, leading letter, at most 64.
- `fonts[]` entries: `{family, file: "fonts/<name>.ttf|otf", weight: 100..900 step 100, style:
  normal|italic, fallback?}`. One entry per face. `fallback` (default `Segoe UI`) is what a missing
  file draws with.
- Palette tokens: the seven slice-1 roles are **required** (`brand.primary`, `brand.secondary`,
  `brand.accent`, `brand.onPrimary`, `brand.onSecondary`, `brand.onAccent`, `brand.surface`);
  `brand.teamA`/`brand.teamB` and the older colour tokens (`brand.onPrimaryMuted`, `brand.background`,
  `brand.foreground`) are optional. Values are exactly `#RRGGBBAA`.
- A pack may ship several families (worship-grace, studio-hour). Each family's faces are matched by the pack.json declaration, so
  `Barlow` and `Barlow Condensed` in one pack never borrow each other's faces.
- Templates may only use template tokens that exist on `main`. Slice 1 (#1271) added
  `brand.onSecondary`/`onAccent`/`surface`; the News anchor's title on the secondary bar uses
  `brand.onSecondary`.
- Packs are core data: no shell code. Built-in packs ride beside the core in `packs/`.

## The pack lint (CI)

`lintGraphicsPack(dir)` returns every problem at once; `GraphicsPack.ShippedPacksPassTheLint` runs it
over every folder in `native/resources/graphics-packs/` in every native test build (Windows, and the
Linux and macOS stub jobs in `ci.yml`). It rejects:

- a raw hex colour in a template layer unless that layer says `"fixed": true` (a white LIVE dot, a
  texture tint). Content keys (`text`, `items`, `rows`, ids and enums) are never treated as colours.
  `"fixed"` is accepted by the template loader on every node and ignored when drawing;
- a template the declarative loader refuses: 64 layers, 32 fields, motion <= 3000 ms and everything
  else the loader checks; plus the lint's own 64-layer / 32-field count so the message is plain;
- a literal `font` that is not one of the pack's families, and a text layer whose weight/style the
  pack does not ship (**packs ship every weight they use**: Windows would synthesize bold, the Mac
  would not; spec 7 known differences). Font tokens (`{"token":"brand.fontBody"}`) are allowed;
- a declared font file missing or not TrueType/OpenType, an undeclared file in `fonts/`, a missing
  `fonts/OFL.txt`, more than 8 MB of fonts;
- palettes with unknown tokens, a missing required token, or a value that is not `#RRGGBBAA`; an
  unlisted file in `palettes/` or `templates/`;
- an asset that is not a PNG (extension and signature), or more than 2 MB of assets in one pack.

## Install

`graphics-template-install` takes **either** `{manifest, packageRoot?}` (one template, unchanged)
**or** `{packRoot}` (a pack folder), never both (`graphics-pack-root-invalid`). A pack install is one
queued job: the worker runs the full lint, then validates every listed template with the pack root as
package root, and publishes all of them or none. Failure reasons: `graphics-pack-invalid` (lint; the
install row's `detail` names the first problem) or the loader/registry reason of the first failing
template (`detail`: `template N: ...`). Install rows of pack jobs carry `packRoot`. Library limits are
unchanged: 16 imported versions, 256 KiB of documents.

**Built-in packs enter the catalog as built-ins (slice 11).** The production core calls
`MediaCore::loadBuiltInGraphicsPacks(graphicsPacksDirectory())` once at startup
(`GraphicsTemplateRegistry::loadBuiltInPacks`): one worker job, never blocking startup, lints every
pack folder and publishes each passing pack's templates with `pack: {id, name, genre}` and
`builtIn: true`. They do not count toward the 16 versions or 256 KiB, cannot be removed
(`template-built-in`) and never appear in `templateInstalls`. A pack that fails the lint or the
loader publishes nothing and is listed in the graphics snapshot's `templatePacks` as `invalid` with
its first problem; the others load. An identical operator import of the same version becomes the
built-in one. Tests and other `MediaCore` hosts load no packs unless they call it, so their catalogs
stay the curated set. The Builder (`graphics-playout.md`, "Style packs in the Builder") is the
shell surface; the gateway still does not expose `packRoot`.

Why built-ins and not install-on-pick (considered in slice 11): installing a pack template only
when the operator picks its card, through the 16-version library and `GraphicsDesignEviction`, would
(a) leave the style strip without live thumbnails for packs not yet installed. The spec requires
every card to be core-rendered in the show palette, and thumbnails render only from catalog
definitions. (b) It would let a saved show row's pack template be evicted, so a row could stop
resolving after a restart or after other imports. (c) It would spend operator library slots on data
that ships with the app. Built-in pack templates are immutable app data, exactly like the curated
looks, so they take the curated looks' path. Nothing about the imported limits changed: 16 versions
and 256 KiB still apply to operator imports and designs, and
`GraphicsBuiltInPacks.BuiltInPacksNeverSpendTheImportedLibrarysSlots` proves the 11th import fits
and the 12th is refused with packs loaded. Preparation admission (`GraphicsResourceBudget`) is
untouched: a catalog definition prepares nothing until an instance or preview uses it. The cost is
memory for the definitions (documents plus at most 2 MB of PNG assets per pack) and, once the
Builder asks, one 320×180 thumbnail per template.

## Fonts (P8)

The pack font registry scans `graphicsPacksDirectory()`: `COREVIDEO_GRAPHICS_PACKS_DIR` if set, else
`packs/` beside the executable. Every readable pack's `fonts[]` is listed, with `present` false for a
missing or non-font file.

- **Windows** (`resolveDirectWriteGraphicsFont`, used by both `GraphicsTemplate` measurement and
  `CompositorOverlayRaster::drawTemplate`, so layout measures the face that draws):
  1. the system font collection, exactly as before packs (every existing graphic and reference row
     is unchanged);
  2. the **private pack collection**: an `IDWriteFactory5` font set built with
     `IDWriteFontSetBuilder1::AddFontFile` over every present pack font, turned into a collection
     with `CreateFontCollectionFromFontSet`. Nothing is installed system-wide. Built once per
     registry generation on a process-lifetime factory and never released (workers may resolve
     during shutdown);
  3. a pack-declared family whose file is missing or did not load: its `fallback` from the system
     collection plus the warning `Font <family> is missing from pack <id>; using <fallback>.` The
     graphic is **ready**, strict or not: never a failure on air;
  4. anything else: the existing rule (strict graphics fail "Requested graphics font is unavailable",
     legacy lower thirds fall back to Segoe UI and warn).
- **Mac** (`GraphicsTextCoreText.cpp`): pack font files are registered with
  `CTFontManagerRegisterFontsForURL` at process scope, like the bundled Selawik faces, once per file,
  re-checked when the registry generation changes. A missing pack font resolves its `fallback`
  through the substitution table (Segoe UI becomes Selawik) and warns with the same pack wording.
  The Mac shell names the app's `Contents/Resources/packs` in `COREVIDEO_GRAPHICS_PACKS_DIR`
  (`CoreLaunchEnvironment.extras`), because the pkg-installed core runs outside the app.
- **Strict pack-font mode** (`COREVIDEO_GRAPHICS_STRICT_PACK_FONTS=1`, or
  `setGraphicsPackFontsStrictForTesting`) turns step 3 into a failure:
  `Pack font is missing: <family> (pack <id>)`. Tests only.

## Where packs are staged

- Build: CMake copies `native/resources/graphics-packs/` to `<build>/packs/` at configure
  (`CONFIGURE_DEPENDS`; re-run configure after adding a file). `build-native-dev.ps1` also stages it
  into `build-dev/Release/packs`.
- Windows package: `scripts/package-alpha.ps1` copies it from the repo to `<app>/packs/` beside
  `corevideo-native.exe` and fails if `news-signal/pack.json` is missing.
- Mac: `scripts/make-macos-shell-bundle.sh` copies it to `CoreVideo Pro.app/Contents/Resources/packs/`.

## Adding a pack or a font

1. Folder `native/resources/graphics-packs/<id>/` with the layout above; fonts from an OFL source
   with the licence text as `fonts/OFL.txt`. Prefer static per-weight TTFs over variable fonts.
2. Record source URL, upstream commit, licence and SHA-256 per file in
   `native/resources/graphics-packs/SOURCE.md` and pin the hashes in
   `GraphicsPack.ShippedPackFontsMatchTheirPinnedChecksums`. `.gitattributes` keeps `fonts/**`
   byte-exact (`-text`).
3. Each template gets a parity fixture in `native/tests/fixtures/graphics-parity/index.json`
   (`manifest:../../../resources/graphics-packs/<id>/templates/<t>.json`, brand = the default
   palette's colours), a Windows reference row (`COREVIDEO_WRITE_GRAPHICS_REFERENCE=<repo root>`
   with `--gtest_filter=GraphicsRasterReference.WriteWindowsReference`) and, on the owner's Mac, a
   Mac golden (`COREVIDEO_WRITE_MAC_GOLDENS=1`). `GraphicsRasterParity.MacMatchesWindowsReference`
   on Mac CI is blocking; never loosen a tolerance.

## Shipped packs (wave 1, slice 10; Studio Hour, Task 8.2)

The seven launch packs (spec 6.3) and an eighth, Studio Hour (Task 8.2, owner ruling 2026-12-03: the look of the approved graphics
rail mockup). Templates are generated by `scripts/graphics/generate-style-packs.py`
(edit it, rerun it, commit both; `anchor.json` in news-signal is hand-written and kept). Each template
has a parity fixture `pack-<templateId>` (brand = the pack's first palette). Shadows and glows grow a
template's bounds by their reach, so the bounds never clip them.

All eight also include `segment-opener`, `question-sidebar`, `bulletin-sidebar`, and `qa-question`.

| Pack | Other templates | Palettes (first = default) | Fonts (static OFL) |
|---|---|---|---|
| `news-signal` | anchor, lower-third, lower-third-2-line, name-tag, title, bug, clock-bug, ticker, tile-name, tile-name-compact | navy-red, charcoal-gold, white-blue | Barlow Semi Condensed 400/600/700 |
| `sports-kinetic` | lower-third, lower-third-2-line, name-tag, title, bug, score-bug, stat-lower-third, tile-name, tile-name-compact | home-red, away-blue, night (team tokens) | Barlow Condensed 400/700, 600i/700i |
| `worship-grace` | lower-third, lower-third-2-line, name-tag, title, bug, scripture, lyrics, glass-lower-third, tile-name, tile-name-compact | warm, midnight, light | Cormorant Garamond 400/400i/600, Montserrat 400/500 |
| `corporate-clarity` | lower-third, lower-third-2-line, name-tag, title, bug, webinar-title, speaker-company, glass-lower-third, tile-name, tile-name-compact | clarity-blue, graphite, forest | Montserrat 400/500/600 |
| `esports-neon` | lower-third, lower-third-2-line, name-tag, title, bug, player-card, caster-duo, tile-name, tile-name-compact | neon-cyan, toxic, magenta | Chakra Petch 400/600/700 |
| `talk-studio` | lower-third, lower-third-2-line, name-handle, title, bug, up-next, tile-name, tile-name-compact | studio-coral, mint, mono | Poppins 400/500/600 |
| `minimal-line` | lower-third, lower-third-2-line, name-tag, title, bug, quote, tile-name, tile-name-compact | ink, paper, gold | Inter 400/400i/700 |
| `studio-hour` | lower-third, lower-third-2-line, name-tag, headline, title, bug (logo), live-bug, sponsor, countdown (family `clock`), crawl, tile-name, tile-name-compact | studio-blue, studio-gold, studio-red | Barlow Condensed 500/600/700, Barlow 500/600 |

**Studio Hour** (genre `studio`, name "Studio Hour", so the Builder's style strip labels it "Studio Hour" and lists it after the seven
launch genres, `GraphicsBuilder.PackGenreOrder`). Source: the mockup's `.g-*` CSS, sizes in cqw of a 1920 frame (1 cqw = 19.2 px)
rounded to whole pixels; tokens ink `#0C1626` (`brand.primary`, 88 % as `brand.surface`), blue `#2F8CFF` (`brand.accent`), paper
`#F5F7FA` (`brand.secondary`), sky `#BFD9FF` (`brand.onPrimaryMuted`); gold `#FFC857` is the crawl tag only, `fixed` with its ink
text, so it stays gold in every palette. Lower thirds sit where the mockup puts them (5.5 cqw in, 9.5 cqw up, above the crawl).
Differences from the mockup, by design: bars are fixed widths (the mockup's hug their text), so long text ellipsizes inside the bar;
the countdown reads the core clock's HH:MM:SS at 180 px (the mockup shows MM:SS at 11 cqw) on an opaque ink card; the crawl has no
bullets between items (a gap); the logo's square is the accent under a fixed light-to-shade wash; the sponsor wave is the mockup's SVG
path as line segments without round caps; full-width bars (headline, crawl) have no drop shadow, whose reach would push the bounds past
the frame. The Q&A card takes the feed's `name` (the question) and `title` (the asker line); the headline takes `name` and a `label`
tag. Tile names: see below. With all eight packs (86 catalog rows) the WinUI shell's every-reply catalog summary is 7,156 B against
the 8 KiB ceiling of `GraphicsTemplateCatalogFetch.SummarySnapshotBench`, because summary rows no longer say `builtIn: true`
(`graphics-playout.md`, "Template catalog by revision").

Motion uses slice 8: News plates reveal with a feathered edge (expo-out) and the name bar carries
the 8 s shine sweep; Corporate text builds word by word (80 ms, quint-out); Worship scripture builds
line by line (150 ms); the Esports accent and live square pulse; Minimal text is a feathered mask
reveal (500 ms, quint-out). No curve offers back-out yet, so Sports slams and Talk pops use expo-out
and the existing pop. Worship and Corporate each have a `glass-lower-third`: a rounded plate with
`backdrop` (P9, true backdrop blur) whose fill is the palette surface, under a veil of the primary
for text contrast. The parity fixture judges the raster (fill and veil); the blur itself is judged by
the backdrop pass's own CPU-reference tests (`docs/reference/backdrop-blur.md`). Schema weights are 400-700, so the spec's Inter 300 and Montserrat
Light are 400.

## Tile name templates (P4)

Every pack ships a pair for smart tile names (`docs/superpowers/specs/2026-11-28-graphics-operate-design.md`,
section 6.4): `<pack>-tile-name` (the full plate) and `<pack>-tile-name-compact`, both version 1 (Minimal Line's are version 2, see below), family
`lower-third`. The core finds them by `metadata.tileName` (`"full"` or `"compact"`; the catalog row
carries it as `tileName`), never by id, and a pack must hold exactly one of each kind (a row on air
stores only the full template; the compact one is the same pack's pair).

- **A band behind the name (Task 8.1, owner ruling 2026-12-03; fix round 1):** a rect drawn before the `name` text layer
  covers that layer's box, with a fill at least 25 % opaque in the pack's default palette (`metadata.defaultPalette`, else the first
  palette) at the centre of the name (a gradient is evaluated there, CSS angle). The rect may be at the top level or inside a group
  without `flow` (its children sit at the group's x / y; a group's opacity multiplies theirs). This is its own rule,
  `lintGraphicsPackTileNames`, not part of `lintGraphicsPack`: a pack whose tile name plate fails it still loads and installs, without
  its tile name pair (both plates are left out, so the shell's `HasPair` skips the pack), and its pack row carries
  `tileNamesRejected` with the first problem (also on stderr). A Tile names row that pointed at that pair falls through to the show's
  look or the fallback. CI (`GraphicsPack.ShippedPacksPassTheLint`) requires the rule to pass for every shipped pack. The shell also
  keeps every plate colour at least 25 % opaque at runtime (`GraphicsTileNames.PlatePalette`), whatever the show palette or style.
  Minimal Line's plates sit on a `brand.surface` band (60 % black in Ink and Gold, 60 % white in Paper) since Task 8.1; that changed
  their content, so they are templateVersion 2 and the pack is 1.1.0 (a playlist save pins a row's template by id, version and
  manifest hash, and an id@version never changes content).
- **Bounds, after the shadow margin:** full at most 560 x 96 (shipped 560 x 84, worship 560 x 90, studio-hour 560 x 92),
  compact at most 400 x 56 (shipped 400 x 52, worship 400 x 56, studio-hour 240 x 50). `template()` asserts it.
- **Studio Hour's plates (Task 8.2):** the full plate is the name in Barlow Condensed 700 (46 px) on an 88 % ink band with a blue
  rule under it and the title in sky caps (Barlow 600, 19 px). The mockup puts the title on a sky bar; a bar cannot collapse with an
  empty title (Zoom names have none), so the title is sky caps on the band. The compact plate is Barlow Condensed 600 (34 px) on an
  88 % ink band with a 7 px blue left edge, 240 px wide, so on the owner's wall (273.8 px tiles, 16 px insets: 241.8 px) it draws at
  its designed size (variant `compact`, a 34 px name) where every 400 px plate is shrunk to 154/256. The mockup's compact plate also
  shows a small title; the compact contract is the name only.
- **Fields:** full = `name` (required, bindable, maxLength 128) and an optional `title`; compact =
  `name`. The title collapses when empty (the Zoom-name fallback has no title).
- **Placement:** `lower-left` x=16 y=-16 (worship-grace `lower-center` x=0 y=-16), the inset from the
  tile's corner. The Tile names editor lets the operator move it to any of six tile places and size S/M/L
  (`GraphicsTileNamesLook`); the placement scale applies to the compact plate too (the core copies the full
  revision's placement into the compact one).
- **Motion budget (binding):** 16 full plus 16 compact plates must fit the 64 MiB tile-plate GPU
  budget (`GraphicsTileNames.PlateRastersFitTheGpuBudget`, unconditional). So each template has at most
  5 motion units (stagger units included) or only whole-graphic motion, and a small canvas. Corporate
  uses no staggered text and no soft shadow; Esports drops the glow; Worship, Corporate and Sports
  animate the whole graphic only. Measured with the shipped set: 16 full + 16 compact (the heaviest of
  each kind) admit 30.2 MiB.
- **Parity:** sixteen fixtures `pack-<pack>-tile-name` and `pack-<pack>-tile-name-compact` (atlas,
  default palette), Windows reference rows in `contracts/graphics-raster-reference.json`. **Mac goldens
  are pending:** regenerate `native/tests/golden/metal-graphics` for these 16 fixtures and Studio Hour's other 11 (`pack-studio-hour-*`)
  on the owner's Mac after merge (`COREVIDEO_WRITE_MAC_GOLDENS=1`); until then Mac parity for them is unverified.
