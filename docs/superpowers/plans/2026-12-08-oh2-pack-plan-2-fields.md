# OH2 Pack, Plan 2 of 3: asker, location, flag and topic on the question; name-only tile plates

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The `oh2-qa-question` card shows the asker's name, their location and a country flag, plus the Mukana topic. Tile name plates show only the name from an OH Zoom name (`Name | PIN | Place`).

**Architecture:** The shell gets more optional question fields. A pure `GraphicsQuestionFlags` maps a location to a flag asset id, and `GraphicsPlayoutService.QuestionFields` always writes the full key set. Templates drop the keys they don't declare (`GraphicsLayoutResolver.CueFields` filters to the template). The oh2 pack ships flag PNGs as declared template assets. `GraphicsTileNames.Pick` strips Zoom names to the name segment.

**Tech Stack:** C# (.NET, `native-shell/CoreVideoPro.MediaCore` + xunit `CoreVideoPro.MediaCore.Tests`), Python 3 generator, JSON templates, C++ GoogleTest, CMake.

**Spec:** `docs/superpowers/specs/2026-12-08-oh2-graphics-pack-design.md` sections 6.3 and 6.5. Pack rules: `docs/reference/graphics-packs.md`. Upstream look: `C:\Users\walla\oh2-templates-src\src\question.html` (`animateQuestionIn`, `changeFlag`, `#personZone`) and `css/question.css` (`#questionName`, `#questionLoca`, `#flag`).

**Base:** branch `feat/gfx-oh2-fields`, stacked on `feat/gfx-oh2-pack` (PR #1389, unmerged). The PR targets `feat/gfx-oh2-pack`, or `main` once #1389 has merged.

**Not in this plan:**
- **Wiring Mukana's `location`/`tag`/`timestamp` into `MukanaQuestionSource.cs`/`MukanaApi.cs`.** `walla-9d` owns those files (PRs #1386, #1388). The split was agreed 2026-12-08, and that wiring is a follow-up once #1388 is on main. Until then, every caller passes no location or topic and those layers collapse.
- **Votes and age.** Ruling: OH2 itself has hidden both bubbles since Nov 2021 (`question.html` header: "Bubbles' visibilities to hidden", `visibility: hidden` on their row). MukanaAPI carries no votes. So Plan 2 does not build them. If wrong, it costs one small template and shell task later.

## Global Constraints

- **Ownership:** do NOT edit `MukanaQuestionSource.cs`, `MukanaApi.cs` or their tests, or the Mukana section of `docs/reference/graphics-playout.md`. `GraphicsPlayoutService.QuestionFields` and `GraphicsTileNames` are cleared for this plan by `walla-9d` (2026-12-08).
- **`QuestionFields(text, asker)` keeps its signature, and its `name` and `title` values stay byte-identical** to today (`name` = clipped question; `title` = `""` or `"from " + asker.Trim()`, clipped).
- **Every QuestionFields result holds exactly these keys:** `name`, `title`, `asker`, `location`, `flag`, `topic`. Absent values are `""`. This matters because `WriteFeedFieldsAsync` merges keys into the Q&A row, so a key that is sometimes left out would keep the previous question's location on screen.
  - `asker` = `Clip(asker)`.
  - `location` = `Clip(location)`.
  - `topic` = `Clip(topic)`.
  - `flag` = `GraphicsQuestionFlags.AssetId(location)`.
- **Flag asset ids** are `flag-` + the lowercase ISO alpha-2 code, e.g. `flag-us`. The shipped set is exactly these **125** codes, the same list in the C# table and in the pack:
  `us ca mx gt bz sv hn ni cr pa cu jm ht do bs bb tt ag dm gd kn lc vc co ve ec pe bo br py uy ar cl gy sr pr gb ie fr de nl be lu ch at it es pt dk no se fi is ee lv lt pl cz sk hu si hr ba rs me mk al gr bg ro md ua by ru mt cy li mc sm ad va au nz fj pg cn jp kr in pk bd id ph vn th my sg tw hk il tr sa ae qa kw ir iq lk np kz ng za eg ke gh et ma dz tn tz ug zw ge am az`
  The engine caps a template at 127 asset declarations (`graphics-assets-limit`). An unshipped country gives `""`, and the flag collapses.
- **Location → flag rule** (spec 6.3, fixes OH2's US-state bug). Case-insensitive; trailing `.` and whitespace are trimmed from each token. Take the first match:
  1. The text after the last comma is a 2-letter code:
     - a US state, DC or territory (`AL AK AZ AR CA CO CT DE FL GA HI ID IL IN IA KS KY LA ME MD MA MI MN MS MO MT NE NV NH NJ NM NY NC ND OH OK OR PA RI SC SD TN TX UT VT VA WA WV WI WY DC PR GU VI AS MP`) gives `us`;
     - otherwise a Canadian province or territory (`AB BC MB NB NL NS NT NU ON PE QC SK YT`) gives `ca`;
     - otherwise a shipped alpha-2 code gives that code.
  2. The text after the last comma, as a whole, is a country name or alias in the table. The table holds the English short name and ISO alpha-3 of every shipped code, plus these aliases:
     - `usa, u.s.a., u.s., united states, united states of america, america` → us
     - `uk, u.k., great britain, britain, england, scotland, wales, northern ireland` → gb
     - `holland, the netherlands` → nl
     - `deutschland` → de
     - `korea, south korea` → kr
     - `czechia, czech republic` → cz
     - `uae` → ae
     - `brasil` → br
     - `méxico` → mx
     - `españa` → es
     - `türkiye` → tr
     - `viet nam` → vn
  3. The last space-separated token of the whole location is a shipped alpha-2 code, an alpha-3 code or a one-word name or alias. This is OH2's rule, e.g. `Washington, D.C. USA`.
  4. Otherwise `""`.
  Known and accepted: `Berlin, DE` gives the US flag, because DE is Delaware (spec: "a trailing US state or territory code after a comma means the US flag").
- **Name-only rule** for Tile names, applied to the Zoom name only and never to an operator-typed Sources name. Applied in every show: the oh2 look is not a condition, and a name with no separator is unchanged.
  - Split on `|`.
  - Split on `/` only when some later segment is exactly a standalone 4-digit PIN. This keeps the OH show engine's `identity.ts` convention without breaking `AC/DC Fan` or `Ana / Interpreter`.
  - The first trimmed segment is the name. If that segment is empty, the cleaned name is used unchanged.
- **Template version:** `oh2-qa-question` stays `templateVersion` 1 while #1389 is unmerged, and goes to 2 if #1389 has merged by the time Task 2 commits. The tile-name pair follows the same rule if it changes.
- Pack lint still holds:
  - ≤64 layers and ≤32 fields;
  - motion ≤3000 ms;
  - raw hex only on `"fixed": true` layers;
  - assets PNG only, ≤2 MB per pack;
  - every weight used ships (400, 700).
  The catalog summary stays under 8 KiB (`SummarySnapshotBench`); summary rows carry no fields or assets.
- Rerunning `scripts/graphics/generate-style-packs.py` leaves every other pack byte-identical.
- No input injection; isolated `COREVIDEO_APP_DATA_DIR` for any app run; no real Zoom meetings; never bare `git stash`; no merge.

## Review Focus

1. **A local-queue question after a Mukana question with a location** must not keep the old location or flag on air. Task 1 test `QuestionFieldsAlwaysWritesEveryKey`, and Task 1 playout test `LocalQuestionClearsThePreviousLocation`.
2. **Another pack's question template, or a Designer template, that declares a `flag` image field but not that asset** must not fail to draw. The shell sends `""` for an undeclared flag id: Task 1 test `UndeclaredFlagAssetIsSentEmpty`.
3. **A US location ending in a state code** gets the US flag, not Canada, Germany or India: the Task 1 flag table test.
4. **A long name-only Zoom name on the 240 px compact plate** must shrink before it ellipsizes: Task 2 test `Oh2CompactPlateShrinksALongNameBeforeEllipsis`.
5. **`AC/DC Fan` and `Ana / Interpreter`** stay whole: the Task 3 name-only table test.

---

### Task 1: Question fields and the flag lookup (shell)

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsQuestionFlags.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.Feeds.cs` (`QuestionFields`)
- Modify: the place where `RowFields` / `GraphicsLayoutResolver.CueFields` builds the fields sent for an installed template (`GraphicsPlayoutService.Update.cs:253`). Add the undeclared-flag guard there.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsQuestionFlagsTests.cs` (new), `GraphicsPlayoutServiceTests.Feeds.cs`

**Interfaces:**
- Produces:
  - `public static class GraphicsQuestionFlags`, with these members:
    - `public const string FlagField = "flag";`
    - `public static IReadOnlyList<string> ShippedCodes { get; }`: the 125 codes in Global Constraints order;
    - `public static string AssetId(string? location)`: returns `"flag-xx"` or `""`;
    - `public static string AssetIdFor(string code)`: returns `"flag-" + code`.
  - `GraphicsPlayoutService.QuestionFields(string text, string asker)`: unchanged signature, now returns all six keys.
  - New overload `GraphicsPlayoutService.QuestionFields(string text, string asker, string location, string topic)`.
  - Constants `GraphicsPlayoutService.AskerField = "asker"`, `LocationField = "location"`, `TopicField = "topic"`.
- Task 2 relies on these field ids, on `ShippedCodes` and on the `flag-xx` asset ids.

- [ ] **Step 1: Write the failing tests**

`GraphicsQuestionFlagsTests` is a `[Theory]` table of `(location, expected)`:
- US and Canada:
  - `"Santa Venetia, CA"`→`flag-us`
  - `"Henderson, TX"`→`flag-us`
  - `"Washington, D.C. USA"`→`flag-us`
  - `"San Juan, PR"`→`flag-us`
  - `"Wilmington, DE"`→`flag-us`
  - `"Toronto, ON"`→`flag-ca`
- Codes and names:
  - `"Helsinki FI"`→`flag-fi`
  - `"Helsinki, Finland"`→`flag-fi`
  - `"London, UK"`→`flag-gb`
  - `"Manchester, England"`→`flag-gb`
  - `"Berlin, Germany"`→`flag-de`
  - `"Bern, CH"`→`flag-ch`
  - `"Lagos NG"`→`flag-ng`
  - `"tokyo jp"`→`flag-jp`
  - `"Paris, France."`→`flag-fr`
  - `"São Paulo, Brasil"`→`flag-br`
  - `"Oslo, NOR"`→`flag-no`
  - `"Reykjavik IS"`→`flag-is`
- No flag:
  - `"Nuuk GL"`→`""`
  - `"Mars"`→`""`
  - `""`→`""`
  - `null`→`""`
  - `"Earth 123"`→`""`

Two more tests in the same file:
- `ShippedCodesAreThe125` asserts the count is 125, the codes are distinct, and each is 2 lowercase letters.
- `EveryShippedCodeHasANameEntry` asserts that each code's English name maps back to it.

In `GraphicsPlayoutServiceTests.Feeds.cs`:
- `QuestionFieldsAlwaysWritesEveryKey`:
  - both overloads return exactly the keys {name,title,asker,location,flag,topic};
  - `QuestionFields("Why now?", "Ada")` gives name `"Why now?"`, title `"from Ada"`, asker `"Ada"`, and `""` for the other three;
  - `QuestionFields("Q", "Jeff Veley", "Henderson, TX", "General Questions")` gives flag `flag-us` and topic `General Questions`.
- `LocalQuestionClearsThePreviousLocation`: offer a question with location `"Oslo, Norway"`, approve it, then offer `QuestionFields("Next?", "Bo")`. The Q&A row's `location` and `flag` fields are now `""`.
- `UndeclaredFlagAssetIsSentEmpty`: a declarative template declares string field `flag`, image layer `asset: {field: flag}` with `collapseWhenEmpty`, and **no** `assets`. Showing the Q&A row with flag `flag-us` sends `flag: ""`. Assert on the fake engine's received fields, following the existing fake-engine tests in that file.

- [ ] **Step 2: Run the tests to verify they fail**

Run: `dotnet test native-shell/CoreVideoPro.MediaCore.Tests/CoreVideoPro.MediaCore.Tests.csproj --filter "FullyQualifiedName~GraphicsQuestionFlags|FullyQualifiedName~QuestionFieldsAlwaysWritesEveryKey|FullyQualifiedName~LocalQuestionClearsThePreviousLocation|FullyQualifiedName~UndeclaredFlagAssetIsSentEmpty"`
Expected: FAIL (type or members missing).

- [ ] **Step 3: Implement**
  - **`GraphicsQuestionFlags`:** static dictionaries built once, ordinal-ignore-case, following the rule in Global Constraints. Strip diacritics only for the alias keys written with them; don't normalise generally.
  - **`QuestionFields`:** the 2-arg form calls the 4-arg one with `""`, `""`.
  - **The guard:** when the installed template's `Definition` declares a field `flag`, check the outgoing value. If it is non-empty and not an `id` in the definition's `assets` array, replace it with `""`. Apply the guard only to the field id `flag`, so no other image field changes behaviour.

- [ ] **Step 4: Run the tests to verify they pass**, then the whole MediaCore test project

Run: `dotnet test native-shell/CoreVideoPro.MediaCore.Tests/CoreVideoPro.MediaCore.Tests.csproj`
Expected: PASS. If an existing test asserted the old two-key dictionary, update only its key-set expectation, never its name or title values, and list it in the report.

- [ ] **Step 5: Commit** `feat(gfx): question asker, location, flag and topic fields`

---

### Task 2: oh2 pack: flag assets, asker/location/flag/topic layers, compact plate shrink

**Files:**
- Create: `native/resources/graphics-packs/oh2/assets/<sha256>.png` (125 files)
- Create: `scripts/graphics/fetch-oh2-flags.py`, a one-off fetcher kept for provenance. It downloads `https://flagcdn.com/h40/<code>.png` for the 125 codes into a temp dir, checks the PNG signature, and writes `assets/<sha256>.png` plus a JSON map `code → sha256` that the generator reads.
- Create: `scripts/graphics/oh2-flags.json`, the map.
- Modify:
  - `scripts/graphics/generate-style-packs.py` (`oh2()`)
  - `native/resources/graphics-packs/oh2/templates/qa-question.json` and `tile-name-compact.json` (generated)
  - `native/resources/graphics-packs/SOURCE.md` (oh2 flags: source flagcdn.com / flagpedia.net; national flags are public domain; date fetched; count; size h40)
  - `docs/reference/graphics-packs.md` (oh2 paragraph: question fields, flags, the 127-asset cap and 125 shipped)
- Test:
  - `native/tests/GraphicsStylePacksTest.cpp`
  - `native/tests/fixtures/graphics-parity/index.json`
  - `contracts/graphics-raster-reference.json`
  - `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsQuestionFlagsTests.cs` (cross-check)

**Interfaces:**
- Consumes from Task 1: field ids `asker`, `location`, `flag`, `topic`; `GraphicsQuestionFlags.ShippedCodes`; asset ids `flag-xx`.
- Produces: `oh2-qa-question` with these fields:
  - `label` (unchanged);
  - `name` (unchanged);
  - `title` (kept declared so older rows validate; no longer drawn);
  - `asker` (string, maxLength 128, default `"Maya Okafor"`);
  - `location` (string, maxLength 128, default `"Lagos NG"`);
  - `flag` (image, default `"flag-ng"`);
  - `topic` (string, maxLength 64, default `""`).
  Its `assets` array has 125 `{id:"flag-xx", sha256, file:"assets/<sha256>.png"}` entries.

- [ ] **Step 1: Write the failing tests**
  - In `GraphicsStylePacksTest.cpp`:
    - `Oh2QuestionShowsAskerLocationAndFlag`: resolve with asker `"Jeff Veley"`, location `"Henderson, TX"` and flag `flag-us`. Assert:
      - the asker text box is drawn with uppercase text;
      - the location text box is drawn below the asker box;
      - the flag image node is visible, to the right of the location, within the person zone and within bounds.
    - With location `""` and flag `""`, both nodes are not visible, and the asker and question still draw.
  - `Oh2QuestionDeclaresEveryShippedFlag`: the template declares 125 assets, all ids `flag-` + 2 letters, and loads with its assets (lint clean).
  - `Oh2CompactPlateShrinksALongNameBeforeEllipsis`: `"JONAS LINDQVIST"` on `oh2-tile-name-compact` draws at a font size below 30 and at or above `minFontSize`, with no ellipsis. Guard it with the same native-measurer `#if` as Plan 1's `Oh2QuestionFitsTheLongestMukanaQuestion`. Its stub-CI floor case asserts only valid drawing within bounds.
  - In C#: `PackFlagsMatchTheShellTable` reads `native/resources/graphics-packs/oh2/templates/qa-question.json` (repo-relative, as other MediaCore tests locate repo files) and asserts that the declared flag ids equal `ShippedCodes.Select(AssetIdFor)` as a set.

- [ ] **Step 2: Run them to verify they fail**
  Native: build `corevideo-native-tests`, then `native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsStylePacks.Oh2*`. C#: the `PackFlagsMatchTheShellTable` filter. Expected: FAIL.

- [ ] **Step 3: Fetch the flags, extend `oh2()`, regenerate**
  - Layout follows OH2 `#personZone`, scaled the same way as Plan 1, whose 38 px stands for `--contentFontSize`:
    - asker: Barlow 700, uppercase, right-aligned, 38 px, in Plan 1's asker box;
    - location: Barlow 400, uppercase, 30 px (0.8×), brand.onPrimary at 70 % opacity via token alpha or layer opacity (no raw hex), right-aligned below the asker;
    - flag: image, `fit: contain`, height ≈27 px (0.7×), to the right of the location, `collapseWhenEmpty`, fading in 400 ms after a 400 ms delay as in OH2 `changeFlag`.
  - Location and flag sit inside the clip group `panel-content`, so they never show outside the opening panel. Plan 1's `Oh2QuestionTextNeverShowsOutsideTheOpeningPanel` must stay green; extend its node list to the new layers.
  - Topic: in the bar, after the label, in a horizontal flow group as Barlow 400 uppercase `·  {topic}`, collapsing when empty. Ruling: the template has no fallback or boolean switch from feed strings, so the topic is appended, not swapped in. If wrong, it costs one template edit.
  - Compact plate: name-text gets `minFontSize` 20 (overflow ellipsis stays as the last resort).
  - Rerun the generator. `git status` shows only oh2 files, the scripts and the new json.

- [ ] **Step 4: Parity fixtures and reference rows**
  - Update the `pack-oh2-*` fixtures for the changed templates.
  - Add `pack-oh2-qa-question-location` (asker `Jeff Veley`, location `Henderson, TX`, flag `flag-us`, topic `General Questions`).
  - Regenerate the Windows reference rows for the oh2 fixtures only; every other row stays byte-unchanged.
  - Update the docs fixture count.
  - Mac goldens stay pending, as in Plan 1.

- [ ] **Step 5: Run the tests to verify they pass**
  - The oh2 native filter, `GraphicsPack.*`, `GraphicsRpcPixel*`, `D3D11GraphicsReference*` and `GraphicsTemplateCatalogFetch.SummarySnapshotBench`.
  - The C# cross-check.
  - Expected: PASS. Report the summary bytes.

- [ ] **Step 6: Commit** `feat(gfx): oh2 question shows asker, location, flag and topic; compact plate shrinks long names`

---

### Task 3: Name-only Tile names from OH Zoom names (shell)

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNames.cs`. Add `NameOnly` and use it in `Pick` for the Zoom name, and wherever else the Zoom name is shown as a plate name (`People`).
- Test: the existing GraphicsTileNames tests file in `native-shell/CoreVideoPro.MediaCore.Tests` (find it with `grep -l "GraphicsTileNames.Resolve"`).

**Interfaces:**
- Produces: `public static string GraphicsTileNames.NameOnly(string cleanedZoomName)`.

- [ ] **Step 1: Write the failing tests**
  - A `[Theory]` `NameOnlyKeepsOnlyTheName`:
    - `"J.J. Mc Kenna | 1383 | Santa Venetia, CA"`→`"J.J. Mc Kenna"`
    - `"Ana|1234"`→`"Ana"`
    - `"Ana | Oslo"`→`"Ana"`
    - `"Ana / 1234 / Oslo"`→`"Ana"`
    - `"AC/DC Fan"`→`"AC/DC Fan"`
    - `"Ana / Interpreter"`→`"Ana / Interpreter"`
    - `"| 1234 | Oslo"`→`"| 1234 | Oslo"`
    - `"Plain Name"`→`"Plain Name"`
  - `ResolveShowsTheZoomNameOnly`: a candidate with Zoom name `"J.J. Mc Kenna | 1383 | Santa Venetia, CA"` and no Sources name resolves to a plate named `"J.J. Mc Kenna"`, origin `zoom`.
  - `SourcesNameIsNeverStripped`: Sources name `"Ana | Producer"` stays whole.

- [ ] **Step 2: Run them to verify they fail.** Expected: FAIL (`NameOnly` missing, or the plate keeps the full name).

- [ ] **Step 3: Implement `NameOnly`** to the Global Constraints rule, then apply it after `Clean` on the Zoom name only.

- [ ] **Step 4: Run the whole MediaCore test project.** Expected: PASS. Junk-flag tests (`JunkFlags`) still see the raw name if they did before; say in the report which one they see.

- [ ] **Step 5: Commit** `feat(gfx): Tile names show only the name from "Name | PIN | Place" Zoom names`

---

### Task 4: Live proof and PR

- [ ] **Step 1:** Build the matched shell and core in the worktree (`npm run build:native-dev` with the Zoom SDK path from Plan 1, plus the shell build). Copy `zoom-runtime` as in Plan 1 Task 4. Use an isolated `COREVIDEO_APP_DATA_DIR`, set the show palette to OH2 Teal, and use the fake engine or RTMP ingests. No real Zoom.
- [ ] **Step 2:** Get a question on air with an asker, location and topic.
  - Use whatever path the build offers: a Q&A row field edit, the control API, or a feed offer.
  - The Mukana source wiring is out of scope, so say which path you used.
  - Capture three frames: settled, entrance montage, and a local-queue question after it, showing no stale location or flag.
- [ ] **Step 3:** Show Tile names with a participant or source named in `Name | PIN | Place` form, if the fake engine can supply a Zoom name. If it can't, say so; the unit tests carry the rule. Capture the plates.
- [ ] **Step 4:** Run the full native suite and the MediaCore test project, then write the PR body to the SDD workspace (`pr-body.md`). The body states:
  - that the PR is stacked on #1389;
  - the rulings: votes and age dropped, topic appended, flags limited to 125, the DE caveat, name-only applied in every show;
  - that the Mukana wiring follows #1388;
  - that Mac goldens are pending;
  - "do not merge without the owner".
  The controller pushes and opens the PR.

---

### Task 5: Pass Mukana's location and topic to the question (added 2026-12-08 after #1386/#1388 merged; `walla-9d` cleared these files)

The branch is rebased on `main` 08686648. Mukana's Firebase `qs_liveQ` record uses the keys `n` (name), `q` (question), `l` (location), `tag` (topic), `v` (votes) and `ts`. This comes from `ohglobal/MukanaAPI` `src/server.ts:176-177`, `location: questionData.l, tag: questionData.tag`, not from a guess. MukanaAPI normalises the record to `{id, name, question, location, tag, timestamp}`. A live sample from the hosted server: `location: "Henderson, TX"`, `tag: "General Questions"`.

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MukanaQuestionSource.cs` (`Parse` reads `l` and `tag`)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MukanaApi.cs` (the question record reads `location` and `tag`)
- Modify: `GraphicsFeedQuestion`, an additive change only. Add optional members so the question's full field set, built by `QuestionFields(text, asker, location, topic)`, reaches `OfferFeedAsync`/approval. Every existing `new GraphicsFeedQuestion(text, title)` call still compiles and behaves the same.
- Test: `MukanaQuestionSourceTests.cs`, `MukanaApiProtocolTests.cs` (or whichever file tests MukanaApi's question parsing)

- [ ] **Step 1: Write the failing tests**
  - `Parse` of a PHP-feed record `{"q":"Why?","n":"Jeff Veley","l":"Henderson, TX","tag":"General Questions"}` gives fields location `Henderson, TX`, topic `General Questions` and flag `flag-us`, while name and title stay as today.
  - A record without `l`/`tag`, or with non-string values, gives `""` for them.
  - The same two cases for MukanaApi's `{id,name,question,location,tag,timestamp}`.
  - End to end in a playout test: a Mukana question offered and approved writes location and flag to the Q&A row.
- [ ] **Step 2: Run them to verify they fail.**
- [ ] **Step 3: Implement.** Clip and trim as the existing fields do. Do not change the dedupe signature (`Text + Title`) or the reconnect, poll or hands behaviour.
- [ ] **Step 4: Run the whole MediaCore test project.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(gfx): Mukana questions carry location and topic to the Q&A row`
