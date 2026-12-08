# OH2 Pack, Plan 1 of 3: the `oh2` pack (question + tile plates) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Ship a built-in graphics pack `oh2` ("Office Hours") with the OH2 question lower third and the OH2 tile name plates, data only, so a show can pick the Office Hours look today.

**Architecture:** Packs are data under `native/resources/graphics-packs/<id>/`, authored by `scripts/graphics/generate-style-packs.py` (edit the script, rerun it, commit both). CMake copies the folder to `packs/` beside the core; the core loads, lints and catalogs it; Tile names find the plate pair by `metadata.tileName`. No shell or core code changes in this plan.

**Tech Stack:** Python 3 generator, JSON templates, C++ GoogleTest (`native/tests`), CMake.

**Spec:** `docs/superpowers/specs/2026-12-08-oh2-graphics-pack-design.md` (sections 5, 6.1, 6.2). Pack rules: `docs/reference/graphics-packs.md`. Upstream look: `C:\Users\walla\oh2-templates-src\src` (`css/variables.css`, `css/question.css`, `css/spx_ssNames.css`, `screenshots/question.gif`, `screenshots/presets.png`).

**Later plans (not here):** Plan 2 = question fields (topic, location, flag, votes, age) + name-only tile plates, after a `walla-9d` ping and a captured `qs_liveQ` payload. Plan 3 = poll source + `oh2-poll-results`.

## Global Constraints

- Pack id `oh2`, name `Office Hours`, genre `office-hours` (not in `GraphicsBuilder.PackGenreOrder`, so it sorts after every launch pack and Studio Hour without a shell change), version `1.1.0` (the generator default).
- Templates in this plan: exactly `oh2-qa-question`, `oh2-tile-name`, `oh2-tile-name-compact`. **No** shared broadcast panels (segment-opener, question-sidebar, bulletin-sidebar) and no headline: the catalog summary is 7,156 B against `EXPECT_LT(templateBytes, 8u * 1024u)` in `GraphicsTemplateCatalogFetch.SummarySnapshotBench`; every row costs ~85 B, and Plan 3 adds one more.
- Fonts: Barlow 400 and 700 only, from google/fonts commit `5026800714d07231937d92eb4cceabf06e05d74e`:
  - `Barlow-Regular.ttf` SHA-256 `95aa02c7c43096e0dd44d787ba6216864a67157e402adab59b35572e0c1577ea`
  - `Barlow-Bold.ttf` SHA-256 `84e6a4d61e7c3e21f3c50ea6a4f7e5303a3467864c038be6ea3759bab8d547f9`
  - `OFL.txt` = `ofl/barlow/OFL.txt` at that commit, SHA-256 `186d750eb496a4c17a76385f82be6aea2ac1cf2de074a811d63786cf374ea73f` (same text as studio-hour's).
  Do **not** copy the OH2 repo's `BARLOW.*.TTF` (different, older builds; unpinned provenance).
- Default palette `oh2-teal` (first), values `#RRGGBBAA`: primary `#000000E6` (slim bar, black 90 %), secondary `#05A5AFFF`, accent `#05A5AFFF` (`--accentColor`), surface `#00000099` (thick panel / plates, black 60 %), onPrimary `#AAAAAAFF` (OH2 `--white` is light grey: keep it), onPrimaryMuted `#A7F9FFFF` (`--leaderColor`), onSecondary `#000000FF`, onAccent `#000000FF`. Two more palettes, same roles, builder picks hues: `oh2-blue` (accent `#2F6BFFFF`, muted `#BFD3FFFF`) and `oh2-white-text` (teal accent, onPrimary `#FFFFFFFF`).
- Raw hex in a layer only with `"fixed": true` (pack lint). Every weight used is shipped (400, 700).
- Tile plates: full <= 560 x 96, compact **240 x 50** (a compact plate that is neither 400 px nor fits the owner's 273.8 px tile fails `GraphicsRpcPixel` at `native/tests/GraphicsRpcPixelTest.cpp:1986`), band >= 25 % opaque behind the name, <= 5 motion units each.
- Text is uppercase everywhere (OH2 `text-transform: uppercase`): `textTransform='uppercase'`.
- Every other pack's generated files must be byte-identical after rerunning the generator (`git status` shows only `oh2/` and the script).

## Review Focus

1. **A 300-character Mukana question** (ruling 2026-11-14) must wrap and fit the panel, never overflow the bounds: test `Oh2QuestionFitsTheLongestMukanaQuestion` in Task 2.
2. **An empty asker line** (typed local-queue question, no asker): the asker zone collapses, the question still renders: covered by the same parity fixture run with `title` empty (Task 3 adds fixture `pack-oh2-qa-question-no-asker`).
3. **A long guest name on a small Tiles wall tile:** the compact plate draws at its designed 240 px on the owner's wall (existing `GraphicsRpcPixel` loop asserts it once `oh2` exists; Task 2 adds the `pack.id == "oh2"` designed expectation beside studio-hour's).
4. **Recolouring with a show palette** (owner's palette, onPrimary white): every template resolves under every palette: Task 2 adds `oh2` to `EveryTemplateResolvesUnderEveryPaletteOfItsPack`.
5. **Rerunning the generator** must not perturb the other eight packs (a pinned template's content can never change under the same id@version): Task 2 Step 5 checks `git status`.

---

### Task 1: Barlow fonts for `oh2`, with provenance and pinned hashes

**Files:**
- Create: `native/resources/graphics-packs/oh2/fonts/Barlow-Regular.ttf`, `Barlow-Bold.ttf`, `OFL.txt`
- Modify: `native/resources/graphics-packs/SOURCE.md` (new `## oh2` section after `## studio-hour`)
- Test: `native/tests/GraphicsPackTest.cpp` (`GraphicsPack.ShippedPackFontsMatchTheirPinnedChecksums`, the pin list near line 145)

**Interfaces:**
- Produces: font files at `oh2/fonts/Barlow-Regular.ttf` (weight 400) and `oh2/fonts/Barlow-Bold.ttf` (700), family `Barlow`, for Task 2's `pack.json`.

- [ ] **Step 1: Add the three pins** after the studio-hour rows:
```cpp
      {"oh2/fonts/Barlow-Regular.ttf", "95aa02c7c43096e0dd44d787ba6216864a67157e402adab59b35572e0c1577ea"},
      {"oh2/fonts/Barlow-Bold.ttf", "84e6a4d61e7c3e21f3c50ea6a4f7e5303a3467864c038be6ea3759bab8d547f9"},
      {"oh2/fonts/OFL.txt", "186d750eb496a4c17a76385f82be6aea2ac1cf2de074a811d63786cf374ea73f"},
```
- [ ] **Step 2: Build and run; expect FAIL** (files missing):
`cmake --build native/build-dev --config Release --target corevideo-native-tests` then
`native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsPack.ShippedPackFontsMatchTheirPinnedChecksums` (check the exe timestamp is new; CLAUDE.md stale-binary warning).
- [ ] **Step 3: Fetch the files byte-exact** from `https://raw.githubusercontent.com/google/fonts/5026800714d07231937d92eb4cceabf06e05d74e/ofl/barlow/{Barlow-Regular.ttf,Barlow-Bold.ttf,OFL.txt}` into `oh2/fonts/`; confirm `sha256sum` matches the Global Constraints values. `.gitattributes` already keeps `graphics-packs/*/fonts/**` binary.
- [ ] **Step 4: Write `## oh2` in SOURCE.md** in the studio-hour section's form: the date (2026-12-08), source commit, licence line, the note that `OFL.txt` is the Barlow licence verbatim, and the three-row table (file, SHA-256, URL).
- [ ] **Step 5: Run the test; expect PASS.**
- [ ] **Step 6: Commit** `feat(gfx): Barlow 400/700 for the oh2 pack, pinned`.

### Task 2: Generate the `oh2` pack (palettes, Q&A question, tile name pair) and its tests

**Files:**
- Modify: `scripts/graphics/generate-style-packs.py` (new `oh2()` builder after `studio()`; `pack()` gains `panels=True`; `main()` builds `oh2`)
- Create (generated): `native/resources/graphics-packs/oh2/pack.json`, `palettes/oh2-teal.json`, `palettes/oh2-blue.json`, `palettes/oh2-white-text.json`, `templates/qa-question.json`, `templates/tile-name.json`, `templates/tile-name-compact.json`
- Test: `native/tests/GraphicsStylePacksTest.cpp`, `native/tests/GraphicsRpcPixelTest.cpp:1987`

**Interfaces:**
- Consumes: Task 1 font files.
- Produces: template ids `oh2-qa-question` (fields `label` string max 48 default `"Office Hours"` = the topic bar; `name` string required max 512 = the question; `title` string max 128 default `"from Maya, Lagos"` = the asker line), `oh2-tile-name` (fields from `tile_name_fields()`), `oh2-tile-name-compact` (field `name`). Plan 2 adds fields to `oh2-qa-question` as templateVersion 2.

- [ ] **Step 1: Write the failing tests** in `GraphicsStylePacksTest.cpp`:
```cpp
const char* const kOh2 = "oh2";

TEST(GraphicsStylePacks, Oh2ShipsTheOfficeHoursLooks) {
  const auto manifest = Json::parse(readText(kPacks / kOh2 / "pack.json"));
  ASSERT_TRUE(manifest && manifest->isObject());
  EXPECT_EQ("Office Hours", manifest->getString("name"));
  EXPECT_EQ("office-hours", manifest->getString("genre"));
  std::set<std::string> ids;
  for (const auto& file : manifest->get("templates")->asArray())
    ids.insert(Json::parse(readText(kPacks / kOh2 / file.asString()))->getString("templateId"));
  EXPECT_EQ((std::set<std::string>{"oh2-qa-question", "oh2-tile-name", "oh2-tile-name-compact"}), ids);
  const auto teal = Json::parse(readText(kPacks / kOh2 / "palettes" / "oh2-teal.json"));
  EXPECT_EQ("#05A5AFFF", teal->getString("brand.accent"));
  EXPECT_EQ("#AAAAAAFF", teal->getString("brand.onPrimary"));
  EXPECT_EQ("palettes/oh2-teal.json", manifest->get("metadata")->getString("defaultPalette"));
  const auto compact = Json::parse(readText(kPacks / kOh2 / "templates" / "tile-name-compact.json"));
  EXPECT_EQ(240, compact->get("bounds")->getNumber("width"));
}

TEST(GraphicsStylePacks, Oh2QuestionFitsTheLongestMukanaQuestion) {
  // 300 chars (owner ruling 2026-11-14), the panel must wrap, not clip at the bounds.
  // Resolve oh2-qa-question with name = std::string(300, 'W') broken into words every 7 chars
  // under oh2-teal; expect a valid drawing and the question primitive's box inside the bounds.
}
```
Fill `Oh2QuestionFitsTheLongestMukanaQuestion` with the same resolve calls `EveryTemplateResolvesUnderEveryPaletteOfItsPack` uses; assert `drawing` is valid and the `question-text` primitive's box lies within `bounds`. Also add `kOh2` to the pack loop of `EveryTemplateResolvesUnderEveryPaletteOfItsPack` (iterate `kWaveOne` then `kOh2`); keep `AllEightPacksShipTheSpecDeliverables` on `kWaveOne` only (oh2 deliberately has no title/bug/panels). In `GraphicsRpcPixelTest.cpp` beside line 1987 add:
```cpp
    if (pack.id == "oh2") EXPECT_TRUE(designed) << "oh2's " << pack.compactWidth << " px compact plate no longer fits the owner's tile";
```
- [ ] **Step 2: Build and run; expect FAIL** (`pack.json` missing):
`--gtest_filter=GraphicsStylePacks.*:GraphicsPack.*`
- [ ] **Step 3: In the generator, add `panels=True` to `pack(ident, name, genre, fonts, palettes, templates, panels=True)`**; when false, skip `broadcast_panels`. Every existing call keeps the default, so their output is unchanged.
- [ ] **Step 4: Write `oh2()`** and add it to `main()`'s build tuple after `studio`. Source values (1920 x 1080; 1 vw = 19.2 px, 1 vh = 10.8 px; OH2 font size 2 vw = 38 px):
  - **`qa-question`** `'OH2 Q&A question'`, family `lower-third`, bounds 1872 x 306, placement `{'anchor':'lower-center','x':0,'y':-24,'scale':1}`.
    Layers, top to bottom of the drawing order:
    `panel` rect 0,58,1872,248 `tok('surface')` (thick, black 60 %);
    `panel-glow` rect 0,58,1872,40 `fixed` `#0672854D` fading to transparent (2-stop linear gradient, angle 180) for OH2's teal inner top shadow;
    `panel-edge` rect 0,58,13,248 `tok('accent')` (accent width = font/3);
    `bar` rect 0,0,1872,58 `tok('primary')` (slim bar, black 90 %); `bar-edge` rect 0,0,13,58 `tok('accent')`;
    `label-text` text 34,10,1300,40 `fld('label')` Barlow 700 34 px `tok('onPrimary')` uppercase (the topic);
    `asker-text` text 24,82,560,44 `fld('title')` Barlow 700 34 px `tok('onPrimary')` uppercase, `align='right'`, `maxLines=2`, `collapseWhenEmpty=True` (OH2 `#personZone` is 31.5 % wide, right-aligned);
    `divider` rect 1832,82,8,200 `tok('accent')`, `cornerRadius=4` (the vertical pill at the far right);
    `question-text` text 610,78,1200,212 `fld('name')` Barlow 400 38 px `tok('onPrimary')`, `maxLines=5`, `lineHeight=1.12`, `minFontSize=26`, `overflow='wrap-then-ellipsis'`.
    Motion (OH2 800 ms ease-in-out cubic; use the engine's nearest curve, `quint-out` in / `ease-in` out): `panel`/`panel-glow`/`panel-edge` `reveal` direction `up`, 0-800 ms; `bar`/`bar-edge`/`label-text` `rise` distance 248 over 800 ms (the slim bar riding up on the panel); `question-text` `rise` distance 40, start 200, 600 ms; `asker-text` `fade` start 800, 500 ms. Out: `fade` 0-250 ms on the whole graphic. Total motion <= 3000 ms.
  - **`tile-name`** `'OH2 tile name'` 560 x 64, `tile_name='full'`, placement `TILE_LEFT`. `band` rect 0,0,560,64 `tok('surface')`; `edge` rect 0,0,12,64 `tok('accent')` (OH2 `.backBar` 0.6 em accent border); a group `line` x 26, y 0, 520 x 64, `flow='horizontal'`, `gap=10` with children: `name-text` (520 wide, 64 high, Barlow 700 34 px `tok('onPrimary')` uppercase, `maxLines=1`, `overflow='ellipsis'`), `pill` rect (6 x 18, y 23, `tok('accent')`, `cornerRadius=3`, OH2 `.dottie`), `title-text` (300 wide, Barlow 400 30 px `tok('onPrimary')` uppercase, `collapseWhenEmpty=True`). Motion: `edge` `wipe` down 200 ms; whole graphic fade in 200 / out 200 ms. If the loader rejects the horizontal flow for this mix, put the title on a second line under the name inside the same 64 px (name 34 px at y 2, title 22 px at y 40) and record the deviation in the generator comment.
  - **`tile-name-compact`** `'OH2 tile name (compact)'` 240 x 50, `tile_name='compact'`, placement `TILE_LEFT`: `edge` rect 0,0,10,50 accent; `band` rect 10,0,230,50 surface; `name-text` 20,7,212,40 Barlow 700 30 px onPrimary uppercase, ellipsis. Same motion as the full plate.
  - Call `pack('oh2', 'Office Hours', 'office-hours', [{'family': 'Barlow', 'files': ['Barlow-Regular.ttf', 'Barlow-Bold.ttf']}], {'oh2-teal': ..., 'oh2-blue': ..., 'oh2-white-text': ...}, [qa, tn, tnc], panels=False)` and set `STATUS['oh2'] = 'OH2 SPX look (design 2026-12-08-oh2-graphics-pack-design.md): question lower third and SS_names plates.'`. Comment each template with the OH2 CSS it comes from, as `studio()` does.
- [ ] **Step 5: Run the generator and check scope:** `python scripts/graphics/generate-style-packs.py` prints `oh2 3 templates 3 palettes`; `git status --porcelain native/resources/graphics-packs` lists only `oh2/` paths.
- [ ] **Step 6: Build and run; expect PASS:** `--gtest_filter=GraphicsStylePacks.*:GraphicsPack.*:GraphicsRpcPixel.*:GraphicsTemplateCatalogFetch.SummarySnapshotBench` (the bench prints the new catalog bytes; record them in the PR body; must stay < 8192).
- [ ] **Step 7: Commit** `feat(gfx): oh2 pack — Office Hours question lower third and tile plates`.

### Task 3: Parity fixtures, Windows reference rows, docs

**Files:**
- Modify: `native/tests/fixtures/graphics-parity/index.json` (fixtures `pack-oh2-qa-question`, `pack-oh2-qa-question-no-asker` with `title` = `""`, `pack-oh2-tile-name`, `pack-oh2-tile-name-compact`; manifest `../../../resources/graphics-packs/oh2/templates/<t>.json`; brand = `oh2-teal`; copy the `pack-studio-hour-*` entries' shape)
- Modify: `contracts/graphics-raster-reference.json` (generated rows)
- Modify: `docs/reference/graphics-packs.md` (shipped-packs table row for `oh2`, a short "Office Hours" paragraph like Studio Hour's: source, tokens, deliberate differences from OH2, bounds 560 x 64 / 240 x 50 in the tile-name bounds list, Mac goldens pending for the four fixtures)
- Modify: `CLAUDE.md` reference-table row for `graphics-packs.md` ("the seven launch packs plus Studio Hour" → add "and Office Hours (oh2)")

- [ ] **Step 1: Add the four fixtures**; run `--gtest_filter=GraphicsRasterReference.*` and expect FAIL (no reference rows).
- [ ] **Step 2: Write the reference rows:** set `COREVIDEO_WRITE_GRAPHICS_REFERENCE=<repo root>` and run `--gtest_filter=GraphicsRasterReference.WriteWindowsReference`; `git diff contracts/` shows only four new `pack-oh2-*` rows.
- [ ] **Step 3: Rerun `GraphicsRasterReference.*`; expect PASS.**
- [ ] **Step 4: Render the four fixtures to PNG** (the reference writer's raster, or the `GraphicsRasterReference` debug dump) and compare side by side with frames of `screenshots/question.gif` (extract with `ffmpeg -i question.gif -vf "select='not(mod(n\,25))'" -vsync vfr f%02d.png`) and `SS_names` styling. Fix the generator where the look drifts (colour, weight, proportions), regenerate, rewrite the reference rows. Put the side-by-side image in the PR.
- [ ] **Step 5: Update the docs and CLAUDE.md row** (same change, per repo rule).
- [ ] **Step 6: Full native suite:** `native/build-dev/corevideo-native-tests.exe` (Release build); expect 0 failures. Report the count.
- [ ] **Step 7: Commit** `test(gfx): oh2 parity fixtures and Windows reference; docs`.

### Task 4: Live proof in the app

**Files:** none (evidence for the PR).

- [ ] **Step 1: Build the dev core so `packs/oh2` is staged** (`npm run build:native-dev`; check `native/build-dev/packs/oh2/pack.json` exists). Launch per CLAUDE.md (`npm run app -- -StubOnly`, WMI launch if run from an agent).
- [ ] **Step 2: Through the control API** (`127.0.0.1:8011`, `docs/reference/observing-a-running-core.md`), confirm `templatePacks` lists `oh2` with three templates and no `tileNamesRejected`.
- [ ] **Step 3: In a test show,** set the Q&A row's look to `oh2-qa-question`, load a 300-character question with an asker, Show it, then Hide; set Tile names to the Office Hours look on a 4-up Tiles scene with the synthetic engine. Capture Program screenshots (both states) via the existing graphics acceptance probe or a Program recording frame.
- [ ] **Step 4: Open the PR** to `main` from `feat/gfx-oh2-pack`: summary, the bench byte count, the OH2-vs-CVP side-by-side, the live screenshots, the full-suite count, and "Mac goldens pending for pack-oh2-* (owner Mac)". Do not merge without the owner.
