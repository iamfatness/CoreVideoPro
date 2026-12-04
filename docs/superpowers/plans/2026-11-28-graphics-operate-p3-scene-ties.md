# Graphics Operate P3: Scene-tied graphics Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A row can be tied to one or more scenes ("only in") or can list scenes it skips ("all except"). When Program cuts into a scene, its tied rows Show under the P2 slot rules. When Program cuts away, tied rows that the new scene doesn't also tie Hide with their own exit. Global rows hide in their "except" scenes and return when Program leaves them. An operator Hide holds a tied row down until Program next enters the row's scenes. Cueing a scene to Preview shows the graphics the Take will bring. All of this runs in the core, on every cut path. The shell configures ties in Manage, shows purple scene badges, exposes ties on the control API and in the scene and row menus, and reconciles shot layouts. It offers, and never silently applies, a migration from layouts to ties.

**Architecture:**
- **One funnel, in the core.** Every Program scene change reaches the core as `load-scene-graph` with a new `sceneId`. That covers Take, Auto, Fade-through, OHG `cut`, Magic Scene, multiview double-click solo (the hidden `multiview-solo-a/b` scenes), `scene.*` and `graphics.layout.take`, because `commitGuardedLayout` replays the batch through `applyCommandMutation`. `MediaCore::loadSceneGraph` (`native/src/core/MediaCore.cpp:2222`) already uses that change to arm the take record (`docs/reference/take-tracing.md`). `begin-take-transition` is sent only with `reason=="take"` (`StudioViewModel.cs:9080`), and it runs before the scene id changes. So the core reacts in a new `GraphicsInstances::observeProgramScene`, called from `loadSceneGraph`. During a cold-media hold (`takeTransition_.waitingForColdMedia`, `:2365`) the on-air scene is still the outgoing one, so the call is repeated when the hold ends (`:5685`).
- **One decision function.** `GraphicsInstances::planCut(from, to, riders, suppress)` decides which graphics enter, exit, are held or are released. The cut applies it. `publish()` runs the same function against the Preview scene to choose which tied rows Preview draws, so Preview shows exactly what the Take will bring, by construction.
- **Three tie kinds on one instance model:**
  - `followScene` ties: P3 rows that enter and exit on cuts.
  - Legacy `scope:"scene"`: today's Design workspace cues. They keep their Program presence, are held while Program is elsewhere, and return with an entrance. They never auto-show.
  - `exceptSceneIds` on global rows: held in those scenes, returned on exit.

  Holding reuses P2's suspension. The reserved token `"@scene"` goes in `suspendedBy`; it can never be an instance id, because `validId` allows only `[a-z0-9-]`.
- **Take precedence is explicit.**
  - The graphics a Take presents (ordinary rideTake winners, or a guarded layout's cues) are that cut's **riders**. Riders beat entering tied rows in interacting slots, and are exempt from that cut's exit and except rules.
  - A layout with `PlayOutOthers` suppresses every tie entry for its Take.
- **The shell only configures and displays.** It persists ties by scene id plus scene name, sends them on instance commands, and creates hidden instances for "only in" rows ahead of time so the core can enter them. It renders core state (`tiePreview`, `tieHold`, `"@scene"` holds).

**Tech Stack:** C++20 native core (vendored gtest, `native/tests`), C# / .NET 9, WinUI 3, xUnit (MediaCore.Tests, Control.Tests, WinUI.Tests), the WinUI probes (`scripts/test-studio-layout.ps1`), and the contract generator (`npm run contract:generate|check`).

**Spec:** `docs/superpowers/specs/2026-11-28-graphics-operate-design.md`, sections 3, 6.3, 6.6 (scene menu and row menu items) and 7 P3. Execution: `docs/superpowers/plans/2026-11-28-graphics-operate-execution.md`, slices 3.1–3.3.

**Depends on:**
- **P2, all of it,** merged into `feat/graphics-operate`. Consumed:
  - `GraphicsSlot`, `slotsInteract`, `claimSlot`, `suspend`, `releaseSuspensionsBy`, `restore`, `clearProgram`, `evict`, `cueSequence`, `stampShowRequest`;
  - the shell's `GraphicsSlots`, `GraphicsSlotDefaults.Effective`, `GraphicsStripItem.Held/HeldBy`, `GraphicsStripState.Held`, `GraphicsOperateWords.HiddenUnder`, `GraphicsTileNamesStub`, `SaveRowSlotAsync`.
- **P6,** merged before P3 executes. Consumed: `SceneMenuContext(..., TiedRows)`, `SceneMenuBuilder.BuildItems`, `ContextMenuRenderer.Render`, `ui.edit.open` with `edit://graphic-row/<id>`, and the merged `GraphicsMenuItem` record.
- **Pre-flight** (record the output in the task report):
  `git log --oneline -1; grep -n "record GraphicsMenuItem" -A2 native-shell/CoreVideoPro.WinUI/Views/GraphicsRowMenuBuilder.cs; grep -n "TiedRows" native-shell/CoreVideoPro.WinUI/Views/SceneMenuBuilder.cs; grep -n "kNativeMediaCoreCommandTypes\|kCoreRequestTypes" native/src/core/Protocol.h`.
  Use the record's merged parameter names (`Children:`, checked state) exactly as printed.

## Global Constraints

- **Wire (core, exact):**
  - `graphics-instance-create` adds `sceneIds` (string array), `exceptSceneIds` (string array) and `followScene` (bool).
  - `graphics-instance-update` adds a tie-metadata form: `scope`, `sceneId`, `sceneIds`, `exceptSceneIds` and `followScene`, sent alone with `target:"cue"`.
  - New command `graphics-cut-ties {sceneId, suppressEntries}`.
  - Reasons:
    - `invalid-scope`;
    - `graphics-scene-tie-updated`;
    - `graphics-scene-tie-must-be-separate`;
    - `invalid-cut-ties`;
    - `graphics-cut-ties-set`.
  - Tie refusals on a row (`tieRefusal`):
    - `graphics-tie-yielded-to-take`;
    - `graphics-tie-suppressed-by-layout`;
    - `graphics-tie-slot-taken`;
    - otherwise the slot or show refusal text the instance already reports (`slotRefusal`, `required-field-empty`, `graphics-preparation-failed`, `source-identity-changed`).
- **Scope rules:**
  - `scope:"scene"` needs a non-empty `sceneId` **or** a non-empty `sceneIds`. Both non-empty is refused. A `sceneId` is stored as a one-element `sceneIds` (compatibility).
  - `scope:"global"` refuses non-empty `sceneId`/`sceneIds` and allows `exceptSceneIds`.
  - `followScene:true` is valid only with `scope:"scene"`.
  - Each list holds at most 16 unique ids, each 1–256 chars, with no `\0`. Anything else gets `invalid-scope`.
  - A tie-metadata update fully replaces the tie fields: anything omitted resets to empty or false.
- **What counts as a cut:** a change of the settled on-air scene id seen by `observeProgramScene(id, settled=true)`. Not a cut:
  - the first id after `"unloaded"` (startup or core respawn: nothing auto-shows);
  - a repeated sync of the same id;
  - an unsettled observation (cold-media hold).
- **Snapshot (per instance):**
  - `sceneIds` (sorted array);
  - `exceptSceneIds` (sorted array);
  - `followScene`;
  - `sceneId` (the single id when `sceneIds` has exactly one, else `""`, for compatibility);
  - `tieHold` (`""` or `"hidden-until-entry"`);
  - `tieRefusal`;
  - `tiePreview` (bool).
- **Snapshot (top level):** `"sceneTies": {"programSceneId", "previewSceneId", "nextCut": {"sceneId", "suppressEntries"}, "lastCut": {"sequence", "fromSceneId", "toSceneId", "entered": [], "exited": [], "held": [], "restored": [], "cleared": [], "yielded": []}}`. `lastCut` is `null` until the first cut.
- **No Program change without an explicit action:**
  - Editing ties never changes Program; ties apply from the next cut.
  - Import, scene rename and layout migration never touch Program.
  - Arming tied rows creates **hidden** instances only.
- **API ids never renamed.** New control id: `graphics.playlist.ties.set`. New gateway action: `graphics.cut.ties`.
- **Words (UI only):**
  - "Scenes", "All scenes", "Only in", "All except";
  - badge texts "Interview", "Interview +2", "not in Slides";
  - "hidden until the next cut into its scenes", "with Interview" (Preview chip), "hidden in this scene" (a `"@scene"` hold);
  - "Graphics tied to this scene", "Tie to scene", "None tied".
- **Colour:** a new theme token, `StudioSceneTieBrush` `#A78BFA`, in `Themes/StudioTheme.xaml`, exposed as `StudioBrushes.SceneTie`. Text on `StudioPanelBrush` must meet 4.5:1; the reviewer checks it with the ui-quality contrast step.
- **Mac/Linux compile safety:** `GraphicsSceneTies.h` and `GraphicsInstancesSceneTies.cpp` use the standard library only (`<set>`, `<string>`, `<vector>`, `<map>`), with no Windows types and no `std::format`. The new `.cpp` sits in the single `corevideo_native` source list (`native/CMakeLists.txt:127`), which every platform builds. The WSL GCC gate is unavailable on this box (P2 ledger), so the reviewer checks portability by reading.
- **Anti-goals:**
  - no output tolerance change;
  - no shell layout stutter: badges and notes update only the changed row's elements, and the strip signature includes the new fields;
  - one path per graphic.

## Rulings made by this plan (the owner can overturn)

1. **`followScene` separates P3 ties from legacy `scope:"scene"`.** If legacy scene-scoped Design cues auto-entered on a cut, cues the operator never showed would appear (anti-goal). Legacy cues keep today's meaning (visible only in their scene) and gain exit and entrance in place of a hard skip. *Cost if wrong:* one more flag on the wire.
2. **"Hidden until next entry" means until Program leaves the row's scene set and enters it again.** A cut between two scenes the row ties keeps its state: on air stays on air without replaying, and hidden stays hidden. *Cost if wrong:* after a Hide in A, the operator presses Show in B.
3. **Take precedence:**
   - Riders beat entering ties in interacting slots (`slotsInteract`), and are exempt from that cut's exit and except rules.
   - Among entering ties, the first in rack (rail) order wins.
   - An entering tie replaces an on-air non-rider occupant by P2's rules, with `replacedVia:"scene-tie"`. Entries count as operator intent, so automation cannot evict a tied graphic.
   - An entering tie beats a global returning from its except hold in the same cut: the global is cleared, never restored then evicted.

   *Cost if wrong:* the operator re-shows a bug.
4. **`PlayOutOthers` suppresses every tie entry for that Take.** The guarded path gets this from `commitLayoutTake(..., playOutOthers)`. The ordinary path gets it from `graphics-cut-ties`, which the shell sends when it cues a layout.
5. **Operator vs automation in except scenes.** An operator Show in an except scene shows the graphic: the except rule fires on entry only. An automation Show there presents held (`"@scene"`). *Cost if wrong:* a rule's plate appears in an excluded scene.
6. **Clear all sets the hold** on tied rows that are in their scenes ("manual Hide wins").
7. **All instances compose downstream (the Global pass).** The Scene pass appends no instance; graphics play their own exit and entrance instead of riding the scene's fade. This replaces "Scene graphics enter each scene before the video transition" (`volt-native-instances.md:360`).
8. **Preview draws only entering tied rows,** exactly like today's Preview, which never draws on-air graphics. The rail's Preview chips also list rows that stay.
9. **"Only in" is allowed only on single-instance rows:** Title, Logo, LiveBug and Sponsor without a names list.
   - Guest and names-list rows can use "All except" only.
   - Web page and Caption rows have no core instance, so the core cannot react to them. They are refused with a reason; spec 6.1 lists them, and this is deferred.
   - Tile names ties arrive with P4.
10. **Tied rows are armed early** (hidden instances) within the core's 8-instance cap. A capacity refusal shows on the row. P4 raises the cap.
11. **Removed scenes keep their ties,** shown as "(scene removed)" and harmless in the core. Names refresh on save and on scene rename.
12. **The layout migration offer is per layout and unchecked by default.** Nothing converts until "Convert selected". It skips rows that are not single-instance, rows with layout `RowSettings`, and rows that hide in that scene. "Don't ask again" is persisted.

## Review Focus

1. **One funnel:** no shell code decides tie visibility. A `load-scene-graph` without `begin-take-transition` behaves like a Take with no cues (Task 2, Task 3).
2. **No show-then-evict and no exit for a graphic that never entered:**
   - a rider vs an entering tie;
   - two entering ties;
   - an entering tie vs a returning except-held global (Task 3).
3. **Riders never leak to a later cut:** a Take that does not change the scene drops them; a cold-media hold keeps them (Task 3).
4. **Preview equals the cut:** `tiePreview` before the cut equals `lastCut.entered` after it in every Task 4 table case.
5. **Legacy cues unchanged in meaning,** and existing `GraphicsInstances.*` and `GraphicsSlots.*` tests pass. The three updated tests are listed in Task 2.
6. **Snapshot weight and stutter:** the strip signature adds `tiePreview`/`tieHold`, and badges are set only when their text changes (Task 6, Task 7).

---

## Phase A: core scene ties (slice 3.1, opus)

### Task 1: Tie fields on create and update, the snapshot, the automation scope check

**Files:**
- Create: `native/src/graphics/GraphicsSceneTies.h` (header-only).
- Modify: `native/src/graphics/GraphicsInstances.h`. In `Instance` (`:85-148`), replace `sceneId` with `GraphicsSceneTies ties;` and add `bool tieHiddenUntilEntry = false; std::string tieRefusal; bool showByScene = false;`.
- Modify: `native/src/graphics/GraphicsInstances.cpp`:
  - `actionKeys` (`:386-396`): add `sceneIds`, `exceptSceneIds` and `followScene` to create; add `scope`, `sceneId`, `sceneIds`, `exceptSceneIds` and `followScene` to update.
  - Value loop (`:399-443`): `sceneIds`/`exceptSceneIds` must be arrays per Global Constraints, and `followScene` a bool, or the request is refused with `invalid-scope`.
  - Create scope parse (`:589-593`): call `readGraphicsSceneTies`.
  - Update: a tie-metadata branch next to the slot-metadata branch (`:662-676`).
  - Automation configure (`:492`): `instance.ties.scoped() && !instance.ties.ties(rule.sceneId)`.
  - `publish()` (`:1761-1762`): the new instance keys.
- Test: `native/tests/GraphicsSceneTiesTest.cpp` (new). Add it to `corevideo-native-tests` (`native/CMakeLists.txt:984`) and `corevideo-graphics-tests` (`:1295`) next to `GraphicsSlotsTest.cpp`.
  - Copy `requestFor`, `readyFor`, `rowFor`, `rev`, `drawProgram`, `ids` and `occupancy` from `GraphicsSlotsTest.cpp:13-80` into the anonymous namespace.
  - Add helpers, each with fields `{name: id}` and the slots test's `none`-in / 200 ms fade-out animations:
    - `createTied(state, id, slot, std::vector<std::string> scenes, bool follow = true)` (`compact-solid`, `scope:"scene"`, `sceneIds`);
    - `createGlobal(state, id, slot, std::vector<std::string> except = {})`;
    - `cut(state, scene)`, which is `state.observeProgramScene(scene, true); state.observe(ProgramFrame{});`.

**Interfaces:**
- `GraphicsSceneTies.h` (namespace `corevideo::graphics`):
  - `inline constexpr std::string_view kSceneHold = "@scene";`
  - `inline constexpr std::size_t kMaxTiedScenes = 16;`
  - `struct GraphicsSceneTies { std::set<std::string> sceneIds, exceptSceneIds; bool followScene = false; bool scoped() const; bool ties(const std::string&) const; bool excepts(const std::string&) const; };`
  - `inline std::string readGraphicsSceneTies(const rpc::Json& body, std::string& scope, GraphicsSceneTies& out);` returns `""` or `"invalid-scope"`, applying the Global Constraints rules.
- The tie-metadata update:
  - Allowed keys: the common keys plus `target`, `scope`, `sceneId`, `sceneIds`, `exceptSceneIds` and `followScene`. Any other key gets `graphics-scene-tie-must-be-separate`; so does `target != "cue"`.
  - The branch is checked **before** the rack-metadata branch. A body that mixes tie keys with `label`, `rackOrder` or `slot` is refused.
  - It does not bump the revision, never touches `program`, `suspendedBy` or `occupied`, and answers `graphics-scene-tie-updated`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsSceneTies.SingleSceneIdStillLoadsAsAOneElementSet`: create `{scope:"scene", sceneId:"interview"}` → `sceneIds == ["interview"]`, `sceneId == "interview"`, `followScene == false`.
  - `GraphicsSceneTies.SceneIdsSetIsPublishedSortedAndSceneIdIsBlankForTwo`: `sceneIds:["panel","interview"]` → `["interview","panel"]` and `sceneId == ""`.
  - `GraphicsSceneTies.InvalidTieShapesAreRefused`. Each of these answers `invalid-scope`:
    - `sceneId` together with `sceneIds`;
    - `exceptSceneIds` on a scene-scoped instance;
    - `followScene:true` on a global instance;
    - 17 ids;
    - a duplicate id;
    - an empty-string id;
    - a non-array `sceneIds`.
  - `GraphicsSceneTies.GlobalRowCarriesExceptScenes`: `exceptSceneIds == ["slides"]`.
  - `GraphicsSceneTies.TieMetadataUpdateIsSeparateAndNeverTouchesProgram`:
    - `a` is on air. Update `{target:"cue", scope:"scene", sceneIds:["interview"], followScene:true}` → `graphics-scene-tie-updated`.
    - `rowFor(a).revision` and `programRevision` are unchanged, and `visibility == "on-air"`.
    - The same keys plus `fields` → `graphics-scene-tie-must-be-separate`.
  - `GraphicsSceneTies.TieUpdateReplacesEveryTieField`: global with except `["slides"]`, then update `{target:"cue", scope:"global"}` → `exceptSceneIds == []`.
  - `GraphicsSceneTies.AutomationRuleSceneMustBeInTheInstanceSceneIds`: instance tied to `["interview","panel"]`. A rule with `sceneId:"panel"` is accepted; one with `"intro"` gets `graphics-automation-scope-or-family-conflict`.
- [ ] **Step 2: Build and run, see them fail.**
  - `npm run build:native-dev`
  - `native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsSceneTies.*`
  - Expected: failures (`unsupported-request-field`).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus the full suite.
  - `native/build-dev/corevideo-native-tests.exe` → `N tests passed, 0 failed.`
  - `GraphicsInstances.*` and `GraphicsSlots.*` are unchanged.
- [ ] **Step 5: Commit:** `git commit -m "Core scene ties: sceneIds set, exceptSceneIds, followScene and tie metadata on instance commands (P3)"`

### Task 2: The Program scene funnel, enter/exit/hold/release, hidden-until-entry, downstream composition

**Files:**
- Create: `native/src/graphics/GraphicsInstancesSceneTies.cpp` (member definitions of `GraphicsInstances`). Add it to `corevideo_native` next to `src/graphics/GraphicsInstances.cpp` (`native/CMakeLists.txt:127`).
- Modify: `native/src/graphics/GraphicsInstances.h`: the public method plus private state and methods below.
- Modify: `native/src/graphics/GraphicsInstances.cpp`:
  - `append()` (`:893-998`):
    - the Scene pass appends no instance: after the preparation block, `if (scope == ScopePass::Scene) continue;`;
    - the Program pass has no `plan.sceneId` filter;
    - the Preview pass skips `instance.ties.scoped() && !instance.ties.ties(plan.sceneId)` (replaces `:934-936`).
  - Trigger `hide`/`clear` (`:829-843`): set `tieHiddenUntilEntry` (below).
  - `graphics-program-clear` (`:537-550`): set the hold on follow-tied rows that are in their scenes.
  - Every Show path (`show()` at `:1259`): clear `tieHiddenUntilEntry` and `tieRefusal` when presented. `claimSlot` `via` (`:1327`): `showByScene ? "scene-tie"`.
  - `stampShowRequest` (`:1253`): `instance.showByScene = sceneEntryApplying_;`.
  - `publish()`: `sceneTies`.
- Modify: `native/src/core/MediaCore.h` (near `:900`) and `MediaCore.cpp`. Add `void syncGraphicsProgramScene();` and call it:
  - at the end of `loadSceneGraph` (after `:2366`);
  - after the cold-media release block in the render tick (after `:5689`).

  Both sites already mutate core state under the same lock as `graphicsInstances_.observe(producedFrame)` (`:6243`). Read `:5660-5692` and `:6225-6245` to confirm before adding the call.
- Modify: `native/tests/GraphicsInstancesTest.cpp`. Three tests change, because Program presence is now event-driven:
  - `SceneAndSourceScopesPreventPreviousGuestLabelOnNewScene` (`:289`): switch to `double now = 0` with a `[&]{ return now; }` clock. Replace the last block (`plan.sceneId = "elsewhere"`) with:
    - `state.observeProgramScene("interview", true)` before the Show;
    - `state.observeProgramScene("elsewhere", true)`, then `now += 1000; state.observe({});`;
    - `plan.layers.resize(1); state.append(plan, false, frames); EXPECT_EQ(1u, plan.layers.size());`;
    - `EXPECT_EQ("suspended", row(state).getString("visibility"))`.
  - `EntranceWaitsForEligibleCompositionAndReportsLatestDrawSeparately` (`:806`): delete `CompositorRenderPlan plan; plan.sceneId="other"; state.append(plan,false); EXPECT_TRUE(plan.layers.empty());` and keep `CompositorRenderPlan plan; plan.sceneId="interview";`. Scene gating is now covered by `GraphicsSceneTies.*`.
  - Any test that `grep -n "ScopePass::Scene" native/tests/*.cpp` shows expecting a scene-scoped layer in the Scene pass: expect it in the Global pass. Today none does; the grep proves it.
- Test: `native/tests/GraphicsSceneTiesTest.cpp`, `native/tests/MediaCoreCommandTest.cpp`.

**Interfaces:**
- `void GraphicsInstances::observeProgramScene(const std::string& onAirSceneId, bool settled);`
  - `settled == false`: no change at all (riders are kept).
  - The same id: drop the riders (Task 3) and return.
  - From `"unloaded"`: set `programSceneId_`, with no cut.
  - Otherwise: `applyCut(from, to)`, `++cutSequence_`, then `publish()`.
- `void MediaCore::syncGraphicsProgramScene()` calls `graphicsInstances_.observeProgramScene(takeTransition_.waitingForColdMedia ? takeTransition_.outgoingSceneId : sceneId_, !takeTransition_.waitingForColdMedia);`.
- Private:
  - `struct CutPlan { std::vector<std::string> enter, exit, hold, release, clear; std::map<std::string, std::string> refused; };`
  - `CutPlan planCut(const std::string& from, const std::string& to, const std::set<std::string>& riders, bool suppress) const;` (riders and suppress are empty/false until Task 3)
  - `void applyCut(const std::string& from, const std::string& to);`
  - `void hideForScene(Instance&);` is the trigger-hide branch (`:832-842`): `clearProgram` when the instance is suspended and its motion phase is `hidden`, else `startHide`. It also cancels `showPending`.
  - `void releaseSceneHold(Instance&);` erases `kSceneHold`, and calls `restore` when `suspendedBy` empties and `program` is set.
  - State: `std::string programSceneId_ = "unloaded"; uint64_t cutSequence_ = 0; rpc::Json lastCut_; bool sceneEntryApplying_ = false;`
- `planCut` rules, per instance, skipping riders for every rule except entry arbitration:
  - **Follow tie,** `to` not tied: present (`program`, `showPending` or `slotWaitFor`) → `exit`. Always clear `tieHiddenUntilEntry`.
  - **Follow tie,** `to` tied:
    - present → nothing (stays, no replay);
    - `tieHiddenUntilEntry && ties(from)` → nothing (stays hidden);
    - else → entry candidate.
  - **Legacy scope** (`scoped && !followScene`), with `program` set: `to` not tied and not held → `hold`; `to` tied and held → `release`.
  - **Global with except,** with `program` set: `excepts(to)` and not held → `hold`; `!excepts(to)` and held → `release`.
  - **Entry arbitration:** candidates in `rackOrder`. A candidate that `slotsInteract`s with an accepted earlier candidate is refused with `graphics-tie-slot-taken`. A `release` that interacts with an accepted entry moves to `clear`.
- `applyCut` order:
  1. `exit` → `hideForScene`.
  2. `hold` → `suspend(i, kSceneHold)`.
  3. `clear` → erase `kSceneHold`, then `clearProgram`.
  4. `release` → `releaseSceneHold`.
  5. `enter`, with `sceneEntryApplying_ = true`. A ready draft (`readyRevision == draft->number`) → `show(i)`; a refusal copies `slotRefusal` to `tieRefusal`. A not-ready draft → `stampShowRequest(i); i.showPending = true;`. Fields not ready, a failed preparation or a lost binding → `tieRefusal` with the existing reason.

  Then `advanceAnimations()`, and fill `lastCut_`.
- `tieHiddenUntilEntry` is set by an operator trigger `hide`/`clear` (`!automationApplying_`) when `ties.followScene && ties.ties(programSceneId_)`. It is published as `tieHold:"hidden-until-entry"`.
- Automation Show into an except scene: in `show()`, when `showByAutomation && !ties.scoped() && ties.excepts(programSceneId_)`, insert `kSceneHold` before `present` (the P2 rule-4 path presents it held).
- Legacy scope Show while Program is elsewhere (`scoped && !followScene && programSceneId_ != "unloaded" && !ties(programSceneId_)`): the same `kSceneHold` insert. This keeps today's meaning.

- [ ] **Step 1: Write failing tests** (`GraphicsSceneTiesTest.cpp`; `double now = 0`; Program starts at `cut(state, "intro")` from unloaded):
  - `GraphicsSceneTies.FirstSceneLoadIsNotACut`: `t` is tied to `intro`. After `observeProgramScene("intro", true)`, `t` is `hidden` and `sceneTies.lastCut` is null.
  - `GraphicsSceneTies.CutIntoATiedSceneShowsTheTiedRow`: `t` (`corner-tr`) is tied to `interview`. After `cut(interview)` and `drawProgram`, `t` is `on-air` and `lastCut.entered == ["t"]`, `fromSceneId == "intro"`, `toSceneId == "interview"`.
  - `GraphicsSceneTies.CutAwayHidesTheTiedRowWithItsOwnExit`: at the cut, `t` is `exiting` and `lastCut.exited == ["t"]`. At `now=250` after `observe`, it is `hidden` and `programRevision == 0`.
  - `GraphicsSceneTies.CutBetweenScenesTheRowTiesKeepsItOnAirWithoutReplay`: `t` is tied to `{interview, panel}` and on air. After `cut(panel)`, `t` is `on-air`, `firstDrawSubmittedFrame` is unchanged and `lastCut.entered == []`.
  - `GraphicsSceneTies.ManualHideHoldsUntilTheNextEntryIntoTheSet`: `t` is tied to `{interview, panel}`. In `interview`, hide it → `tieHold == "hidden-until-entry"`.
    - `cut(panel)`: still `hidden`, `entered == []`.
    - `cut(closing)`: `tieHold == ""`.
    - `cut(interview)`: `entered == ["t"]`.
  - `GraphicsSceneTies.ProgramClearHoldsTiedRowsInTheirScene`.
  - `GraphicsSceneTies.GlobalRowHidesInItsExceptSceneAndReturnsOnExit`: `bug` is global with except `["slides"]`, on air with Program revision `r`.
    - `cut(slides)`: `suspendedBy == ["@scene"]`, `lastCut.held == ["bug"]`; at `now=250`, `visibility == "suspended"` and `programRevision == r`.
    - `cut(interview)`: `on-air` after the draw, `programRevision == r`, `lastCut.restored == ["bug"]`.
  - `GraphicsSceneTies.ManualHideInAnExceptSceneDoesNotReturn`.
  - `GraphicsSceneTies.OperatorShowInAnExceptSceneShows`.
  - `GraphicsSceneTies.AutomationShowInAnExceptScenePresentsHeld`. Copy `participant`, `videoFrame`, `armTwoGuestRules` and `guestsDrawn` from `GraphicsSlotsTest.cpp:281-312`. Give the rule instance except `["slides"]` and Program `slides`; the rule's Show gives `suspendedBy == ["@scene"]`.
  - `GraphicsSceneTies.LegacySceneScopeKeepsItsProgramAndReturnsWithAnEntrance`: `{scope:"scene", sceneId:"interview"}` (follow false), shown in `interview`.
    - `cut(intro)`: held, with the same `programRevision`.
    - `cut(interview)`: `entering`, then `on-air`.
  - `GraphicsSceneTies.LegacySceneScopeShownElsewhereStaysHeldUntilItsScene`.
  - `GraphicsSceneTies.LegacySceneScopeNeverAutoShowsOnEntry`: never shown; `cut(interview)` leaves it `hidden`.
  - `GraphicsSceneTies.TiedLowerThirdEnteringReplacesTheOnAirLowerThird`: global `a` (`lower-third`) on air, `t` (`lower-third`) tied to `interview`. After `cut(interview)`: `rowFor(a).replacedBy == "t"`, `replacedVia == "scene-tie"`, `occupancy("lower-third") == ["t"]`.
  - `GraphicsSceneTies.TwoTiedLowerThirdsEnteringTheFirstInRackOrderWins`: `t1` with rackOrder 0 and `t2` with 1, both tied to `interview`. `t1` is on air; `t2` is `hidden` with `tieRefusal == "graphics-tie-slot-taken"` and is in `lastCut.yielded`.
  - `GraphicsSceneTies.TiedLowerThirdEnteringUnderAFullScreenPresentsSuspended`.
  - `GraphicsSceneTies.SuspendedTiedGraphicIsClearedNotExitedOnCutAway`.
  - `GraphicsSceneTies.EnteringTieBeatsAReturningGlobalInTheSameSlot`: `bug` (global, `corner-tr`, except `["slides"]`) is held in `slides`; `t` (`corner-tr`) is tied to `interview`. After `cut(interview)`: `rowFor(bug).programRevision == 0`, `lastCut.cleared == ["bug"]`, `lastCut.restored == []`, and `t` is `on-air`.
  - `GraphicsSceneTies.TiedDraftNotYetReadyEntersWhenPrepared`: `showPending` at the cut; `on-air` after `readyFor`.
  - `GraphicsSceneTies.AutomationCannotEvictAnEnteredTie`: `t` is on air through a tie entry; an armed rule's Show into `lower-third` gets `slotRefusal == "graphics-slot-held-by-operator-graphic"`.
  - `GraphicsSceneTies.TiedGraphicsComposeDownstreamOfTheSceneTransition`: `t` is on air. `append(plan, false, {}, ScopePass::Scene)` adds no `graphics:t` layer; `ScopePass::Global` adds it.
  - `MediaCoreCommand.SceneLoadWithANewSceneIdIsACutForSceneTies`, built like `GuardedShotLayoutWithTwoLowerThirdsIsRefusedWholeAsASlotConflict` (`MediaCoreCommandTest.cpp:10880`, `PreparingCompositor`):
    - `load-scene-graph intro`, create `t` tied to `interview` (`followScene:true`), render one tick so it is prepared;
    - `load-scene-graph interview` with **no** `begin-take-transition`;
    - `graphics.sceneTies.lastCut.entered == ["t"]`, and `t` is in `observed->visible` after the next render.
  - `MediaCoreCommand.RepeatedSceneSyncIsNotACut`: `load-scene-graph interview` twice → `lastCut.sequence` unchanged.
- [ ] **Step 2: Run them and see them fail:** `native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsSceneTies.*:MediaCoreCommand.SceneLoad*:MediaCoreCommand.RepeatedSceneSync*`.
- [ ] **Step 3: Implement,** and update the three listed `GraphicsInstancesTest.cpp` tests.
- [ ] **Step 4: Run them and see them pass,** plus the full suite (`0 failed`).
  - Check the core size: `powershell -c "(Get-Item native/build-dev/corevideo-native.exe).Length -lt 5MB"` → `True`.
- [ ] **Step 5: Commit:** `"Core scene ties: one Program scene funnel, enter/exit on every cut, except-scene holds, hidden until next entry (P3)"`

### Task 3: Take precedence, layout Takes, `graphics-cut-ties`

**Files:**
- Modify: `native/src/graphics/GraphicsInstances.h` and `.cpp`:
  - `promoteCuedForTake` (`:1651-1671`): factor the winner selection into `takeWinnerIds() const`, and record riders.
  - `commitLayoutTake` (`:1609-1635`): record riders and suppression.
  - `actionKeys`: `{"graphics-cut-ties", {"sceneId", "suppressEntries"}}`.
  - Value loop: `suppressEntries` must be a bool, otherwise `invalid-cut-ties`.
  - A literal `if (type == "graphics-cut-ties")` branch before the `instanceId` check (`:563`), as `ContractParity.ProductionBuilderCommandsAreInTheLiveDispatcher` requires.
- Modify: `GraphicsInstancesSceneTies.cpp`: `planCut` uses riders and suppress; `applyCut` consumes them.
- Modify: `native/src/core/Protocol.h`: add `"graphics-cut-ties"` to `kNativeMediaCoreCommandTypes` and `kCoreRequestTypes`, raising each array's size by one from the merged P2 count.
- Modify: `native/src/rpc/JsonRpcServer.cpp:434`: add `hasType(request, "graphics-cut-ties")` to the graphics route.
- Test: `GraphicsSceneTiesTest.cpp`, `MediaCoreCommandTest.cpp`, `ContractParityTest.cpp` (unchanged; must pass).

**Interfaces:**
- State: `std::set<std::string> cutRiders_; bool cutSuppress_ = false; std::string nextCutSceneId_; bool nextCutSuppress_ = false;`
- `std::vector<std::string> takeWinnerIds() const`: the P2 newest-first walk over eligible rideTake cues, unchanged. `promoteCuedForTake` shows them oldest first, as today, then sets `cutRiders_` to the ids it presented and `cutSuppress_ = false`.
- `commitLayoutTake(owner, cues, playOutOthers)`: on success, `cutRiders_` = the cue ids and `cutSuppress_ = playOutOthers`.
- `graphics-cut-ties {sceneId, suppressEntries}`:
  - Both keys are required. `sceneId ""` with `suppressEntries:true` is refused with `invalid-cut-ties`.
  - Success sets `nextCutSceneId_`/`nextCutSuppress_` (the pair `""`/`false` clears) and answers `graphics-cut-ties-set`. Program is unchanged.
- `planCut(from, to, riders, suppress)`:
  - Riders skip every exit, hold and release rule.
  - With `suppress`, every entry candidate is refused with `graphics-tie-suppressed-by-layout`.
  - A candidate that `slotsInteract`s with any rider is refused with `graphics-tie-yielded-to-take`.
- `applyCut` passes `cutRiders_`, plus `cutSuppress_ || (to == nextCutSceneId_ && nextCutSuppress_)`, then clears all four fields.
- The same-id branch of `observeProgramScene(settled=true)` clears `cutRiders_`/`cutSuppress_`. `nextCut*` is cleared by any cut, and by `observePreviewScene` (Task 4) when Preview moves to another id.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsSceneTies.TakeRiderWinsOverATiedGraphicInAnInteractingSlot`: `t` (`lower-third`) is tied to `interview`; `c` (`lower-third`) is cued and ready.
    - `promoteCuedForTake(); cut(interview)`.
    - `c` is `on-air`, `t` is `hidden` with `tieRefusal == "graphics-tie-yielded-to-take"`, and `rowFor(t).replacedBy == ""` (no exit was drawn).
  - `GraphicsSceneTies.TakeRiderIsExemptFromTheCutAwayExit`: `c` is tied to `intro` only, cued in `intro`. After the promote and `cut(interview)`, `c` is still `on-air`.
  - `GraphicsSceneTies.TakeRiderIsExemptFromItsExceptHold`.
  - `GraphicsSceneTies.TakeLeavesNonInteractingTiesEntering`: rider `lower-third`, tie `corner-tr` → both on air.
  - `GraphicsSceneTies.LayoutTakeWithPlayOutOthersSuppressesTieEntries`: `commitLayoutTake("op-1", cues, true)`, then `cut(interview)`. `t` is `hidden` with `tieRefusal == "graphics-tie-suppressed-by-layout"`.
  - `GraphicsSceneTies.LayoutTakeWithoutPlayOutOthersLetsTiesEnterAndLayoutCuesWin`.
  - `GraphicsSceneTies.CutTiesSuppressOnlyTheNextCutIntoThatScene`: `graphics-cut-ties {sceneId:"interview", suppressEntries:true}` → `graphics-cut-ties-set`.
    - `cut(interview)`: `t` not entered.
    - `cut(intro)`, then `cut(interview)`: `t` entered.
  - `GraphicsSceneTies.CutTiesShapesAreValidated` (`invalid-cut-ties`).
  - `GraphicsSceneTies.RidersAreDroppedWhenTheTakeDoesNotChangeTheScene`: promote `c` (tied to `intro`), then `observeProgramScene("intro", true)`. A later `cut(interview)` exits `c`.
  - `GraphicsSceneTies.UnsettledObservationKeepsRidersForTheDeferredCut`: promote, `observeProgramScene("intro", false)`, then `observeProgramScene("interview", true)` → `c` is still exempt.
  - `MediaCoreCommand.TakeBatchShowsTheCuedLowerThirdNotTheTiedOne`: one `applyCommands` with `begin-take-transition` + `load-scene-graph interview` + `set-preview-scene intro` → `observed->visible` contains the cue and not the tie.
  - `MediaCoreCommand.ColdMediaTakeAppliesSceneTiesWhenTheHoldEnds`, modelled on `GuardedShotLayoutKeepsTheOldPlanWhileColdAndCommitsBothGraphicsOnce` (`:7898`):
    - while warming, `sceneTies.programSceneId` is the outgoing id and `lastCut` is unchanged;
    - after the hold ends, `lastCut.toSceneId` is the incoming id.
- [ ] **Step 2: Run them and see them fail:** `--gtest_filter=GraphicsSceneTies.*:MediaCoreCommand.TakeBatch*:MediaCoreCommand.ColdMediaTake*:ContractParity.*`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus the full suite and the size check.
- [ ] **Step 5: Commit:** `"Core scene ties: Take riders win and are exempt, layout PlayOutOthers suppresses tie entries, graphics-cut-ties (P3)"`

### Task 4: Preview shows the tied graphics a cut will bring; docs

**Files:**
- Modify: `native/src/graphics/GraphicsInstances.h` and `.cpp`:
  - `observePreviewScene`;
  - `publish()` computes the projection;
  - the `append()` Preview pass draws projected drafts;
  - the preparation condition (`:926-928`) also prepares follow-tied drafts whose scene is on Preview or Program.
- Modify: `native/src/core/MediaCore.cpp`, `applyPreviewScene` (`:3951`, after `previewSceneActive_ = true`): `graphicsInstances_.observePreviewScene(previewSceneId_);`.
- Modify: `docs/reference/volt-native-instances.md`:
  - a new "Scene ties" section after "Slots": the wire, scope rules, the funnel, cut rules, hold token, precedence, `graphics-cut-ties`, Preview projection and snapshot fields;
  - line 360 rewritten to "All graphics compose downstream with their own exit and entrance (P3)".
- Modify: `docs/reference/take-tracing.md`: one bullet saying that the same `loadSceneGraph` scene change drives graphics scene ties (`observeProgramScene`), deferred through a cold-media hold.
- Test: `GraphicsSceneTiesTest.cpp`, `MediaCoreCommandTest.cpp`.

**Interfaces:**
- `void GraphicsInstances::observePreviewScene(const std::string& previewSceneId);` stores `previewSceneId_` and clears `nextCut*` when the id differs from `nextCutSceneId_`. It then calls `publish()`.
- `std::set<std::string> projectedRiders() const` = `takeWinnerIds()` plus every instance with a non-empty `cueOwner` whose cue is ready (layout cues).
- In `publish()` (before the rows): `tiePreview_` = `planCut(programSceneId_, previewSceneId_, projectedRiders(), nextCutSceneId_ == previewSceneId_ && nextCutSuppress_).enter`. It is left empty when `previewSceneId_` is empty, equals `programSceneId_`, or `programSceneId_ == "unloaded"`. Each row publishes `tiePreview`.
- Preview pass: when `!instance.cue && tiePreview_.count(id) && instance.readyRevision == instance.draft->number && resourceMatches(instance.draftResource, instance.draft->contentHash)`, draw `*instance.draft` with `draftResource`. A real cue still wins.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsSceneTies.PreviewShowsEnteringTiedRowsAsCues`: Program `intro`, Preview `interview`, `t` tied to `interview` and prepared. `rowFor(t).tiePreview == true`, and `append(plan, true)` with `plan.sceneId = "interview"` has layer `graphics:t`.
  - `GraphicsSceneTies.PreviewOmitsStayingYieldedSuppressedAndHeldRows`: four cases, each `tiePreview == false`:
    - the row is already on air and tied to both scenes;
    - a ready rideTake cue in `lower-third` makes `t` yield;
    - `graphics-cut-ties` suppresses;
    - `tieHold` within the set.
  - `GraphicsSceneTies.PreviewProjectionEqualsTheCut` (Review Focus 4): table-driven over the cases above plus the rack-order case. The set of rows with `tiePreview` before `promoteCuedForTake(); cut(preview)` equals `lastCut.entered` after it.
  - `GraphicsSceneTies.TiedDraftIsPreparedWhileItsSceneIsOnPreview`: `append(plan, false)` lists a `graphicsPreparations` candidate for `t` without a cue.
  - `GraphicsSceneTies.CutTiesClearWhenPreviewMovesToAnotherScene`.
  - `MediaCoreCommand.PreviewSceneDrivesTheTiePreview`: after `set-preview-scene interview`, the snapshot row has `tiePreview: true`.
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement,** and write both docs.
- [ ] **Step 4: Run the full native suite** (`0 failed`) and the size check.
  - Raster reference: `$env:COREVIDEO_WRITE_GRAPHICS_REFERENCE=(Get-Location).Path; native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsRasterReference.WriteWindowsReference; git diff --stat contracts/graphics-raster-reference.json` → no diff.
  - `npm run contract:check` → clean (no contract files change; the new fields sit inside `graphics`).
  - GCC: record "GCC check skipped: no toolchain" (P2 ledger).
- [ ] **Step 5: Commit:** `"Core scene ties: Preview shows the tied graphics the cut will bring; scene tie contract documented (P3)"`

## Phase B: shell scene ties (slice 3.2, sonnet)

### Task 5: Tie model, persistence, native state, gateway

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsSceneTies.cs`
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsSceneTieRules.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsPlaylist.cs`: `GraphicsPlaylistRow` gains `SceneTies` and an `IsValid` clause next to the `Slot` clause.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDocumentStore.cs`: `GraphicsShowDocument` gains `SceneTieOfferDismissed` (used in Task 8). Additive in schema 3 (the spec's "schema 2" predates designs); no bump.
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/NativeGraphicsState.cs`: `NativeGraphicsInstance` gains the tie fields (next to `SceneId`, `:172`); `NativeGraphicsState` gains `SceneTies`.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsCommandGateway.cs`:
  - `Parameters` (`:86-96`): create adds `sceneIds`, `exceptSceneIds`, `followScene`; update adds `scope`, `sceneId`, `sceneIds`, `exceptSceneIds`, `followScene`; add `["graphics.cut.ties"] = ["sceneId", "suppressEntries"]`.
  - The property loop: `sceneIds`/`exceptSceneIds` are arrays of at most 16 unique non-empty strings of 256 bytes or fewer, otherwise `invalid-scope`; `followScene` and `suppressEntries` are bools.
  - `libraryAction` (`:156`) includes `graphics.cut.ties`.
  - The create scope check (`:185-186`) follows the core rules.
- Test:
  - `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsSceneTiesModelTests.cs` (new);
  - `GraphicsSceneTieRulesTests.cs` (new);
  - `GraphicsCommandGatewayTests.cs`, `NativeGraphicsStateTests.cs` and `GraphicsDocumentStoreTests` (existing files; find them with `grep -l GraphicsDocumentStore native-shell/CoreVideoPro.MediaCore.Tests`).

**Interfaces:**
- `public sealed record GraphicsSceneTie(string SceneId, string SceneName);`
- `public sealed record GraphicsSceneTies { public const string Only = "only", Except = "except"; public const int MaxScenes = 16; public string Mode { get; init; } = Only; public IReadOnlyList<GraphicsSceneTie> Scenes { get; init; } = []; public bool IsValid => ...; }`
  - Valid when: `Mode` is `only` or `except`; 1–16 scenes; ids unique; each id 1–64 chars (the `ShotLayout.SceneId` bound); each name 0–128 chars.
- `GraphicsPlaylistRow`:
  - `[JsonIgnore(Condition = WhenWritingNull)] public GraphicsSceneTies? SceneTies { get; init; }`
  - Valid when it is null, or valid and `GraphicsSceneTieRules.Refusal(row, Mode) is null`.
- `public static class GraphicsSceneTieRules`:
  - `string? Refusal(GraphicsPlaylistRow row, string mode)`:
    - Web page or Caption → `"Web page and Caption rows follow no scene yet."`;
    - `TileNames` → `"Tile names follow scenes with smart tile names."`;
    - `only` on Guest or `HasVariants` → `"{row.Name} shows more than one graphic; use All except."`;
    - else null.
  - `(string Scope, IReadOnlyList<string> SceneIds, IReadOnlyList<string> ExceptSceneIds, bool FollowScene) Wire(GraphicsPlaylistRow row)`:
    - Only → `("scene", ids, [], true)`;
    - Except → `("global", [], ids, false)`;
    - null → `("global", [], [], false)`.
  - `bool SameWire(GraphicsPlaylistRow row, NativeGraphicsInstance instance)`: compares Scope, SceneIds and ExceptSceneIds as ordinal sets, and FollowScene.
  - `IReadOnlyList<(string RowId, string Name)> RowsTiedTo(string sceneId, IReadOnlyList<GraphicsPlaylistRow> rows)`: Only rows containing the scene, in playlist order.
  - `string BadgeText(GraphicsSceneTies ties, Func<string, string?> liveName)`:
    - Only with one scene → `"Interview"`;
    - Only with n scenes → `"Interview +2"`;
    - Except → `"not in Slides"` / `"not in Slides +1"`.
    - The live name wins over the stored name; a missing scene shows `"<stored> (scene removed)"`.
  - `GraphicsSceneTies WithNames(GraphicsSceneTies ties, IReadOnlyDictionary<string, string> liveNames)`.
  - `IReadOnlyList<string> Conflicts(IReadOnlyList<GraphicsPlaylistRow> rows, Func<GraphicsPlaylistRow, string> effectiveSlot, bool lowerThirdHidesTileNames)`: `"{scene}: {rowA} and {rowB} share the {Label} slot; only {rowA} enters."` for each pair of Only rows that share a scene and interact (P2's interact rule; `rowA` is first in playlist order).
- `NativeGraphicsInstance` gains:
  - `IReadOnlyList<string> SceneIds = []`, `IReadOnlyList<string> ExceptSceneIds = []`;
  - `bool FollowScene`, `string TieHold = ""`, `string TieRefusal = ""`, `bool TiePreview`.
- `NativeGraphicsState.SceneTies : NativeGraphicsSceneTies?` with:
  - `record NativeGraphicsSceneTies(string ProgramSceneId, string PreviewSceneId, NativeGraphicsNextCut? NextCut, NativeGraphicsLastCut? LastCut)`;
  - `NativeGraphicsLastCut { long Sequence; string FromSceneId, ToSceneId; IReadOnlyList<string> Entered, Exited, Held, Restored, Cleared, Yielded; }`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsSceneTiesModelTests.RoundTripKeepsIdsAndNames`.
  - `GraphicsSceneTiesModelTests.OldDocumentLoadsWithNoTies`: a schema-3 document without the fields → `SceneTies == null`, `SceneTieOfferDismissed == false`.
  - `GraphicsSceneTiesModelTests.InvalidTiesAreRefused`: 17 scenes, a duplicate id, an empty Only, mode `"sometimes"`.
  - `GraphicsSceneTiesModelTests.OnlyTiesRefusedOnGuestNamesListWebPageCaptionAndTileNames`, and `ExceptAllowedOnGuest`.
  - `GraphicsSceneTieRulesTests.WireForOnlyExceptAndNone`.
  - `GraphicsSceneTieRulesTests.BadgeTextUsesLiveNamesAndMarksRemovedScenes`.
  - `GraphicsSceneTieRulesTests.RowsTiedToListsOnlyRowsInPlaylistOrder`.
  - `GraphicsSceneTieRulesTests.ConflictsNameTwoLowerThirdsTiedToOneScene`.
  - `GraphicsCommandGatewayTests.TieFieldsAreAcceptedAndArraysValidated`: a 17-id array → `invalid-scope`.
  - `GraphicsCommandGatewayTests.CutTiesNeedsNoInstance`.
  - `NativeGraphicsStateTests.ParsesSceneTieFieldsAndLastCut`.
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter "FullyQualifiedName~GraphicsSceneTie|FullyQualifiedName~GraphicsCommandGateway|FullyQualifiedName~NativeGraphicsState|FullyQualifiedName~GraphicsDocumentStore"` → FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus all of MediaCore.Tests (0 failed). `GraphicsShellVectorTests` passes without regenerating vectors.
- [ ] **Step 5: Commit:** `"Shell scene tie model: only in / all except by scene id and name, native tie state, gateway (P3)"`

### Task 6: Playout sends ties, arms tied rows, strip and tally, control API

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.SceneTies.cs` (partial).
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.cs`:
  - `Ensure` (`:376-450`):
    - on create, add the tie keys only when `row.SceneTies` is non-null;
    - on an existing instance, send a tie-metadata update alone when `!SameWire`, before P2's slot update and the cue update.
  - `Observe` (`:285-325`):
    - `OnPreview` adds `TiePreview && CueRevision == 0` instances with `WithScene = true`;
    - the signature adds `TiePreview` and `TieHold`.
  - `GraphicsStripItem` (`:18`) gains `bool WithScene = false`, appended.
  - The P2 `HeldBy` label maps `"@scene"` to `GraphicsOperateWords.HiddenInThisScene`.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsOperateWords.cs`: add the words below.
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsPlayout.cs`: call `GraphicsPlayout.ArmTiedRowsAsync()` after the library loads, on library `Changed`, and on core epoch change.
- Modify: `GraphicsWorkspaceLibrary.Playlist.cs`: add `SaveRowTiesAsync` and `RefreshSceneTieNamesAsync`, following P2's `SaveRowSlotAsync`.
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs`: after `graphics.playlist.slot.set`, add `graphics.playlist.ties.set(rowId, mode, sceneIds)`.
- Modify: `native-shell/CoreVideoPro.Control/ControlState.cs:40`: `ControlGraphicsPlaylistRow` gains `string TieMode = ""` and `IReadOnlyList<string>? TieSceneIds = null`, appended after P2's `Slot`.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs`:
  - the supported id (`:83`);
  - a handler next to `graphics.playlist.hotkey.set` (`:530`);
  - `ControlPlaylist()` (`:887`) fills the new fields.
- Regenerate the contracts with the P2 Task 6 procedure:
  - `$env:COREVIDEO_WRITE_CONTROL_CONTRACT=1; dotnet test native-shell/CoreVideoPro.Control.Tests --filter ControlManifestExportTests`;
  - a `contracts/control.platforms.json` row `{"id":"graphics.playlist.ties.set","mac":"blocked","blockedOn":"GFX"}`;
  - `contracts/control.fixtures.json` cases: an unknown scene is refused, Only on a Guest row is refused, and a valid set succeeds;
  - `npm run contract:generate`, then `npm run contract:check`, then revert EOL-only diffs.
- Test:
  - `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsPlayoutSceneTiesTests.cs` (new; fakes as in `GraphicsPlayoutServiceTests.cs:49`);
  - `native-shell/CoreVideoPro.Control.Tests` (`ControlActionRegistryTests`, `ControlFixtureTests`).

**Interfaces:**
- `public Task<NativeGraphicsOperationResult> ArmTiedRowsAsync(CancellationToken ct = default)`:
  - For every row whose `SceneTies.Mode == Only` and `Refusal(row, Only) is null`, it runs `Ensure(EntryFor(row))`, which creates a hidden instance or syncs its metadata.
  - It runs at most once per `(CoreEpoch, tie signature)`; the signature joins row ids and scene ids.
  - An `instance-capacity` refusal is recorded through P1's `Refusal(rowId)` path with `GraphicsOperateWords.NotArmed`.
  - It never cues or shows anything.
- `GraphicsOperateWords` adds:
  - `HiddenInThisScene = "hidden in this scene"`;
  - `HiddenUntilNextCut = "hidden until the next cut into its scenes"`;
  - `WithScene(string scene) => $"with {scene}"`;
  - `NotArmed = "Not armed: the core holds 8 graphics. Remove one or untie a row."`;
  - `Scenes = "Scenes"`, `AllScenes = "All scenes"`, `OnlyIn = "Only in"`, `AllExcept = "All except"`, `TieToScene = "Tie to scene"`, `TiedToThisScene = "Graphics tied to this scene"`, `NoneTied = "None tied"`.
- `graphics.playlist.ties.set(rowId, mode, sceneIds)`:
  - `mode` is `""` (untie), `only` or `except`; `sceneIds` is comma-separated.
  - Refusals:
    - `"mode must be blank, only or except."`;
    - `"That playlist row does not exist."`;
    - `"scene '{id}' is not in this show."` (checked against `_vm.VisibleScenes`);
    - `"Choose at most 16 scenes."`;
    - `"Only in needs at least one scene."`;
    - `GraphicsSceneTieRules.Refusal` text.
  - Success saves the row with names from `VisibleScenes`, calls `ArmTiedRowsAsync`, and returns `"Saved. Program is unchanged; the ties apply from the next cut."`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsPlayoutSceneTiesTests.CreateCarriesTiesOnlyWhenTheRowHasThem`: an Only row → create body `scope == "scene"`, `sceneIds == ["interview"]`, `followScene == true`, `sceneId == ""`.
  - `GraphicsPlayoutSceneTiesTests.CreateWithoutTiesIsUnchanged`: the body has no `sceneIds`, `exceptSceneIds` or `followScene` key (vectors stay valid).
  - `GraphicsPlayoutSceneTiesTests.TieChangeIsSentAloneBeforeOtherUpdates`: the commands, in order, are `graphics.instance.update {target:"cue", scope, sceneIds, exceptSceneIds, followScene}` with no other keys, then the slot update (when one is due), then the cue path.
  - `GraphicsPlayoutSceneTiesTests.UntieSendsGlobalWithNoExceptions`.
  - `GraphicsPlayoutSceneTiesTests.ArmCreatesHiddenInstancesForOnlyRowsOncePerEpoch`: two Observe calls with one epoch → one create and no cue or trigger. A new epoch → a second create.
  - `GraphicsPlayoutSceneTiesTests.ArmReportsCapacityRefusalOnTheRow`: `Refusal(rowId) == NotArmed`.
  - `GraphicsPlayoutSceneTiesTests.TiePreviewInstancesAreOnPreviewWithScene`: `Strip.OnPreview[0].WithScene == true`.
  - `GraphicsPlayoutSceneTiesTests.SceneHoldIsHeldInThisScene`: `suspendedBy == ["@scene"]` → `Strip.Held[0].HeldBy == "hidden in this scene"`, not in `OnProgram`.
  - `GraphicsPlayoutSceneTiesTests.StripSignatureChangesWhenTiePreviewChanges`.
  - `ControlActionRegistryTests.RegistryExposesTheTiesId` (exact id and params), plus the fixture cases.
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter GraphicsPlayoutSceneTiesTests` and `dotnet test native-shell/CoreVideoPro.Control.Tests`.
- [ ] **Step 3: Implement and regenerate the contracts.**
- [ ] **Step 4: Run them and see them pass.**
  - MediaCore.Tests, Control.Tests and WinUI.Tests (`-p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true`) → 0 failed.
  - `npm run contract:check` → clean.
- [ ] **Step 5: Commit:** `"Playout sends scene ties, arms tied rows hidden, shows tie cues and scene holds; graphics.playlist.ties.set (P3)"`

### Task 7: Manage tie picker, purple badges, Tie to scene ▸, Graphics tied to this scene ▸, scene rename

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Themes/StudioTheme.xaml`: add `<SolidColorBrush x:Key="StudioSceneTieBrush" Color="#A78BFA" />` next to `StudioLiveBrush` (`:15`).
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsOnAirStripControl.cs` (`StudioBrushes`, `:383`):
  - add `public static Brush SceneTie => Lookup("StudioSceneTieBrush", 0xA7, 0x8B, 0xFA);`;
  - a `WithScene` Preview chip reads `WithScene(<scene name>)` and has no ✕.
- Create: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsSceneTiePicker.cs`. It is a flyout content:
  - a `RadioButtons` group: All scenes / Only in / All except;
  - one `CheckBox` per `VisibleScenes` entry;
  - removed-scene ties listed checked, with "(scene removed)";
  - Save and Cancel buttons;
  - the refusal text inline.
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.cs`:
  - **Manage:**
    - a "Scenes" column button showing `BadgeText` (or "All scenes"), which opens the picker;
    - Save calls `SaveRowTiesAsync`, then `ArmTiedRowsAsync`;
    - a conflicts line under the header from `GraphicsSceneTieRules.Conflicts`.
  - **Rail:**
    - a purple badge (`StudioBrushes.Badge` with Foreground `SceneTie`) after the P2 slot badge;
    - a dim note `HiddenUntilNextCut` when the row's instance has `TieHold == "hidden-until-entry"`;
    - both set only when their text changes.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/GraphicsRowMenuBuilder.cs`:
  - `BuildItems` gains an appended `IReadOnlyList<(string SceneId, string Name)>? scenes = null`;
  - when it is non-null, a "Tie to scene ▸" submenu goes after P2's "Slot ▸", with:
    - "All scenes" (checked when untied);
    - one item per scene, checked when the Only ties contain it; choosing it toggles membership through `graphics.playlist.ties.set` with args `[rowId, "only"|"", csv]`;
    - a separator;
    - "Choose scenes…" → `ui.edit.open [edit://graphic-row/<rowId>]`.
  - A row with `Refusal(row, Only) != null` shows the submenu disabled with that reason.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/SceneMenuBuilder.cs` (P6): when `TiedRows` is non-null and empty, the submenu has one disabled child `NoneTied` with the reason "tie rows in Graphics, Manage".
- Modify: `StudioWorkspace.SceneNaming.cs` and `SourcesPage.SceneNaming.cs` (P6 `OnSceneMenuOpening`): pass `TiedRows: GraphicsSceneTieRules.RowsTiedTo(id, studio.GraphicsPlayout.Playlist)`.
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.SceneNaming.cs`: after `RenameScene(sceneId, trimmed)` in the rename command (`:47`), add `_ = GraphicsLibrary.RefreshSceneTieNamesAsync(sceneId, trimmed);`.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/GraphicsWorkspaceLayoutProbe.cs` and `StudioWorkspaceLayoutProbe.cs`: the checks below, with state injected the way the P2 probe checks do.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsRowMenuBuilderTests.cs`, `SceneMenuBuilderTests.cs`, and the probes.

**Interfaces:**
- `Task<bool> GraphicsWorkspaceLibrary.SaveRowTiesAsync(string rowId, GraphicsSceneTies? ties)`
- `Task<bool> GraphicsWorkspaceLibrary.RefreshSceneTieNamesAsync(string sceneId, string name)`: writes only when a stored name differs; never touches Program.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsRowMenuBuilderTests.TieToSceneSubmenuChecksTiedScenesAndNeverChangesProgram`: the action id is not in P1's Program allow-list.
  - `GraphicsRowMenuBuilderTests.TieToSceneDisabledWithReasonOnAGuestRow`.
  - `SceneMenuBuilderTests.TiedRowsSubmenuListsRowsAndSaysNoneTiedWhenEmpty`.
  - Probe checks:
    - `manage-tie-picker-only-in-saves-scene-id-and-name`: the document row gets `{Mode:"only", Scenes:[{SceneId:"interview", SceneName:"Interview"}]}`.
    - `manage-tie-picker-guest-only-in-disabled-with-reason`.
    - `manage-tie-change-leaves-program-unchanged`: no `graphics.instance.trigger` sent and `ActiveSceneId` unchanged.
    - `manage-tie-conflict-line-names-both-rows`.
    - `rail-scene-badge-purple-only-in-interview`: text `"Interview"`, `Foreground == StudioBrushes.SceneTie`.
    - `rail-scene-badge-not-in-slides`.
    - `rail-preview-chip-says-with-interview`.
    - `rail-held-chip-hidden-in-this-scene`.
    - `rail-row-note-hidden-until-next-cut`.
    - `scene-menu-graphics-tied-lists-rows-and-edits-the-row` (opens `edit://graphic-row/logo`).
    - `scene-rename-refreshes-tie-names`.
    - `rail-tie-badge-refresh-does-not-rebuild-rows`: the row container keeps its identity across 10 strip ticks.
- [ ] **Step 2: Run them and see them fail.**
  - The WinUI.Tests filter `GraphicsRowMenuBuilderTests|SceneMenuBuilderTests`.
  - `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64`, then `powershell -File scripts/test-studio-layout.ps1` → the new checks FAIL and the existing ones PASS.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass.** Save probe screenshots as `ui-quality` evidence: the Manage Scenes column and open picker, rail badges, the Preview "with" chip, the held chip, the scene menu with tied rows.
- [ ] **Step 5: Commit:** `"Manage scene tie picker, purple rail badges, Tie to scene and Graphics tied to this scene menus (P3)"`

## Phase C: shot layouts (slice 3.3, sonnet)

### Task 8: Layout reconciliation (PlayOutOthers wins) and the migration offer

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsSceneTieMigration.cs` (pure).
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.cs` `CueLayout` (`:227-282`) and `GraphicsPlayoutService.Layouts.cs`:
  - after the scene select succeeds (both the plain path at `:263` and `PrepareLayout`), and before any cue, when `layout.SceneId.Length > 0`, send `graphics.cut.ties {sceneId: layout.SceneId, suppressEntries: layout.PlayOutOthers}`. A refusal refuses the layout: `"{layout}: could not set the scene's tied graphics for this Take: {reason}"`.
  - Layout cancel (`graphics.layout.cancel`, the prepared-layout cancel in `.Layouts.cs`) sends `{sceneId:"", suppressEntries:false}`.
- Modify: `GraphicsSceneTieRules.cs`: add `LayoutHint`.
- Modify: `GraphicsPlayoutControl.cs` (Manage):
  - the layout editor shows `LayoutHint` under each layout;
  - a dismissible notice `"Shot layouts can travel as scene ties. Review…"` appears when `!Document.SceneTieOfferDismissed && Offers(...).Count > 0`;
  - Review opens a `ContentDialog`, "Scene ties from shot layouts", with one unchecked `CheckBox` per offer, its notes, and the buttons "Convert selected", "Not now" and "Don't ask again".
  - Convert writes rows, layouts and the flag in one `SavePlaylistAsync(rows, layouts)`, logs each line to `launch.log`, then calls `ArmTiedRowsAsync`.
- Modify: `docs/reference/graphics-playout.md`: in Shot Layouts (`:1028`), add the reconciliation paragraph (one-off tie, riders win, `PlayOutOthers` suppresses ties for that Take, ordinary vs guarded) and the migration offer.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsSceneTieMigrationTests.cs`, `GraphicsPlayoutSceneTiesTests.cs` (layout cases), probes.

**Interfaces:**
- `public sealed record LayoutTieOffer(string LayoutId, string LayoutName, string SceneId, IReadOnlyList<string> RowIdsToTie, IReadOnlyList<string> Notes);`
- `public static IReadOnlyList<LayoutTieOffer> GraphicsSceneTieMigration.Offers(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts)`:
  - A layout qualifies when its `SceneId` is non-empty and at least one of its rows is convertible.
  - A row is convertible when: `Refusal(row, Only) is null`; it has no `layout.RowSettings` entry; its ties are null or Only without that scene.
  - Notes, exact:
    - an untied row: `"{Row} will hide when you cut away from {Scene}; today it stays up."`;
    - a kept row: `"{Row} stays in the layout ({reason})."`, where reason is one of `it shows more than one graphic`, `it has values set by this layout`, `it is set to hide in {Scene}`, `it is a Web page or Caption row`, `Tile names`.
- `public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<ShotLayout> Layouts, IReadOnlyList<string> Log) Apply(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts, IReadOnlyCollection<string> acceptedLayoutIds, IReadOnlyDictionary<string, string> sceneNames)`:
  - It is pure.
  - Each accepted offer adds its scene to each convertible row's Only ties (creating Only when null), and removes those rows from the layout's `RowIds`. The layout keeps its scene, hotkey, `PlayOutOthers` and other rows.
  - Log: `"Layout '{L}': {Row} now shows on every cut into {Scene}."` plus each kept note.
  - An empty `acceptedLayoutIds` returns the inputs unchanged with an empty log.
- `public static string GraphicsSceneTieRules.LayoutHint(ShotLayout layout, IReadOnlyList<GraphicsPlaylistRow> rows, Func<string, string> sceneName)`:
  - `PlayOutOthers` with tied rows → `"Taking this layout keeps {names} (tied to {scene}) off for that Take."`;
  - otherwise, tied rows not in the layout → `"Also brings {names}, tied to {scene}."`;
  - else `""`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsSceneTieMigrationTests.DefaultLayoutsOfferTitleAndLogoButKeepGuestRows`. Input: default rows and `DefaultShotLayouts()` (`GraphicsWorkspaceLibrary.Playlist.cs:39-44`), after the P2 Tile names migration. `open` offers `[title, logo]` with 2 "will hide when you cut away" notes; `two-up` offers nothing.
  - `GraphicsSceneTieMigrationTests.NothingConvertsWithoutAcceptance`.
  - `GraphicsSceneTieMigrationTests.ApplyTiesRowsAndTrimsTheLayout`: `open.RowIds == []`, `title.SceneTies == {only, [{intro, "Intro"}]}`, and the log has 2 lines.
  - `GraphicsSceneTieMigrationTests.RowsWithLayoutValuesOrExceptOrManyGraphicsStay`.
  - `GraphicsSceneTieMigrationTests.TwoLayoutsOnOneSceneUnion`.
  - `GraphicsSceneTieMigrationTests.ApplyIsIdempotent`.
  - `GraphicsPlayoutSceneTiesTests.CueLayoutWithPlayOutOthersArmsSuppressionForItsScene`: the first command after the scene select is `graphics.cut.ties {sceneId:"intro", suppressEntries:true}`.
  - `GraphicsPlayoutSceneTiesTests.CueLayoutWithoutPlayOutOthersClearsSuppression` (`suppressEntries:false`).
  - `GraphicsPlayoutSceneTiesTests.LayoutWithoutASceneSendsNoCutTies`.
  - `GraphicsPlayoutSceneTiesTests.CancelPreparedLayoutClearsTheArm`.
  - `GraphicsSceneTieRulesTests.LayoutHintSaysAlsoBringsOrKeepsOff`.
  - Probe checks:
    - `manage-scene-tie-offer-lists-layouts-unchecked`;
    - `scene-tie-offer-never-applies-on-load` (the document bytes are unchanged after launch);
    - `manage-layout-hint-also-brings-tied`.
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter "FullyQualifiedName~GraphicsSceneTieMigration|FullyQualifiedName~GraphicsPlayoutSceneTies|FullyQualifiedName~GraphicsSceneTieRules"`, plus the probe.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass.**
  - All .NET test projects → 0 failed.
  - The Release WinUI build, then `scripts/test-studio-layout.ps1` → every check PASS.
  - Save the offer dialog screenshot.
- [ ] **Step 5: Commit:** `"Shot layouts reconcile with scene ties (PlayOutOthers wins for its Take); migration offered, never silent (P3)"`

## Phase D: docs and acceptance

### Task 9: Docs, full local gate, acceptance evidence

**Files:**
- Modify: `docs/reference/graphics-playout.md`:
  - a "Scene ties" section after "Slots": operator model, Only in / All except, the badge, Preview "with" chips, hidden until next cut, held in this scene, Web page/Caption/Guest limits, the arming cap;
  - "Control API" (`:1234`): `graphics.playlist.ties.set`;
  - "Rules to keep" (`:1322`): tie decisions live in the core only (one funnel, one `planCut`).
- Modify: `docs/reference/scenes.md`, "consumers that cue catalog ids": ties persist by scene id plus name; rename refreshes names; a removed scene leaves its ties marked "(scene removed)"; solo scenes are cuts.
- Modify: `CLAUDE.md`, the graphics-playout row: append "**Scene ties** (P3): `sceneIds`/`exceptSceneIds`/`followScene`, one core funnel (`observeProgramScene` from `loadSceneGraph`), Take riders win, `PlayOutOthers` suppresses ties, Preview projection, purple badges, layout migration offer".
- Modify: `CHANGELOG.md` `[Unreleased]` (CRLF on disk; edit as bytes).

- [ ] **Step 1: Run the full local gate** (execution doc table):
  1. `dotnet test` on MediaCore.Tests, Control.Tests and WinUI.Tests (WinUI flags as in Task 6) → 0 failed.
  2. `npm run build:native-dev`, then `native/build-dev/corevideo-native-tests.exe` → `N tests passed, 0 failed.`
  3. `powershell -c "(Get-Item native/build-dev/corevideo-native.exe).Length -lt 5MB"` → `True`.
  4. GCC: recorded as skipped (no toolchain).
  5. The raster reference shows zero diff (Task 4 command).
  6. `npm run contract:check` → clean.
  7. The Release WinUI build, then `scripts/test-studio-layout.ps1` → every check PASS.
  8. Companion and show engine are untouched: no run.
- [ ] **Step 2: Fill in the `ui-quality` evidence table.**
  - Screenshots:
    - Manage Scenes column populated, with the picker open;
    - a conflict line;
    - rail badges, the "with Interview" chip and the held chip;
    - an empty playlist;
    - a refusal (Not armed);
    - core reconnecting;
    - the migration dialog;
    - 1280×720 and 4K.
  - Keyboard: the Menu key → Tie to scene ▸ → a scene. Focus stays on the row after a strip refresh.
  - Contrast: `#A78BFA` on `StudioPanelBrush`.
  - List anything unchecked as unverified.
- [ ] **Step 3: Commit:** `"Scene ties docs and acceptance evidence (P3)"`
- [ ] **Step 4: Owner acceptance on an installed build** (spec 7, P3), after P1–P6 are integrated:
  - cutting between two scenes brings and removes their tied graphics;
  - the LIVE bug stays except in its excluded scene;
  - Preview shows the tied graphics before the Take.

  Also check these by API, without input injection:
  - a multiview double-click solo and a `graphics.layout.take` cut obey the same rules (`sceneTies.lastCut` in `GET /snapshot`);
  - a Hide holds until the next entry.
