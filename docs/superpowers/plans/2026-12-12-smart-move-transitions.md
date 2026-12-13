# Smart Move Take Transition Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A fifth Take transition, Smart move, that glides people present in both looks to their new boxes, slides people in or out through the nearest frame edge, crossfades everything else, and holds the new look's graphics entrances until the move settles.

**Architecture:** A pure, header-only planner (`compositor/SmartMove.h`, standard library + `modules/Interfaces.h`, shared with the Mac core) matches outgoing and incoming render-plan layers by identity through a rules table (Tiles first) and composes one frame at a given elapsed time on a normalised critically damped curve. `MediaCore::applyTakeTransition` calls it for `mode == "smart-move"` after a Clear phase that waits for exiting tied graphics; `GraphicsInstances` gains an entrance gate that holds tied entries, Take riders and layout rows until Settle. The shell adds the mode and a Smart-move-only time (default 500 ms) to the picker, the control API and the Mac footer.

**Tech Stack:** C++20 media core (`native/`), vendored gtest (`ASSERT_*` does not abort; no `GTEST_SKIP`), D3D11 / Metal compositors, WinUI 3 / .NET 9 shell, xUnit, SwiftUI Mac shell, Node contract check.

**Spec:** `docs/superpowers/specs/2026-12-12-smart-move-transitions-design.md`

## Global Constraints

- Wire mode string `smart-move`; operator label `Smart move`. Picker order: Cut, Fade, Dip, Wipe, Smart move.
- Smart move time (owner, 2026-12-12: its own setting): 300, 500, 750, 1000 ms; **default 500**; applies to Smart move only; Cut/Fade/Dip/Wipe keep the fixed 300 ms; kept for the session (not saved), like the mode. `durationMs` on `transport.transition.set` is accepted only with `smart-move` ("Transition time applies to Smart move only.").
- The "No question loaded" note is operator-only (rail note and status line); nothing is ever drawn on Program or Preview for it (owner: "don't show no questions loaded on program").
- Curve: `w = 6.6384 / T`; `s(t) = (1 - (1 + w t) e^(-w t)) / (1 - (1 + w T) e^(-w T))`, clamped to [0, 1]; `s(0) = 0`, `s(T) = 1` exactly.
- Clear phase cap `kSmartMoveMaxClearMs = 1200`; gate watchdog = clear cap + T + 250 ms; log tag `[take-smart-move]`.
- Order offsets and namespaces as today: `take-out:` (+0), `take-in:` (+100000). Moved and slid-in layers carry `take-in:<incoming layerId>`.
- Plan builders stay `const`; nothing advances during snapshot/prefetch builds. The program Tiles wall is not advanced while a Smart move composes.
- The cold-cut hold (#1418) runs first and is unchanged; FTB stays appended after the transition.
- Build native tests only with `cmake --build native\build-dev --config Release --target corevideo-native-tests` (CLAUDE.md: never without `--config Release`); run `native\build-dev\corevideo-native-tests.exe --gtest_filter=<filter>`.
- Managed tests: `dotnet test native-shell\CoreVideoPro.MediaCore.Tests\CoreVideoPro.MediaCore.Tests.csproj --filter <name>` and `dotnet test native-shell\CoreVideoPro.WinUI.Tests\CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --filter <name>`; contract: `npm run contract:check`.
- Do not touch OHG transition lists (`ShowConfigValidator.cs:12`, `StudioViewModelOhgFacade.cs:33`, `OhgSettingsViewModel.cs:195`); phase A removes OHG.
- Every behaviour change updates its reference doc in the same task (CLAUDE.md "Keep docs current").
- The plan ends at a PR from branch `feat/smart-move-transition`; no release.

## Review Focus

1. **The first frame after Settle.** Expect every moved tile at exactly its incoming box and opacity, and no wall tile fading in from 0 afterwards (the wall's animator must not have adopted an empty set during the move). Task 3 `TheFrameAfterSettleIsTheMoveSLastFrameAndTheWallDoesNotFadeIn`.
2. **A Take pressed mid-move or mid-Clear.** Expect tiles to continue from where they are drawn (no jump back), and during Clear the old look to stay the outgoing look. Task 5.
3. **A tied graphic whose entrance is held when the move is interrupted** (re-Take, Cut, core reset). Expect it never stranded hidden and never shown over the wrong look. Task 4 `AHeldEntranceIsNeverStranded`.
4. **Smart move between two looks with nothing to match** (two camera scenes, or a cold clip). Expect a Fade-equivalent result with identical layers kept still, and the take record saying `matched=0`. Task 3.
5. **A tile sliding off frame in the multiview Program cell or on the CPU preview.** Expect it clipped to the cell / frame, never drawn into a neighbouring cell. Task 6.

---

### Task 1: Smart move matching (pure)

**Files:**
- Create: `native/src/compositor/SmartMove.h`
- Create: `native/tests/SmartMoveTest.cpp`
- Modify: `native/CMakeLists.txt` (add `tests/SmartMoveTest.cpp` beside `tests/TilesAnimatorTest.cpp`, ~line 1213; it must also build in the portable stub suite — header uses only std + `modules/Interfaces.h`)

**Interfaces:**
- Produces (namespace `corevideo::compositor::smart_move`):
  - `enum class Treatment { Stay, Move, SlideOut, SlideIn, FadeOut, FadeIn };`
  - `struct Rule { const char* name; std::string_view (*identity)(const modules::CompositorRenderPlanLayer&); std::string_view (*follows)(const modules::CompositorRenderPlanLayer&); };` — `identity` returns empty when the rule does not apply; `follows` returns the identity a follower rides, or empty.
  - `inline constexpr std::array<Rule, 1> kRules` with the Tiles rule: identity of `participant-video` `tile:<m>` → `<m>`; `tiles-bg:` and `tiles-source-bg:` → the reserved identity `"#wall-bg"` / `"#wall-source-bg:" + sourceId` (one per side); followers `tiles-glow:<m>`, `tile-name:<m>` → `<m>`.
  - `struct Match { int outIndex = -1; int inIndex = -1; Treatment treatment; std::string identity; const char* rule = nullptr; };`
  - `std::vector<Match> match(const std::vector<modules::CompositorRenderPlanLayer>& out, const std::vector<modules::CompositorRenderPlanLayer>& in, std::span<const Rule> rules = kRules);` — every layer of both sides appears in exactly one Match.
  - `bool sameVisual(const modules::CompositorRenderPlanLayer& a, const modules::CompositorRenderPlanLayer& b);` — kind, sourceId, participantId, mediaAssetId, rect, fitMode, crops/scale/offsets, opacity, hasFillColor/fillColor, hasColorGrade/colorGrade, chroma key, clip rect, hasOverlayContent false on both.
  - `std::string personKey(const modules::CompositorRenderPlanLayer&);` — `sourceId` if set, else `"zoom:" + participantId`, else empty.

- [ ] **Step 1: Write the failing tests** in `SmartMoveTest.cpp` with a small `tile(member, rect)` / `layer(id, kind, rect)` builder:
  - `SmartMove.SameMembersAreMoved`: out `tile:zoom:1`, `tile:zoom:2`; in the same ids at other rects → two `Move` matches, identities `zoom:1`, `zoom:2`, both indices set.
  - `SmartMove.APersonOnlyInTheOldLookSlidesOut` / `...OnlyInTheNewLookSlidesIn`: treatments `SlideOut` (inIndex -1) / `SlideIn` (outIndex -1).
  - `SmartMove.APersonStillOnScreenAsAnotherKindIsFadedNotSlid`: out `tile:zoom:3`; in `route:cam` with `participantId "3"` → tile `FadeOut`, route `FadeIn`.
  - `SmartMove.ADuplicateIdentityIsNeverMatched`: two `tile:zoom:1` on the in side → all three fade.
  - `SmartMove.IdenticalLayersStay`: same `background:a` media layer, same rect, both sides → one `Stay` with both indices; changing its rect → `FadeOut` + `FadeIn`.
  - `SmartMove.FollowersRideTheirTileAndAreNotMatchedOnTheirOwn`: `tiles-glow:zoom:1` on both sides → treatment `Move` with identity `zoom:1` and the follower flag via `rule` name `"tiles-follower"`.
  - `SmartMove.WallBackgroundsMatchOneToOne`: one `tiles-bg:tiles:a` out, one `tiles-bg:tiles:b` in → `Move`.
  - `SmartMove.ZeroSizeOrNonFiniteBoxesAreNeverMatched` → fade.
  - `SmartMove.EveryLayerAppearsExactlyOnce` over a 16-member to 9-member pair (count out/in indices).
- [ ] **Step 2: Build and run** `--gtest_filter=SmartMove.*` — expect compile failure (`SmartMove.h` missing).
- [ ] **Step 3: Implement** `match`, `sameVisual`, `personKey`, `kRules` in `SmartMove.h`. Order: Stay first (pairs by `layerId` + `sameVisual`), then rule identities (unique per side per rule), then followers, then slide vs fade by `personKey` presence in the other side's full layer list.
- [ ] **Step 4: Run** `--gtest_filter=SmartMove.*` — all pass.
- [ ] **Step 5: Commit** `compositor: smart move matches take layers by identity`.

### Task 2: Smart move composition at a time (pure)

**Files:**
- Modify: `native/src/compositor/SmartMove.h`
- Test: `native/tests/SmartMoveTest.cpp`

**Interfaces:**
- Consumes: Task 1 `match`, `Match`, `Treatment`.
- Produces:
  - `double curve(double elapsedMs, double durationMs);` — the Global Constraints formula; `durationMs <= 0` → 1.
  - `enum class Edge { Left, Right, Top, Bottom }; Edge nearestEdge(const modules::CompositorLayerRect&);` — by centre; ties left, right, top, bottom.
  - `modules::CompositorLayerRect offFrame(const modules::CompositorLayerRect&, Edge);` — same size, just past the edge (e.g. Left: `x = -width`).
  - `struct Summary { int matched = 0, slidIn = 0, slidOut = 0, faded = 0, stayed = 0; };`
  - `Summary compose(std::vector<modules::CompositorRenderPlanLayer> out, std::vector<modules::CompositorRenderPlanLayer> in, double elapsedMs, double durationMs, const std::map<std::string, modules::CompositorLayerRect>& fromOverride, std::vector<modules::CompositorRenderPlanLayer>& result);` — `out`/`in` arrive already namespaced (`take-out:` / `take-in:`, orders offset) by MediaCore; moved layers are the incoming layer with interpolated rect; a wall background whose `fillColor` differs emits both layers at the moving rect with Fade opacities; `fromOverride[identity]` replaces the outgoing rect when present.

- [ ] **Step 1: Write the failing tests:**
  - `SmartMove.CurveStartsAtZeroAndLandsExactlyAtTheDuration`: `curve(0,300)==0`, `curve(300,300)==1`, `curve(150,300)` within 0.005 of 0.852 (critically damped shape, front-loaded), monotonic over 0..300 in 1 ms steps, `curve(400,300)==1`.
  - `SmartMove.AMovedTileIsAtItsOldBoxAtZeroAndItsNewBoxAtTheEnd`: rect equals out rect at 0, in rect at T (exact float equality), `layerId == "take-in:tile:zoom:1"`, opacity = incoming opacity.
  - `SmartMove.AMovedTileUsesTheFromOverride`.
  - `SmartMove.SlidesUseTheNearestEdge`: box centred at x 0.2 → Left; at T a slide-out rect is `offFrame(...)`; a slide-in is off frame at 0 and at its box at T; opacity unchanged.
  - `SmartMove.FadedLayersUseFadeMath`: at `elapsed = T/4` (fades are linear in `elapsed/T`, like Fade, not on `curve`) out opacity `0.75*o`, in `0.25*o`.
  - `SmartMove.AWallBackgroundWithADifferentColourCrossfadesWhileMoving`.
  - `SmartMove.SummaryCountsEachTreatment`.
  - `SmartMove.FollowersTakeTheirTilesInterpolatedBox` (glow rect == tile rect; name line keeps its offset like `followTilesNameLine`).
- [ ] **Step 2: Run** `--gtest_filter=SmartMove.*` — new tests fail to compile.
- [ ] **Step 3: Implement** the functions in `SmartMove.h`. Fades use linear `elapsed/T` (identical to `MediaCore.cpp:4781-4785`); moves and slides use `curve`. Reserve `result` to `out.size() + in.size()`.
- [ ] **Step 4: Run** `--gtest_filter=SmartMove.*` — all pass.
- [ ] **Step 5: Commit** `compositor: smart move composes a frame at a given time`.

### Task 3: MediaCore runs a Smart move Take (no graphics gate yet)

**Files:**
- Modify: `native/src/core/MediaCore.h` (`TakeTransitionState`, ~912-951)
- Modify: `native/src/core/MediaCore.cpp` (`beginTakeTransition` ~1632-1675, `transitionOutgoingSceneId` ~758, `applyTakeTransition` ~4704-4827, `advanceTakeTransition` ~4829, program wall advance ~6320-6328)
- Modify: `native/src/core/CoreStateCapture.cpp` (~620-629, ~872-890)
- Modify: `contracts/observation.schema.json` only if `takeTransition` sub-fields are enumerated there (it is `typed: include` at ~319)
- Test: `native/tests/TilesRenderPlanTest.cpp` (reuse `wallSceneWithDuration`, `wallLessScene`, `take`, `RecordingCompositor`)

**Interfaces:**
- Consumes: Task 2 `smart_move::compose`, `Summary`.
- Produces:
  - `TakeTransitionState` fields: `double clearRemainingMs = 0;` `std::map<std::string, modules::CompositorLayerRect> smartMoveFrom;` `smart_move::Summary smartMoveSummary;` `bool smartMoveLogged = false;`
  - `const char* MediaCore::smartMovePhase() const;` — `"clearing"` while `clearRemainingMs > 0`, `"moving"` while active, `"settled"` after; nullptr for other modes.
  - Snapshot `takeTransition.phase` and `takeTransition.smartMove {matched, slidIn, slidOut, faded, stayed, clearMs}` (Smart move only).
  - Log line once per Take on its first moving frame: `[take-smart-move] op=<id> matched=N in=N out=N faded=N stayed=N clearMs=N T=N`.

- [ ] **Step 1: Write the failing tests** (Tiles fixtures; wall A full frame members g1..g4, wall B rect `{0,0,1,0.6667}` members g1..g3 + g5):
  - `TilesRenderPlan.SmartMoveIsAcceptedAndReportedActive`: after `begin-take-transition {mode:"smart-move", durationMs:300}` + load, snapshot `takeTransition.mode == "smart-move"`, `phase == "moving"`.
  - `TilesRenderPlan.SmartMoveGlidesSharedTilesAndSlidesTheOthers`: on the first released frame `take-in:tile:capture:g1` rect equals its wall-A box; after 300 ms of ticks it equals its wall-B box; `take-out:tile:capture:g4` ends off frame; `take-in:tile:capture:g5` starts off frame.
  - `TilesRenderPlan.TheFrameAfterSettleIsTheMoveSLastFrameAndTheWallDoesNotFadeIn`: with `animateLayout` true on wall B, the first post-Settle `tile:capture:g1` rect equals the last move frame's rect and every tile opacity is 1 on that frame and the next 10.
  - `TilesRenderPlan.SmartMoveBetweenTwoCameraScenesIsAFadeThatKeepsIdenticalLayersStill`: shared `background:` layer drawn once at full opacity every frame; snapshot `smartMove.matched == 0`.
  - `TilesRenderPlan.SmartMoveStartsFromAWallThatWasStillAnimating`: wall A mid-animation at Take → first frame rect equals wall A's drawn (applyLatest) rect, not its target.
- [ ] **Step 2: Build and run** `--gtest_filter=TilesRenderPlan.*SmartMove*:TilesRenderPlan.TheFrameAfterSettle*` — FAIL (mode normalised to cut).
- [ ] **Step 3: Implement:** accept `smart-move` at `MediaCore.cpp:1636`; count it in `transitionOutgoingSceneId`; in `applyTakeTransition` add the branch: build outgoing as today, apply the outgoing wall's latest geometry read-only (`tilesWallSources_.find(outgoingTiles.layerId)->applyLatest(outgoing, ...)`), bake grades and namespace as today, return the outgoing plan unchanged while `clearRemainingMs > 0`, else `smart_move::compose(...)` with `elapsedMs`; skip the program wall `advance` at ~6326 while a Smart move is composing (call nothing; generation must not move); record `smartMoveSummary` and the log line from the render tick (non-const), not from the plan builder: on the first moving frame only (`!smartMoveLogged`), the render tick rebuilds the outgoing and incoming plans once and runs `smart_move::match` to count treatments (one extra build per Take, never per frame); publish `phase` / `smartMove` in `CoreStateCapture`.
- [ ] **Step 4: Run** the filter from Step 2 plus `--gtest_filter=TilesRenderPlan.*:TilesStudioTest.*:MediaCoreCommand.*Take*` — all pass (Fade/Dip/Wipe unchanged).
- [ ] **Step 5: Update docs:** `docs/reference/take-tracing.md` new "Smart move" section (treatments, curve, phases, snapshot fields, log line, wall not advanced); `docs/reference/tiles-composed-source.md` one paragraph on the wall during a Smart move.
- [ ] **Step 6: Commit** `core: smart move take transition`.

### Task 4: Graphics entrance gate and the Clear phase

**Files:**
- Modify: `native/src/graphics/GraphicsInstances.h`, `GraphicsInstances.cpp` (`promoteCuedForTake` ~2343, `commitLayoutTake`), `GraphicsInstancesSceneTies.cpp` (`applyCut` ~226)
- Modify: `native/src/core/MediaCore.cpp` (`beginTakeTransition`, `loadSceneGraph` after `syncGraphicsProgramScene` ~2512, cold release ~5980-6013, `advanceTakeTransition`), `native/src/core/GuardedLayoutTake.cpp` (`commitGuardedLayout` ~173)
- Test: `native/tests/GraphicsSceneTiesTest.cpp`, `native/tests/MediaCoreCommandTest.cpp`

**Interfaces:**
- Consumes: Task 3 `TakeTransitionState::clearRemainingMs`.
- Produces (`GraphicsInstances`):
  - `void holdEntrances();` — from now, instances shown by a scene-tie cut entry, by `promoteCuedForTake` or by `commitLayoutTake` are on Program but not drawn and their entrance not started; manual Show is unaffected.
  - `void releaseEntrances();` — held instances start their entrance now; idempotent.
  - `bool entrancesHeld() const;`
  - `double exitRemainingMs() const;` — the longest remaining exit motion among instances currently exiting on Program; 0 if none.
  - Rule: a cut while held re-judges held instances: stay → remain held; exit → cleared with no exit motion.
- Produces (`MediaCore`): `void armSmartMoveClear();` — sets `clearRemainingMs = min(kSmartMoveMaxClearMs, graphicsInstances_.exitRemainingMs())`; called right after the cut (after `syncGraphicsProgramScene()` in `loadSceneGraph` when not holding, and at the cold release). `advanceTakeTransition` consumes `clearRemainingMs` before `elapsedMs`, calls `releaseEntrances()` when `elapsedMs` reaches `durationMs`, and releases with a `[take-smart-move] watchdog released held entrances` line at clear cap + T + 250 ms. `beginTakeTransition` calls `holdEntrances()` for Smart move and `releaseEntrances()` for every other mode; core reset releases.

- [ ] **Step 1: Write the failing tests:**
  - `GraphicsSceneTies.HeldEntrancesAreNotDrawnUntilReleased`: tie row to scene B, `holdEntrances()`, cut A→B → instance on Program, absent from `append` output; `releaseEntrances()` → present and in its entrance phase.
  - `GraphicsSceneTies.AManualShowWhileHeldIsShownAtOnce`.
  - `GraphicsSceneTies.AHeldEntranceCutAwayIsClearedWithoutAnExit`: hold, cut A→B (enters held), cut B→A → instance not on Program, `lastCut.exited` lists it, no exiting motion drawn.
  - `GraphicsSceneTies.ExitRemainingMsIsTheLongestExit`: two rows exiting with 300 and 600 ms motion → ≈600 at the cut.
  - `MediaCoreCommand.SmartMoveWaitsForTiedGraphicsToLeaveBeforeMoving`: row tied Only in B (300 ms exit) on air in B; Smart move B→A → Program plan equals the outgoing plan for the first 300 ms (snapshot `phase == "clearing"`), then tiles move.
  - `MediaCoreCommand.SmartMoveShowsTiedGraphicsAndRidersAfterTheMoveSettles`: row tied Only in B + a cued rider; Smart move A→B 300 ms → neither drawn before Settle, both drawn (entrance phase) on the Settle tick.
  - `MediaCoreCommand.AHeldEntranceIsNeverStranded`: Smart move A→B then a `cut` Take to C before Settle → gate released at that cut; separately, a core `reset` releases; separately, ticks past the watchdog release with the log line present.
  - `MediaCoreCommand.ASmartMoveShotLayoutHoldsItsOwnRowsUntilSettle` (guarded layout with `mode:"smart-move"`).
- [ ] **Step 2: Run** `--gtest_filter=GraphicsSceneTies.*Held*:GraphicsSceneTies.ExitRemaining*:MediaCoreCommand.*SmartMove*:MediaCoreCommand.AHeldEntrance*` — FAIL.
- [ ] **Step 3: Implement** the gate in `GraphicsInstances` (a held flag per instance alongside `awaitingEntrance`; `append` skips held instances; `releaseEntrances` clears the flags and starts entrances via the existing `startEntrance`); `MediaCore` wiring as in Interfaces. In `commitGuardedLayout`, when the take's `begin-take-transition` command has mode `smart-move`, call `holdEntrances()` before `commitLayoutTake`.
- [ ] **Step 4: Run** Step 2's filter plus `--gtest_filter=GraphicsSceneTies.*:GraphicsTileNames.*:MediaCoreCommand.*` — all pass.
- [ ] **Step 5: Update docs:** `docs/reference/graphics-playout.md` "Scene ties (P3)": a "Smart move" bullet (exits first, entrances and riders after the move, manual Show not held, gate safety); `docs/reference/volt-native-instances.md` "Scene ties": the gate API; `docs/reference/take-tracing.md` Smart move section: Clear phase.
- [ ] **Step 6: Commit** `graphics: smart move holds the new look's entrances until the move settles`.

### Task 5: Re-Take, cold hold and Fade to Black with Smart move

**Files:**
- Modify: `native/src/core/MediaCore.cpp` (`beginTakeTransition`)
- Test: `native/tests/TilesRenderPlanTest.cpp`, `native/tests/MediaCoreCommandTest.cpp`, `native/tests/ProgramBlackoutTest.cpp`

**Interfaces:**
- Consumes: Task 3 `smartMoveFrom`, Task 4 `clearRemainingMs`.
- Produces: on a new Take while a Smart move is `moving`, `next.smartMoveFrom` = for each `take-in:` layer in `lastRenderPlan_` with a rule identity, its drawn rect; while `clearing`, the new Take keeps the current outgoing state (copy the `outgoing*` fields as the `waitingForColdMedia` branch does at ~1642).

- [ ] **Step 1: Write the failing tests:**
  - `TilesRenderPlan.ASecondSmartMoveMidMoveContinuesFromWhereTilesAreDrawn`: A→B, tick to T/2, Take B→A Smart move → first frame g1 rect equals the previous frame's drawn rect (within 1e-5).
  - `TilesRenderPlan.ASecondTakeDuringClearStartsFromTheLookStillOnAir`.
  - `MediaCoreCommand.ASmartMoveToAColdClipHoldsThenClearsThenMoves`: snapshot `status` `warming` → `active` with `phase` `clearing`/`moving`; first moving frame only after the release tick.
  - `ProgramBlackout.FadeToBlackCoversASmartMove`: FTB on mid-move → blackout layer above every take layer; the move still reaches Settle.
- [ ] **Step 2: Run** `--gtest_filter=*SmartMove*:*DuringClear*:ProgramBlackout.*` — new ones FAIL.
- [ ] **Step 3: Implement** the re-Take capture and the clearing branch in `beginTakeTransition`.
- [ ] **Step 4: Run** the same filter plus `--gtest_filter=MediaCoreCommand.*Take*:ProgramPixelContinuity.*` — all pass.
- [ ] **Step 5: Commit** `core: smart move re-take continues from the drawn picture`.

### Task 6: Off-frame layers and the multiview cell

**Files:**
- Test: `native/tests/TilesRenderPlanTest.cpp` (`TilesStudioTest`), the D3D tiles pixel test (`TilesGpuPicture` in the same file), `native/tests/MetalTilesPixelTest.cpp`, `native/tests/ProgramFramePreviewHealthTest.cpp`
- Modify (only if a test fails): `native/src/compositor/D3D11CompositorAdapter*`, `MetalCompositorAdapter.mm`, the CPU preview `buildProgramFramePreview`

**Interfaces:** none new.

- [ ] **Step 1: Write the tests:**
  - `TilesStudioTest.ProgramCellClipsATileSlidingOffFrame`: Smart move mid-slide, `multiview-pgm:take-out:tile:...` has a clip rect inside the PGM cell and a rect partly outside it.
  - `TilesGpuPicture.AParticipantLayerPartlyOffFrameDrawsOnlyItsVisiblePart`: layer rect `{-0.25,0,0.5,0.5}` solid source → pixels at x<0.25 inside, nothing wraps or stretches, no D3D debug error.
  - The Metal twin in `MetalTilesPixelTest.cpp` (`#if COREVIDEO_WITH_METAL`) and a CPU-preview twin in `ProgramFramePreviewHealthTest.cpp`.
- [ ] **Step 2: Run** `--gtest_filter=TilesStudioTest.*OffFrame*:TilesGpuPicture.*OffFrame*:*PartlyOffFrame*` — record which pass already.
- [ ] **Step 3: Fix** only the paths that fail (clamp the viewport/scissor to the target, never the source sampling).
- [ ] **Step 4: Run** the filter plus `--gtest_filter=TilesGpuPicture.*:TilesStudioTest.*` — all pass; Mac CI `native-stub-macos` green for the Metal twin.
- [ ] **Step 5: Commit** `compositor: layers partly off frame draw only their visible part`.

### Task 7: Windows shell: Smart move and Transition time in the picker and the control API

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.cs` (`NormalizeTakeTransitionMode` ~4091, `TakeTransitionLabel` ~4297, `SetTakeTransition` ~4507, take wire ~9101, new `SmartMoveDurationMs` beside `_takeTransitionMode` ~829)
- Modify: `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.xaml` (~1088-1101), `Views/StudioWorkspace.TransportHotkeys.cs:13`
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs` (~309)
- Modify: `contracts/control.manifest.json` (~148-161)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/` (new `TakeTransitionChoiceTests.cs`), `native-shell/CoreVideoPro.MediaCore.Tests/MediaCoreCommandBuilderTests.cs`

**Interfaces:**
- Produces: `public int SmartMoveDurationMs` (observable, default 500; used only when the mode is smart-move, other modes send 300); `public static IReadOnlyList<int> SmartMoveTimes = [300, 500, 750, 1000];` `[RelayCommand] void SetTakeTransitionTime(int? ms)` (unknown values ignored with status "Transition time must be 300, 500, 750 or 1000 ms."); `TransitionDuration(mode, ms)` → `"Instant"` for cut else `"· {ms} ms"`; control `transport.transition.set` args `[mode, durationMs?]`.

- [ ] **Step 1: Write the failing tests:**
  - `TakeTransitionChoiceTests.SmartMoveIsKeptAndLabelled`: `SetTakeTransition("smart-move")` → mode `smart-move`, label `Smart move`, status `Take transition set to Smart move`; `"SMART-MOVE "` normalises the same.
  - `TakeTransitionChoiceTests.TheTakeSendsTheChosenTime`: set 500 → the sync's `begin-take-transition` carries `durationMs` 500 and `mode` `smart-move`.
  - `TakeTransitionChoiceTests.AnUnknownTimeIsRefusedAndTheTimeIsUnchanged`.
  - `TakeTransitionChoiceTests.TheControlActionSetsModeAndTime`: `transport.transition.set ["smart-move", 750]` → both set, `Success`; `["fade"]` leaves the time unchanged.
  - `MediaCoreCommandBuilderTests.SmartMoveRidesTheTakeCommand` (mirror the existing wipe case at ~83).
- [ ] **Step 2: Run** `dotnet test ...WinUI.Tests... --filter TakeTransitionChoiceTests` and `dotnet test ...MediaCore.Tests... --filter SmartMoveRidesTheTakeCommand` — FAIL.
- [ ] **Step 3: Implement** the view-model members, the flyout (a `MenuFlyoutItem` "Smart move" after Wipe, a `MenuFlyoutSeparator`, a "Time" `MenuFlyoutSubItem` or four `ToggleMenuFlyoutItem`s bound to the Smart move time, shown only while Smart move is the mode; automation names "Smart move", "Transition time 500 ms"), the button text, the control case, and the manifest: description `"Set the Take transition (cut/fade/dip/wipe/smart-move) and, optionally, its time."`, param `mode` description `"cut | fade | dip | wipe | smart-move"`, new param `{ "Name": "durationMs", "Type": "int", "Required": false, "Description": "Smart move only: 300 | 500 | 750 | 1000" }`. Read `docs/reference/winui-crash-class-0xc000027b.md` before the XAML edit.
- [ ] **Step 4: Run** the Step 2 commands plus `npm run contract:check` — pass. If the WinUI layout probe for the Studio footer exists (`docs/reference/studio-layout-fit.md`), run its footer fit check: the wider label "Smart move · 1000 ms" fits the 128 px button or the button widens without clipping the footer.
- [ ] **Step 5: Update docs:** `docs/reference/take-tracing.md` (operator picker and control param), `CLAUDE.md` reference-table row for take-tracing: "Take, Take transitions (incl. Smart move), Program/Preview routing, ...".
- [ ] **Step 6: Commit** `shell: Smart move and Transition time in the Take picker and control API`.

### Task 8: Mac shell picker

**Files:**
- Modify: `mac-shell/Sources/CoreVideoProShell/StudioFooter.swift:35`, `AppModel.swift` (~5331 normalize, ~5348 label, ~5655 `durationMs`)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTests.swift` (~2171, ~3027)

**Interfaces:** Consumes the wire mode `smart-move` and times from Global Constraints; Mac `AppModel.takeTransitionDurationMs: Int = 300`.

- [ ] **Step 1: Update tests:** `StudioFooterReadout.transitions.map(\.mode) == ["cut","fade","dip","wipe","smart-move"]`; `normalizeTakeTransitionMode("smart-move") == "smart-move"`; the take command carries `takeTransitionDurationMs`.
- [ ] **Step 2: Implement** the three edits (plus a time picker in the footer menu mirroring Windows if the footer menu has room; else the control API only, noted in the PR).
- [ ] **Step 3: Verify** on Mac CI (`native-stub-macos` and the Mac shell job) — green. No local Mac build on this box.
- [ ] **Step 4: Commit** `mac: Smart move in the Take picker`.

### Task 9: A tied Q&A row with no question is not armed

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.SceneTies.cs` (the arm path), `GraphicsSceneTieRules.cs` (a pure predicate)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsPlayoutSceneTiesTests.cs`, `GraphicsSceneTieRulesTests.cs`

**Interfaces:**
- Produces: `public static string? ArmRefusal(GraphicsPlaylistRow row)` in `GraphicsSceneTieRules` — for `row.Feed == GraphicsPlaylistRow.QuestionFeed` with empty question text (`name` field), returns `"No question loaded; the question stays off on the next cut."`, else null. (If phase A has renamed `QuestionFeed`, use its replacement.)

- [ ] **Step 1: Write the failing tests:**
  - `GraphicsSceneTieRulesTests.AnEmptyQuestionRowIsNotArmable` / `AQuestionRowWithTextIsArmable`.
  - `GraphicsPlayoutSceneTiesTests.AnEmptyTiedQuestionRowWithdrawsItsArmAndShowsTheNote`: tied Only in B, empty → no armed hidden instance for B (or it is withdrawn), row note equals the text above.
  - `GraphicsPlayoutSceneTiesTests.ApprovingAQuestionArmsTheTiedRow`: fill the row (`QuestionFields`) → armed, note cleared.
- [ ] **Step 2: Run** `dotnet test ...MediaCore.Tests... --filter "GraphicsSceneTieRulesTests|GraphicsPlayoutSceneTiesTests"` — FAIL.
- [ ] **Step 3: Implement** the predicate and use it where the arm decides to create/update the hidden instance (withdraw an existing arm the same way an untied row is withdrawn).
- [ ] **Step 4: Run** the Step 2 command and the full MediaCore.Tests graphics set (`--filter Graphics`) — pass.
- [ ] **Step 5: Update docs:** `docs/reference/graphics-playout.md`: replace the "Scene ties are the gap" bullet (~2482-2484) with the new rule.
- [ ] **Step 6: Commit** `graphics: a tied Q&A row with no question stays off the next cut`.

### Task 10: Recorded A/B and performance in an isolated profile

**Files:**
- Create: `docs/qa/smart-move-ab-2026-12.md` (the record: hardware, build sizes, workload, duration, results, links to recordings)

**Interfaces:** Consumes everything above. Control API at `127.0.0.1:8011` (`docs/reference/observing-a-running-core.md`).

- [ ] **Step 1:** Build a matched Release shell + core pair (check the core exe size against Debug, CLAUDE.md). Set `COREVIDEO_APP_DATA_DIR` to a fresh folder; use the fake Zoom engine with 8 participants (CLAUDE.md "Synthetic meeting setup", back up and restore the real engine).
- [ ] **Step 2:** Create scenes "Panel" (wall full, 4 people) and "Panel + question" (wall top 2/3, 3 of the 4 + 1 other; Q&A row with a typed question tied Only in it). Start Program recording.
- [ ] **Step 3:** Via the control API: `transport.transition.set ["fade",300]`, Take there and back; then `["smart-move",300]` and `["smart-move",500]`, Take there and back. Save the recording.
- [ ] **Step 4:** Check: snapshot `takeTransition.smartMove` counts (matched 3, slidOut 1, slidIn 1), `[take-smart-move]` lines in `media-core.log`, the question enters only after Settle and leaves before the move back (frame-step the recording), and delivery counters show zero underruns and zero missed deadlines.
- [ ] **Step 5:** Performance: 16-member wall pair, Smart move every 2 s for 5 minutes at 1080p60, then 1 minute at 4K; compare render work in `perf.log` with the same run using Fade (within 10 %). Record exact hardware and say it is a bounded run.
- [ ] **Step 6:** Write `docs/qa/smart-move-ab-2026-12.md`; restore the real engine; commit `qa: smart move A/B and performance record`; open the PR to `main` with the A/B recording paths for the owner.
