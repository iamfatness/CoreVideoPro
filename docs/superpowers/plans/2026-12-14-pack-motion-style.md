# Pack Motion Style Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Each style pack declares its motion once, by layer role. Every pack template and every Designer graphic shown in that pack enters and leaves with the pack's choreography. Two new moves (Push, Focus pull) and an Overshoot easing are added, the rail plays pack motion by default on Windows and Mac, and existing shows are upgraded without losing deliberate choices.

**Architecture:** A pure core resolver (`graphics/GraphicsMotionStyle.{h,cpp}`) takes a template document plus a pack's `motion` block and writes ordinary per-layer `animations` into a derived document. That document is loaded through the unchanged `GraphicsTemplate::load`, so the sampler, atlas, renderers and caps are the ones that run today. The shell names the style per instance (`motionStyle: <packId>` on `graphics.instance.create`/`update`, authoring preview and thumbnails, the same pattern as `palette`). `GraphicsInstances` resolves the styled definition per revision, and the style becomes part of the revision's content hash. Push and Overshoot reuse the existing scale path. Focus pull adds `blurPx` to the shared `placeRun` result, plus a per-run blur pass that reads only the run's atlas slice. That pass is built on the backdrop-blur kernel and judged against a CPU reference on D3D11 and Metal.

**Tech Stack:** C++20 media core (`native/`, vendored gtest: `ASSERT_*` does not abort, no `GTEST_SKIP`), D3D11 and Metal compositors, Python pack generator, WinUI 3 / .NET 9 shell with xUnit, SwiftUI Mac shell (compiled and tested only on Mac CI), JSON shell contract vectors.

**Spec:** `docs/superpowers/specs/2026-12-14-pack-motion-style-design.md`. §8 (owner ruling O1) and §8.1 (builder decisions) override §6 wherever they conflict.

## Global Constraints

- Role vocabulary is closed: `plate`, `accent`, `primary`, `secondary`, `label`, `media`, `decoration`, `crawl`. Inference order when `role` is absent:
  1. field `name`/`question`/`asker` → `primary`; `title`/`location`/`topic` → `secondary`; `label` → `label`;
  2. image → `media`; crawl → `crawl`;
  3. a shape containing a text layer's box → `plate`;
  4. any other shape → `accent`.
- Group rule (§8.1.5): a group takes the role of its largest descendant shape when that shape contains the group's text; otherwise the group has no role and doesn't animate. `decoration` always rides its parent.
- Resolution is per instance (§8.1.1). The wire key is `motionStyle` (a pack id string, or absent/null for none). It applies only under `layers:"own"`. Under `layers:"whole"`, the revision and its hash are exactly today's.
- Explicit wins, per phase (§8.1.6): a layer's own `animations.in` or `animations.out` is never replaced. The style fills only the missing phase.
- Under `own` with a style applied, the template-level in/out is `none` (§8.1.7). The instance leaves air when its last unit finishes, as today.
- Caps are unchanged and checked on the resolved result: ≤ 16 authored motion units, each phase ≤ 3000 ms, ≤ 64 layers. A cap that only the style would break folds roles (lowest priority in `order` first) and never refuses a template. A template that loads today still loads.
- Tile name plates (the `tile-name` motion family, both full and compact, and therefore `compact-scaled` too): no focus pull (§6.6), no stagger, and at most 5 motion units. That is the existing binding 64 MiB tile-plate budget (`GraphicsTileNames.PlateRastersFitTheGpuBudget`).
- New move parameters:
  - `push.from`: 0.80–1.25, default 1.06.
  - `focus.radius`: 2–24 template px, default 12.
  - `back-out` overshoot: 0–1, default 0.5. Valid only on slide, rise, wipe, grow, push and pop.
- `pop` output is bit-for-bit what it is today (`GraphicsMotion.PopOvershootsAboutTheCentreAndGrowScalesFromItsEdge` stays unchanged and green).
- Pack in-moves finish in about 400–900 ms (§6.4 table). Out uses `mirror` with `speed`, unless the pack gives its own `roles`.
- Immutability (§8.1.2): an id@version never changes content. Every regenerated pack template moves to version + 1: the 109 shipped v1 templates, `news-signal/anchor.json` included, go to v2, and the 2 minimal-line tile plates go from v2 to v3. Old versions are not shipped, because studio-hour is already at the 16-template pack limit. Old rows reach them through their show pins until O1 re-pins them. Pack versions: `1.1.0` → `1.2.0`; minimal-line `1.2.0` → `1.3.0`.
- Focus pull is a GPU pass. It runs only while `blurPx > 0`, uses the backdrop kernel (radius cap `kBackdropMaxRadius` = 12 taps), and its loads are clamped to the run's atlas slice. It must match the CPU reference within `kBackdropReferenceTolerance` (2 levels). If the pass is unavailable, the run draws sharp and the frame carries `graphics-focus-unavailable`, never silently.
- Performance acceptance (§6.6, CLAUDE.md frame-delivery rule) is recorded at 1080p60 and 4K30. Render mean and p95 must be within 10 % of today, with **0 underruns** and 0 missed output deadlines. An average never waives a failure.
- O1: rows on built-in pack looks are re-pinned to the new version. A row whose Motion is `Fade 300/200` at speed 1.0× (null `MotionSpeed`) becomes Pack motion (`Motion = null`). Slide, Cut, any non-default speed, and Fade at another speed are kept. The show is backed up first, and one launch.log line lists every row changed and every row kept. A row on air or cued waits for the next launch.
- Native build: always `--config Release` (CLAUDE.md). From the worktree root in PowerShell:
  ```powershell
  $vs = "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat"
  cmd /c "call `"$vs`" -arch=amd64 >nul 2>&1 && cmake --build native\build-dev --config Release --target corevideo-native-tests 2>&1" | Select-String " error |Build succeeded"
  native\build-dev\corevideo-native-tests.exe --gtest_filter=<filter>
  ```
  If a new test is missing from the output, check which binary ran before suspecting CMake (CLAUDE.md).
- Managed tests:
  - `dotnet test native-shell\CoreVideoPro.MediaCore.Tests\CoreVideoPro.MediaCore.Tests.csproj --filter <name>`
  - `dotnet test native-shell\CoreVideoPro.WinUI.Tests\CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --filter <name>`
- Shell vectors are regenerated with `$env:COREVIDEO_WRITE_GRAPHICS_SHELL_VECTORS=1`; the Mac shell is updated in the same commit. Native editor fixtures use `UPDATE_GRAPHICS_FIXTURES=1`.
- Swift and Metal compile only on Mac CI (`native-stub-macos` and the Mac shell job). There is no local Mac build on this box. A Mac step is "done" only when that CI is green.
- Pack lint = `GraphicsPack.ShippedPacksPassTheLint`, plus a deterministic generator: `python scripts/graphics/generate-style-packs.py; git diff --exit-code native/resources/graphics-packs` must be clean after a regenerate.
- Every behaviour change updates its reference doc in the same task (`docs/reference/graphics-playout.md` "Motion", `graphics-packs.md`, `backdrop-blur.md`, `gotchas.md`). This follows CLAUDE.md's "Keep docs current".
- Do not touch the crawl scroll (px/s, loop, boundary adoption). Do not add Mac Builder or Designer surfaces.

## Review Focus

1. **A design from an old (v1) pack look, or an imported show, that has baked layer motion and no `role` keys.** Expect it to play exactly as today, with no extra role motion on top of its explicitly animated groups. Task 3 `LegacyAuthoredTemplatesAreLeftUntouched`.
2. **A Q&A question whose text wraps, under a style that staggers `primary` by word.** Expect it to load and stagger by line (the loader refuses word stagger on `wrap-then-ellipsis`), never to fail to cue. Task 3 `WordStaggerOnAWrappingTextBecomesLineStagger`.
3. **A Tile names wall of 16 plates entering at once under every pack.** Expect no focus pull, at most 5 units per plate, and `PlateRastersFitTheGpuBudget` green. Task 12 `TileNameFamilyNeverFocusPullsAndFitsThePlateBudget`.
4. **Focus pull on a run whose parent has a feathered reveal or a mask.** Expect the blurred draw to stay inside the same scissor and to honour the same reveal-edge constants as the sharp draw, with nothing bleeding outside its slice or mask. Task 7 `FocusPassHonoursTheMaskAndRevealEdge`.
5. **The O1 upgrade on the owner's real show with a row on air at launch, or with a non-pack row using Fade.** Expect the on-air row to wait for the next launch, curated and design rows to be untouched, and the backup to be written before the save. Task 16 `UpgradeOnTheOwnerShapedShowKeepsDeliberateChoices` and `OnAirOrCuedRowsWaitForTheNextLaunch`.

## Decisions this plan makes where the spec is silent (owner may correct)

- **Old designs and imports.** A template with layer `animations` and no explicit `role` anywhere counts as legacy-authored and gets no style at all. The Designer stamps inferred roles explicitly on the first motion edit, so new designs keep inheriting.
- **Shared units.** "Same-role siblings share one unit" is implemented by giving a role-less parent group that role when all its role-bearing children share it. Groups are never restructured.
- **Tile name plates.** The `tile-name` family cap is 5 units, not 16 (existing GPU plate budget), and it has no stagger.
- **Motion family.** The family is `metadata.motionFamily` (the generator stamps `crawl` on crawl/ticker templates), else `tile-name` for `metadata.tileName`, else the template's `family`.
- **Mirrored out.** Mirrored out uses reversed order with the same gaps. Easings swap `ease-in`↔`ease-out`, and `back-out` becomes `ease-in`: no overshoot when leaving.
- **Push direction.** An absent `direction` scales about the centre; a given `direction` names the edge held still.
- **Stagger on wrapping text.** Word stagger on a wrapping text becomes line stagger.
- **Focus pull failure.** The run draws sharp with frame warning `graphics-focus-unavailable`. The blurred draw honours the same mask scissor and reveal edge as the sharp draw.
- **Unknown pack.** An unknown `motionStyle` pack id is refused (`graphics-motion-style-unknown`).
- **Shell compatibility.** A shell that sends no `motionStyle` gets no style. The new pack versions then play only their template-level transition (no core-side default from `metadata.pack`).
- **oh2 golden cells.** oh2 ships no lower third or crawl template, so its golden row pins tile name and Q&A only. The crawl cell for the other packs is the template that carries their crawl layer.

---

## Phase 1 — roles and resolver (no visual change)

### Task 1: Layer roles and inference in the core

**Files:**
- Create: `native/src/graphics/GraphicsMotionStyle.h`, `native/src/graphics/GraphicsMotionStyle.cpp` (add to the core source list beside `src/graphics/GraphicsMotion.cpp`, `native/CMakeLists.txt:174`)
- Modify: `native/src/graphics/GraphicsTemplate.h` (`GraphicsNodeGeometry` gains `std::string role; bool roleInferred = false;`)
- Modify: `native/src/graphics/GraphicsTemplate.cpp:636` (allow `"role"` on every node; validate it against the vocabulary with reason `template-layer-role`), and `resolve()` (fill `drawing.nodes[*].role/roleInferred` after layout)
- Modify: `native/src/graphics/GraphicsTemplateDraft.cpp:61` (the draft layout node JSON gains `"role"` and `"roleInferred"`)
- Create: `native/tests/fixtures/graphics-editor/layer-roles.json` (template plus expected `{nodeId: role}` and the inferred set; shared with Task 14)
- Create: `native/tests/GraphicsMotionStyleTest.cpp` (register it in both `corevideo-native-tests` source lists, `native/CMakeLists.txt` ~1039 and ~1388)

**Interfaces:**
- Produces:
  - `inline constexpr std::array<std::string_view, 8> kGraphicsLayerRoles` and `bool isGraphicsLayerRole(std::string_view)`
  - `struct GraphicsLayerRoleAssignment { std::string nodeId, role; bool inferred = false; };` (`role` is empty when the node has none)
  - `std::vector<GraphicsLayerRoleAssignment> resolveLayerRoles(const rpc::Json& document, const std::vector<GraphicsNodeGeometry>& nodes);` Containment uses the default-field layout boxes (flow children placed), with a 0.5 px tolerance.
  - A draft layout node's JSON carries `role` and `roleInferred`.

- [ ] **Step 1: Write failing tests** in `GraphicsMotionStyleTest.cpp`:
  - `GraphicsMotionStyle.InferenceFollowsTheSpecOrder`: one template with every rule.
    - Fields: `name`, `question` and `asker` → `primary`; `title`, `location` and `topic` → `secondary`; `label` → `label`.
    - Kinds: an image → `media`; a crawl → `crawl`.
    - Shapes: a rect containing `name-text` → `plate`; a 4 px strip → `accent`.
    - Explicit `"role":"decoration"` is kept, with `inferred == false`.
  - `GraphicsMotionStyle.GroupTakesItsLargestContainingShapesRole`: a group whose largest rect contains its text gets `plate`. A group whose only rect is a strip beside the text gets `""`.
  - `GraphicsMotionStyle.UnknownRoleIsRefusedByName`: `"role":"hero"` makes load fail with `template-layer-role`.
  - `GraphicsMotionStyle.InferenceMatchesTheSharedRolesFixture`: load `layer-roles.json`, resolve, and `EXPECT_EQ` every node against the fixture's `roles` map.
  - `GraphicsMotionStyle.DraftLayoutReportsRoles`: a `GraphicsTemplateDraft` layout node for `name-text` has `role == "primary"` and `roleInferred == true`.
- [ ] **Step 2: Run** `--gtest_filter=GraphicsMotionStyle.*`. Expected: FAIL to compile (`resolveLayerRoles` undeclared).
- [ ] **Step 3: Implement** the vocabulary, the `role` key in the loader, and `resolveLayerRoles`. Precedence is explicit > field binding > kind > containment > other shape. Groups resolve after their descendants.
- [ ] **Step 4: Run** `--gtest_filter=GraphicsMotionStyle.*:GraphicsMotion.*:GraphicsStylePacks.*:GraphicsPack.*`. Expected: PASS. Every existing test is unchanged (no template carries `role` yet).
- [ ] **Step 5: Docs.** Add a "Layer roles" subsection under `docs/reference/graphics-playout.md` "## Motion (Graphics Designer slice 3)".
- [ ] **Step 6: Commit.** `feat(graphics): layer roles and role inference (#1420)`

### Task 2: Pack `motion` block — schema, validation, registry

**Files:**
- Modify: `native/src/graphics/GraphicsMotionStyle.h/.cpp` (style model and reader)
- Modify: `native/src/graphics/GraphicsPack.h:40` (`GraphicsPackManifest` gains `std::optional<GraphicsMotionStyle> motion;`) and `GraphicsPack.cpp` (`readGraphicsPackManifest` parses `motion`; `lintGraphicsPack` reports its errors)
- Modify: `native/src/graphics/GraphicsTemplateRegistry.h:20` (`Publication` gains `std::map<std::string, std::shared_ptr<const GraphicsMotionStyle>> motionStyles;`, keyed by pack id, filled by `loadBuiltInPacks`)
- Test: `native/tests/GraphicsMotionStyleTest.cpp`, `native/tests/GraphicsPackTest.cpp`

**Interfaces:**
- Consumes: `isGraphicsMotionType`, `isGraphicsMotionEasing` (extended in Tasks 4–6; this task accepts only today's types and easings and gets widened there).
- Produces:
  ```cpp
  struct GraphicsRoleMove { GraphicsLayerMotion motion; std::string staggerBy; double staggerMs = 0; };  // staggerBy "" | "line" | "word"
  struct GraphicsMotionPhaseStyle { std::vector<std::string> order; double gapMs = 0; std::map<std::string, GraphicsRoleMove> roles; };
  struct GraphicsMotionStyleBody { std::optional<GraphicsMotionPhaseStyle> in; bool mirrorOut = true; double outSpeed = 1; std::optional<GraphicsMotionPhaseStyle> out; };
  struct GraphicsMotionStyle { std::string packId, packVersion; GraphicsMotionStyleBody base; std::map<std::string, GraphicsMotionStyleBody> families; };
  bool readGraphicsMotionStyle(const rpc::Json& value, const std::string& packId, const std::string& packVersion,
                               GraphicsMotionStyle& out, std::string& error);
  const GraphicsMotionStyleBody& motionStyleBodyFor(const GraphicsMotionStyle&, const std::string& family);  // family entry merged over base
  std::string motionFamilyOf(const rpc::Json& templateDocument);  // metadata.motionFamily, else "tile-name" if metadata.tileName, else document "family"
  ```
  - Family merge: a family block's `in` or `out` replaces `order` and `gapMs` only when it gives them, and its `roles` override the base's per role.
  - Named errors:
    - `pack-motion-shape`
    - `pack-motion-role-unknown`
    - `pack-motion-order` (duplicate or unknown role)
    - `pack-motion-move` (wraps the layer-move reasons)
    - `pack-motion-out-speed` (outside 0.25–4)
    - `pack-motion-too-long` (worst case: `(order.size()-1)*gapMs + max(duration + stagger spread at kGraphicsStaggerMaxWords)` > 3000)
    - `pack-motion-tile-name-focus`
    - `pack-motion-tile-name-stagger`

- [ ] **Step 1: Failing tests**:
  - `GraphicsMotionStyle.ReadsTheSpecExampleBlock`: the §6.2 JSON with `push` changed to `rise`, `focus` to `fade` and `back-out` to `expo-out` until Tasks 4–6 widen the move list. It reads; `order.size() == 6`, `gapMs == 90`, `mirrorOut`, `outSpeed == 1.6`.
  - `GraphicsMotionStyle.RefusesBadBlocksWithNamedReasons`: table-driven, one row per error name above.
  - `GraphicsMotionStyle.FamilyOverridesMergePerRole`: `families.tile-name.in.roles.primary` replaces base `primary`; base `plate` remains.
  - `GraphicsPack.PackMotionErrorsAreLintProblems`: a temp pack whose `pack.json` holds `"motion":{"in":{"order":["hero"]}}` gives a lint line containing `pack-motion-role-unknown`.
  - `GraphicsBuiltInPacks.PublicationCarriesEachPacksMotionStyle`: a temp pack with a valid block makes `publication->motionStyles.at(id)->packVersion` equal the manifest version.
- [ ] **Step 2: Run** `--gtest_filter=GraphicsMotionStyle.*:GraphicsPack.*:GraphicsBuiltInPacks.*`. Expected: FAIL.
- [ ] **Step 3: Implement** the reader, the lint hook and the registry fill. A pack with no `motion` gets no entry.
- [ ] **Step 4: Run** the same filter. Expected: PASS, and `GraphicsPack.ShippedPacksPassTheLint` is still green.
- [ ] **Step 5: Docs.** `graphics-packs.md`: add `motion` to the pack.json shape (line 18) and the new lint rules to "## The pack lint (CI)".
- [ ] **Step 6: Commit.** `feat(graphics): pack motion block schema and lint (#1420)`

### Task 3: The resolver (role style → per-layer motion), with golden tests

**Files:**
- Modify: `native/src/graphics/GraphicsMotionStyle.h/.cpp`
- Modify: `native/src/graphics/GraphicsTemplate.h` (store the load-time default layout: `const std::vector<GraphicsNodeGeometry>& defaultLayout() const;`, filled from the analysis pass in `load`)
- Test: `native/tests/GraphicsMotionStyleTest.cpp`; fixtures `native/tests/fixtures/graphics-motion-style/*.json` (input template, style, expected resolved `animations` per node)

**Interfaces:**
- Consumes: Task 1 `resolveLayerRoles`; Task 2 `GraphicsMotionStyle`, `motionStyleBodyFor`, `motionFamilyOf`.
- Produces:
  ```cpp
  inline constexpr size_t kGraphicsMotionStyleUnitCap = 16, kGraphicsMotionStyleTileNameUnitCap = 5;
  struct GraphicsStyledDocument { rpc::Json document; bool applied = false; std::vector<std::string> foldedRoles; };
  bool applyGraphicsMotionStyle(const GraphicsTemplate& base, const GraphicsMotionStyle& style,
                                GraphicsStyledDocument& out, std::string& error);
  // Loads the styled document with base.assets(). Returns `base` itself when nothing applied or the styled
  // document fails to load. The failure is logged "[graphics-motion-style] <id>@<v> <pack>: not applied: <reason>".
  // Folding is logged "[graphics-motion-style] <id>@<v> <pack>: folded <roles> (cap N)".
  std::shared_ptr<const GraphicsTemplate> styleTemplate(const std::shared_ptr<const GraphicsTemplate>& base,
                                                        const GraphicsMotionStyle& style);
  ```
- Rules the implementation must follow (each one has a test below):
  1. **Legacy-authored skip.** If any layer has `animations` and no layer has an explicit `role`, set `applied = false` and leave the document byte-identical. This is how §8.1.2's "baked animations count as explicit" holds for v1 designs and imported shows.
  2. **Unit owner.** Role motion goes on the highest node carrying a role. Descendants with the same role or no role ride it. When every role-bearing child of a role-less group shares one role, the group carries that role (one unit). `decoration` gets nothing.
  3. **Timing.** Role start = the previous present role's start + `gapMs`, in `order`. Roles absent from the template are skipped, and same-role nodes start together. `motion.startMs` is the slot start plus the move's own `startMs`.
  4. **Per-phase fill.** A layer's own `in` or `out` is kept, and only the missing phase is filled.
  5. **Mirrored out.**
     - Order reversed, with the same gaps.
     - `startMs` and `durationMs` divided by `outSpeed`.
     - Easing `ease-in`↔`ease-out`, and `back-out` → `ease-in`. Every other easing is kept.
     - A staggered text keeps its stagger ms on out.
  6. **Stagger.** A role `stagger` goes only on a `text` node without its own `stagger`. `word` on a `wrap-then-ellipsis` node becomes `line` with the same ms.
  7. **Unit cap.** Count explicit units, loop-only units and new units. If the count exceeds the cap (5 for family `tile-name`, else 16), drop the role motion of the lowest-priority role (last in `order`) first. Its nodes then ride their parent. Repeat until within the cap; explicit units are never dropped.
  8. **Template-level transition.** When applied, the document's top-level `animations` become `{"in":{"type":"none"},"out":{"type":"none"}}`.
  9. **Metadata.** Set `metadata.motionStyle` to `"<packId>@<packVersion>"`, so the styled definition's hash differs from the base.

- [ ] **Step 1: Failing tests** (each one pins its rule with exact numbers):
  - `ResolvesOrderAndGapsAndSkipsAbsentRoles`: the order is plate, accent, primary, secondary, with gap 90 and no `accent` in the template. Starts: plate 0, primary 90, secondary 180.
  - `SameRoleLayersStartTogether`
  - `ExplicitPhaseWinsAndTheOtherPhaseIsFilled`: a layer with only `in` keeps it byte-identical and gains the style's `out`.
  - `MirroredOutReversesOrderReversesEasesAndAppliesSpeed`: in plate@0/380 expo-out, primary@90/340 ease-out, speed 1.6. Out: primary start 0, duration 212.5, ease-in; plate start 56.25, duration 237.5, expo-out.
  - `OwnOutRolesReplaceTheMirror`
  - `DecorationRidesItsParent`
  - `RoleMotionGoesOnTheHighestRoleNode`
  - `SameRoleSiblingsShareTheirGroupsUnit`
  - `WordStaggerOnAWrappingTextBecomesLineStagger`
  - `FoldsLowestPriorityRolesToStayWithinSixteenUnits`: 18 role nodes are folded, with `foldedRoles == {"label","secondary"}`. The result loads, and `motionSummary().units <= 16`.
  - `TileNameFamilyFoldsToFiveUnits`
  - `TemplateLevelTransitionBecomesNoneWhenApplied`
  - `LegacyAuthoredTemplatesAreLeftUntouched`: today's `studio-hour-lower-third` v1, copied to fixture `graphics-motion-style/legacy-studio-hour-lower-third.json` because Task 12 replaces the shipped file, gives `applied == false`, and `styleTemplate` returns the same pointer.
  - `ATemplateThatLoadsTodayStillLoadsUnderAnyStyle`: every template shipped today × {the §6.2 example style, a stress style giving all 8 roles moves with a word stagger} has `styleTemplate(...)` non-null, and its `motionSummary().inMs <= 3000`. Task 12 re-runs it with the shipped styles.
  - `StyledDefinitionHashDiffersAndBaseIsUnchanged`
  - `GoldenResolvedMotionMatchesFixtures`: each `fixtures/graphics-motion-style/*.json` resolves to its expected `animations` map. Regenerate with `UPDATE_GRAPHICS_FIXTURES=1`.
- [ ] **Step 2: Run** `--gtest_filter=GraphicsMotionStyle.*`. Expected: FAIL.
- [ ] **Step 3: Implement** `applyGraphicsMotionStyle` (pure document → document) and `styleTemplate`.
- [ ] **Step 4: Run** `--gtest_filter=GraphicsMotionStyle.*:GraphicsMotion.*:GraphicsStylePacks.*`. Expected: PASS. Nothing calls the resolver yet, so there is no visual change.
- [ ] **Step 5: Docs.** Add "Pack motion style resolution" under the Motion section of `graphics-playout.md` (rules 1–9, the logs). Add one `gotchas.md` line: style resolution happens per instance, never at template load.
- [ ] **Step 6: Commit.** `feat(graphics): pack motion style resolver with golden tests (#1420)`

## Phase 2 — Push and Overshoot

### Task 4: One shared easing, `back-out`, and the whole-graphic easings

**Files:**
- Create: `native/src/graphics/GraphicsEasing.h` (header-only)
- Modify: `native/src/graphics/GraphicsMotion.h:28-33,102` (the easing list gains `back-out`; `motionEase` moves to the new header), `GraphicsMotion.cpp:22-29`
- Modify: `native/src/graphics/GraphicsTimeline.h:32,55` (`GraphicsTransition::read` accepts `expo-out`, `quint-out` and `back-out`; `GraphicsTimeline::sample` calls the shared ease)
- Test: `native/tests/GraphicsMotionTest.cpp`

**Interfaces:**
- Produces:
  - `double motionEase(std::string_view easing, double t, double overshoot = 0.5);` in `GraphicsEasing.h`.
  - `back-out`: `c1 = 3.40316 * overshoot`, `c3 = c1 + 1`, `s = t - 1`, `f = 1 + c3*s^3 + c1*s^2`.
  - `kGraphicsMotionEasings` has 7 entries.

- [ ] **Step 1: Failing tests**:
  - `GraphicsMotion.BackOutOvershootsThenSettles`:
    - overshoot 0.5: peak 1.0999 ±1e-3 at t 0.580 ±0.01;
    - overshoot 1: peak 1.3012 ±1e-3;
    - overshoot 0: `motionEase("back-out", .5, 0) == 0.875`;
    - `f(0) == 0` and `f(1) == 1` exactly.
  - `GraphicsMotion.WholeGraphicTransitionAcceptsTheNewEasings`: `GraphicsTransition::read` with `expo-out`, `quint-out` and `back-out` is true; with `"bounce"` it is false.
  - Extend `EasingMatchesTheWholeGraphicTimeline` to cover all 7 easings through `GraphicsTimeline::sample`.
- [ ] **Step 2: Run** `--gtest_filter=GraphicsMotion.*`. Expected: FAIL.
- [ ] **Step 3: Implement.** Delete the duplicate easing in `GraphicsTimeline.h`.
- [ ] **Step 4: Run** `--gtest_filter=GraphicsMotion.*:GraphicsCrawl.*:GraphicsInstances*`. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(graphics): shared easing with back-out overshoot (#1420)`

### Task 5: `push` move and overshoot on spatial moves

**Files:**
- Modify: `native/src/graphics/GraphicsMotion.h:23-44` (`kGraphicsMotionTypes` gains `push`; `GraphicsLayerMotion` gains `double from = 1.06, overshoot = 0.5;`)
- Modify: `native/src/graphics/GraphicsMotion.cpp` `sampleUnit` (push branch; pass `motion.overshoot` to `motionEase`; pop becomes `scale = 0.5 + 0.5 * backOut(q, 0.5)`, numerically identical)
- Modify: `native/src/graphics/GraphicsTemplate.cpp:911-955` (`GraphicsLayerMotion::read/json`)
- Test: `native/tests/GraphicsMotionTest.cpp`, `native/tests/ContractParityTest.cpp` (it reads `kGraphicsMotionTypes`; there is no edit, it just stays green)

**Interfaces:**
- Produces:
  - JSON `{"type":"push","from":1.06,"direction"?:"left|right|up|down"}`. An absent `direction` scales about the centre; a given `direction` names the edge held still.
  - `overshoot` is accepted only with `easing:"back-out"`, and `back-out` only on slide, rise, wipe, grow, push and pop.
  - New reasons: `template-motion-push-from`, `template-motion-overshoot`.

- [ ] **Step 1: Failing tests**:
  - `GraphicsMotion.PushScalesFromItsStartScaleToOneWhileFadingIn`: box {100,100,200,50}, from 1.06, linear easing.
    - u=0: sx = sy = 1.06, opacity 0;
    - u=.5: sx 1.03, opacity .5;
    - Settled: identity, opacity 1;
    - the centre stays fixed (`transform.apply(box)` has centre (200,125) at every u).
  - `GraphicsMotion.PushHeldEdgeStaysPut`: with `direction:"left"`, the left x stays 100.
  - `GraphicsMotion.BackOutSlidePassesItsRestPoseThenSettles`: a slide from the left with back-out 0.5 has `tx > 0` at u .6 and `tx == 0` at u 1.
  - `GraphicsMotion.PolishValidationRefusesBadShapesWithExactReasons`, extended with rows: `from` .79 → `template-motion-push-from`; overshoot on `fade` → `template-motion-overshoot`; `back-out` on `reveal` → `template-motion-overshoot`.
  - The existing pop test is unchanged and must still pass.
- [ ] **Step 2: Run** `--gtest_filter=GraphicsMotion.*:ContractParity.*`. Expected: FAIL.
- [ ] **Step 3: Implement.** Widen Task 2's style reader to accept `push` and `back-out` (the spec-example test now uses the literal §6.2 block, `focus` excepted until Task 6).
- [ ] **Step 4: Run** `--gtest_filter=GraphicsMotion.*:GraphicsMotionStyle.*:ContractParity.*`. Expected: PASS.
- [ ] **Step 5: Docs.** Add Push and `back-out` to "### Motion polish" in `graphics-playout.md`.
- [ ] **Step 6: Commit.** `feat(graphics): push move and overshoot easing (#1420)`

## Phase 3 — Focus pull

### Task 6: `focus` sampling, `blurPx` in placement, portable blur plan and CPU reference

**Files:**
- Modify: `native/src/graphics/GraphicsMotion.h` (types gain `focus`, 10 entries in total; `GraphicsLayerMotion` gains `double radius = 12;`; `GraphicsMotionSample` and `GraphicsRunPlacement` gain `double blurPx = 0;`), `GraphicsMotion.cpp` (`sampleUnit` focus branch; `sampleRun` combines child and parent as `hypot(parent, child * parentScaleX)`; `placeRun` copies it), `GraphicsTemplate.cpp` (read/json; reason `template-motion-focus-radius`)
- Create: `native/src/compositor/FocusBlur.h` (portable, header-only)
- Test: `native/tests/GraphicsMotionTest.cpp`; create `native/tests/FocusBlurTest.cpp` (register beside `tests/FitBlurTest.cpp`, CMakeLists ~1138)

**Interfaces:**
- Consumes: `BackdropKernel backdropKernel(double sigmaPx)`, `BackdropRegion`, `BackdropPixelRect`, `kBackdropReferenceTolerance` (`compositor/BackdropBlur.h`).
- Produces (`FocusBlur.h`):
  ```cpp
  struct FocusBlurDraw {
    BackdropKernel kernel;          // sigma = blurPx/2 template px x (slice.width / run.source.width) atlas px
    BackdropRegion region;          // in ATLAS px; origin at the slice, loads clamped to the slice (clampX1/Y1 = slice end)
    float destination[4]{};         // x0,y0,x1,y1 target px
    BackdropPixelRect bounds;       // scissor: destination ∩ mask ∩ layer clip ∩ target
    float opacity = 1;
    float revealEdge[4]{};          // graphics::revealEdgeConstants, as the sharp draw
  };
  struct FocusBlurShaderConstants { /* 160 bytes */ };
  static_assert(sizeof(FocusBlurShaderConstants) == 160, "HLSL/MSL constant layout");
  bool resolveFocusBlurDraw(const graphics::GraphicsRunLayout&, size_t run, const graphics::GraphicsRunPlacement&,
                            const LayerRect& destination, const LayerRect& scissor, float opacity, const float revealEdge[4],
                            int targetWidth, int targetHeight, FocusBlurDraw& out);  // false when blurPx <= 0 or nothing to draw
  FocusBlurShaderConstants focusBlurConstants(const FocusBlurDraw&, int stepX = 0, int stepY = 0);
  // Premultiplied BGRA atlas in, blended over the BGRA target in place.
  void focusBlurReference(const std::vector<uint8_t>& atlasBgra, int atlasWidth, int atlasHeight,
                          std::vector<uint8_t>& targetBgra, int targetWidth, int targetHeight, const FocusBlurDraw&);
  ```

- [ ] **Step 1: Failing tests**:
  - `GraphicsMotion.FocusSharpensWhileFadingIn`: radius 12, linear. u .25 gives blurPx 9 and opacity .25; Settled gives blurPx 0.
  - `GraphicsMotion.ParentFocusBlursItsChildren`: a parent at blur 6 over a child at blur 8 gives the child run blurPx 10 (no scale).
  - `GraphicsMotion.PlaceRunIsTheSharedRunGeometry`, extended: `placement.blurPx` equals the sample's.
  - `FocusBlur.RegionNeverReadsOutsideTheSlice`: a slice at y 40 of an atlas whose neighbouring slice is solid red; the reference output inside the destination has no red.
  - `FocusBlur.ZeroBlurResolvesNothing`
  - `FocusBlur.KernelRadiusNeverExceedsTwelveTaps`: blurPx 24 at atlas scale 2 gives `kernel.radius <= kBackdropMaxRadius`.
  - Radius validation rows: 1.9 and 24.1 both give `template-motion-focus-radius`.
- [ ] **Step 2: Run** `--gtest_filter=GraphicsMotion.*:FocusBlur.*`. Expected: FAIL.
- [ ] **Step 3: Implement.** Widen the style reader to accept `focus`.
- [ ] **Step 4: Run** the same filter plus `GraphicsMotionStyle.*`. Expected: PASS. The adapters ignore `blurPx` until Tasks 7 and 8, so a focus layer draws sharp with its fade.
- [ ] **Step 5: Commit.** `feat(graphics): focus pull sampling and portable blur plan (#1420)`

### Task 7: D3D11 focus pass and compositor wiring

**Files:**
- Modify: `native/src/compositor/D3D11BackdropBlur.h/.cpp`: add a run pass and two pixel shaders. `focusDownsample_` reads the atlas SRV directly (no region copy) with slice-clamped loads. `focusComposite_` does a bilinear upsample of the low-res premultiplied run into the destination, times opacity, with the reveal edge, premultiplied-over blending, and the scissor from `bounds`. The separable blur stage is reused.
- Modify: `native/src/modules/D3D11CompositorAdapter.cpp:2364-2384` (in the run loop, when `placement.blurPx > 0` and `resolveFocusBlurDraw` succeeds, call `applyRun` instead of `draw(...)`, then restore overlay state; on failure, draw sharp and set `focusFailedThisFrame_`), `:539,563` (frame warning `graphics-focus-unavailable`)
- Test: `native/tests/D3D11BackdropBlurTest.cpp`

**Interfaces:**
- Consumes: Task 6 `FocusBlurDraw`, `focusBlurConstants`, `focusBlurReference`.
- Produces: `bool D3D11BackdropBlur::applyRun(ID3D11DeviceContext*, ID3D11ShaderResourceView* atlas, int atlasWidth, int atlasHeight, ID3D11RenderTargetView* target, int targetWidth, int targetHeight, const compositor::FocusBlurDraw&);`

- [ ] **Step 1: Failing tests**:
  - `D3D11FocusBlur.RunPassMatchesTheCpuReference`: a text-like atlas slice at blurPx 12, 8 and 2, on 1920x1080 and on an odd 1366x769 target. Every channel is within `kBackdropReferenceTolerance`.
  - `D3D11FocusBlur.FocusPassHonoursTheMaskAndRevealEdge`: nothing is drawn outside `bounds`, and the feathered side matches the reference.
  - `D3D11FocusBlur.CompositorFocusPullSharpensToTheSharpRaster`: a Program frame with a focus layer at Settled is pixel-identical to the same template without focus. Mid-in, the frame differs and has no `graphics-focus-unavailable` warning.
  - `D3D11FocusBlur.UnavailablePassDrawsSharpAndWarns`: an uninitialized pass draws the sharp run and adds the warning.
  - `D3D11FocusBlurBench.LowerThirdAndQaFocusPlus16TileNamesAt1080p` (bench, same harness as `D3D11BackdropBlurBench`): print the GPU ms for 4 blurred runs.
- [ ] **Step 2: Run** `--gtest_filter=D3D11FocusBlur.*:D3D11BackdropBlur.*:D3D11FitBlur.*`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the same filter plus `--gtest_filter=D3D11FocusBlurBench.*`. Expected: PASS. Record the bench numbers for Task 16.
- [ ] **Step 5: Docs.** Add a "Focus pull (per-run blur)" section to `docs/reference/backdrop-blur.md`: source = atlas slice, clamp, cost, warning. Add one `gotchas.md` line: never blur a run by reading Program; it must read its own slice.
- [ ] **Step 6: Commit.** `feat(compositor): D3D11 focus pull pass (#1420)`

### Task 8: Metal focus pass and compositor wiring

**Files:**
- Modify: `native/src/compositor/MetalBackdropBlur.h/.mm` (`applyRun`: one compute encoder for downsample and the two blur stages reading the atlas texture, then one render encoder with loadAction Load, as `apply`)
- Modify: `native/src/compositor/MetalCompositorAdapter.mm` (the run loop that calls `graphics::placeRun`: split the encoder around a blurred run, the same way `drawBackdrops` does at :3045/:3390; also the `graphics-focus-unavailable` warning, using the `monitorBackdropBlur_` choice of :3157)
- Test: `native/tests/MetalBackdropBlurTest.mm`

**Interfaces:**
- Consumes: Task 6 header.
- Produces: `bool MetalBackdropBlur::applyRun(id<MTLCommandBuffer>, id<MTLTexture> atlas, id<MTLTexture> target, const compositor::FocusBlurDraw&);`

- [ ] **Step 1: Failing tests** (Metal twins of Task 7): `MetalFocusBlur.RunPassMatchesTheCpuReference`, `MetalFocusBlur.FocusPassHonoursTheMaskAndRevealEdge`, `MetalFocusBlur.CompositorFocusPullSharpensToTheSharpRaster`.
- [ ] **Step 2: Implement.**
- [ ] **Step 3: Verify** on Mac CI. `native-stub-macos` must be green and the three tests must appear in its log. This cannot run locally.
- [ ] **Step 4: Commit.** `feat(compositor): Metal focus pull pass (#1420)`

## Phase 4 — Wire contract, pack styles, versions

### Task 9: Core `motionStyle` on instances, authoring preview and thumbnails

**Files:**
- Modify: `native/src/graphics/GraphicsInstances.h:138-160` (`Revision` gains `std::string motionStyle;` and `std::shared_ptr<const GraphicsTemplate> styled;`; a private `const GraphicsTemplate* drawn(const Revision&)` returns `styled` when set, else `definition`; a bounded `std::list`/`map` LRU `styledCache_` of 64 entries keyed `(definition hash, packId@version)`)
- Modify: `native/src/graphics/GraphicsInstances.cpp`:
  - `:140` (authoring draft keys gain `motionStyle`);
  - `:491-500` (create, update and thumbnail keys gain `motionStyle`);
  - `readRevision` (`motionStyle` is a string or null; an unknown pack id refuses `graphics-motion-style-unknown`);
  - a new `void applyMotionStyle(Revision&)`, called after `readAnimations`/`readRevision` and before `hashRevision` at every site (`:156-161`, `seedRevision :204-214`, the create/update paths). It applies only when `layerMotion == "own"`; it sets `styled`, sets `entrance = exit = GraphicsTransition{}` (type `none`), and is a no-op under `whole`;
  - `hashRevision :376-405` (`content["motionStyle"] = "<pack>@<version>"` only when `styled` is set; `input->definition = styled` when set);
  - `:276` `layered()` uses the styled summary;
  - `:966` equality includes `motionStyle`;
  - the instance snapshot `:2553-2594` gains `motionStyle`, `cueMotionStyle` and `programMotionStyle` (null when none);
  - the compact tile copy (`:241-247`) copies `motionStyle` and re-styles the compact definition with the same pack.
- Test: create `native/tests/GraphicsInstancesMotionStyleTest.cpp` (register it in both lists)

**Interfaces:**
- Consumes: Task 3 `styleTemplate`; Task 2 `Publication::motionStyles`.
- Produces:
  - Wire key `motionStyle` on `graphics.instance.create`/`update`, the authoring draft and `graphics.template.thumbnail`.
  - Snapshot keys `motionStyle`/`cueMotionStyle`/`programMotionStyle`.
  - Refusal `graphics-motion-style-unknown`.

- [ ] **Step 1: Failing tests** (built-in packs loaded from a temp dir holding a template with roles and no layer motion, plus a pack `motion`):
  - `GraphicsInstancesMotionStyle.CreateWithMotionStyleResolvesRoleMotion`: the cue revision's summary is layered, with `inMs` equal to the style's total.
  - `GraphicsInstancesMotionStyle.UnderWholeTheRevisionHashIsTodays`: the hash with `motionStyle` under `layers:"whole"` equals the hash without it.
  - `GraphicsInstancesMotionStyle.StyleIsPartOfTheContentHash`: different packs give different hashes, and `templateId@version` is unchanged.
  - `GraphicsInstancesMotionStyle.TemplateLevelTransitionIsNoneUnderOwn`: the shell sends `in: fade 200`, and the program entrance type is `none`.
  - `GraphicsInstancesMotionStyle.LeavesAirWhenTheLastUnitFinishes`: hide; `exitEndsAtMs` equals the style's out total divided by speed (speed 2 halves it).
  - `GraphicsInstancesMotionStyle.UnknownPackIsRefusedByName`
  - `GraphicsInstancesMotionStyle.ThumbnailKeyEqualsProgramContentHash`: `graphics-template-thumbnail` with the same `motionStyle` gives the same key as the created row.
  - `GraphicsInstancesMotionStyle.AuthoringPreviewPlaysTheStyle`: `authoringPreview` with `motionStyle` and `play:{mode:"in"}` gives a layered state.
  - `GraphicsInstancesMotionStyle.SnapshotReportsTheStyle`
  - `GraphicsInstancesMotionStyle.CompactPlateUsesTheSamePack`
- [ ] **Step 2: Run** `--gtest_filter=GraphicsInstancesMotionStyle.*`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `--gtest_filter=GraphicsInstances*:GraphicsTileNames*:GraphicsBuiltInPacks.*:ContractParity.*`. Expected: PASS. Instances without `motionStyle` must have today's hashes.
- [ ] **Step 5: Docs.** `graphics-playout.md`: the `motionStyle` wire key, beside "Show palette".
- [ ] **Step 6: Commit.** `feat(graphics): per-instance motionStyle (#1420)`

### Task 10: Windows shell sends `motionStyle` (rail, Builder preview, Designer preview, thumbnails)

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsMotionStyleChoice.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsBuilder.Packs.cs:201-206` (`EffectiveMotion` sends `own` for every template with a style, not only `Pack != null` and designs)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.cs:605-686` (create: `body["motionStyle"]`; update: `designChanged` includes `existing.MotionStyle != style`, and the update carries `motionStyle`), `GraphicsPlayoutService.Update.cs:184` (Update on air carries it), and the thumbnail request in `GraphicsRowThumbnails.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/NativeGraphicsState.cs:409` (`NativeGraphicsInstance` gains `MotionStyle`, `CueMotionStyle`, `ProgramMotionStyle`), `:664` (`NativeGraphicsNodeGeometry` gains `Role`, `RoleInferred`)
- Modify: the Designer preview lease draft (the `NativeGraphicsDraft` it sends) to add `motionStyle`
- Test: create `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsMotionStyleChoiceTests.cs`; add a `MotionStyleVectors` fact to `GraphicsShellVectorTests.cs`, writing `contracts/graphics-shell/motion-style.vectors.json`

**Interfaces:**
- Consumes: Task 9 wire keys; `GraphicsTileNames.ShowPack(rows, catalog)`.
- Produces:
  ```csharp
  public static class GraphicsMotionStyleChoice {
      // Pack template -> its own pack id; a design -> its manifest metadata.pack when that pack is installed, else ShowPack(rows, catalog);
      // a curated/compatibility look -> null. Never a pack that is not in the catalog.
      public static string? For(NativeGraphicsTemplate template, IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<NativeGraphicsTemplate> catalog);
      public static string? PackName(string? packId, IReadOnlyList<NativeGraphicsTemplate> catalog);   // "Studio Hour"
  }
  ```
  The vector rows are `{row, template, showRows} → {animations, motionStyle}`. The Mac reads the same file in Task 11.

- [ ] **Step 1: Failing tests**:
  - `PackTemplateUsesItsOwnPack`
  - `DesignFromALookUsesThatLooksPack`
  - `BlankDesignInAStudioHourShowUsesStudioHour`: a show of 3 studio-hour guest rows and 1 news lower third, plus a blank design, gives `"studio-hour"`.
  - `BlankDesignWithNoShowPackHasNoStyle`
  - `CuratedLookHasNoStyle`
  - `ExplicitRowMotionStillFlattensAndSendsNoStyleEffect`: the row has Slide, so `layers == "whole"`. The style is still sent; the core ignores it under whole.
  - `PlayoutCreateCarriesMotionStyleAndUpdateNoticesItsChange` (in `GraphicsPlayoutServiceTests` style, with a fake `Send` capturing bodies)
  - `MotionStyleVectors`, run once with `COREVIDEO_WRITE_GRAPHICS_SHELL_VECTORS=1`, then verified.
- [ ] **Step 2: Run** `dotnet test ...MediaCore.Tests... --filter "GraphicsMotionStyleChoiceTests|GraphicsShellVectorTests|GraphicsPlayoutServiceTests|GraphicsBuilderPacksTests"`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the same filter. Expected: PASS. Then run the full MediaCore suite: `dotnet test ...MediaCore.Tests...`. Expected: no regressions.
- [ ] **Step 5: Commit** with the regenerated vectors (Task 11 lands in the same PR before merge). `feat(shell): send pack motionStyle on graphics instances (#1420)`

### Task 11: Mac shell sends `motionStyle`

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/GraphicsMotionStyleChoice.swift` (a port of Task 10's `For`, including the `ShowPack` rule)
- Modify: `mac-shell/Sources/CoreVideoProShell/GraphicsState.swift:55-75,270` (`GraphicsTemplate` gains `packId: String?` from `json["pack"]["id"]` and `metadataPack: String?`; `GraphicsInstance` gains `motionStyle`), `GraphicsPlayout.swift:271-305` (create body and update carry `motionStyle`; `designChanged` includes a style change)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsGraphicsPlayout.swift` (`testGraphicsMotionStyleVectors` reads `motion-style.vectors.json` through `loadGraphicsVectors("motion-style")`)

**Interfaces:**
- Consumes: Task 10's vector file.
- Produces: `nonisolated static func motionStyle(for template: GraphicsTemplate, rows: [GraphicsRow], catalog: [GraphicsTemplate]) -> String?`

- [ ] **Step 1: Write** `testGraphicsMotionStyleVectors`. Every vector's `motionStyle` must equal the Swift choice.
- [ ] **Step 2: Implement.**
- [ ] **Step 3: Verify** on Mac CI: the Mac shell job must be green with the new test listed.
- [ ] **Step 4: Commit.** `feat(mac): send pack motionStyle on graphics instances (#1420)`

### Task 12: Pack styles for all nine packs, roles, generator, version bumps

**Files:**
- Modify: `scripts/graphics/generate-style-packs.py`:
  - each pack builder (`news :335`, `sports :443`, `worship :550`, `corporate :645`, `esports :742`, `talk :859`, `minimal :933`, `studio :1017`, `oh2 :1205`) returns a `motion` block built from its helpers;
  - `node()`/`rect()`/`text()` take `role=`; every layer gets an explicit role;
  - per-layer `animate(...)` calls are removed except the deliberate exceptions (the esports glitch cut, the news name-bar highlight sweep loop);
  - `template()` takes `version=2` by default; minimal-line tile plates get 3;
  - crawl/ticker templates stamp `metadata.motionFamily = "crawl"`;
  - `PACK_VERSIONS`: all `1.2.0`, minimal-line `1.3.0`;
  - `main()` writes `motion` into `pack.json`.
- Modify: `native/resources/graphics-packs/news-signal/templates/anchor.json` (hand-written: roles, version 2)
- Regenerate: `native/resources/graphics-packs/*/pack.json`, `*/templates/*.json`
- Modify: `native/src/graphics/GraphicsPack.cpp` (lint rules: every layer of a shipped template has an explicit `role` → problem `template <file>: layer <id> has no role`; a style whose `tile-name` family resolves `focus` or a stagger is refused, from Task 2)
- Create: `contracts/graphics-pack-template-hashes.json` (`id@version → sha256` of the manifest; rows only ever added)
- Test: `native/tests/GraphicsStylePacksTest.cpp`, `native/tests/GraphicsPackTest.cpp`; parity goldens `contracts/graphics-raster-reference.json` (settled frames are unchanged in pixels, but fixture ids move to the new versions, so refresh the Windows rows). Mac goldens for changed fixture ids are pending and noted in `graphics-packs.md`, as today.

**Interfaces:**
- Consumes: Tasks 2–6 (`push`, `focus` and `back-out` all accepted).
- Produces: every shipped pack has `motion`. The §6.4 characters are the brief; tune the numbers on the Task 16 reel.

- [ ] **Step 1: Failing tests**:
  - `GraphicsStylePacks.EveryPackDeclaresAMotionStyle`
  - `GraphicsStylePacks.EveryShippedLayerHasAnExplicitRole`
  - `GraphicsStylePacks.ResolvedMotionMatchesThePackStyle`. Table: 9 packs × {lower third, tile name, Q&A, crawl template}. The crawl templates are `studio-hour-crawl`, `news-signal-ticker`, and `<pack>-bulletin-sidebar` for the rest; oh2 has neither a lower third nor a crawl template and is pinned as absent. Each row is resolved via `styleTemplate` and checked:
    - unit roles in `order`;
    - starts = order index × gap after skipping absent roles;
    - each move type and easing equals the pack's role move;
    - explicit exceptions are byte-identical;
    - every in-total is within [400, 900] ms, except worship-grace ≤ 900 ms;
    - the golden file is `native/tests/fixtures/graphics-motion-style/packs.json`.
  - `GraphicsStylePacks.TileNameFamilyNeverFocusPullsAndFitsThePlateBudget`: for each pack the styled tile name and compact have no `focus` unit, `units + staggerUnits <= 5`. Plus `GraphicsTileNames.PlateRastersFitTheGpuBudget` green with styled plates.
  - `GraphicsStylePacks.ShippedTemplateVersionsAreImmutable`: every shipped `id@version` hash equals its row in `graphics-pack-template-hashes.json`. A new id@version must be added, and a changed hash for an existing row fails. The old v1/v2 rows are kept from origin/main as history.
  - `GraphicsStylePacks.Oh2QuestionTextNeverShowsOutsideTheOpeningPanel` (existing, 5 ms sampling) must still pass under the oh2 style.
- [ ] **Step 2: Run** `--gtest_filter=GraphicsStylePacks.*:GraphicsPack.*:GraphicsTileNames*`. Expected: FAIL.
- [ ] **Step 3: Regenerate and fix.** Run `python scripts/graphics/generate-style-packs.py`, then `python scripts/graphics/generate-style-packs.py; git diff --exit-code native/resources/graphics-packs` (expected: clean on the second run).
- [ ] **Step 4: Run** the same filter plus `GraphicsBuiltInPacks.*:GraphicsMotionStyle.*:GraphicsParity*`. Expected: PASS. Also run `GraphicsPack.ShippedPacksPassTheLint` alone: PASS.
- [ ] **Step 5: Docs.** In `graphics-packs.md`:
  - per pack, one "Motion:" line describing the character;
  - the new versions ("Tile name templates" says v2/v3; "an id@version never changes content" now points at the hash file);
  - Mac goldens pending for the moved fixture ids.
  Also update the CLAUDE.md graphics-packs row to mention "pack motion style (`motion`, roles)".
- [ ] **Step 6: Commit.** `feat(packs): motion styles and roles for all nine packs (#1420)`

## Phase 5 — Operator surfaces and Mac parity

### Task 13: Builder / rail Motion list: "<Pack> motion" default, speeds

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsBuilderControl.Packs.cs:250-262` (`SyncMotionItems`: the pack list appears whenever `GraphicsMotionStyleChoice.For(...)` is non-null. Its first item is `"{PackName} motion"`, then `Fade`, `Cut`, the four `Slide` items; tooltip: "Plays the {PackName} style's choreography. Fade, Cut and Slide replace it for this graphic.")
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsBuilderControl.cs:871-893` (`_packMotion` follows the style choice)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsBuilder.cs:184` (no change to `MotionPresets`; add `public static string PackMotionLabel(string packName) => packName + " motion";`)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsBuilderPacksTests.cs`

**Interfaces:**
- Consumes: Task 10 `GraphicsMotionStyleChoice.For/PackName`; `GraphicsBuilder.SpeedChoices` (0.5×, 0.75×, 1.0×, 1.5×, 2.0×).

- [ ] **Step 1: Failing tests**:
  - `PackMotionIsTheDefaultAndIsNamedForThePack`: `PackMotionLabel("Studio Hour") == "Studio Hour motion"`.
  - `ADesignInAStudioHourShowOffersStudioHourMotion`
  - `PackMotionAtEverySpeedSendsOwnWithSpeed`: for speeds .5–2, `EffectiveMotion(...)` gives `Layers == "own"`, with `Speed` null at 1.
  - Extend `PackDefaultMotionPlaysThePacksOwnLayeredMotionAtTheChosenSpeed`: Fade, Cut and Slide still give `whole`.
- [ ] **Step 2: Run** `dotnet test ...MediaCore.Tests... --filter GraphicsBuilderPacksTests`. Expected: FAIL.
- [ ] **Step 3: Implement.** Follow `docs/reference/winui-crash-class-0xc000027b.md` for the ComboBox ItemsSource swap.
- [ ] **Step 4: Run** the same filter plus the WinUI tests: `dotnet test ...WinUI.Tests... --filter GraphicsBuilder`. Expected: PASS.
- [ ] **Step 5: Docs.** `graphics-playout.md` "## Style packs in the Builder": "Pack motion" renamed, plus the design rule.
- [ ] **Step 6: Commit.** `feat(shell): pack motion is the row default (#1420)`

### Task 14: Designer: Push, Focus pull, Overshoot, Role picker

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsMotionModel.cs:6-96`:
  - `GraphicsLayerMotion` gains `double? From = null, double? Radius = null, double? Overshoot = null`;
  - `Moves` gains `("push","Push")` and `("focus","Focus pull")`; `Feels` gains `("back-out","Overshoot")`;
  - new choice lists:
    - `Scales(type)`: push → ("1.04","Subtle push 1.04×"), ("1.06","Push 1.06×"), ("1.12","Strong push 1.12×"), ("0.92","Pull in 0.92×");
    - `Blurs(type)`: focus → "4 px", "8 px", "12 px", "16 px", "24 px";
    - `Amounts(easing)`: back-out → ("0.25","Light"), ("0.5","Medium"), ("1","Strong");
  - `DefaultFor("push") = new("push",0,380,"expo-out",From:1.06)`; `DefaultFor("focus") = new("focus",0,340,"expo-out",Radius:12)`;
  - captions: `Caption` push → "Push in" or "Pull in" (from below 1); focus → "Focus pull".
  - Overshoot is offered only for slide, rise, wipe, grow, push and pop.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTemplateEditor.Motion.cs:157-225` (write `from`, `radius` and `overshoot`; `ReverseEase` maps `back-out` → `ease-in`). Add `public static (string Role, bool Inferred) LayerRole(NativeGraphicsScratch, string id, NativeGraphicsLayout? layout)` and `public static NativeGraphicsScratch SetLayerRole(NativeGraphicsScratch, string id, string? role)` (null removes the key).
  - `SetLayerMotion` on a scratch with no explicit roles first stamps every layer's current inferred role (from `layout`) as explicit. Without that, Task 3 rule 1 would switch the whole style off.
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsDesignerControl.MotionPanel.cs:72-120` (Scale, Blur and Amount choices beside Feel), `GraphicsDesignerControl.Inspector.cs` (a "Role" ComboBox under Opacity: items are "Auto ({inferred})" plus the eight roles, with names from the vocabulary)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsTemplateEditorMotionTests.cs`; fixture `native/tests/fixtures/graphics-editor/designer-motion.json` (regenerate)

**Interfaces:**
- Consumes: Task 1 draft layout `role`/`roleInferred` (`NativeGraphicsNodeGeometry.Role`); Task 5/6 JSON keys; Task 10 Designer preview lease `motionStyle`.

- [ ] **Step 1: Failing tests**:
  - `PushFocusAndOvershootWriteTheNativeShapeAndRoundTrip`: the written JSON equals `{"type":"push","from":1.06,...}`, `{"type":"focus","radius":12,...}`, and `easing:"back-out","overshoot":0.5`.
  - `OvershootIsOfferedOnlyForSpatialMoves`
  - `RoleShowsAutoAndOverrideRoundTrips`: `LayerRole` gives ("primary", true); after `SetLayerRole(...,"label")` it gives ("label", false); `null` restores auto.
  - `FirstMotionEditMaterializesInferredRoles`
  - `EditorMotionOutputMatchesTheNativeFixture` (extended with a push, a focus and an overshoot layer). Then native `GraphicsMotion.*` loads the fixture: add `GraphicsMotion.DesignerFixtureLoads` if it is not already covered.
- [ ] **Step 2: Run** `dotnet test ...MediaCore.Tests... --filter GraphicsTemplateEditorMotionTests`. Expected: FAIL.
- [ ] **Step 3: Implement** the model, the editor and the WinUI controls.
- [ ] **Step 4: Run** the same filter, then `UPDATE_GRAPHICS_FIXTURES=1` once, then without it. Run the native `--gtest_filter=GraphicsMotion.*` and the WinUI tests `--filter GraphicsDesigner`. Expected: PASS. Also run the a11y scan of the Designer motion panel (memory: run a11y scans on UI).
- [ ] **Step 5: Manual check** (spec §7.4) in the real app: a blank design shown in a Studio Hour show plays Studio Hour motion on Play in. Push, Focus pull and Overshoot preview and save.
- [ ] **Step 6: Docs.** `graphics-playout.md` "## Motion": Push, Focus pull, Overshoot, the Role picker, the role stamping on first edit.
- [ ] **Step 7: Commit.** `feat(designer): push, focus pull, overshoot and role picker (#1420)`

### Task 15 (Mac half of Phase 5): Mac pack branch and speed

**Files:**
- Modify: `mac-shell/Sources/CoreVideoProShell/GraphicsPlayout.swift:271-275` (the motion choice mirrors `GraphicsBuilder.EffectiveMotion`: row motion gives `whole`; a template with a style (`packId != nil`, or a design) gives `installed.animations` with `own`; else `defaultMotion`. `speed` is set when `row.motionSpeed` is present and not 1), `:607-617` (`normalizedMotion` keeps `speed` when not 1)
- Modify: `mac-shell/Sources/CoreVideoProShell/GraphicsDocument.swift:59` (`var motionSpeed: Double?` from `json["motionSpeed"]`; validated 0.25–4 like C# `ValidSpeed`)
- Modify: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsShellVectorTests.cs` (`MotionStyleVectors` gains rows for a pack row at speeds .5 and 2 and a Slide row; expected `animations` comes from `EffectiveMotion`)
- Test: `ShellTestsGraphicsPlayout.swift` `testGraphicsPackLookPlaysItsAuthoredMotion` (regression for §2's defect) and `testGraphicsMotionStyleVectors` (now also asserts `animations` equality)

- [ ] **Step 1: Regenerate vectors** (`COREVIDEO_WRITE_GRAPHICS_SHELL_VECTORS=1 dotnet test ...MediaCore.Tests... --filter GraphicsShellVectorTests`), then verify without the variable. Expected: PASS.
- [ ] **Step 2: Write the Swift tests.** A studio-hour row with no motion sends `layers:"own"`, the template's in/out and `motionStyle:"studio-hour"`; at `motionSpeed` 1.5 it sends `speed:1.5`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Verify** on Mac CI (Mac shell job green, both tests listed).
- [ ] **Step 5: Docs.** `graphics-playout.md`: the Mac parity note; remove the defect note.
- [ ] **Step 6: Commit.** `fix(mac): pack looks play their own motion at the row speed (#1420)`

## Phase 6 — Upgrade existing shows (O1)

### Task 16: Pack motion upgrade, tested on an owner-shaped real show

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPackMotionMigration.cs` (shape of `GraphicsTileNamesMigration`: `BackupTag = "pre-pack-motion"`, a pure `Migrate` and an `ApplyAsync`)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDocumentStore.cs:73-100` (`public bool PackMotionMigrated { get; init; }`, additive and omitted while false, not carried by show files), `GraphicsWorkspaceLibrary.Playlist.cs:97-133` (`SavePlaylistAsync(..., bool? packMotionMigrated = null)`; the pin loop re-pins the new versions)
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsPlayout.cs` (`MaybeMigratePackMotion()`, the same guards as `MaybeMigrateTileNames`. It runs after the Tile names repair task, and only once the catalog lists a built-in pack at the new version. It logs every line with the prefix `"graphics: pack motion upgrade: "`)
- Create: `native-shell/CoreVideoPro.MediaCore.Tests/Fixtures/owner-show-2026-12.json`. This is a sanitized copy shaped like the owner's real show:
  - read the owner's show file **read-only**, only to learn its shape; never write to `%LOCALAPPDATA%\CoreVideoPro`;
  - replace names and URLs;
  - keep the row kinds, motions, speeds, template pins, Tile names row, designs, layouts and old fields.
  The test csproj copies `Fixtures\**` to the output.
- Test: create `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsPackMotionMigrationTests.cs`

**Interfaces:**
- Consumes: the catalog (`NativeGraphicsTemplate.Pack`, `BuiltIn`, `TemplateVersion`); `GraphicsWorkspaceLibrary.BackupOnceAsync`, `SavePlaylistAsync`.
- Produces:
  ```csharp
  public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<string> Log) Migrate(
      IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<NativeGraphicsTemplate> catalog, IReadOnlySet<string> onAirOrCuedRowIds);
  public static Task<string> ApplyAsync(GraphicsWorkspaceLibrary library, IReadOnlyList<NativeGraphicsTemplate> catalog,
      IReadOnlySet<string> onAirOrCuedRowIds, Action<string> log, DateTime localNow);
  ```
- Rules:
  - **Which rows.** A row whose `TemplateId` (or `Image.TemplateId`) is a built-in pack template is re-pinned to the highest built-in `TemplateVersion` of that id. This includes the Tile names row.
  - **Motion.** If `Motion` equals Fade in 300 ms ease-out / out 200 ms ease-in (the Builder's `PackFade`) and `MotionSpeed` is null, set `Motion = null`. Keep every other motion and every speed.
  - **What is skipped.** Rows in `onAirOrCuedRowIds` are skipped (logged "waits for next launch"; the flag stays false so the next launch retries). Curated looks and designs are untouched.
  - **Logging.** The log is exactly one summary line: `changed: <name> (v1→v2, Fade→Pack motion), ...; kept: <name> (Slide), <name> (speed 1.5×), ...`.

- [ ] **Step 1: Failing tests**:
  - `DefaultFadeBecomesPackMotionAndRowsRepin`
  - `DeliberateChoicesAreKept`: Slide, Cut, Fade at 600 ms, Fade 300 at speed 1.5 are all kept, and each is listed under kept.
  - `CuratedAndDesignRowsAreUntouched`
  - `OnAirOrCuedRowsWaitForTheNextLaunch`
  - `OneLogLineListsEveryChangedAndKeptRow`
  - `BackupIsWrittenBeforeTheSaveAndAFailedBackupStopsTheUpgrade`
  - `RunsOnceThenTheFlagHoldsIt`
  - `UpgradeOnTheOwnerShapedShowKeepsDeliberateChoices`: load `Fixtures/owner-show-2026-12.json` into a temp `GraphicsDocumentStore` and run `ApplyAsync` against a catalog built from the shipped packs (the real pack.json and template files, read from the repo). Assert:
    - every pack row is re-pinned and its pin's manifest hash equals the shipped file;
    - the Tile names row still resolves its pair (`GraphicsTileNames` look resolution non-null);
    - kept rows match the fixture's deliberate motions;
    - the saved document still loads and validates (`IsValid` on every row);
    - then simulate the operator's first action: `GraphicsPlayoutService` Show on the Guest row sends `animations.layers == "own"` and `motionStyle` equal to the row's pack.
- [ ] **Step 2: Run** `dotnet test ...MediaCore.Tests... --filter GraphicsPackMotionMigrationTests`. Expected: FAIL.
- [ ] **Step 3: Implement** the migration and its WinUI orchestration.
- [ ] **Step 4: Run** the same filter, then the full MediaCore suite and `dotnet test ...WinUI.Tests... --filter "TileNames|GraphicsPlayout"`. Expected: PASS.
- [ ] **Step 5: Real-app check** (memory: test with a real upgraded show). Install or launch the previous release's show copy under an isolated `COREVIDEO_APP_DATA_DIR` holding a copy of the owner's show. Launch the new build and confirm:
  - `launch.log` holds the backup line and the one upgrade line;
  - Show on a guest row plays pack motion;
  - the Tile names wall still names people.
- [ ] **Step 6: Docs.** `graphics-playout.md`: "Pack motion upgrade (O1)", beside the Tile names migrations.
- [ ] **Step 7: Commit.** `feat(shell): upgrade shows to pack motion, keeping deliberate choices (#1420)`

## Phase 7 — Owner review and performance

### Task 17: Demo reel and 1080p60 / 4K30 performance A/B

**Files:**
- Create: `scripts/qa/pack-motion-ab.py`. Use the method of `scripts/qa/media-take-ab.py`: a headless Release core over stdin JSON lines, the fake Zoom engine via `COREVIDEO_ZOOM_ENGINE_PATH`, a fresh `COREVIDEO_APP_DATA_DIR`, and `COREVIDEO_GRAPHICS_PACKS_DIR` set to the repo packs.
- Create: `scripts/qa/pack-motion-reel.ps1` (real WinUI app via the control API at `127.0.0.1:8011`, isolated app data with a prepared show holding each pack's lower third, Tile names, Q&A and crawl rows; it toggles rows and records Program)
- Create: `docs/qa/pack-motion-ab-2026-12.md`

- [ ] **Step 1: Build** the Release core and the fake engine:
  `cmake --build native\build-dev --config Release --target corevideo-native corevideo-zoom-engine-fake` (inside VsDevCmd). Record the bytes and SHA-256 of `corevideo-native.exe`; confirm it imports `VCRUNTIME140.dll`, not `VCRUNTIME140D`.
- [ ] **Step 2: Performance A/B.** The worst case is §6.6:
  - a lower third and a Q&A both entering with focus pull on 1–2 text runs each;
  - a 16-up Tiles wall with Tile names entering;
  - 8 fake participants at 1080p60, a 3-frame Program buffer, a Program recording.
  Run A (origin/main core, same packs at their v1 motion) vs B (this branch), each at 1080p60 and at 4K30, with 20 show/hide cycles per run. Pass: render mean and p95 within 10 % of A, **0 underruns** and 0 missed output deadlines in B. Report n, hardware and failures as `docs/qa/smart-move-ab-2026-12.md` does. A failure is fixed in the pipeline, never by removing focus pull (§5).
- [ ] **Step 3: Demo reel.** Run `pack-motion-reel.ps1` to produce one MP4 per pack: lower third, Tile names 2-up and 9-up, Q&A and crawl, each in and out on Program. Write the paths in the QA doc. Then check every frame of the recordings with `scripts/qa/recording-pixel-verdict.py`: none dropped or duplicated.
- [ ] **Step 4: Tune.** Per-pack numbers change only in the generator `motion` blocks. Re-run Task 12's tests and regenerate after any change.
- [ ] **Step 5: Docs.** The QA doc (hardware, binary hash, n, tables, unverified items such as Mac performance). Link it from `backdrop-blur.md` "measured GPU cost".
- [ ] **Step 6: Commit.** `test(qa): pack motion reel and performance A/B (#1420)`. Then hand the reel to the owner for review (spec §7.6). The plan ends at a PR from `feat/pack-motion-style`; there is no release.
