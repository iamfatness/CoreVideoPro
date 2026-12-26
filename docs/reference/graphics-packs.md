# Graphics style packs and bundled pack fonts

Read before touching a pack (`native/resources/graphics-packs/`), the pack lint, pack install, or how
graphics text picks a font. Spec: `graphics-styles-color-lower-thirds-spec.md` 6.1 P8, 6.2, 6.3, 7
(font rule) and 8 row 7. Code: `native/src/graphics/GraphicsPack.{h,cpp}` (reader, lint, font
registry, portable), `GraphicsFontsDirectWrite.{h,cpp}` (Windows), `GraphicsTextCoreText.cpp` (Mac).

## Designing a show look

Nine packs ship. Each of the eight general packs (all but Office Hours, which carries its own Q&A question look) includes a segment opener, a compact question sidebar, a larger audience question, and a scrolling bulletin sidebar. Use the opener for a segment title and optional presenter credit. Choose the question size for the amount of copy and space in the shot. Use the bulletin for short updates in sequence. Each treatment follows the selected pack palette and ships with its fonts.

The template placement is a starting point. The show operator sets the size and position of the camera wall and graphics for each look, including any intentional overlap. Preview the composition at Program size with representative names and question text.

## The format

```
packs/<id>/
  pack.json    {id, name, genre, version, palettes:[...], fonts:[...], templates:[...], metadata?, motion?}
  palettes/    <name>.json  {"brand.primary": "#RRGGBBAA", ...}
  templates/   <name>.json  ordinary declarative template documents
  fonts/       OFL .ttf/.otf + OFL.txt
  assets/      PNG only, <= 2 MB per pack (template assets: assets/<sha256>.png)
```

`motion` (optional, #1420) is the pack's motion style: `{in:{order,gapMs,roles}, out:{mirror,speed}|{order,gapMs,roles}, families:{<family>:{in,out}}}`,
one move per layer role (the vocabulary of `isGraphicsLayerRole`). `readGraphicsMotionStyle` reads it with the
manifest; a pack with no block has no style and loads as before. A role move is an ordinary layer move plus an
optional `stagger:{by,ms}`. `motion.in` (with its `order`) is required; `out` is optional. A family block merges over the base (its `order` and `gapMs` replace only when given, its `roles` override per role); a family phase the base lacks must bring its own `order`, a family that mirrors its `out` drops the base's own `out` roles, and a family `out` with roles stops mirroring. The merged `tile-name` body (declared or not) always drops stagger, so Tile name plates never stagger on the 16-up wall; writing a stagger inside a `tile-name` family is refused. `loadBuiltInPacks` publishes each pack's style in `Publication::motionStyles`, keyed by pack id. A role listed in `order` with no move in `roles` gets no style motion (it rides its parent and takes no slot); a role given a move in `roles` but absent from `order` is ignored (no motion). Once a style applies, the template-level transition is `none`, so a **top-level** layer the style leaves without an `in` (or `out`) - no role, `decoration`, a role with no move, or a folded role - gets a synthesized **graphic fade** for that phase instead of cutting (ruling T3-cv1): in starts at 0 ms and lasts the duration of the first role in `in.order` that has a (non-cut) move (200 ms if none); out ends exactly when the last out unit ends (stagger spread included) and lasts the same duration (shorter only when the whole out is shorter; never before 0 ms). Easings: `ease-out` in, `ease-in` out. A nested rider rides its parent and gets nothing. Each such fade is its own motion unit with the lowest priority under the unit cap: fades fold first (last layer first; those layers cut again, logged "graphic fade folded on ..."), then roles. How a style becomes layer motion: `graphics-playout.md` "Pack motion style resolution".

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
- an asset that is not a PNG (extension and signature), or more than 2 MB of assets in one pack;
- a bad `motion` block, one named reason each: `pack-motion-shape` (wrong type, unsupported key, missing `order`),
  `pack-motion-order` (an unknown or repeated role in `order`), `pack-motion-role-unknown` (an unknown role key in
  `roles`), `pack-motion-move` (the role's layer move or stagger is refused), `pack-motion-out-speed` (outside
  0.25-4), `pack-motion-too-long` (worst case `(order-1) x gapMs` + the slowest move plus its stagger spread at 12 words,
  over 3000 ms; a mirrored out at a slow speed counts too), `pack-motion-tile-name-stagger` (a stagger written inside the
  `tile-name` family), `pack-motion-tile-name-focus` (the merged `tile-name` body, base plus its family, would
  play a `focus` move in or out: Tile names run on a 16-up wall and take scale and opacity only, spec 6.6; a pack whose
  base focuses must override that role in its `tile-name` family). A merged family phase with no `order`, and a missing `motion.in`, are `pack-motion-shape`.
  A bad `motion` block invalidates the whole pack (templates and fonts included), loudly, with that reason; it never
  loads partly.

**The role rule (#1420 Task 12, spec 6.1)** is apart from the lint, like the tile name band rule: `lintGraphicsPackRoles(dir)`
reports every layer (nested ones included) of every listed template that has no `role`, as `template <file>: layer <id> has no
role`. CI requires it empty for every shipped pack (`GraphicsPack.ShippedPacksPassTheLint`), so a shipped pack never depends on
role inference; an operator pack without roles still passes the lint, installs and infers its roles. A bad role value is the
template loader's own refusal (`template-layer-role`).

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

## Shipped packs (wave 1, slice 10; Studio Hour, Task 8.2; Office Hours)

The seven launch packs (spec 6.3) and an eighth, Studio Hour (Task 8.2, owner ruling 2026-12-03: the look of the approved graphics
rail mockup), and a ninth, Office Hours (`oh2`, below). Templates are generated by `scripts/graphics/generate-style-packs.py`
(edit it, rerun it, commit both; `anchor.json` in news-signal is hand-written and kept). Each template
has a parity fixture `pack-<templateId>` (brand = the pack's first palette).

**Versions (#1420 Task 12).** Every shipped template is `templateVersion` 2 (Minimal Line's tile plates 3; Talk Studio's lower
thirds, tile plates, bug, up-next and title 3; Office Hours' three 1, see below), every pack 1.2.0 (Minimal Line, Talk Studio and
Office Hours 1.3.0): version 2 added an explicit `role` on every layer and moved the per-layer motion into the pack's `motion`
block. An id@version never changes content: `contracts/graphics-pack-template-hashes.json` holds the catalog `manifestHash` of
every shipped id@version (the version 1 rows are history, seeded from origin/main before the regeneration) and
`GraphicsStylePacks.ShippedTemplateVersionsAreImmutable` fails when a shipped id@version no longer matches its row, or has none.
So any change to a shipped template's content is a new version: bump it in the generator, regenerate, and add its row with
`COREVIDEO_WRITE_TEMPLATE_HASHES=1 corevideo-native-tests --gtest_filter=GraphicsStylePacks.ShippedTemplateVersionsAreImmutable`
(the writer only adds rows; it never rewrites one). Old versions are not shipped (Studio Hour is at the 16-template limit); a
saved row pinned to version 1 reinstalls as an operator import, and the O1 upgrade re-pins built-in pack rows (Task 16). Each
template keeps a template-level fade (or the pack's slide) for a caller that sends no motion style and for a row whose Motion
flattens the graphic (`layers: "whole"`); `GraphicsStylePacks.AV2TemplateWithNoMotionStyleNeverCuts` checks that none is `none`.
Settled frames did not change: with all motion keys stripped, every one of the 113 pack parity fixtures rendered byte-identical
from origin/main's and the regenerated templates on Windows (2026-12-15). An `atlas` pack parity fixture renders its template
under the pack's motion style (`parityInput` applies `applyGraphicsMotionStyle`, as a pack row does by default): a v2 template is
one layer unstyled and prepares no atlas, so without the style every text would be judged over its plate, gradient or a
neighbour's shadow instead of alone in its run's slice (the Mac parity failures of run 49562033715). The parity layout packs slices
only when the rasters prepare an atlas (`fixtureLayout`), never by the `atlas` flag alone. Shadows and glows grow a
template's bounds by their reach, so the bounds never clip them.

All but `oh2` also include `segment-opener`, `question-sidebar`, `bulletin-sidebar`, and `qa-question`.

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
| `oh2` | only qa-question (`oh2-qa-question`), tile-name, tile-name-compact; no shared panels | oh2-teal, oh2-blue, oh2-white-text | Barlow 400/700 |

**Talk: Studio, version 3 (owner defect 2026-12-17: "looks dumb with one line; it isn't lined up").** The reel showed a one-line
lower third in a pill sized for two lines with the name riding high, every pill a fixed width whatever the text (a short name left a
long empty bar), and the lower third sitting on the bottom row's tile names. Version 3 of `lower-third`, `lower-third-2-line`,
`name-handle`, `tile-name`, `tile-name-compact`, `bug`, `up-next` and `title` (pack 1.3.0):
- **Pills hug their text** (`hug()` in the generator): even padding on both sides of the measured text (name pill: 72 px tall, 40 px
  name, 32 px inset, 320-960 px; role pill: 40 px, 24 px title, 20 px inset; compact tile pill: 52 px, 28 px name, 22 px inset,
  104-398 px; full tile pill: 56 px, 32 px name, 24 px inset, 112-558 px). A plate has no trailing inset of its own, so `hug()` is built
  from layout the core already has: a width `"auto"` rect beside a width `"auto"` horizontal-flow group holding the text and a 1 x 1
  transparent end mark, `gap` 2 x the inset; the flow adds the gap only when the text is there, so the pill is the text plus the inset
  on each side. A first-class per-axis inset (`paddingX` on a group, or a trailing inset on an auto plate) would remove the end mark;
  it is not in the renderer or the Designer today.
- **An optional line goes away with its text:** the role pill (and the handle pill, and the full tile plate's title tab) sits in an
  auto group whose minWidth is 1 and starts at x 1, so with an empty field the group is 1 px wide and clips its pill away: no empty pill.
- **Text sits on the capitals' centre:** the raster puts the baseline 0.8 em below the text box top; Poppins' capitals are 0.70 em,
  so `caps_centre_y()` puts the box top at half the plate height minus 0.45 em. Every Talk Studio text (bug, up-next and title too) uses
  it; before, every text rode 7-19 px high in its plate.
- **The lower thirds clear the Tile names band:** `lower-left` x 96, y -160 (the lowest plate edge at 920, above a full tile plate
  on a 2 x 2 wall and every compact plate, inside title safe), where every other pack's sit at y -64 over the bottom row's names.
- **The full tile plate's title is a tab above the name pill** (the up-next label's grammar, `brand.secondary`), so with no title (every
  Zoom name) the name pill stays on the tile's inset line instead of floating over an empty second line.
- **Plate and name move as one on Tile names:** the pack's `tile-name` family orders only `plate` (`gapMs` 0), so the name and the
  title tab ride their pill's pop and no frame shows an empty pill (the reel's "empty pills" were the 130 ms between the pill's pop and
  the name's push on the way in, and about 100 ms on the way out where the name's push had faded before the pill left).
- The compact name does not shrink: on the owner's 273.8 px wall tiles the plate draws at 154/256 (a 16.8 px name, the 16 px floor),
  so a long name ellipsizes. The full plate's name shrinks to 24 px, the lower third's to 30 px, before ellipsis.
- **Parity fixtures clamp the hugging pills.** A hugging pill's width follows the measured text, and CoreText and DirectWrite
  measure a pixel apart, so the Mac/Windows edge-band judge saw the role pill's end move (PR #1466's first Mac run). The
  `pack-talk-studio-*` fixtures give every hugged field text that pins its pill: a short name holds the minWidth, and long titles,
  handles and tile names reach the maxWidth (a tile name long enough to stay over its box at the 24 px floor). The tolerances are
  unchanged.
- The tile name band rule (`lintGraphicsPackTileNames`) finds the name text anywhere it has a known place (top level, a group without
  flow, or first in a flow group) and judges a width `"auto"` band at its maxWidth.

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
(`graphics-playout.md`, "Template catalog by revision"). With Office Hours (three more rows, 89) it is 7,559 B. With the
segment openers, sidebars and Q&A cards (120 rows) and every pack template at version 2 (#1420 Task 12) it is 7,735 B, because the
WinUI shell now reads an omitted `templateVersion` as 2 (`volt-native-instances.md`); spelled out, the versions would add about
2 KB and cross the ceiling.

**Office Hours** (`oh2`, genre `office-hours`, name "Office Hours"; not in `GraphicsBuilder.PackGenreOrder`, so it sorts after every
launch pack and Studio Hour). Design: `docs/superpowers/specs/2026-12-08-oh2-graphics-pack-design.md`. Source: the OH2 SPX templates'
`question.html` / `question.css` / `variables.css` and `SS_names.html` / `spx_ssNames.css`, with every position measured from the
settled frames of `screenshots/question.gif` scaled to a 1920 frame (the question card's fonts are OH2's 2 vw, 38 px; the tile
plates' sizes differ, see below). Tokens: `--accentColor` `#05A5AF`
(`brand.accent`, `brand.secondary`), `#slim` black 90 % (`brand.primary`), `#thick` black 60 % (`brand.surface`, also the tile plates'
band), `--white` light grey `#AAAAAA` (`brand.onPrimary`, kept; `oh2-white-text` makes it white), `--leaderColor` `#A7F9FF`
(`brand.onPrimaryMuted`); the panel's inset teal shadow `rgba(6,114,133,.3)` is a `fixed` 20 px gradient. `oh2-blue` swaps the accent
for `#2F6BFF`. The question card is 1872 x 292: a 44 px topic bar (`label`, Barlow 700 caps, then the `topic` as `·  TOPIC` in
Barlow 400 caps) riding on a 248 px panel with a 13 px accent edge; OH2's `#personZone` right-aligned in 526 px left of the question
(`name`, Barlow 400 at 38 px, line height 1.2, 1240 px wide): the `asker` (Barlow 700 caps, 38 px, one line, shrinking to 24 px
before it ellipsizes), under it the `location` (Barlow 400 caps, 30 px, 70 % opacity) and, right of the location, its country
`flag` (an image, 27 px tall, `fit: contain`, fading in 400-800 ms as in OH2's `changeFlag`); an 11 x 185 accent pill at the right.
**Question fields** (Plan 2): the Q&A feed writes `name` (the question), `title` (`from <asker>`, still declared so older rows
validate, no longer drawn), `asker`, `location`, `flag` and `topic` on every question (`GraphicsPlayoutService.QuestionFields`;
absent values are `""`, so a local question after a Mukana one never keeps the old location or flag). `flag` is a `flag-xx` asset
id from `GraphicsQuestionFlags` (the location → country rule, spec 6.3), or `""` for no location or an unshipped country; the
location and the flag each collapse when empty. An empty `topic` leaves the bar as the label alone: the topic and its dot sit in a
width `auto` group whose 1 px minimum clips the dot away (the dot is an auto-width rect sized from the topic like a plate), because
a horizontal flow advances by declared, not measured, widths. **Flags:** `oh2` is the first pack that ships assets: 125 PNGs
(`oh2/assets/<sha256>.png`, flagcdn.com `h40`, 43,779 B; provenance in `SOURCE.md`), one per code in
`GraphicsQuestionFlags.ShippedCodes`, declared on `oh2-qa-question` under the engine's cap of 127 asset declarations per template
(`graphics-assets-limit`). The declarations are `optional` and the flag layer is `missing: "hide"`, so a lost file hides one flag
instead of failing the pack (a pack with any problem installs nothing); `GraphicsStylePacks.Oh2QuestionDeclaresEveryShippedFlag`
fails if any declared PNG does not load, and the shell test `GraphicsQuestionFlagsTests.PackFlagsMatchTheShellTable` keeps the
declared ids equal to the shell's table. `scripts/graphics/fetch-oh2-flags.py` refetches them; `oh2-flags.json` maps code to hash.
A Designer copy of the oh2 look carries the flag declarations but not the PNGs, so its flags hide (the layer is `missing: "hide"`);
the shell sends `""` for a flag id a template does not declare at all.

**Motion: OH2's own, as authored (owner ruling 2026-12-17).** The Office Hours templates replicate the owner's real show, so they
keep the per-layer motion they shipped with in v1.4.0 and are **version 1, byte for byte** (`templateVersion` 1, matching their v1
rows in `contracts/graphics-pack-template-hashes.json`): the panel, its teal glow and its edge reveal from the bottom up (800 ms,
ease-in-out), the bar and its label ride up on the panel's top edge (slide 248 px, 800 ms), the asker, location and flag fade in
at 800 ms and the question rises 40 px (200-800 ms, quint-out); the out reverses it (the texts fade 0-250 ms, then the panel closes
downward and the bar rides back down, 150-850 ms). The template-level in is `none` and the out a 250 ms fade (ruling 12 does not
apply to an authored look). Everything inside the panel sits in a group with the panel's geometry that carries its reveal, so no
text draws over the bar or outside the panel (`GraphicsStylePacks.Oh2QuestionTextNeverShowsOutsideTheOpeningPanel`). The tile name
plates' accent edge wipes down (200 ms in, 140 ms out) under a 200 ms fade.
- **Why version 1, not a version 3 copy:** the pack motion upgrade (`GraphicsPackMotionMigration`, Task 16) re-pins a show's row to
  the catalog's *newest* built-in version; with version 1 the newest, a show saved on v1.4.0 keeps its row untouched, and the
  catalog's id@version is the very document the show pinned. #1420 Task 12 had made them version 2 (roles, the generic oh2 style:
  panel push, bar wipe, question focus pull), which the owner rejected after the reels ("it didn't look like the one I use for
  questions"); version 2 is withdrawn and never shipped in a release (its hash rows stay as history). A show saved on a dev build
  with a version 2 row reinstalls that version from its pin as an import, like any old version.
- **They carry no roles:** the pack style's legacy skip (rule 1 of "Pack motion style resolution" in `graphics-playout.md`: layer
  motion and no explicit role) leaves them byte-identical under `motionStyle: "oh2"`, so a row on Pack motion plays OH2's motion.
  `pack.json` lists them in `metadata.authoredMotion`, the only templates the role rule skips (`lintGraphicsPackRoles`; a listed
  template that names a role or has no layer motion of its own fails it). `MaybeMigratePackMotion` and the style are unchanged.
- **The generator keeps them:** `oh2()` in `scripts/graphics/generate-style-packs.py` builds them with `template(..., version=1,
  authored=True)`, which asserts no roles and some layer motion; regenerating reproduces the v1.4.0 files (checked byte for byte
  against v1.4.0's installed `packs/oh2/templates`, 2026-12-17). `OH2_MOTION` in `pack.json` stays: it is what a Designer design on
  the Office Hours pack with no motion of its own plays (the panel pushes in from 1.05, the bar wipes, the label fades, the asker and
  question focus-pull, the location and flag fade; 750 ms, out 1.6x).
**To get OH2's colours, set the show palette (Graphics → Design → Palette) to OH2 Teal**, the values in
`oh2/palettes/oh2-teal.json`: the resolution is row override → show palette → pack default, so a show palette (every show has one,
seeded from the app default) otherwise wins over the pack's default and the cards draw in the show's colours.
A Q&A row on `oh2-qa-question` is a lower third, so it counts toward the show's pack for Tile names (`GraphicsTileNames.ShowPack`: the
pack most guest and lower-third rows use; ties go to the ordinally smaller pack id, so `oh2` wins a tie with `studio-hour` but loses
one with `news-signal`). Deliberate differences from OH2 (and from design §5):
- **The full tile plate is two lines without the `.dottie` pill** (name over title); design §5 said one line with the pill, as OH2
  draws it. See "Office Hours' plates" below for why.
- **The question rises 40 px over 200-800 ms** where OH2 fades it in over 0-800 ms while moving it 400 px.
- **The divider pill does not move**: OH2 moves `#divider2` in from Y -400 over 800 ms (`question.html`); here it rides the panel's
  reveal.
- The question wraps to at most **3 lines** (the engine's `maxLines` limit) and shrinks to a **24 px floor** (`minFontSize`), where OH2
  flows freely at 38 px; a real 300-character question fits above the floor, and 300 wide capitals end the third line in an ellipsis
  (`GraphicsStylePacks.Oh2QuestionFitsTheLongestMukanaQuestion`).
- The question is mixed case, as in OH2's `#questionZone`; the topic, asker and tile names are uppercase.
- The asker is one line (it is a name now), shrinking to 24 px before it ellipsizes, so the location always has its line. The
  location box ends 8 px before a 54 x 27 flag box (the flag hugs the location, align left), so with no flag the location still ends
  there. OH2's age / up-vote bubbles are not drawn.
- The topic is appended to the label (`OFFICE HOURS · GENERAL QUESTIONS`), not swapped in for it: the template has no fallback or
  switch from feed strings. The dot is a 7 px round rect, not a glyph.
- The bar is a fixed 1872 px (the label ellipsizes at 1300 px, the topic at 466 px); there is no `#leader` flash, no URL block and
  no headline-only bar.
- The divider pill and every panel text and the flag ride the panel's reveal (a group with the panel's geometry), so they never show
  over the bar.
- The accent edge is continuous from the bar down the panel (13 px, one colour). OH2's `.accent` (bar) and `.accentShaded` (panel)
  are separate elements with a small gap between them, and the panel's edge carries the inset shadow; neither is drawn.
- The panel's shadow is a 20 px linear gradient, not a blurred inset shadow.
- Colours follow the CSS (90 % / 60 % black, `#AAAAAA` text); the GIF capture reads darker and brighter than those values.
- Tile names: see below (a 60 % band where `.backBar` is 50 %; text sizes are
  34 / 22 px on the full plate and 30 px on the compact one, not 38 px, so a name fits the 64 px and 50 px plates).

**Motion (#1420 pack motion style, Task 12).** Each pack's `motion` block builds its graphics by role (spec 6.4 is the brief;
the numbers are tuned on the Task 16/17 reel). The in-totals below are the resolved two-line lower third, Q&A, tile name and crawl
(`GraphicsStylePacks.ResolvedMotionMatchesThePackStyle`, golden `native/tests/fixtures/graphics-motion-style/packs.json`; a word
stagger counts at its worst case, 12 words). Every out mirrors the in (reversed order, same gaps, eases reversed, `back-out`
becomes `ease-in`) at the pack's out speed. Tile name plates never focus-pull and never stagger (spec 6.6, the 16-up wall): a pack
whose base focuses overrides that role in its `tile-name` family.
- **News: Signal** (order accent, plate, primary, secondary; 90 ms): the strip wipes down (200, expo-out), the bars reveal left
  to right behind a 24 px feather (380, expo-out), the name rises 12 px and the title 10 px (quint-out); the name bar keeps its
  8 s shine sweep (a `loop`, untouched by styles). Out 1.5x. In: lower third 550, Q&A 490, tile name 550, ticker 380 ms.
- **Sports: Kinetic** (plate, primary, secondary, label; 80 ms): the skewed plates slam in from the left with a strong overshoot
  (slide 160 px, 300, `back-out` 0.9), the name cuts in once the plate has landed (250 ms), the title slides in with a softer
  overshoot (120 px, 260, `back-out` 0.7). Out 1.6x. In: 420 / 520 / 420 / 360 ms.
- **Worship: Grace** (plate, accent, label, primary, secondary; 120 ms): the wash dissolves (560, ease-in-out), the rule wipes in
  (480), the name rises 6 px on a slow ease (480), the title fades (400); full-frame titles (family `title`: scripture) build
  their text line by line (150 ms). Out 1.4x. In: 760 / 880 / 760 / 600 ms.
- **Corporate: Clarity** (plate, accent, primary, secondary, label; 90 ms): the plate pushes in from 1.04 (380, expo-out), the
  strip wipes down (260, quint-out), the name rises 10 px with a soft overshoot (320, `back-out` 0.3) and builds word by word
  (35 ms; a wrapping text builds by line), the title fades (300). Out 1.6x. In: 885 / 600 / 570 / 420 ms.
- **Esports: Neon** (plate, accent, primary, secondary, label; 80 ms): the HUD frame cuts in, the scanlines glitch on 80 ms
  later (an explicit cut, the pack's one deliberate exception: `animations.in` on the scanlines group, kept byte for byte), the
  accent wipes in fast (140, quint-out), the name focus-pulls from 8 px (260, expo-out), the title fades (200); the accent and the
  LIVE square keep their pulse loops. Tile names fade the name (200). Out 2x. In: 440 / 480 / 440 / 320 ms.
- **Talk: Studio** (plate, primary, secondary, label; 130 ms): the pills pop (380), the name pushes in from 1.08 (340,
  expo-out), the title fades (300); Tile names move plate, name and title as one (`tile-name` family: `plate` only). Out 1.6x. In: 560 / 820 / 560 / 560 ms.
- **Minimal: Line** (accent, plate, primary, secondary; 120 ms): no scale. The rule wipes in (320, quint-out), the band and the
  name reveal behind a soft 64 px feather (400 and 500, quint-out), the title fades (350). Out 1.75x. In: 620 / 780 / 740 / 540 ms.
- **Studio Hour** (accent, plate, primary, secondary; 120 ms): the blue edge wipes in (300, expo-out), the bars reveal behind a
  24 px feather (400, expo-out), the name focus-pulls from 10 px (360, expo-out), the title rises 10 px (300, quint-out). Tile
  names rise the name 8 px instead (300). Out 1.6x. In: 660 / 600 / 660 / 520 ms.
- **Office Hours** (plate, accent, label, primary, secondary, media; 100 ms): only for Designer designs on the pack; the shipped
  templates play OH2's own authored motion (see "Motion" under Office Hours). Out 1.6x. No lower third or crawl.

Crawl bands (Studio Hour's `crawl`, News's `ticker` and every pack's `bulletin-sidebar`) say `metadata.motionFamily: "crawl"` and
hold the band and the crawl in one band group (`crawl-band`, role `plate`), so the crawl rides the band's move and its scroll (speed,
pass width, window) is unchanged (ruling 22, `GraphicsStylePacks.ACrawlRidesItsBandAndScrollsTheSameDistance`); no shipped pack
declares a `crawl` family yet, so they play the base style. Worship and Corporate each have a `glass-lower-third`: a rounded plate with
`backdrop` (P9, true backdrop blur) whose fill is the palette surface, under a veil of the primary
for text contrast. The parity fixture judges the raster (fill and veil); the blur itself is judged by
the backdrop pass's own CPU-reference tests (`docs/reference/backdrop-blur.md`). Schema weights are 400-700, so the spec's Inter 300 and Montserrat
Light are 400.

## Tile name templates (P4)

Every pack ships a pair for smart tile names (`docs/superpowers/specs/2026-11-28-graphics-operate-design.md`,
section 6.4): `<pack>-tile-name` (the full plate) and `<pack>-tile-name-compact`, both version 2 (Minimal Line's are version 3, see below; version 2 added roles, #1420), family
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
  their content, so they became templateVersion 2 and the pack 1.1.0 (a playlist save pins a row's template by id, version and
  manifest hash, and an id@version never changes content: `contracts/graphics-pack-template-hashes.json`); the roles and the
  pack style (#1420 Task 12) made them version 3 and the pack 1.3.0.
- **Bounds, after the shadow margin:** full at most 560 x 96 (shipped 560 x 84, worship 560 x 90, studio-hour and talk-studio 560 x 92, oh2 560 x 64),
  compact at most 400 x 56 (shipped 400 x 52, worship 400 x 56, studio-hour 240 x 50, oh2 240 x 50). `template()` asserts it.
- **Studio Hour's plates (Task 8.2):** the full plate is the name in Barlow Condensed 700 (46 px) on an 88 % ink band with a blue
  rule under it and the title in sky caps (Barlow 600, 19 px). The mockup puts the title on a sky bar; a bar cannot collapse with an
  empty title (Zoom names have none), so the title is sky caps on the band. The compact plate is Barlow Condensed 600 (34 px) on an
  88 % ink band with a 7 px blue left edge, 240 px wide, so on the owner's wall (273.8 px tiles, 16 px insets: 241.8 px) it draws at
  its designed size (variant `compact`, a 34 px name) where every 400 px plate is shrunk to 154/256. The mockup's compact plate also
  shows a small title; the compact contract is the name only.
- **Office Hours' plates:** `.backBar` is one line (bold name, a 6 x 16 accent `.dottie` pill, regular title). A horizontal flow cannot
  draw it (a text child advances the flow by its declared box width, not its measured width), so the full plate is the name (Barlow
  700, 34 px) over the title (Barlow 400 caps, 22 px) on a 60 % black band, without the pill. The accent edge keeps `.backBar`'s
  0.6 em border: 20 px on the full plate, 18 px on the 240 x 50 compact plate (Barlow 700, 30 px), which draws at its designed size
  on the owner's wall. A long name on the compact plate shrinks to 20 px (`minFontSize`) before it ellipsizes
  (`GraphicsStylePacks.Oh2CompactPlateShrinksALongNameBeforeEllipsis`: `JONAS LINDQVIST` draws below 30 px with no ellipsis). The plates play OH2's
  authored motion (version 1, owner ruling 2026-12-17): the accent edge wipes down (200 ms) under a 200 ms fade of the plate.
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
  animated the whole graphic only until #1420. Since Task 12 every plate plays its pack's `tile-name` style (at most 5 units, no
  stagger, no focus pull; `GraphicsStylePacks.TileNameFamilyNeverFocusPullsAndFitsThePlateBudget`), and the budget test judges the
  styled plates: 16 full + 16 compact (the heaviest of each kind, esports-neon full and news-signal compact) admit 44.77 MiB
  (2026-12-15; 30.2 MiB before, with whole-graphic motion).
- **Parity:** eighteen fixtures `pack-<pack>-tile-name` and `pack-<pack>-tile-name-compact` (atlas,
  default palette), Windows reference rows in `contracts/graphics-raster-reference.json`. **Mac goldens
  are pending:** regenerate `native/tests/golden/metal-graphics` for these 18 fixtures (Office Hours' `pack-oh2-tile-name` and
  `pack-oh2-tile-name-compact` among them), Studio Hour's other 11 (`pack-studio-hour-*`) and Office Hours' three question fixtures
  (`pack-oh2-qa-question`, `pack-oh2-qa-question-no-asker` with empty `title`, `asker`, `location` and `flag`, and
  `pack-oh2-qa-question-location`: Jeff Veley, Henderson, TX, the US flag and the topic General Questions) on the owner's Mac after merge (`COREVIDEO_WRITE_MAC_GOLDENS=1`); until then Mac parity for them is
  unverified.
  **#1420 Task 12 moved the pack fixtures** to the v2 templates: the 75 `atlas` `pack-*` rows now hold the styled atlas (40 of them
  byte-identical to the v1 atlas on origin/main, 35 packed differently because the style's role units differ from the old layer
  motion), and no other row changed. The Mac goldens for those fixtures are pending the same regeneration on the owner's Mac; until
  then Mac golden parity for them is unverified (Mac-vs-Windows parity is judged on every CI run).
