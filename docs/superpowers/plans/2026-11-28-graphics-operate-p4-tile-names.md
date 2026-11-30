# Graphics Operate P4: Smart tile names Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** One action, Show on the Tile names row, puts a designed name plate on every named person in Program's current multi-up scene. Plates follow each person when tiles move, join or leave. They use a compact style in small tiles and drop out in tiny ones, never land on screen shares, clips or empty tiles, and stay armed on a one-up until the next multi-up cut. Names come from Sources first and Zoom second. Renames of plates on air wait for Update. Junk names are flagged, with a one-click Fix name. All seven packs gain a tile-name template and a compact variant. "Name each tile" and OHG `setNameplates` are moved onto this feature.

**Architecture:**
- **N ordinary instances, one group (spec 4).** Each eligible person gets one plate instance with the existing per-source id (`playlist-<rowId>-<sha256(sourceId)[:12]>`). Each plate has `slot:"tile-names"`, `slotGroup` = row id, a source `binding`, and a new `tile` object that names its compact template. The P2 group rules (a group replaces another group; Lower third and Full screen suspend it) and the P3 tie rules (members of one group never interact) already serve a group. The cap rises from 8 instances to 32.
- **The core decides where, every frame.** `GraphicsInstances::append` finds the bound person's video layer in the plan being built and decides:
  - multi-up or not;
  - full, compact or none, from the tile's size;
  - where the plate sits inside the tile, using the plate's anchor.

  A new non-const `observeTiles(plan)`, called once per Program render tick, records tile presence. A plate whose tile appears or disappears fades in or out over 200 ms, and its Program revision is untouched. On a Tiles wall, the existing `TilesPlanAnimation::applyLatest` moves plates with their tiles; plates move but are not resized. The shell never streams positions.
- **One command shows or hides the group atomically:** `graphics-group-trigger {slotGroup, action}`.
- **The shell decides who and what name.** A pure MediaCore resolver turns routed sources into plates:
  - only people: Zoom participants, plus cameras, NDI, SRT and RTMP sources that have a Sources name;
  - Sources name and title first, else the Zoom name, else no plate;
  - junk flags.

  `GraphicsPlayoutService` replaces the P2 stub. It creates plates, shows and hides the group, keeps plates in step with roster and name changes, and applies the Update rule. A plate's text is changed directly only while that plate is not drawn, and the core enforces that.

**Tech Stack:** C++20 native core (vendored gtest, `native/tests`), Python pack generator (`scripts/graphics/generate-style-packs.py`), C# / .NET 9, WinUI 3, xUnit (MediaCore.Tests, Control.Tests, WinUI.Tests), WinUI probes (`scripts/test-studio-layout.ps1`), TypeScript Companion module, contract generator (`npm run contract:generate|check`).

**Spec:** `docs/superpowers/specs/2026-11-28-graphics-operate-design.md`, sections 6.4 (binding), 2, 3, 6.1 (grouped chip), 6.2 (Tile names slot), 6.3 (ties), 6.6 (Source menu: Fix name, Show/Hide tile name), 7 P4 and 8. Execution: `docs/superpowers/plans/2026-11-28-graphics-operate-execution.md`, slices 4.1–4.4.

**Depends on:**
- **P2,** merged. Consumed:
  - core: `GraphicsSlot::TileNames`, `slotGroup`, `claimSlot`, `suspend`/`restore`, `graphicsSlotsInteract`;
  - shell: `GraphicsTileNamesStub` (removed here), `GraphicsTileNamesMigration`, `GraphicsSlots.Interact`, `GraphicsRowThumbnails`, `TileNamesMigrated`.
- **P3 core (Tasks 1–4),** merged and settled. Consumed: `planCut`, `observeProgramScene`, `tiePreview_`, `followScene` preparation.
- **P3 shell Tasks 5–6,** merged. Consumed: `GraphicsSceneTieRules.Refusal/Wire/SameWire`, `AddTieFields`, `SyncTies`, `ArmTiedRowsAsync`, `GraphicsStripItem.WithScene/Stays`.
- **Phase C does not start until P3 Tasks 7–9 have merged** (they touch `GraphicsPlayoutControl` and layouts). Phases A and B can start now.
- **P6,** merged. Consumed: `SourceMenuBuilder`, `SourceMenuContext`, `GraphicsMenuItem`, `ContextMenuDispatcher`.
- **Pre-flight** (record the output in each task report):
  `git log --oneline -1; grep -n "instances_.size() >= 8" native/src/graphics/GraphicsInstances.cpp; grep -n "kNativeMediaCoreCommandTypes\|kCoreRequestTypes" native/src/core/Protocol.h; grep -n "Refusal\|TileNames" native-shell/CoreVideoPro.MediaCore/Services/GraphicsSceneTieRules.cs; grep -n "ArmTiedRowsAsync\|AddTieFields" native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService*.cs`.
  Use the array sizes as printed; each new command raises them by one.

## Global Constraints

- **Wire (core, exact):**
  - `graphics-instance-create` and `graphics-instance-update` gain `tile`, an object `{"compactTemplateId": string, "compactTemplateVersion": number}`, or `null`:
    - valid only with an effective `slot:"tile-names"` and a non-null `binding`;
    - the compact template must resolve in the catalog with family `lower-third`.

    Anything else is refused with `invalid-tile-binding`. On update, `tile` is content: it travels with fields and bumps the revision, like `templateVersion`.
  - `graphics-instance-update` gains `whileUndrawn` (bool, only with `target:"program"`). When it is true and the plate is drawn or fading, the update is refused with `graphics-plate-drawn`.
  - New command `graphics-group-trigger {slotGroup, action}`, where `action` is `"show"` or `"hide"`:
    - it applies `show()` or the trigger-hide path to every instance whose `slotGroup` matches, in rack order, within one `apply`;
    - it answers `graphics-group-triggered` with `{"shown": [], "hidden": [], "refused": {id: reason}}` on the result;
    - an empty group gets `graphics-group-empty`; a bad shape gets `invalid-group-trigger`.
  - Catalog rows gain `"tileName": "full" | "compact"` when the template document's `metadata.tileName` says so. Otherwise the key is absent.
- **Snapshot (per instance):** `"tile"` is `null`, or `{"compactTemplateId", "compactTemplateVersion", "state", "variant", "drawn"}`.
  - `state` is one of: `shown`, `not-in-scene`, `one-up`, `too-small`, `not-bound`.
  - `variant` is `full`, `compact` or `""`.
  - `drawn` (bool) is true while the plate is visible or fading.
  - It is published only when one of these changes, never every frame.
- **Capacities (core):**
  - instances 32 (`kMaxGraphicsInstances`);
  - distinct revision content keys 96;
  - total template nodes 1024;
  - `GraphicsResourceBudget` resident count 96. The GPU limit stays 256 MB.
- **Geometry (core, 1080-line reference px, exact):**
  - `kTileNameCompactBelowPx = 180`;
  - `kTileNameHardMinimumPx = 90`;
  - `kTileNameMinInsetPx = 16`;
  - `kTileNameBackgroundShare = 0.95` (a video layer covering at least this share of the canvas is not a tile);
  - `kTileNameFadeMs = 200`.
  - **Multi-up:** at least 2 *tiles*. A tile is a visible video layer that has no overlay content and no fill colour, has opacity above 0, has a `participantId` or `mediaAssetId`, has a height of at least 90 px, and covers less than 0.95 of the canvas.
  - A plate rides only a tile of kind `participant-video` whose `participantId` equals `GraphicsSourceCatalog::frameId(binding.sourceId)`.
- **Variant choice:**
  - **full** when the tile height is at least 180 and the full plate width plus 2 × inset is no more than the tile width;
  - else **compact** when the tile height is at least 90 and the compact width plus 2 × inset is no more than the tile width;
  - else none, with `too-small`.
  - The inset is `max(kTileNameMinInsetPx, |placement.x|, |placement.y| on its axis, tilesNameInsetPx(0, decoration.borderWidth, decoration.radius))`.
- **Pack templates:**
  - `<pack>-tile-name`: family `lower-third`, `metadata.tileName:"full"`, bounds no larger than 560 × 96, fields `name` (required, bindable, maxLength 128) and `title` (optional).
  - `<pack>-tile-name-compact`: `metadata.tileName:"compact"`, bounds no larger than 400 × 56, field `name` only.
  - Both use `defaultPlacement` `lower-left` x=16 y=-16, unless a pack's look centres (worship-grace: `lower-center` x=0 y=-16).
- **Shell plate rules:**
  - at most 16 plates per Tile names row (`GraphicsTileNames.MaxPlates`);
  - candidates are the routed people: assigned Show Input slots whose kind is a person kind (`ZoomParticipant`, `UvcWebcam`, `Blackmagic`, `Aja`, `Ndi`, `SrtIngest`, `RtmpIngest`), plus Fixed-route Zoom participants in the Program and Preview scenes, deduplicated by source id and ordered by slot number;
  - Zoom participants need a Sources name or a non-empty Zoom name; every other person kind needs a Sources name;
  - `Screen`, `Media` and `Browser` never qualify.
- **Junk flags (wire strings, shell):**
  - `device-name`: `(?i)\b(iphone|ipad|android|galaxy|pixel|samsung|macbook|laptop)\b`, or `^DESKTOP-[A-Z0-9]+$`;
  - `generic-name`: `(?i)^(zoom user|guest|user|unknown|participant)( \d+)?$`;
  - `emoji-only`: no letter or digit rune;
  - `email`: `[^@\s]+@[^@\s]+\.[A-Za-z]{2,}`;
  - `too-long`: more than 40 text elements.
- **API ids never renamed.**
  - New control ids: `graphics.tileNames.fixName(sourceId, name)` and `graphics.tileNames.person.set(rowId, sourceId, shown)`.
  - New gateway action: `graphics.group.trigger`.
  - New OSC/Companion row flag: `armed`.
  - `scene.tiles.names.set` keeps its id and now toggles the Tile names tie on the Preview scene.
- **Words (UI only):**
  - "Tile names · {n} people";
  - "Tile names · armed (no multi-up scene)";
  - origins: "from Sources", "from Zoom";
  - "tile too small", "not in this scene", "no name";
  - "Fix name…", "Show tile name", "Hide tile name";
  - the flag words: "Looks like a device name", "Generic Zoom name", "No letters", "An email address", "Over 40 characters";
  - "Choose a tile name style".
- **No Program change without an explicit action:**
  - name edits reach a drawn plate only through Update;
  - `whileUndrawn` updates are refused by the core once the plate is drawn;
  - the migrations never touch Program;
  - arming creates hidden instances only.
- **Operator presses are never delayed by cosmetic work.** Group Show and Hide are single operator-lane commands. Name, roster and thumbnail syncs run off the press path, and the thumbnail lane stays separate (P2 ruling). Snapshot growth is measured (Task 1).
- **No output tolerance change.** Raster parity fixtures only gain new entries. The Windows reference shows zero diff apart from the new fixtures.
- **Mac/Linux compile safety:**
  - `GraphicsTileNames.h` and `GraphicsInstancesTileNames.cpp` use the standard library only, with no Windows types and no `std::format`;
  - edits to `Interfaces.h`, `TilesPlanAnimation.h` and `TilesNameLine.h` stay header-portable;
  - the Metal compositor is not changed (plates move, never resize, so no new compositor field).

  The new `.cpp` joins the single `corevideo_native` source list. There is no local GCC check (P2 ledger), so the reviewer checks portability by reading.
- **Mac goldens are owner-Mac work after merge.** No task here requires a Mac. Task 5 lists the new fixtures for the owner.
- **Build and gate (every task's report attaches the rows it touched):**
  - native only with `npm run build:native-dev` (Release); the core exe stays under 5 MB;
  - `native/build-dev/corevideo-native-tests.exe` with 0 failed;
  - `dotnet test` on MediaCore.Tests, Control.Tests and WinUI.Tests with 0 failed;
  - `npm run contract:check` clean (revert EOL-only diffs);
  - `npm test && npm run lint && npm run build` in `companion-module-corevideopro`;
  - `npm test -w show-engine`;
  - `npm run test:scripts`;
  - `scripts/test-studio-layout.ps1`, all PASS with screenshots.
- **Probes isolate prefs** (`COREVIDEO_GRAPHICS_DOCUMENT_PATH` and the profile env the probes already set). Never touch the owner's running CoreVideo. On a memory kill, clean up your own orphaned processes and retry at most 3 times.

## Rulings made by this plan (the owner can overturn)

1. **Compact also when the full plate is too wide.** The spec's 180 px height rule alone would give a 1080p 16-up (tiles about 260 px tall) full plates, which contradicts acceptance "a 16-up uses compact plates". The width-fit rule makes 12-up and 16-up compact and keeps 9-up full. *Cost if wrong:* 12-up shows compact plates.
2. **Joins, leaves and one-up to multi-up cuts fade (200 ms); only Show and Hide play the pack's entrance and exit.** Tile presence must never end Program presence, so it needs its own clock. *Cost if wrong:* a later slice drives the template motion on joins.
3. **Plates move with an animating Tiles wall but do not resize.** Resizing a prepared raster mid-flight means a new compositor field on D3D11 *and* Metal, and the Mac cannot be built here. For up to one wall animation, a plate can overhang a tile that is growing in; the plate is faded by the tile's alpha at the time. *Cost if wrong:* a compositor slice later.
4. **Multi-up means at least 2 non-background video tiles of 90 px or more,** and plates go only on person tiles among them. So speaker + slides gets a plate on the speaker; a full-frame host with a small picture-in-picture is a one-up. *Cost if wrong:* a host with a large picture-in-picture guest gets no plates.
5. **Armed is not on Program.**
   - Tally, Companion `onProgram` and the ON AIR count read *drawn* plates.
   - Armed (group up, nothing drawn) is a separate rail state and Companion flag `armed`.
   - A toggle treats armed as up, so a press hides it.

   *Cost if wrong:* one more OSC address.
6. **Undrawn plates take renames directly** (`target:"program"`, `whileUndrawn:true`, guarded by the core). Without this, an armed plate would appear on the next cut with a stale name. Drawn plates wait for Update. *Cost if wrong:* none visible; Program content of an invisible plate changes.
7. **With the Zoom fallback the title is empty;** Zoom role labels ("Host") are never plate titles. *Cost if wrong:* the operator types a title in Sources.
8. **P2 revisit: a layout holding a Lower third row and Tile names stays refused while "Lower third hides tile names" is on.** The core already refuses interacting pairs whole (P2 Task 4 ruling). P4 replaces the vague refusal with: "This layout puts a lower third and tile names up together while 'Lower third hides tile names' is on. Remove one, or turn that off." *Cost if wrong:* a core layout rule to present Tile names suspended.
9. **Plate style is the row's template's pack pair.**
   - The row stores only the full template.
   - The compact one is `<pack>-tile-name-compact` from the same pack.
   - A row whose template is not a tile-name template (P2 migration copied a Guest template) shows "Choose a tile name style", and meanwhile uses its pack's pair, or `minimal-line`'s when the template has no pack.

   *Cost if wrong:* one more persisted field later.
10. **"Name each tile" → tie.**
    - Each scene with the option on becomes an "Only in" tie of the Tile names row. The row is created if missing, using the pack used by most playlist rows, else `minimal-line`.
    - If the row is already "All except", that scene is logged and skipped.
    - The option is then off, the migration runs once (flag `NameEachTileMigrated`), and the backup follows the P2 I3 pattern.
    - The core's legacy `tile-name:` emission stays in code but is unreachable from the shell (documented retired); deleting it is not needed for the feature.

    *Cost if wrong:* dead core code until a cleanup PR.
11. **OHG `setNameplates`** writes the Sources name (as today) **and** the Sources title from `location`, so plates carry the location line. It obeys the same Update rule; there is no special path. `NameplateLocationNote` is removed. *Cost if wrong:* after a look change the operator presses Update for plates already on air.
12. **Burned-in names, best effort.** Raw SDK feeds carry no Zoom name overlays. A one-time rail warning appears when Tile names Show while Program routes a `Screen` source whose name contains "Zoom". *Cost if wrong:* other burned-in cases go unwarned.
13. **Per-person exclusion is persisted** (`HiddenSourceIds` on the Tile names row) and driven by "Hide tile name" (Source menu, expander, control API). It hides that one plate with its own exit. *Cost if wrong:* one more row field.

## Review Focus

1. **Roster churn while plates are up:** a guest leaves, rejoins with a new source generation, or another guest takes their slot. The plate fades out, the stale binding never draws on the new person, and the new person gets their own plate (Task 4 core, Task 7 shell).
2. **The same person in two tiles** (a route plus a Tiles member, or a duplicate route): one plate, on the larger tile (Task 3).
3. **A participant's screen share next to their camera:** the plate is on the camera layer only. A share-only layout is not multi-up for that person (Task 3).
4. **Mid-transition and cold-media frames:** plates never double. During a fade they ride the highest-opacity layer of their person (Task 3).
5. **Odd names:** emoji, right-to-left text, 200 characters, whitespace only, a Sources name cleared back to the Zoom name, both names empty. The resolver gives the right origin or "no name", and nothing invented airs (Task 6).

---

## Phase A: core (slice 4.1, opus)

### Task 1: Raise the instance cap, budget-checked

**Files:**
- Modify: `native/src/graphics/GraphicsInstances.h`: add `inline constexpr std::size_t kMaxGraphicsInstances = 32, kMaxRevisionKeys = 96, kMaxTemplateNodes = 1024;` in `corevideo::graphics`.
- Modify: `native/src/graphics/GraphicsInstances.cpp`:
  - `:651` becomes `instances_.size() >= kMaxGraphicsInstances`;
  - `revisionCapacity` (`:338`) uses `kMaxRevisionKeys`;
  - `nodeCapacity` (`:358`) uses `kMaxTemplateNodes`.
- Modify: `native/src/graphics/GraphicsResourceBudget.h:79`: the default `residentCount` becomes 96.
- Test: `native/tests/GraphicsTileNamesTest.cpp` (new). Add it to `corevideo-native-tests` and `corevideo-graphics-tests` next to `GraphicsSceneTiesTest.cpp` in `native/CMakeLists.txt`. Copy the helpers `requestFor`, `readyFor`, `rowFor` and `rev` from `GraphicsSceneTiesTest.cpp`.

**Interfaces:**
- Produces: the three constants. Later tasks and the docs quote them.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsTileNames.ThirtyTwoInstancesAreAcceptedAndTheThirtyThirdIsRefused`: 32 creates (`compact-solid`, distinct `name`) answer `created-hidden`; the 33rd answers `instance-capacity`.
  - `GraphicsTileNames.SixteenPlatesAndSixteenGraphicsFitTheRevisionAndNodeCaps`: 16 creates of the heaviest shipped lower-third pack template, plus 16 of `compact-solid`, are all accepted. Each then gets a field update (draft differs from Program) and all are accepted.
  - `GraphicsTileNames.PlateRastersFitTheGpuBudget`: `graphics::overlayAdmissionBytes(template, w, h)` is summed for 16 × the largest full and 16 × the largest compact tile-name template at 1920×1080 (from Task 5's packs; until then, the pack lower-third with the biggest bounds). The sum is at most `64ull*1024*1024`.
  - `GraphicsTileNames.SnapshotGrowsLinearlyWithInstances`:
    - measure `snapshot().stringify().size()` with 8 instances (S8) and with 32 (S32);
    - `EXPECT_LE(S32, S8 * 9 / 2)`;
    - print both sizes and the time of 100 `stringify()` calls, and copy them into the task report;
    - if S32 is over 256 KiB, stop and report: that is a coordinator decision (operator-lane latency, P2 Task 12 lesson).
- [ ] **Step 2: Build and run, see them fail:**
  - `npm run build:native-dev`
  - `native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsTileNames.*`
  - Expected: the 9th create is refused (`instance-capacity`).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus the full suite (0 failed) and the core size check: `powershell -c "(Get-Item native/build-dev/corevideo-native.exe).Length -lt 5MB"` → `True`.
- [ ] **Step 5: Commit:** `"Core graphics: 32 instances, 96 revision keys, 1024 nodes, 96 residents, budget-checked for 16 tile plates (P4)"`

### Task 2: The `tile` binding, the compact revision, `tileName` in the catalog

**Files:**
- Create: `native/src/graphics/GraphicsTileNames.h` (header-only; the Task 3 geometry also lives here).
- Modify: `native/src/graphics/GraphicsInstances.h`:
  - `Revision` gains `std::shared_ptr<const Revision> compact;`.
  - `Instance` gains `std::optional<GraphicsTileBinding> tile;`, `std::shared_ptr<const GraphicsPreparedResource> draftCompactResource, cueCompactResource, programCompactResource;`. Task 4 adds the tile state.
- Modify: `native/src/graphics/GraphicsInstances.cpp`:
  - `actionKeys` (`:403-404`): add `tile` to create and update, and `whileUndrawn` to update.
  - Value loop: `tile` must be an object or null, otherwise `invalid-tile-binding`.
  - Create and content update build `revision.compact` with `buildCompactRevision`.
  - `revisionCapacity` and `nodeCapacity` count the compact revisions.
  - `hashRevision` covers both, so a compact template change is a content change.
  - The preparation candidates in `append()` (`:973-1002`) add a `"compact:"`-prefixed candidate for every prepared revision that has a `compact`.
  - The readiness bookkeeping (`readyRevision`, the `observe(ProgramFrame)` preparation facts) treats a plate revision as ready only when both resources are prepared.
- Modify: `native/src/graphics/GraphicsTemplateRegistry.cpp:149`: publish `tileName` from `document.metadata.tileName` when it is `"full"` or `"compact"`.
- Test: `native/tests/GraphicsTileNamesTest.cpp`.

**Interfaces:**
- `struct GraphicsTileBinding { std::string compactTemplateId; int compactTemplateVersion = 0; };`
- `inline std::string readGraphicsTileBinding(const rpc::Json& body, GraphicsSlot effectiveSlot, bool hasBinding, std::optional<GraphicsTileBinding>& out);` returns `""` or `"invalid-tile-binding"`.
- `std::string GraphicsInstances::buildCompactRevision(const Revision& full, const GraphicsTileBinding&, Revision& out) const;` seeds from the compact template (`seedRevision`), then copies `templateFields` (only the field ids the compact template declares), `palette`, `binding`, `sourceId`, `speed` and the animations. It returns `""` or the seed refusal (`template-not-found`, `template-family`).
- Snapshot: per-instance `tile` as in Global Constraints, with `state:"not-bound"`, `variant:""` and `drawn:false` until Task 4.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsTileNames.TileBindingNeedsTheTileNamesSlotAndASource`. Each of these answers `invalid-tile-binding`:
    - `tile` with `slot:"lower-third"`;
    - `tile` without `binding`;
    - `tile:{compactTemplateId:""}`;
    - a non-object `tile`.
  - `GraphicsTileNames.CompactTemplateMustResolveAsALowerThird`: a `bug` family compact template is refused.
  - `GraphicsTileNames.PlateCarriesItsCompactRevisionAndBothArePrepared`: a plate with fields `{name:"Ada", title:"Host"}`.
    - `append(plan,false)` lists the two candidates `graphics:<id>` and `compact:graphics:<id>` (by `layerId` prefix);
    - the compact candidate's fields hold `name` only;
    - before the compact resource is ready, `rowFor(id).readyRevision == 0`; after both, it equals the revision.
  - `GraphicsTileNames.FieldUpdateRebuildsTheCompactRevision`: an update of `name` → the compact revision's content hash changes.
  - `GraphicsTileNames.CatalogPublishesTileNameFromMetadata`: install a manifest with `metadata.tileName:"compact"` → its catalog row has `tileName == "compact"`; a plain template has no `tileName` key.
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus the full suite. `GraphicsInstances.*`, `GraphicsSlots.*` and `GraphicsSceneTies.*` are unchanged.
- [ ] **Step 5: Commit:** `"Core tile plates: tile binding, compact revision prepared beside the full one, tileName in the catalog (P4)"`

### Task 3: Per-frame placement in the tile, multi-up, size thresholds, following the Tiles wall

**Files:**
- Modify: `native/src/graphics/GraphicsTileNames.h`: the constants and pure functions below.
- Modify: `native/src/graphics/GraphicsInstances.cpp`, in `append()`:
  - for an instance with `tile`, the binding gate (`:1021-1033`) accepts only `participant-video` layers;
  - placement replaces `layer()`'s rect with `placeTileName`;
  - the compact resource is chosen when `variant == compact`;
  - the layer gets `graphicsTileLayerId`;
  - the Preview pass uses the same resolution against the Preview plan, with no fade.
- Modify: `native/src/modules/Interfaces.h` (`CompositorRenderPlanLayer`, near `:635`): `std::string graphicsTileLayerId; // P4: the tile layer a plate rides`.
- Modify: `native/src/compositor/TilesNameLine.h`: add `followTilePlate`.
- Modify: `native/src/compositor/TilesPlanAnimation.h`, `applyLatest` (`:66-90`): a layer with `graphicsTileLayerId` starting `"tile:"` follows the sampled tile with `followTilePlate`, and its `opacity *= alpha`.
- Test: `native/tests/GraphicsTileNamesTest.cpp`; `native/tests/TilesRenderPlanTest.cpp` (existing).

**Interfaces:**
- In `GraphicsTileNames.h` (namespace `corevideo::graphics`):
  - `struct TilePlateSize { double widthPx = 0, heightPx = 0; };` uses template bounds at 1080-line reference.
  - `enum class TileVariant { None, Full, Compact };`
  - `struct TilePlacement { TileVariant variant = TileVariant::None; modules::CompositorLayerRect rect{}; std::string state; };` where `state` is `shown` or `too-small`.
  - `bool isTileLayer(const modules::CompositorRenderPlanLayer&, double canvasAspect);`
  - `bool isMultiUp(const modules::CompositorRenderPlan&);` is true when at least 2 layers are tile layers.
  - `const modules::CompositorRenderPlanLayer* personTile(const modules::CompositorRenderPlan&, const std::string& frameId);` returns the largest-area `participant-video` tile layer with that `participantId`, preferring the highest opacity when areas tie within 1 %.
  - `TilePlacement placeTileName(const modules::CompositorLayerRect& tile, double canvasAspect, TilePlateSize full, TilePlateSize compact, const GraphicsPlacement& anchor, double decorationInsetPx);` applies the Global Constraints variant and inset rules. The plate rect is `widthPx/(1080*aspect)` by `heightPx/1080`, anchored at `anchor.anchor` inside the tile, and clipped by the tile's `clipRect` when the tile has one.
- In `TilesNameLine.h`: `inline LayerRect followTilePlate(const LayerRect& plate, const LayerRect& targetTile, const LayerRect& sampledTile, const std::string& anchor);` keeps the plate's offset from the anchored corner of the target tile, applied to the sampled tile. Width and height are unchanged (ruling 3).
- An `append()` state that is not `shown` draws nothing. The state itself is recorded in Task 4.

- [ ] **Step 1: Write failing tests** (all geometry at 1920×1080):
  - `GraphicsTileNames.FourUpGivesFullPlatesBottomLeftInsideEachTile`: a 960×540 tile, full 560×84, compact 400×44 → `Full`, and the rect's left edge is `tile.x + 16/1920`, its bottom `tile.y+tile.h - 16/1080`.
  - `GraphicsTileNames.SixteenUpUsesCompactBecauseTheFullPlateDoesNotFit`: 480×270 tile → `Compact` (ruling 1).
  - `GraphicsTileNames.NineUpKeepsFullPlates`: 640×360 → `Full`.
  - `GraphicsTileNames.ShortTileBelow180UsesCompact`: 900×170 → `Compact`.
  - `GraphicsTileNames.TileBelow90GetsNoPlate`: 300×89 → `None`, `too-small`.
  - `GraphicsTileNames.PackAnchorLowerCenterCentresThePlate`.
  - `GraphicsTileNames.DecorationRadiusWidensTheInset`: border 6, radius 40 → inset `max(16, 6 + 40*(1-1/sqrt2))`.
  - `GraphicsTileNames.OneUpIsNotMultiUp`: one full-canvas layer plus a 300×80 picture-in-picture → `false`.
  - `GraphicsTileNames.SpeakerPlusSlidesIsMultiUp`: a speaker layer (participant-video) and a slides layer (media) → `true`; only the speaker gets a plate.
  - `GraphicsTileNames.PlateNeverRidesAScreenShare` (Review Focus 3): the same `participantId` as kind `screen-share` and as `participant-video` → the plate is on the `participant-video` rect. With the share alone, no `graphics:` layer is drawn.
  - `GraphicsTileNames.SamePersonInTwoTilesGetsOnePlateOnTheLarger` (Review Focus 2): exactly one `graphics:<id>` layer, inside the larger rect.
  - `GraphicsTileNames.DuringAFadeThePlateRidesTheMostOpaqueLayer` (Review Focus 4): two layers of the person with equal area and opacities 0.3 and 0.7 → the plate is in the 0.7 one.
  - `GraphicsTileNames.PreviewPassPlacesCuedPlatesOnThePreviewScene`.
  - `TilesRenderPlan.PlateFollowsItsMemberWhileTheWallAnimates`: a wall member moves from x 0.0 to 0.5. After `applyLatest`, the plate's x moved by the sampled delta, its width is unchanged, and its opacity is multiplied by the tile's alpha.
- [ ] **Step 2: Run them and see them fail:** `--gtest_filter=GraphicsTileNames.*:TilesRenderPlan.PlateFollows*`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus the full suite. `TilesNameLine.*` and `TilesRenderPlan.*` are unchanged otherwise.
- [ ] **Step 5: Commit:** `"Core tile plates: placed in their person's tile every frame, multi-up and size thresholds, compact variant, follow the Tiles wall (P4)"`

### Task 4: Tile presence and fades, `graphics-group-trigger`, `whileUndrawn`, docs

**Files:**
- Create: `native/src/graphics/GraphicsInstancesTileNames.cpp` (member definitions). Add it to `corevideo_native` next to `GraphicsInstancesSceneTies.cpp` in `native/CMakeLists.txt`.
- Modify: `native/src/graphics/GraphicsInstances.h`:
  - public: `void observeTiles(const modules::CompositorRenderPlan& programPlan);`
  - `Instance` gains `struct TileState { std::string state = "not-bound"; TileVariant variant = TileVariant::None; bool present = false; double changedMs = -1e18; modules::CompositorLayerRect lastRect{}; TileVariant lastVariant = TileVariant::None; } tileState;`
- Modify: `native/src/graphics/GraphicsInstances.cpp`:
  - `append()` Program pass: alpha = `tileFadeAlpha(...)`. A plate whose tile is gone but is still fading draws at `lastRect` with `lastVariant`.
  - The `graphics-group-trigger` literal branch goes before the `instanceId` check (as `ContractParity` requires).
  - The `whileUndrawn` check in the update branch.
  - `publish()` emits `tile`.
- Modify: `native/src/core/MediaCore.cpp`: call `graphicsInstances_.observeTiles(renderPlan)` in the render tick immediately before `graphicsInstances_.observe(producedFrame)` (`:6254`), using the Program plan *after* the Tiles wall `advance` (`:6004`). Read `:5929-6260` to confirm the variable that holds the animated Program plan.
- Modify: `native/src/core/Protocol.h`: add `"graphics-group-trigger"` to `kNativeMediaCoreCommandTypes` and `kCoreRequestTypes` (size +1 each).
- Modify: `native/src/rpc/JsonRpcServer.cpp` (`:470`): `hasType(request, "graphics-group-trigger")` on the graphics route.
- Modify: `docs/reference/volt-native-instances.md`: a new "Tile plates (P4)" section after "Scene ties". It covers `tile`, the compact revision, placement and thresholds, multi-up, fades, `observeTiles`, `graphics-group-trigger`, `whileUndrawn`, the snapshot `tile`, and the capacities.
- Test: `GraphicsTileNamesTest.cpp`, `MediaCoreCommandTest.cpp`, `ContractParityTest.cpp` (unchanged; must pass).

**Interfaces:**
- `observeTiles(plan)`, for every instance with `tile`:
  - compute `state`:
    - `not-bound` when the binding is not contained;
    - `one-up` when `!isMultiUp(plan)`;
    - `not-in-scene` when `personTile` is null;
    - else `placeTileName(...).state`;
  - `present = state == "shown"`; on a change, set `changedMs = now`;
  - while present, store `lastRect` and `lastVariant`;
  - call `publish()` only when `state`, `variant` or `drawn` changed.
- `drawn` = Program revision set, not suspended, and (`present` or `now - changedMs < kTileNameFadeMs`).
- `static double tileFadeAlpha(bool present, double changedMs, double now);` ramps linearly from 0 to 1 over `kTileNameFadeMs` when present, and from 1 to 0 when not. An instance seen present before its Show has `changedMs` far in the past, so alpha is 1 and only the template entrance plays.
- `graphics-group-trigger`:
  - `show`: per member, the same path as `graphics-instance-trigger {action:"show"}` (draft). Not ready → `showPending`. A slot refusal goes into `refused`.
  - `hide`: the trigger-hide branch per member, including P3's `tieHiddenUntilEntry`.
  - It answers with the lists on the result object and the operation record.
- `whileUndrawn:true` with `target:"program"` is refused with `graphics-plate-drawn` when `drawn`. With `target != "program"` it is refused with `invalid-tile-binding`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsTileNames.PlateFadesInWhenItsPersonAppearsAndOutWhenTheyLeave`: the group is on air.
    - `observeTiles` with the person absent, then present at `now=0`: at `now=100` the alpha is 0.5; at 200 it is 1.
    - Then absent at `now=1000`: at 1100 the plate draws at `lastRect` with alpha 0.5; at 1200 there is no `graphics:` layer.
    - `rowFor(id).programRevision` is unchanged throughout.
  - `GraphicsTileNames.ShowWhileTheTileIsPresentPlaysOnlyTheEntrance`: alpha 1 at the first drawn frame.
  - `GraphicsTileNames.OneUpKeepsTheGroupArmedAndTheNextMultiUpCutShowsIt`: the group is shown on a one-up plan → `tile.state == "one-up"`, `drawn == false`, `visibility == "on-air"`. A multi-up plan → `shown`, `drawn == true`.
  - `GraphicsTileNames.RejoinWithANewGenerationNeverDrawsTheOldPlate` (Review Focus 1): after the source's generation changes, the plate is `not-bound` and draws nothing on the new person's layer.
  - `GraphicsTileNames.GroupTriggerShowsAndHidesEveryMemberAtomically`: 3 members are shown in one `apply`, `shown` lists all 3, and the next `append` draws 3 layers. `hide` → all 3 are `exiting`.
  - `GraphicsTileNames.GroupTriggerShapes`: an empty group → `graphics-group-empty`; `action:"cue"` → `invalid-group-trigger`.
  - `GraphicsTileNames.GroupShowReplacesAnotherGroupAndIsSuspendedByALowerThird`: P2 rules through the group command.
  - `GraphicsTileNames.WhileUndrawnUpdateIsRefusedOnceThePlateIsDrawn`: armed (one-up) → `target:"program"`, `whileUndrawn:true` is accepted and the Program revision changes. Drawn → `graphics-plate-drawn`.
  - `GraphicsTileNames.TileStateIsPublishedOnChangeOnly`: 10 identical `observeTiles` calls leave `snapshot()` unchanged (compare `stringify()`).
  - `MediaCoreCommand.TilePlatesFollowProgramThroughARealRenderTick`, built like the P3 `SceneLoadWithANewSceneIdIsACutForSceneTies` (`PreparingCompositor`): two routed participants in a two-up scene, a plate for each, then `graphics-group-trigger show` → after two renders, `observed->visible` holds both plate ids and `tile.state == "shown"`.
- [ ] **Step 2: Run them and see them fail:** `--gtest_filter=GraphicsTileNames.*:MediaCoreCommand.TilePlates*:ContractParity.*`.
- [ ] **Step 3: Implement,** and write the docs section.
- [ ] **Step 4: Run them and see them pass:**
  - the full suite (0 failed) and the size check;
  - the raster reference: `$env:COREVIDEO_WRITE_GRAPHICS_REFERENCE=(Get-Location).Path; native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsRasterReference.WriteWindowsReference; git diff --stat contracts/graphics-raster-reference.json` → no diff;
  - `npm run contract:check` clean (add the new type to any contract list it reports);
  - record "GCC check skipped: no toolchain".
- [ ] **Step 5: Commit:** `"Core tile plates: tile presence with fades, graphics-group-trigger, whileUndrawn, docs (P4)"`

## Phase B: pack templates (slice 4.2, sonnet)

### Task 5: Tile-name and compact templates in all seven packs, parity fixtures

**Files:**
- Modify: `scripts/graphics/generate-style-packs.py`. Each pack function (`news`, `sports`, `worship`, `corporate`, `esports`, `talk`, `minimal`) gains `tile-name` and `tile-name-compact` via `template(...)`, with `metadata['tileName']` set and the pack's own fonts, tokens and motion vocabulary. Each fits the Global Constraints bounds *after* `shadow_margin`. Each sets the placement given there.
- Regenerate: `native/resources/graphics-packs/*/pack.json` and `templates/tile-name*.json` (run the generator; never hand-edit the output).
- Modify: `native/tests/GraphicsStylePacksTest.cpp`.
- Modify: `native/tests/fixtures/graphics-parity/index.json`: 14 entries, `pack-<id>-tile-name` and `pack-<id>-tile-name-compact`, shaped like `pack-talk-studio-lower-third` with `"atlas": true` and the pack's default palette tokens.
- Regenerate: `contracts/graphics-raster-reference.json` (new fixtures only).
- Modify: `docs/reference/graphics-packs.md`: a "Tile name templates (P4)" paragraph covering bounds, `metadata.tileName`, the pair rule and Mac goldens.

**Interfaces:**
- Produces: template ids `<pack>-tile-name` and `<pack>-tile-name-compact`, version 1, for the 7 pack ids; catalog `tileName` (Task 2).

- [ ] **Step 1: Write failing tests** (`GraphicsStylePacksTest.cpp`):
  - `GraphicsStylePacks.EveryPackShipsATileNamePair`: per pack, exactly one template with `metadata.tileName == "full"` and one with `"compact"`. Their ids are `<pack>-tile-name` and `<pack>-tile-name-compact`, and both have family `lower-third`.
  - `GraphicsStylePacks.TileNameTemplatesFitTheirBounds`: full `bounds.width <= 560 && bounds.height <= 96`; compact `<= 400 && <= 56`.
  - `GraphicsStylePacks.TileNameFieldsAreNameAndOptionalTitle`: full = `{name (required, bindable, maxLength 128), title (optional)}`; compact = `{name}`.
  - The existing `ShippedPacksPassTheLint` and `EveryTemplateResolvesUnderEveryPaletteOfItsPack` cover the new files.
- [ ] **Step 2: Run them and see them fail:** `--gtest_filter=GraphicsStylePacks.*:GraphicsPack.*`.
- [ ] **Step 3: Implement:** edit the generator, run `python scripts/graphics/generate-style-packs.py`, and add the fixtures.
- [ ] **Step 4: Run them and see them pass:**
  - the full native suite;
  - regenerate the Windows reference: `git diff --stat contracts/graphics-raster-reference.json` shows only the 14 added entries; every existing entry is byte-identical;
  - `GraphicsTileNames.PlateRastersFitTheGpuBudget` (Task 1) still passes with the real templates.
- [ ] **Step 5: Commit:** `"Style packs: tile name and compact templates in all seven packs, parity fixtures and Windows reference (P4)"`
- **Owner-Mac (not a task):** regenerate `native/tests/golden/metal-graphics` for the 14 new fixtures on the owner's Mac after merge. Record this in the evidence file (Task 11).

## Phase C: shell (slices 4.3–4.4, sonnet; starts after P3 Tasks 7–9 merge)

### Task 6: Who gets a plate and what it says (pure resolver), row model

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNames.cs`.
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsPlaylist.cs`:
  - `GraphicsPlaylistRow` gains `[JsonIgnore(Condition = WhenWritingNull)] public IReadOnlyList<string>? HiddenSourceIds { get; init; }`, valid only on `TileNames` rows, with at most 64 ids, each 1–128 chars and unique;
  - `ValidTileNamesShape` is kept, plus that rule;
  - update the `TileNames` doc comment (no longer a stub).
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsSceneTieRules.cs`: drop the `TileNames` refusal, so both modes are allowed.
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/NativeGraphicsState.cs`:
  - `NativeGraphicsInstance` gains `NativeGraphicsTile? Tile`, with `record NativeGraphicsTile(string CompactTemplateId, int CompactTemplateVersion, string State, string Variant, bool Drawn)`;
  - `NativeGraphicsTemplate` gains `string TileName = ""`.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsTileNamesTests.cs` (new); `GraphicsSceneTiesModelTests.cs`; `NativeGraphicsStateTests.cs`.

**Interfaces:**
- `public sealed record GraphicsTileNameCandidate(string SourceId, int SlotNumber, bool IsPerson, bool NeedsSourcesName, string? SourcesName, string SourcesTitle, string? ZoomName);`
- `public sealed record GraphicsTileNamePlate(string SourceId, int SlotNumber, string Name, string Title, string Origin, IReadOnlyList<string> Flags);` where `Origin` is `"sources"` or `"zoom"`.
- `public sealed record GraphicsTileNameSkip(string SourceId, string Reason);` where `Reason` is `"no-name"`, `"hidden"` or `"over-limit"`.
- `public static class GraphicsTileNames`:
  - `const int MaxPlates = 16;`
  - the flag constants `DeviceName = "device-name"`, `GenericName = "generic-name"`, `EmojiOnly = "emoji-only"`, `Email = "email"`, `TooLong = "too-long"`.
  - `(IReadOnlyList<GraphicsTileNamePlate> Plates, IReadOnlyList<GraphicsTileNameSkip> Skipped) Resolve(IEnumerable<GraphicsTileNameCandidate> candidates, IReadOnlyCollection<string> hiddenSourceIds)`:
    - skip `!IsPerson`;
    - name = trimmed `SourcesName` when non-blank (origin sources, title = `SourcesTitle`); else, unless `NeedsSourcesName`, the trimmed `ZoomName` (origin zoom, title `""`, ruling 7); else skip with `no-name`;
    - hidden ids are skipped with `hidden`;
    - order by `SlotNumber` then `SourceId` (ordinal); plates beyond 16 get `over-limit`.
  - `IReadOnlyList<string> JunkFlags(string name)` applies the exact patterns in Global Constraints.
  - `string FlagText(string flag)` returns the Global Constraints words.
  - `(string Full, int FullVersion, string Compact, int CompactVersion, bool Chosen) Templates(GraphicsPlaylistRow row, IReadOnlyList<NativeGraphicsTemplate> catalog)` implements ruling 9. `Chosen` is false when the row's template is not a `tileName:"full"` template. It falls back to `minimal-line-tile-name`/`-compact`.
  - `GraphicsPlaylistEntry Entry(GraphicsPlaylistRow row, GraphicsTileNamePlate plate)` returns `new(row.Id, plate.SourceId, plate.Name, plate.Title) { SlotNumber = plate.SlotNumber }`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsTileNamesTests.SourcesNameWinsThenZoomThenNoPlate`.
  - `GraphicsTileNamesTests.CameraWithoutSourcesNameGetsNoPlate`: `NeedsSourcesName`, device name "Logitech BRIO" → `no-name`.
  - `GraphicsTileNamesTests.ScreenMediaAndBrowserNeverQualify`.
  - `GraphicsTileNamesTests.ZoomFallbackHasNoTitle` (ruling 7).
  - `GraphicsTileNamesTests.OddNamesResolveHonestly` (Review Focus 5):
    - `"  "` Sources plus Zoom `"Ana"` → zoom `"Ana"`;
    - both blank → `no-name`;
    - `"مريم"` → sources, no flags;
    - 200 chars → `too-long`;
    - `"🎉🎉"` → `emoji-only`.
  - `GraphicsTileNamesTests.JunkFlagsMatchTheSpecExamples`: `"iPhone"` → `device-name`; `"Zoom user"` → `generic-name`; `"ada@example.com"` → `email`; `"DESKTOP-4F2K9QZ"` → `device-name`; `"Ada Otieno"` → none.
  - `GraphicsTileNamesTests.SeventeenPeopleGiveSixteenPlatesAndOneOverLimit`.
  - `GraphicsTileNamesTests.HiddenSourceIsSkipped`.
  - `GraphicsTileNamesTests.TemplatesUseThePackPairAndFlagUnchosen` (ruling 9): a talk-studio lower-third row → `talk-studio-tile-name`/`-compact`, `Chosen == false`; a row on `news-signal-tile-name` → `Chosen == true`; a curated template → the `minimal-line` pair.
  - `GraphicsSceneTiesModelTests.TileNamesRowAcceptsOnlyAndExcept` (replaces the P3 refusal test).
  - `NativeGraphicsStateTests.ParsesTilePlateState`.
  - `GraphicsPlaylistTests.HiddenSourceIdsOnlyOnTileNames` (the existing row-validity test file; find it with `grep -l "ValidTileNamesShape\|TileNames" native-shell/CoreVideoPro.MediaCore.Tests`).
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter "FullyQualifiedName~GraphicsTileNames|FullyQualifiedName~GraphicsSceneTiesModel|FullyQualifiedName~NativeGraphicsState|FullyQualifiedName~GraphicsPlaylist"`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus all of MediaCore.Tests (0 failed).
- [ ] **Step 5: Commit:** `"Tile names resolver: people only, Sources then Zoom, junk flags, pack pair, hidden people (P4)"`

### Task 7: Playout: plates, group Show/Hide/Cue/toggle, roster and name sync, the Update rule

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.TileNames.cs` (partial).
- Delete: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesStub.cs`. Replace every `GraphicsTileNamesStub.Is/NotYet` site (`GraphicsPlayoutService.cs:284-370, 450, 458, 504`, `GraphicsRowThumbnails.cs:106`) with the routes below.
- Modify: `GraphicsPlayoutService.cs`:
  - `Ensure` (`:499`): a TileNames entry sends `slotGroup = row.Id` and `tile` on create and when the compact template changes, with the template from `GraphicsTileNames.Templates`;
  - the strip (`GraphicsStripState`) gains `IReadOnlyList<GraphicsStripItem> Armed` (plates with a Program revision, not held, `Tile.Drawn == false`);
  - `IsOnProgram` for a plate also requires `Tile.Drawn`.
- Modify: `GraphicsPlayoutService.Update.cs`: `AirEntries` includes plate entries, so `RowDirtyOnAir` and `UpdateRowOnAirAsync` cover drawn plates.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsCommandGateway.cs`: `Parameters` (`:124`) adds `tile` to create and update, `whileUndrawn` to update, and `["graphics.group.trigger"] = ["slotGroup", "action"]` as a library action (`:212`, no instance id).
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsPlayout.cs`:
  - `TileNameCandidates()` builds candidates from `ShowInputEditors` (kind → `IsPerson`/`NeedsSourcesName`), `_sourceDisplayNames` (Sources name only when set), `SourceLowerThirdText` (title) and `RoomVideoParticipants` (Zoom name);
  - `RefreshTileNames()` runs after `RefreshGuestEntries`, signature-gated like it, and calls `SyncTileNamesAsync` off the press path.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsPlayoutTileNamesTests.cs` (new), built on the existing fake invoke/observe harness used by `GraphicsPlayoutServiceTests`; `GraphicsCommandGatewayTests.cs`.

**Interfaces:**
- `public IReadOnlyList<GraphicsTileNamePlate> TilePlates { get; private set; }` and `TileSkipped`, set by `ObserveTileNames(IReadOnlyList<GraphicsTileNameCandidate>)`.
- `Task<NativeGraphicsOperationResult> ShowTileNamesAsync(string rowId, CancellationToken)`:
  - `Ensure` every plate (creating missing ones);
  - then one `graphics.group.trigger {slotGroup: rowId, action:"show"}`;
  - with no plates at all → `Refuse("Tile names: nobody on the show has a name yet. Fix names in the Tile names list.")`.
- `Task<NativeGraphicsOperationResult> HideTileNamesAsync(string rowId, CancellationToken)`: one `graphics.group.trigger hide`.
- `Task<NativeGraphicsOperationResult> CueTileNamesAsync(string rowId, CancellationToken)`: `Ensure`, then `graphics.instance.cue` per plate (`rideTake:true`).
- Toggle (`GraphicsPlayoutService.Toggle.cs`): for a TileNames row, "up" = `RowUp(rowId)` ∪ `Armed` of the row; up → Hide, else Show (ruling 5). The F-key, `graphics.row.toggle`, `graphics.playIn`/`playOut`/`toPreview` and the row menu all route here.
- `Task SyncTileNamesAsync(CancellationToken)`, serialized by the existing gate, for each TileNames row:
  - a new plate while the group is up (any member presented or armed) → `Ensure`, then `graphics.instance.trigger show` for that plate only;
  - a plate whose text changed:
    - drawn → `Ensure` (draft only; the row turns amber through `AirEntries`);
    - armed and undrawn → `graphics.instance.update {target:"program", whileUndrawn:true, fields}`; `graphics-plate-drawn` falls back to the draft path (ruling 6);
    - not presented → `Ensure` (draft);
  - a person no longer a candidate (left, unassigned, hidden): not presented → `graphics.instance.remove`; presented → hidden plates are hidden with `graphics.instance.trigger hide`; other ex-candidates are left to the core (not drawn) and removed after the group's next Hide;
  - a changed source generation → the existing `source-identity-changed` re-`Ensure` path rebinds.
- Guest rows: an on-air Guest plate whose Sources text changed is refreshed draft-only (the same rule); confirm the existing path or add it.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsPlayoutTileNamesTests.ShowCreatesOnePlatePerPersonAndSendsOneGroupTrigger`: 3 plates → 3 creates, each with `slot:"tile-names"`, `slotGroup:"tile-names"`, `binding`, and `tile.compactTemplateId == "talk-studio-tile-name-compact"`, then exactly one `graphics.group.trigger show`.
  - `GraphicsPlayoutTileNamesTests.HideIsOneGroupTrigger`.
  - `GraphicsPlayoutTileNamesTests.ToggleWhileArmedHides` (ruling 5).
  - `GraphicsPlayoutTileNamesTests.ArmedPlatesAreNotOnProgramForTally`: plates with a Program revision and `Tile.Drawn == false` → in `Armed`, not in `OnProgram`; `RowUp` plus `Armed` is non-empty.
  - `GraphicsPlayoutTileNamesTests.JoinerWhileUpGetsShownAlone`: a 4th candidate appears while the group is up → one create and one per-instance `trigger show`, and no group trigger.
  - `GraphicsPlayoutTileNamesTests.RenameOfADrawnPlateWaitsForUpdate`: the Zoom name changes on a drawn plate → a draft update only (no `target:"program"`), and `RowDirtyOnAir("tile-names") == true`. `UpdateRowOnAirAsync` → `target:"program"` for that plate.
  - `GraphicsPlayoutTileNamesTests.RenameOfAnArmedPlateGoesStraightToProgramGuarded` (ruling 6): the update body carries `whileUndrawn:true`; a reply of `graphics-plate-drawn` → a draft update follows.
  - `GraphicsPlayoutTileNamesTests.LeaverIsRemovedOnlyWhenNotPresented` (Review Focus 1).
  - `GraphicsPlayoutTileNamesTests.RejoinRebindsTheSamePlateId` (Review Focus 1): same source id, new generation → the same instance id, and the binding is updated.
  - `GraphicsPlayoutTileNamesTests.HiddenPersonPlateIsHiddenWithItsOwnExit`.
  - `GraphicsPlayoutTileNamesTests.NobodyNamedRefusesShowWithTheReason`.
  - `GraphicsPlayoutTileNamesTests.GuestPlateRenameWaitsForUpdateToo`.
  - `GraphicsCommandGatewayTests.GroupTriggerNeedsNoInstanceAndValidatesAction`.
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter "FullyQualifiedName~GraphicsPlayoutTileNames|FullyQualifiedName~GraphicsCommandGateway"`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus MediaCore.Tests and WinUI.Tests (0 failed). Fix the P2 tests that asserted `NotYet` refusals so they assert the new behaviour, and list each changed test in the report.
- [ ] **Step 5: Commit:** `"Tile names on air: one plate per person, group Show/Hide in one command, joiners, renames wait for Update, armed state (P4)"`

### Task 8: Layouts, scene ties, control API, OSC and Companion parity

**Files:**
- Modify: `GraphicsPlayoutService.cs` (layouts, `:284-389`):
  - `TileNamesOnly` refusal and `TileNamesNotYetNote` are deleted;
  - a layout's TileNames row stages one guarded cue per plate (`cueOwner` = the layout operation, as for other rows);
  - a layout with a Lower third row plus Tile names while `LowerThirdSuspendsTileNames` is on is refused before staging, with the ruling 8 text (`GraphicsOperateWords.LayoutLowerThirdWithTileNames`);
  - the P2 "Tile names stub + Full screen" exemption (`:324`) is removed; the normal interaction table applies.
- Modify: `GraphicsPlayoutService.SceneTies.cs`: `ArmTiedRowsAsync` arms a tied TileNames row as hidden plates for every current plate, with `AddTieFields` on each.
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs`: `graphics.tileNames.fixName(sourceId, name)` and `graphics.tileNames.person.set(rowId, sourceId, shown)`. Update the `scene.tiles.names.set` description to "Tie the Tile names row to the Preview scene (on) or untie it (off)."
- Modify: `native-shell/CoreVideoPro.Control/ControlState.cs`: `ControlGraphicsPlaylistRow` gains `bool Armed = false`, appended.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs`:
  - supported ids;
  - handlers: `fixName` → `SetSourceDisplayName`; `person.set` → save `HiddenSourceIds` and then `SyncTileNamesAsync`;
  - `ControlPlaylist()` fills `Armed`.
- Modify: `companion-module-corevideopro/src/graphicsPresets.ts`: `RowFlag` adds `'armed'`. The TileNames row toggle preset gets an `armed` feedback (dim red `TALLY_RED` at 50 % alpha, the module's existing colour helper).
- Contracts: `npm run contract:generate`.
- Modify: `GraphicsPlayoutService.TileNames.cs`: add the two pure helpers below. The control handlers call them, so the handlers stay one line each.
- Test:
  - `GraphicsPlayoutTileNamesTests.cs`;
  - `GraphicsTileNamesMigrationTests` (existing, unchanged);
  - `native-shell/CoreVideoPro.WinUI.Tests/StudioControlSurfaceCoverageTests.cs` (the new ids are supported and registered);
  - `companion-module-corevideopro/src/graphicsPresets.test.ts`.

**Interfaces:**
- `GraphicsOperateWords.LayoutLowerThirdWithTileNames = "This layout puts a lower third and tile names up together while 'Lower third hides tile names' is on. Remove one, or turn that off."`
- The control ids above. Refusals: "That playlist row is not a Tile names row.", "No source {id} on this show.", and "Name must be 1–128 characters."
- `public static string? FixNameRefusal(string sourceId, string name, Func<string, bool> sourceKnown)` returns null or one of the refusals.
- `public static (IReadOnlyList<GraphicsPlaylistRow>? Rows, string? Refusal) WithPersonShown(IReadOnlyList<GraphicsPlaylistRow> rows, string rowId, string sourceId, bool shown)` returns the rows with `HiddenSourceIds` edited (null when the list empties).
- `public static bool RowArmed(GraphicsStripState strip, string rowId)` feeds `ControlGraphicsPlaylistRow.Armed`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsPlayoutTileNamesTests.TileNamesOnlyLayoutCuesItsPlates`.
  - `GraphicsPlayoutTileNamesTests.MixedLayoutStagesPlatesWithoutTheOldNote`.
  - `GraphicsPlayoutTileNamesTests.LayoutWithLowerThirdAndTileNamesRefusedWithReasonWhileSwitchOn` and `...AllowedWhileSwitchOff` (ruling 8).
  - `GraphicsPlayoutTileNamesTests.TiedTileNamesRowArmsHiddenPlatesWithTies`: an Only `["interview"]` tie → each create carries `scope:"scene"`, `sceneIds:["interview"]`, `followScene:true`, and none is shown.
  - `StudioControlSurfaceCoverageTests` covers the two ids (the existing 1:1 coverage test fails until they are supported).
  - `GraphicsPlayoutTileNamesTests.FixNameRefusesBlankAndUnknownSources`.
  - `GraphicsPlayoutTileNamesTests.WithPersonShownEditsHiddenSourceIds`: hide adds the id; show removes it, and the list becomes null when empty; a non-TileNames row is refused.
  - `GraphicsPlayoutTileNamesTests.RowArmedReadsTheArmedStrip`.
  - `graphicsPresets.test.ts`: "tile names row has an armed feedback", "onProgram false while armed".
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement;** run `npm run contract:generate`.
- [ ] **Step 4: Run them and see them pass:** MediaCore, Control and WinUI tests, Companion `npm test && npm run lint && npm run build`, and `npm run contract:check`.
- [ ] **Step 5: Commit:** `"Tile names in layouts and scene ties; fixName and person controls; armed tally for Companion (P4)"`

### Task 9: Rail and Manage UI, Source menu, thumbnails, burned-in warning

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.TileNames.cs`:
  - the Manage template picker lists only `TileName == "full"` templates, grouped by pack, with "Choose a tile name style" when `!Chosen`;
  - the rail row expander lists people: name, origin ("from Sources" / "from Zoom"), flag chips with `FlagText`, tile state ("tile too small" / "not in this scene"; nothing when shown), **Fix name…** (a `ContentDialog` with a `TextBox` named `TileNameFixField`, prefilled, which calls `graphics.tileNames.fixName`), and **Hide tile name** / **Show tile name**;
  - skipped people appear with "no name" and Fix name…;
  - the expander's rows update in place by source id (no list rebuild on a snapshot tick: operator-stutter rule).
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.cs`:
  - the kind text (`:295`) becomes "Tile names";
  - the `_addTileNames` tooltip (`:92`) becomes "Add the Tile names row: one name plate per person in multi-up scenes.";
  - `:1067-1086` allows Edit design for the row's template.
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsOnAirStripControl.cs`: plates of one TileNames row render as one chip, "Tile names · {drawn count} people" (red), expandable to the per-person list with Hide on the chip (group Hide). An armed group renders "Tile names · armed (no multi-up scene)" with the red outline only. Chip keys are the row id, so a count change updates text in place.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsRowThumbnails.cs:106`:
  - a TileNames row thumbnails its full template with the first plate's name, else "Ada Otieno";
  - P2 parked Minor: a timed-out fetch keeps the previous picture and retries at the I5 backoff (1/4/16 s) instead of blanking.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/SourceMenuBuilder.cs`:
  - `SourceMenuContext` gains `bool TileNamesRow = false, bool TileNameHidden = false, string? TileNamesRowId = null`;
  - after Rename, add **Fix name (for tile names)…** → `local.source.fixTileName [SourceId]`, then **Hide tile name** / **Show tile name** → `graphics.tileNames.person.set [rowId, SourceId, shown]`;
  - both are disabled with "No Tile names row" when there is none, and with the no-source reason when there is no source;
  - update the class comment.
- Modify: `GraphicsOperateWords.cs`: the UI words in Global Constraints plus `BurnedInZoomNames = "This scene shows a Zoom window. If it shows Zoom's own names, turn them off in Zoom so names don't show twice."`
- Modify: `StudioViewModel.GraphicsPlayout.cs`: the one-time-per-session burned-in check on a successful Tile names Show (ruling 12), written to the rail footer through the P1 refusal/notice path (6 s).
- Modify: `native-shell/CoreVideoPro.WinUI/Services/GraphicsWorkspaceLayoutProbe.cs`: a Tile names check, using a synthetic state with 3 named plates, 1 flagged ("iPhone") and 1 too small. It requires the expander rows, the flag text, the Fix name button and the grouped chip text, and saves a screenshot at minimum rail width (300) and default (380).
- Test: `native-shell/CoreVideoPro.WinUI.Tests/SourceMenuBuilderTests.cs`, `GraphicsRowMenuBuilderTests.cs`, `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsRowThumbnailsTests.cs`, and a new `native-shell/CoreVideoPro.WinUI.Tests/GraphicsTileNamesChipTests.cs` (the pure helper below).

**Interfaces:**
- `internal static class GraphicsTileNamesChip { public static string Text(int drawn, bool armed); public static IReadOnlyList<GraphicsStripItem> Group(IReadOnlyList<GraphicsStripItem> items, Func<string, GraphicsPlaylistRow?> rowOf); }`. `Group` collapses a TileNames row's plates into its first item, carrying the count.

- [ ] **Step 1: Write failing tests:**
  - `SourceMenuBuilderTests.OrderIncludesTileNameItemsAfterRename` (replaces `OrderMatchesTheSpecWithoutTileNameItems`).
  - `SourceMenuBuilderTests.TileNameItemsDisabledWithoutATileNamesRow`.
  - `SourceMenuBuilderTests.NoSafetyViolations` (existing; must still pass: no item changes Program unlabelled).
  - `GraphicsTileNamesChipTests.FourDrawnPlatesReadFourPeople`, `ArmedReadsArmed`, `GroupCollapsesOneRowsPlates`.
  - `GraphicsRowThumbnailsTests.TileNamesRowThumbnailsItsTemplateWithTheFirstName`.
  - `GraphicsRowThumbnailsTests.TimedOutFetchKeepsThePreviousPictureAndBacksOff`.
  - `GraphicsRowMenuBuilderTests.TileNamesRowOffersShowHideAndEditDesign`.
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass:**
  - WinUI and MediaCore tests;
  - `scripts/test-studio-layout.ps1`, every check PASS, with the Tile names screenshots attached;
  - ui-quality pass on the screenshots: hierarchy, labels, contrast of flag chips on `StudioPanelBrush` (4.5:1), keyboard order through the expander (Fix name reachable by Tab, focus kept across a snapshot refresh). Anything not checked is recorded as unverified.
- [ ] **Step 5: Commit:** `"Tile names rail: people list with origin, flags, Fix name and per-person hide; grouped ON AIR chip; Source menu items; thumbnails (P4)"`

### Task 10: Migrate "Name each tile", `scene.tiles.names.set` toggles the tie, OHG nameplates

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/TileNamesSceneMigration.cs` (pure, like `GraphicsTileNamesMigration`).
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDocumentStore.cs`: `GraphicsShowDocument` gains `bool NameEachTileMigrated` (additive).
- Modify: `StudioViewModel.GraphicsPlayout.cs`: `MaybeMigrateNameEachTile()`, run once next to `MaybeMigrateTileNames()` with the same guards. It saves the playlist (ties) and the flag, turns `DynamicGallery.NameEachTile` off on the migrated scenes, persists the scenes, logs every line to `launch.log`, and shows its notice in Manage through `TileNamesMigrationNotice`.
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.Tiles.cs:153`: `SetTilesNames(bool)` now adds or removes the Preview scene in the Tile names row's Only ties, creating the row when absent (ruling 10). It never sets `NameEachTile`. `GalleryNameEachTile` reads "the Preview scene is in the Tile names row's Only ties".
- Modify: `native-shell/CoreVideoPro.WinUI/Services/OhgHostAdapter.cs`: `ApplySetNameplates` also calls `_facade.SetInputTitle(slot, location)`. Remove `NameplateLocationNote` and `_reportedNameplateLocationNote`.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioViewModelOhgFacade.cs` and `IOhgHostFacade`: `bool SetInputTitle(int slot, string title)` writes the source's Sources secondary line (the store `SourceLowerThirdText` reads); a blank title clears it.
- Modify: `docs/reference/tiles-composed-source.md`: the per-tile name line is retired; it is now the Tile names row (P4), and `scene.tiles.names.set` toggles the tie.
- Modify: `docs/reference/ohg-show-engine-host.md`: `setNameplates` writes the name and title (location), and Tile names draws them.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/TileNamesSceneMigrationTests.cs` (new); `OhgHostAdapterTests.cs` (existing).

**Interfaces:**
- `public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<string> MigratedSceneIds, IReadOnlyList<string> Log) TileNamesSceneMigration.Migrate(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<(string SceneId, string SceneName, bool NameEachTile)> scenes, Func<string> defaultTileNameTemplate)`:
  - no Tile names row → create `{Id:"tile-names" (suffix on clash), Kind: TileNames, Name:"Tile names", TemplateId: defaultTileNameTemplate()}` with version 1;
  - null ties → Only with the scenes; Only → add the missing ones; Except → log `"Scene '{name}': Name each tile could not become a tie because Tile names uses All except; set it in Manage."` and skip;
  - every migrated scene is logged as `"Scene '{name}': Name each tile became a Tile names tie."`.
- `defaultTileNameTemplate` = `<pack>-tile-name` of the pack used by most playlist rows (from the catalog's `pack`), else `minimal-line-tile-name`.
- `public static IReadOnlyList<GraphicsPlaylistRow> TileNamesSceneMigration.ToggleTie(IReadOnlyList<GraphicsPlaylistRow> rows, string sceneId, string sceneName, bool on, Func<string> defaultTileNameTemplate)`:
  - `SetTilesNames` calls it, then saves;
  - on: add the scene to the Only ties, creating the row (and Only ties) as in `Migrate`; an Except row has the scene removed from its except list instead;
  - off: remove the scene from the Only ties; ties become null when empty.
- `public static bool TileNamesSceneMigration.Tied(IReadOnlyList<GraphicsPlaylistRow> rows, string sceneId)` backs `GalleryNameEachTile`.

- [ ] **Step 1: Write failing tests:**
  - `TileNamesSceneMigrationTests.TwoNamedScenesBecomeOnlyTiesOnANewRow`.
  - `TileNamesSceneMigrationTests.ExistingOnlyRowGainsTheScene`.
  - `TileNamesSceneMigrationTests.ExceptRowIsLoggedAndSkipped`.
  - `TileNamesSceneMigrationTests.NothingToMigrateChangesNothing`.
  - `TileNamesSceneMigrationTests.PackMostUsedIsTheDefaultStyle`.
  - `OhgHostAdapterTests.SetNameplatesWritesNameAndLocationAsTitle`: the facade fake receives `SetInputDisplayName(1,"Ada")` and `SetInputTitle(1,"Nairobi")`, and no location note status is emitted.
  - `TileNamesSceneMigrationTests.ToggleTieOnAddsTheSceneAndOffRemovesIt`: on → the scene is in the Only ties; off → removed and the ties are null.
  - `TileNamesSceneMigrationTests.ToggleTieOnCreatesTheRowWhenMissing`.
  - `TileNamesSceneMigrationTests.ToggleTieOnAnExceptRowRemovesTheException`.
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement,** and update both docs.
- [ ] **Step 4: Run them and see them pass:** WinUI and MediaCore tests, and `npm test -w show-engine` (conformance must stay green: the engine side is unchanged).
- [ ] **Step 5: Commit:** `"Name each tile becomes a Tile names scene tie; scene.tiles.names.set toggles it; OHG nameplates carry the location as title (P4)"`

### Task 11: Docs, acceptance evidence, full gate (haiku)

**Files:**
- Modify: `docs/reference/graphics-playout.md`:
  - replace "## Tile names stub and layout Guest rows (P2 Task 8)" (`:1724`) with "## Smart tile names (P4)", covering the row, who gets a plate, the name source, junk flags and Fix name, armed, the Update rule, compact and too small, the group commands, layouts and ties, the Source menu items, and rulings 1–13 in one line each;
  - add the P4 lines to "## Acceptance" (`:1524`), each marked verified (with its evidence) or UNVERIFIED, as P2 did.
- Modify: `CHANGELOG.md`, `### Added`: replace the "Tile names row (stub)" bullet with "**Smart tile names.** …" (one paragraph in the existing voice).
- Modify: `CLAUDE.md`: in the `graphics-playout.md` row, append "**Smart tile names** (P4): one plate per named person in multi-up scenes, core-placed per frame, compact under 180 px or when the full plate does not fit, none under 90 px, Sources then Zoom names, renames on air wait for Update, `graphics-group-trigger`, 32-instance cap". Only that row changes (the "keep CLAUDE.md current" rule).
- Test: the full local gate. The evidence goes into the Acceptance section above and the task report.

- [ ] **Step 1: Run the full local gate** (every row in Global Constraints) on the integration tip with P4 merged, and paste the counts. The core exe size is under 5 MB.
- [ ] **Step 2: Headless evidence** (isolated profile, fake Zoom engine per `CLAUDE.md` "Synthetic meeting setup", restore the `*.realbak` engines afterwards):
  - assign 3 fake participants to Show Inputs, Take a 4-up scene, and call `graphics.row.toggle tile-names` over `127.0.0.1:8011`;
  - from `GET /snapshot`, record the 3 plate instances with `tile.state == "shown"` and `drawn == true`;
  - Take a one-up → `one-up` and `drawn == false`; Take the 4-up again → `shown`;
  - rename a fake participant through the control API → the row's `updatePending`, and Program text unchanged until `graphics.row.update`;
  - attach the Program preview PNGs.
- [ ] **Step 3: Record UNVERIFIED for owner acceptance:** every spec 7 P4 line that needs a real meeting (a real screen share in the 4-up, a tile swap with real guests, a real Zoom rename, a 16-up with real feeds), plus "Mac goldens for 14 tile-name fixtures: owner-Mac".
- [ ] **Step 4: Commit:** `"Smart tile names docs and acceptance evidence (P4)"`

## Lanes and order

- **Phase A** (Tasks 1→2→3→4, opus) runs in order now. Each task extends the same instance model.
- **Phase B** (Task 5, sonnet) can run in parallel with Tasks 3–4 once Task 2 merges. It needs only the catalog `tileName`; Task 1's budget test is re-run at its end.
- **Phase C** (Tasks 6→7→8→9→10, sonnet) starts when Phase A has merged and P3 Tasks 7–9 have merged. Task 10 can run in parallel with Task 9 (different files) after Task 8.
- **Task 11** (haiku) is last. At most two native builds run at once.

## Self-review notes (planner)

- Spec 6.4 coverage:
  - row type and slot: Tasks 6, 7;
  - who gets a plate: Tasks 3, 6;
  - name source: Task 6;
  - rename waits for Update: Task 7;
  - which scenes and one-up armed: Tasks 3, 4;
  - core per-frame placement: Task 3;
  - junk names and Fix name: Tasks 6, 9;
  - following people: Tasks 3, 4, 7;
  - placement and per-pack anchor: Tasks 3, 5;
  - tile size thresholds: Task 3;
  - packs and Mac goldens: Task 5;
  - burned-in names: Task 9;
  - slots interaction: P2, plus Task 8 ruling 8;
  - upgrade from Name each tile: Task 10;
  - OHG: Task 10.
- Spec 6.1 grouped chip: Task 9. Spec 6.6 Source menu items: Task 9. The P3 carry-over (Tile names ties): Tasks 6, 8. The P2 carry-overs (the Lower third + Tile names refusal revisit; the thumbnail timeout): Tasks 8, 9. The execution doc's cap raise: Task 1.
