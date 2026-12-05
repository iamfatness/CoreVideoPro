# Graphics Operate P2: Slots (plus core row thumbnails) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Every graphic has a slot. Showing into an occupied slot hides the occupant with its own exit and shows the new graphic, atomically in the core, on every path (rail, API, OSC, Companion, Take, layouts, automation). A Full screen hides the Lower third and Tile names slots and restores them. A regular lower third hides Tile names by default. Operators see "will replace …" before every Show and set a row's slot in Manage. Multi-guest shot layouts move to a Tile names row (a stub until P4). Rail rows show a thumbnail the core renders from the row's template and fields.

**Architecture:**
- **Core is the rule engine (spec 4, design call).** `GraphicsInstances` owns slot occupancy, the new `suspended` and `waiting-for-slot` visibility states, replace timing and the per-show slot settings. Every way an instance reaches Program already funnels through `GraphicsInstances::show()` (`native/src/graphics/GraphicsInstances.cpp:1188`): trigger show (`:735-750`), the deferred `showPending` reveal in `observe()` (`:1045`), `commitLayoutTake` (`:1232`) and `promoteCuedForTake` (`:1261`, called from `MediaCore::beginTakeTransition`, `native/src/core/MediaCore.cpp:1589`). Slot claiming goes there, so no path can bypass it.
- **The shell only configures and displays.** MediaCore services compute a row's default slot from its template, send `slot`/`stack`/`slotGroup` on instance commands, send the per-show settings, and turn the core's published occupancy into the "will replace" hint. The shell never predicts Program on its own.
- **Thumbnails ride the existing package worker.** `GraphicsTemplateRegistry`'s worker already renders library thumbnails (`GraphicsTemplateRegistry.cpp:185-205`, `GraphicsThumbnail.cpp`). A new passive cache class queues per-row jobs that the same worker renders with the row's resolved `GraphicsTemplateInput`, so the thumbnail uses Program's own brand and field resolution.
- **Mac stays untouched by construction.** An instance created without `slot` is `free`, which is exactly today's behaviour. The C# senders add slot fields only when constructed with `slotsEnabled: true` (production), so the shared `contracts/graphics-shell/*.vectors.json` transcripts, which the Swift shell replays, stay byte-identical.

**Tech Stack:** C++20 native core (vendored gtest, `native/tests`), C# / .NET 9, WinUI 3, xUnit (MediaCore.Tests, Control.Tests, WinUI.Tests), the WinUI probes (`scripts/test-studio-layout.ps1`), contract generator (`npm run contract:generate|check`).

**Spec:** `docs/superpowers/specs/2026-11-28-graphics-operate-design.md`, sections 3, 4 ("Where slot rules run"), 6.1 (row thumbnail, slot badge), 6.2, 7 P2. Execution: `docs/superpowers/plans/2026-11-28-graphics-operate-execution.md` slices 2.1-2.4.

**Depends on P1 (merged into `feat/graphics-operate`).** Consumed names: `GraphicsOperateWords.WillReplace(string)`, `GraphicsPlayoutMode { Full, Rail, Manage }`, `GraphicsRailControl`, `GraphicsRowMenuBuilder.BuildItems(...)` / `GraphicsMenuItem`, `GraphicsPlayoutService.Refusal(rowId)` / `RefusalChanged`, `GraphicsStripItem` (with P1's `OnAirSinceUtc`, `AutoOutDeadlineUtc`), `ControlGraphicsPlaylistRow(Id, Kind, Name, Hotkey, PlayOutAfterMs, OnProgram, OnPreview, UpdatePending)`, `graphics.row.toggle`, row kinds `WebPage`/`Caption`, `GraphicsPlaylistRow.Feed`.

## Global Constraints

- **Slot wire strings (exact, closed enum):** `lower-third`, `tile-names`, `corner-tl`, `corner-tr`, `corner-bl`, `corner-br`, `scoreboard`, `ticker`, `clock`, `full-screen`, `free`. Every slot except `free` has capacity 1. `tile-names` holds one **group**: members share `slotGroup`.
- **`stack: true` means the instance behaves as `free`.** It neither replaces nor is replaced. `slot` is kept for display.
- **Absent `slot` = `free`.** Absent `stack` = false. Every existing client, test and the Mac shell keeps today's behaviour.
- **Replace timing:** `replaceTiming` is `"overlap"` (default: the new entrance starts when the occupant's exit starts) or `"wait"` (the new entrance starts when the occupant's exit ends). The same timing governs restoring suspended instances.
- **Suspension:** a Full screen suspends every Lower third and Tile names occupant; a Lower third suspends Tile names occupants when `lowerThirdSuspendsTileNames` is true (default true). Suspended instances keep their Program revision and prepared resource, play their exit, publish `visibility: "suspended"`, and replay their entrance when no suspender remains. Never removed.
- **Visibility strings added:** `suspended`, `waiting-for-slot`. Existing strings unchanged.
- **No Program change without an explicit action.** Changing a row's slot never changes Program. An on-air instance occupies its new slot from its next Show. Cues never claim slots; only Program presentation does. A Rehearsal cue never displaces Program.
- **API ids never renamed.** New core command types: `graphics-slots-configure`, `graphics-template-thumbnail`. New control ids: `graphics.playlist.slot.set`, `graphics.slots.settings.set`.
- **Words (UI only):** slot labels "Lower third", "Tile names", "Corner bug · top left", "Corner bug · top right", "Corner bug · bottom left", "Corner bug · bottom right", "Scoreboard", "Ticker", "Clock", "Full screen", "Free". "Stack instead" for the override. Hints use `GraphicsOperateWords.WillReplace(label)` ("will replace …") from P1.
- **Mac/Linux compile safety (shared native code):** `GraphicsInstances.*`, `GraphicsSlots.h`, `GraphicsInstanceThumbnails.*`, `GraphicsTemplateRegistry.*` and `GraphicsThumbnail.*` compile on MSVC, Apple clang and GCC. Use only the standard library, with no Windows types and no `std::format`. Raster calls stay inside the existing `#if ... COREVIDEO_WITH_D3D11` / `COREVIDEO_WITH_METAL` branches of `GraphicsThumbnail.cpp`, and both branches use the same new inputs. The reviewer checks both.
- **Honest reporting:** a suspended instance is not "on Program" for tally (UI, OSC, Companion). It is listed as held, with the reason.
- **Anti-goals:** no output tolerance change; no shell layout stutter (row hint and thumbnail updates touch only the changed row's elements); one path per graphic.

## Review Focus

1. **The suspender is hidden, cleared, replaced or loses its source** (`observeSources` retire at `:959-965`, clock `finishAction=hide` at `:1305`, `graphics-program-clear`, automation `hide-automatic`, authority `legacy`). Every path must release or transfer its suspensions. No instance may stay `suspended` with an empty `suspendedBy` (Task 2).
2. **Wait timing with an occupant whose exit is `none`** must collapse to an immediate show. A Hide of the waiter cancels the wait and shows nothing (Task 3).
3. **An ordinary Take with two cued lower thirds:** exactly one reaches Program (the most recently cued), and the other stays on Preview, not lost (Task 4).
4. **Core restart (new epoch):** the shell re-sends `graphics-slots-configure` once (driven by `slots.configured == false`), never in a loop, and thumbnails re-request (Task 6, Task 10).
5. **Snapshot weight:** the thumbnail list stays at 16 subjects or fewer, each PNG 64 KiB or less, and the shell decodes a PNG only when its key changes (Task 9, Task 10; operator-stutter anti-goal).

---

## Phase A: core slots (slice 2.1, opus)

### Task 1: `slot`/`stack`/`slotGroup` on instance commands, occupancy, replace (overlap)

**Files:**
- Create: `native/src/graphics/GraphicsSlots.h` (header-only).
- Modify: `native/src/graphics/GraphicsInstances.h`
  - `Instance` (`:72-96`): add fields.
  - Private section: add methods and `lastReplaced_`, `lastSuspended_`.
- Modify: `native/src/graphics/GraphicsInstances.cpp`
  - `actionKeys` (`:374-383`): add `slot`, `stack`, `slotGroup` to create and update.
  - Value loop (`:386-425`): `stack` must be a bool, otherwise refuse with `invalid-slot`.
  - Create (`:545-588`): parse and store.
  - Update (`:611-622`): add a slot-metadata branch next to the rack-metadata branch.
  - `show()` (`:1188`): split into `claimSlot` plus `present`.
  - `finish()` (`:342`): append the lists.
  - `publish()` (`:1342`): new instance keys and top-level `slots`.
  - `apply()` start (`:361`): clear the lists.
- Modify: `native/CMakeLists.txt`. Add `tests/GraphicsSlotsTest.cpp` to `corevideo-native-tests` (`:984`) and `corevideo-graphics-tests` (`:1295`).
- Test: `native/tests/GraphicsSlotsTest.cpp` (new). Copy `requestFor`/`readyFor`/`rowFor` from `GraphicsInstancesTest.cpp:1145-1175` into its anonymous namespace, and add the helper `createSlotted(state, id, slot, stack=false, group="")`. It uses `compact-solid`, `scope:"global"`, fields `{name: id}` and `animations {in:{type:"none",direction:"left",easing:"linear",durationMs:0}, out:{type:"fade",direction:"left",easing:"linear",durationMs:200}}`. Each test builds `GraphicsInstances state{"test-core", [&]{ return now; }}` with `double now = 0`.

**Interfaces:**
- Produces (`GraphicsSlots.h`, namespace `corevideo::graphics`):
  - `enum class GraphicsSlot { LowerThird, TileNames, CornerTopLeft, CornerTopRight, CornerBottomLeft, CornerBottomRight, Scoreboard, Ticker, Clock, FullScreen, Free };`
  - `std::optional<GraphicsSlot> parseGraphicsSlot(std::string_view)` and `std::string_view graphicsSlotName(GraphicsSlot)`, using the wire strings in Global Constraints.
  - `struct GraphicsSlotSettings { bool waitForExit = false; bool lowerThirdSuspendsTileNames = true; bool configured = false; uint64_t revision = 0; };`
- `Instance` gains:
  - `GraphicsSlot slot = GraphicsSlot::Free; bool stack = false; std::string slotGroup;`
  - `std::optional<GraphicsSlot> occupied;` (set by `present`, cleared whenever Program presence ends)
  - `std::set<std::string> suspendedBy; std::string replacedBy;`
  - `std::string slotWaitFor; std::shared_ptr<const Revision> slotWaitRevision; std::shared_ptr<const GraphicsPreparedResource> slotWaitResource;` (used in Task 3)
- Private methods:
  - `GraphicsSlot effectiveSlot(const Instance&) const` (returns `Free` when `stack`)
  - `bool claimSlot(Instance& incoming)` (true = present now)
  - `void present(Instance&, std::shared_ptr<const Revision>, std::shared_ptr<const GraphicsPreparedResource>)`: today's `show()` body, parameterised.
  - `void evict(Instance& occupant, const std::string& by)`
  - `void endProgramPresence(Instance&)`
- Command rules:
  - `slotGroup` is valid only with `slot:"tile-names"` (validId, 64 chars or fewer). Otherwise refuse with `invalid-slot-group`. An unknown slot string is refused with `invalid-slot`.
  - On update, `slot`/`stack`/`slotGroup` must come alone with `target:"cue"`, like `label`/`rackOrder`. Otherwise refuse with `graphics-slot-metadata-must-be-separate`. Success reason: `graphics-slot-metadata-updated`. The revision is not bumped and Program is untouched.
- Result: `lastResult_` and the operation record gain `"replacedInstanceIds": [..]` and `"suspendedInstanceIds": [..]`, each present only when non-empty.
- Snapshot:
  - Per instance: `"slot"`, `"stack"`, `"slotGroup"`, `"occupiedSlot"` (`""` when none), `"suspendedBy"` (sorted array), `"replacedBy"`, `"slotWaitFor"`.
  - Top level: `"slots": {"replaceTiming": "overlap"|"wait", "lowerThirdSuspendsTileNames": bool, "configured": bool, "revision": n, "occupancy": {"<slot>": [instanceId…]}}`. It carries all ten non-free slots, each with an array (possibly empty) in `rackOrder`.

- [ ] **Step 1: Write failing tests** in `GraphicsSlotsTest.cpp`:
  - `GraphicsSlots.AbsentSlotIsFreeSoTwoLowerThirdsStillStack`: create `a`,`b` without `slot` and show both. Both have `visibility == "on-air"`, and the result has no `replacedInstanceIds` key.
  - `GraphicsSlots.SecondLowerThirdReplacesTheFirstUsingItsOwnExit`:
    - `a`,`b` are `lower-third`. Show `a`, then show `b` at `now=0`.
    - Result `replacedInstanceIds == ["a"]`. `rowFor(a).visibility == "exiting"`. `rowFor(b).visibility == "on-air"`. `occupancy["lower-third"] == ["b"]`.
    - At `now=250` after `state.observe(ProgramFrame{})`: `rowFor(a).visibility == "hidden"` and `rowFor(a).replacedBy == "b"`.
  - `GraphicsSlots.BugAndClockCoexist`: `corner-tr` + `clock` are both `on-air`. Occupancy holds one id each.
  - `GraphicsSlots.StackInsteadNeitherReplacesNorIsReplaced`: `a` is `lower-third`; `s` is `lower-third` with `stack:true`; `b` is `lower-third`. Show `a`, `s`, `b`. `s` stays `on-air`, `a` is `exiting`, and `occupancy["lower-third"] == ["b"]`.
  - `GraphicsSlots.SlotChangeOnAnOnAirInstanceWaitsForItsNextShow`: `a` is `lower-third` on air. Update `{target:"cue", slot:"free"}` gives reason `graphics-slot-metadata-updated`. `occupancy["lower-third"]` still `== ["a"]`, `rowFor(a).revision` is unchanged, and `rowFor(a).slot == "free"`.
  - `GraphicsSlots.SlotMetadataMixedWithFieldsIsRefused`: reason `graphics-slot-metadata-must-be-separate`.
  - `GraphicsSlots.SlotGroupOutsideTileNamesIsRefused` (`invalid-slot-group`) and `GraphicsSlots.UnknownSlotIsRefused` (`invalid-slot`).
  - `GraphicsSlots.ReshowingTheOccupantReplacesNothing`: show `a` twice. The second result has no `replacedInstanceIds`.
- [ ] **Step 2: Build and run, see them fail.**
  - `npm run build:native-dev`
  - `native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsSlots.*`
  - Expected: compile error or failures (fields unknown: `unsupported-request-field`).
- [ ] **Step 3: Implement.**
  - `show(instance, fromCue)` becomes: pick `revision`/`resource` as today; `if (claimSlot(instance)) present(instance, revision, resource);`.
  - `claimSlot` for a non-free effective slot `S`: every other instance with `occupied == S` (for `tile-names`, only those with a different `slotGroup`) is evicted.
  - `evict`:
    - sets `occupant.replacedBy = incoming.id` and records the id in `lastReplaced_`;
    - calls `automation_.manual(occupant.id)` (the `commitLayoutTake` precedent at `:1242`, so a rule never re-fights the operator);
    - then `startHide` when the occupant is visible, or the clear path (`:777`) when it is suspended.
  - `present` sets `occupied = effectiveSlot` (`nullopt` for `Free`) and clears `replacedBy`.
  - `endProgramPresence` clears `occupied`. Call it at every place that resets `program` (`:497`, `:511`, `:525`, `:777`, `:963`, `:1306`, `:1331`).
- [ ] **Step 4: Run them and see them pass.**
  - Then run the whole suite: `native/build-dev/corevideo-native-tests.exe`. Expected: `N tests passed, 0 failed.`
  - `GraphicsInstances.*` is unchanged, which proves absent = free.
- [ ] **Step 5: Commit:** `git commit -m "Core graphics slots: slot/stack on instance commands, occupancy, replace with the occupant's exit (P2)"`

### Task 2: Suspended state (Full screen; Lower third over Tile names) and restore

**Files:**
- Modify: `native/src/graphics/GraphicsInstances.h` and `.cpp`
  - `claimSlot`: suspension rules.
  - `advanceAnimations` (`:1330`): a suspended instance keeps `program` when its exit finishes.
  - `append` (`:913`, `:919`): already skips a hidden phase, so nothing changes there.
  - Trigger `hide`/`clear` (`:773-783`): a suspended target takes the clear path.
  - `publish` (`:1380`): `"suspended"`.
  - `graphics-instance-remove` (`:786`): still refused while `program` is set.
- Test: `native/tests/GraphicsSlotsTest.cpp`

**Interfaces:**
- Private methods:
  - `void suspend(Instance& target, const std::string& by)`: inserts `by` into `suspendedBy`, records `target.id` in `lastSuspended_`, and calls `startHide` when the target is visible.
  - `void releaseSuspensionsBy(const std::string& id, const std::string& transferTo = {})`: removes `id` from every `suspendedBy` (or replaces it with `transferTo`). Any instance whose set becomes empty while `program` is set restores with `startEntrance(instance, now)`.
- Rules, all inside `claimSlot` for incoming effective slot `S`:
  1. `S == full-screen`: every occupant of `lower-third` and `tile-names` is suspended by `incoming`. Replacing another full screen calls `releaseSuspensionsBy(old, incoming.id)` (a transfer, no flicker).
  2. `S == lower-third` and `lowerThirdSuspendsTileNames`: every `tile-names` occupant is suspended by `incoming`. Replacing another lower third transfers the same way.
  3. `S == tile-names`: every `lower-third` occupant is evicted (a regular hide, reported in `replacedInstanceIds`). Ruling: the most recent explicit Show is the one the operator sees; spec 6.2 only defines the opposite direction.
  4. `S` in {`lower-third`, `tile-names`} while a `full-screen` occupant other than `incoming` exists: `incoming` presents, then is immediately suspended by that full screen. It never becomes visible, and it publishes `suspended`.
- Release points:
  - `startHide` of an instance calls `releaseSuspensionsBy(id)` in overlap mode.
  - Every `endProgramPresence` (clear, retire, `program-clear`, clock finish-hide, `hide-automatic`, authority `legacy`) calls it unconditionally.
  - `graphics-program-clear` also empties every `suspendedBy`.
- Publish: `visibility` is `"suspended"` when `program` is set, `suspendedBy` is non-empty and the motion phase is `hidden`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsSlots.FullScreenSuspendsLowerThirdAndRestoresItWhenItHides`:
    - `lt` (`lower-third`) on air with Program revision `r`. Show `fs` (`full-screen`) at `now=0`.
    - The result has `suspendedInstanceIds == ["lt"]`. At `now=250`: `rowFor(lt).visibility == "suspended"`, `programRevision == r`, `suspendedBy == ["fs"]`.
    - Hide `fs` at `now=1000`: `rowFor(lt).visibility == "on-air"` and `suspendedBy == []`.
  - `GraphicsSlots.FullScreenSuspendsTileNamesGroup`: `t1`,`t2` are `tile-names` with group `tn`. After the Full screen shows, both are suspended. After it hides, both are `on-air`.
  - `GraphicsSlots.ALowerThirdShownUnderAFullScreenStaysSuspended`: `fs` on air, then show `lt`. `rowFor(lt).visibility == "suspended"` at `now=0`, and no layer for `lt` in `append(plan,false)`.
  - `GraphicsSlots.ReplacingAFullScreenTransfersSuspensions`: `fs1` suspends `lt`; show `fs2`. `rowFor(lt).suspendedBy == ["fs2"]` and it is still `suspended`.
  - `GraphicsSlots.LowerThirdSuspendsTileNamesByDefaultAndRestoresThem`: `t1` (group `tn`) on air; show `lt`. `t1` suspended; hide `lt`, then `t1` is `on-air`.
  - `GraphicsSlots.LowerThirdUnderBothSuspendersRestoresOnlyWhenBothEnd`: `t1` suspended by `fs` and `lt`. Hide `lt`: still `suspended`, `suspendedBy == ["fs"]`.
  - `GraphicsSlots.ShowingTileNamesHidesTheLowerThird`: `lt` on air; show `t1`. The result has `replacedInstanceIds == ["lt"]`.
  - `GraphicsSlots.HidingASuspendedInstanceClearsItWithoutRestore`: hide the suspended `lt`, then `programRevision == 0` and `visibility == "hidden"`. Hiding `fs` later shows nothing for `lt`.
  - `GraphicsSlots.ProgramClearLeavesNoSuspensions` (Review Focus 1): every instance has `suspendedBy == []` and `occupancy` arrays are empty.
  - `GraphicsSlots.SuspenderSourceRetiredRestoresTheSuspended`: create `fs` bound with `binding(state)` from `GraphicsInstancesTest.cpp:197`, then call `observeSources({}, 2)`. `lt` is `on-air`.
- [ ] **Step 2: Run them and see them fail:** `native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsSlots.*`.
- [ ] **Step 3: Implement** the rules above.
- [ ] **Step 4: Run them and see them pass,** plus the full native suite (`0 failed`).
- [ ] **Step 5: Commit:** `"Core graphics slots: suspended state for Full screen and Lower third over Tile names (P2)"`

### Task 3: Per-show slot settings (`graphics-slots-configure`) and wait timing

**Files:**
- Modify: `native/src/graphics/GraphicsInstances.cpp`
  - `actionKeys`: add `{"graphics-slots-configure", {"replaceTiming", "lowerThirdSuspendsTileNames"}}`.
  - Value loop: `lowerThirdSuspendsTileNames` must be a bool, otherwise refuse with `invalid-slot-settings`.
  - New branch `if (type == "graphics-slots-configure")` placed before the `instanceId` check (`:531`). The literal `type == "..."` form is required by `ContractParity.ProductionBuilderCommandsAreInTheLiveDispatcher`.
  - `claimSlot` in wait mode; `advanceAnimations` completes waits; `publish` gains `"waiting-for-slot"`.
- Modify: `native/src/core/Protocol.h`. Add `"graphics-slots-configure"` and `"graphics-template-thumbnail"` (the second is used in Task 9; add both now so the parity tests change once) to `kNativeMediaCoreCommandTypes` (67 → 69) and `kCoreRequestTypes` (51 → 53).
- Modify: `native/src/rpc/JsonRpcServer.cpp:430-433`. Add `hasType(request, "graphics-slots-configure") || hasType(request, "graphics-template-thumbnail")` to the graphics route.
- Test: `native/tests/GraphicsSlotsTest.cpp`, `native/tests/ContractParityTest.cpp` (unchanged; it must still pass).

**Interfaces:**
- Command `graphics-slots-configure {replaceTiming: "overlap"|"wait", lowerThirdSuspendsTileNames: bool}`.
  - Both keys are required. A bad value is refused with `invalid-slot-settings`.
  - Success: `configured = true`, `++revision`, reason `graphics-slots-configured`.
  - Nothing on Program changes. A new setting applies from the next claim.
  - A new core starts at `{overlap, true, configured:false, revision:0}`.
- Wait mode in `claimSlot`:
  - When any evicted occupant is still visible (exit running), stash `slotWaitRevision`/`slotWaitResource` and set `slotWaitFor = <the occupant id whose exit ends last>`. Return false.
  - `present` runs from `advanceAnimations` when that occupant reaches `hidden`.
  - An exit of `none` (or an already-suspended occupant) presents immediately.
  - Suspended restores in wait mode happen when the suspender reaches `hidden`, not at `startHide`.
- A waiting instance publishes `visibility: "waiting-for-slot"` with `programRevision: 0`.
  - Trigger `hide`/`clear` on it cancels the wait: it clears the stash, gives reason `hidden`, and shows nothing.
  - `graphics-instance-remove` while waiting is refused with `instance-visible`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsSlots.ConfigureRequiresBothKeysAndPublishesSettings`: a valid call gives `slots.replaceTiming == "wait"`, `configured == true`, `revision == 1`. Missing a key gives `invalid-slot-settings`.
  - `GraphicsSlots.WaitTimingStartsTheEntranceOnlyAfterTheOccupantsExitEnds`:
    - Wait mode. `a` on air; show `b` at `now=0`.
    - `rowFor(b).visibility == "waiting-for-slot"`, `programRevision == 0`, `slotWaitFor == "a"`, and the result has `replacedInstanceIds == ["a"]`.
    - `now=250`, `observe(ProgramFrame{})`: `rowFor(b).visibility == "on-air"` and `programRevision == rev(b)`.
  - `GraphicsSlots.WaitWithAnOccupantExitOfNoneShowsAtOnce` (Review Focus 2).
  - `GraphicsSlots.HideWhileWaitingCancelsTheWait` (Review Focus 2): after the occupant's exit, `rowFor(b).visibility == "hidden"`.
  - `GraphicsSlots.LowerThirdOverTileNamesCanBeSwitchedOffPerShow`: configured `lowerThirdSuspendsTileNames:false`. `t1` and `lt` are both `on-air`.
  - `GraphicsSlots.WaitTimingRestoresSuspendedOnlyAfterTheFullScreenExitEnds`: at `now=fsHide+100`, `lt` is `suspended`; at `+250` it is `on-air`.
- [ ] **Step 2: Run them and see them fail:** `--gtest_filter=GraphicsSlots.*:ContractParity.*`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus the full native suite. Then check the core size:
  - `powershell -c "(Get-Item native/build-dev/corevideo-native.exe).Length -lt 5MB"` → `True`.
- [ ] **Step 5: Commit:** `"Core graphics slots: per-show replace timing and Lower-third-over-Tile-names setting (P2)"`

### Task 4: Take, guarded layout Take, automation and Rehearsal obey slots

**Files:**
- Modify: `native/src/graphics/GraphicsInstances.h` and `.cpp`
  - `promoteCuedForTake` (`:1261`): same-slot arbitration.
  - Add `layoutSlotConflict`.
- Modify: `native/src/core/GuardedLayoutTake.cpp:129` (`validateGuardedLayout`). After the cue check, return `"layout-slot-conflict:" + id` when `graphicsInstances_.layoutSlotConflict(take.cues)` is non-empty.
- Modify: `docs/reference/volt-native-instances.md`. Document `slot`, `stack`, `slotGroup`, `graphics-slots-configure`, the two visibility strings and the result lists.
- Test: `native/tests/GraphicsSlotsTest.cpp`

**Interfaces:**
- Produces `std::string GraphicsInstances::layoutSlotConflict(const std::vector<LayoutCue>& cues) const`. It returns the second instance id of the first pair of cues that share a capacity-1 effective slot (for `tile-names`, a pair with different groups), else `""`.
- `promoteCuedForTake`: among eligible rideTake cues per non-free effective slot, only the one with the highest `cueRequestedRevision` is shown (for `tile-names`, the whole group of that winner). Others stay cued on Preview, untouched. Each shown cue goes through `show()`, so slot rules apply to Program occupants.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsSlots.TakePromotesTheMostRecentlyCuedOfTwoLowerThirdsAndKeepsTheOtherOnPreview` (Review Focus 3): cue `a` then `b` (both `lower-third`, ready), then `promoteCuedForTake()`. `rowFor(b).visibility == "on-air"`, `rowFor(a).cued == true`, and `rowFor(a).programRevision == 0`.
  - `GraphicsSlots.TakeReplacesAProgramOccupantWithTheCuedLowerThird`: `a` on air, `b` cued, Take. `rowFor(a).replacedBy == "b"`.
  - `GraphicsSlots.LayoutSlotConflictNamesTheSecondCue`: cues `a`,`b` (both `lower-third`, owner `op-1`) → `"b"`. `a` (`lower-third`) + `c` (`corner-tr`) → `""`.
  - `GraphicsSlots.RehearsalCueNeverDisplacesProgram`: `a` on air; `b` cued with `rideTake:false`, then Take. `a` is still `on-air` and `b` is still cued.
  - `GraphicsSlots.NativeRulesShowIsSlottedLikeAnyOther`: a trigger `show` sent with `clientId:"native-graphics-rules"` (the shape `applyAutomation` sends at `:1074-1079`) into an occupied `lower-third` gives `replacedInstanceIds == ["a"]`.
  - `GraphicsSlots.LayoutTakeShowsEveryCueOfOneTileNamesGroup`: `commitLayoutTake` with `t1`,`t2` (group `tn`) shows both.
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement,** and document the core contract in `volt-native-instances.md`.
- [ ] **Step 4: Run the full native suite** (`0 failed`).
  - Run the Linux GCC compile check: `wsl -e bash -lc "cd /mnt/c/Users/walla/<slice-worktree> && cmake -S native -B ~/cvp-gcc-p2 -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON && cmake --build ~/cvp-gcc-p2 --target corevideo-native-tests -j4"` → builds. If WSL has no toolchain, record "GCC check skipped: no toolchain" in the report.
- [ ] **Step 5: Commit:** `"Core graphics slots: Take arbitration, guarded layout conflicts, automation and rehearsal rules (P2)"`

## Phase B: shell slots (slice 2.2, sonnet)

### Task 5: Slot model, family defaults, show settings, DTOs and gateway

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsSlots.cs`
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsSlotDefaults.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsPlaylist.cs`. `GraphicsPlaylistRow` gains `Slot`/`Stack` and the `IsValid` clause (`:77-85`).
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDocumentStore.cs`. `GraphicsShowDocument` (`:36-65`) gains `SlotSettings`; `Validate` (`:216`) checks it. No schema bump: additive in schema 3, like `Palette`.
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/NativeGraphicsState.cs`
  - `NativeGraphicsState` gains `Slots`.
  - `NativeGraphicsInstance` gains the slot fields.
  - `NativeGraphicsOperationResult` (`:252`) gains the lists.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsCommandGateway.cs`
  - `Parameters` (`:82-93`): add `slot`, `stack`, `slotGroup` to create and update; add `["graphics.slots.configure"] = ["replaceTiming", "lowerThirdSuspendsTileNames"]`.
  - `libraryAction` (`:142`) also covers `graphics.slots.configure`.
  - Bools `stack` and `lowerThirdSuspendsTileNames` are validated like `rideTake` (`:124`).
  - `slot` must be in `GraphicsSlots.All`, otherwise error `invalid-slot`. `replaceTiming` must be in `GraphicsSlots.ReplaceTimings`.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsSlotDefaultsTests.cs` (new), `GraphicsCommandGatewayTests.cs` (new cases), `GraphicsDocumentStoreTests` (the existing file; find it with `grep -l GraphicsDocumentStore native-shell/CoreVideoPro.MediaCore.Tests`).

**Interfaces:**
- `public static class GraphicsSlots`:
  - `const string LowerThird="lower-third", TileNames="tile-names", CornerTopLeft="corner-tl", CornerTopRight="corner-tr", CornerBottomLeft="corner-bl", CornerBottomRight="corner-br", Scoreboard="scoreboard", Ticker="ticker", Clock="clock", FullScreen="full-screen", Free="free";`
  - `IReadOnlyList<string> All` (that order)
  - `const string Overlap="overlap", Wait="wait"; IReadOnlyList<string> ReplaceTimings`
  - `string Label(string slot)` (labels in Global Constraints)
- `public sealed record GraphicsSlotSettings { public string ReplaceTiming { get; init; } = "overlap"; public bool LowerThirdHidesTileNames { get; init; } = true; public bool IsValid => ...; }`
- `GraphicsPlaylistRow` gains:
  - `[JsonIgnore(Condition=WhenWritingNull)] public string? Slot { get; init; }`, where null = automatic;
  - `[JsonIgnore(Condition=WhenWritingDefault)] public bool Stack { get; init; }`.
  - Valid when `Slot` is null or in `All`, and `Slot != TileNames` unless the kind is `TileNames` (Task 8).
- `GraphicsShowDocument.SlotSettings : GraphicsSlotSettings?` (null = defaults).
- `public static class GraphicsSlotDefaults`:
  - `string For(GraphicsPlaylistRow row, NativeGraphicsTemplate? template)`, applying the first rule that matches:
    1. kind `Guest` → `lower-third`;
    2. kind `Sponsor` → `full-screen`;
    3. kind `WebPage`/`Caption` → `free` (non-instance rows; the core never sees them);
    4. `Feed` is `ohg.question`/`ohg.headline` → `lower-third`;
    5. otherwise `ForTemplate(template, row.Placement)`.
  - `string ForTemplate(NativeGraphicsTemplate? template, NativeGraphicsPlacement? placement = null)`. With `anchor = placement?.Anchor ?? template.DefaultPlacement?.Anchor ?? ""` and area = bounds w×h over 1920×1080:
    - family `lower-third` with any layer of `"type":"crawl"` in `Definition.layers` (recursive) → `ticker`;
    - otherwise family `lower-third` → `lower-third`;
    - family `bug`: anchor `upper-left`→`corner-tl`, `lower-left`→`corner-bl`, `lower-right`→`corner-br`, anything else→`corner-tr`;
    - family `clock`/`countdown` → `clock`;
    - family `title`: area ≥ 0.5 → `full-screen`; else anchor starting `lower` → `lower-third`; else → `free`;
    - an image template (no family; `Runtime` image) with area ≥ 0.5 → `full-screen`, else corner by anchor;
    - null or unknown → `free`.
    - `scoreboard` has no default; operators choose it.
  - `string Effective(GraphicsPlaylistRow row, NativeGraphicsTemplate? template) => row.Stack ? GraphicsSlots.Free : row.Slot ?? For(row, template);`
- `NativeGraphicsState.Slots : NativeGraphicsSlots?`, with `NativeGraphicsSlots { string ReplaceTiming; bool LowerThirdSuspendsTileNames; bool Configured; long Revision; IReadOnlyDictionary<string, IReadOnlyList<string>> Occupancy }`.
- `NativeGraphicsInstance` gains `Slot` (`"free"`), `Stack`, `SlotGroup`, `OccupiedSlot`, `IReadOnlyList<string> SuspendedBy`, `ReplacedBy`, `SlotWaitFor`.
- `NativeGraphicsOperationResult` gains `IReadOnlyList<string> ReplacedInstanceIds = []` and `SuspendedInstanceIds = []`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsSlotDefaultsTests.FamilyDefaultsMatchTheSpecTable`. Theory over real pack templates loaded the way `GraphicsShellVectorTests.RealCatalog()` loads them:
    - `news-signal/ticker` → `ticker`; `news-signal/lower-third` → `lower-third`;
    - `news-signal/bug` (upper-right) → `corner-tr`; `news-signal/clock-bug` → `clock`;
    - `sports-kinetic/score-bug` (upper-left) → `corner-tl`;
    - `corporate-clarity/title` (center) → `free`; `worship-grace/lyrics` (lower-center) → `lower-third`;
    - curated `corner-logo` → corner by its anchor; `null` → `free`.
  - `GraphicsSlotDefaultsTests.KindRulesWinOverTheTemplate`: Guest with a bug template → `lower-third`; Sponsor → `full-screen`; Caption → `free`.
  - `GraphicsSlotDefaultsTests.StackMakesTheEffectiveSlotFree` and `ExplicitSlotOverridesTheDefault`.
  - `GraphicsSlotDefaultsTests.RowPlacementAnchorPicksTheCorner`: a bug row with `Placement.Anchor="lower-left"` → `corner-bl`.
  - `GraphicsCommandGatewayTests.SlotFieldsAreAcceptedOnCreateAndUpdateAndUnknownSlotIsRefused` (error `invalid-slot`).
  - `GraphicsCommandGatewayTests.SlotsConfigureNeedsNoInstanceAndValidatesBothKeys`.
  - `GraphicsDocumentStoreTests.RowSlotAndShowSlotSettingsRoundTripAndOldDocumentsLoadAutomatic`: a schema-3 document without the fields loads with `Slot == null`, `Stack == false`, `SlotSettings == null`.
  - `GraphicsDocumentStoreTests.InvalidSlotIsRefused`.
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests/CoreVideoPro.MediaCore.Tests.csproj --filter "FullyQualifiedName~GraphicsSlotDefaults|FullyQualifiedName~GraphicsCommandGateway|FullyQualifiedName~GraphicsDocumentStore"` → FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus all MediaCore tests: `dotnet test native-shell/CoreVideoPro.MediaCore.Tests` → 0 failed. `GraphicsShellVectorTests` passes **without** regenerating vectors.
- [ ] **Step 5: Commit:** `"Shell slot model: family defaults, row slot and Stack instead, show slot settings (P2)"`

### Task 6: Playout sends slots, configures the core, predicts replacements, returns replaced ids

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.cs`
  - Constructor (`:56`): add `bool slotsEnabled = false`.
  - `Ensure` (`:336-400`): send slot fields on create; on an existing instance, send a separate slot-metadata update before the cue update when they differ.
  - `IsOnProgram` (`:97`): exclude `suspended`.
  - `Hide` (`:460`): also accept `Visibility == "waiting-for-slot"`.
  - `Observe` (`:262-296`): build `Held`, include held items in the signature, and auto-configure.
  - `GraphicsStripItem` (`:16`) and `GraphicsStripState` (`:22`) gain fields.
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.Slots.cs` (partial).
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsSocialPlayout.cs:107` and `GraphicsWorkspaceSession.cs:371`, `:533`. Add `slot = GraphicsSlotDefaults.ForTemplate(template)` on create when their new `SlotsEnabled` init property is true. `GraphicsCommandGateway.CreateSocialPlayout(bool slotsEnabled = false)` passes it on.
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsPlayout.cs:31`, `StudioViewModel.GraphicsCommands.cs:57`, `StudioViewModel.GraphicsSocialReview.cs:250`. Production passes `slotsEnabled: true` / `SlotsEnabled = true`. `DesignerPreviewProbe.cs:75` stays false.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsOperateWords.cs` (P1). Add the words below.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs`
  - `Graphics(...)` (`:766`) becomes `internal static ControlInvokeResult GraphicsResult(NativeGraphicsOperationResult)`.
  - Add the two supported ids (`:83`) and handlers next to `graphics.playlist.hotkey.set` (`:520`).
  - The state fill sets `ControlGraphicsPlaylistRow.Slot`.
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs`. After `graphics.playlist.hotkey.set` (`:238`), add `graphics.playlist.slot.set(rowId, slot, stack?)` and `graphics.slots.settings.set(replaceTiming, lowerThirdHidesTileNames)`.
- Modify: `native-shell/CoreVideoPro.Control/ControlState.cs:39`. `ControlGraphicsPlaylistRow` gains `string Slot = "free"`, appended.
- Modify: `GraphicsWorkspaceLibrary.Playlist.cs`. Add `SaveRowSlotAsync` and `SaveSlotSettingsAsync`, following `SavePlaylistAsync`.
- Regenerate (P1 Task 8 procedure):
  1. `$env:COREVIDEO_WRITE_CONTROL_CONTRACT=1; dotnet test native-shell/CoreVideoPro.Control.Tests --filter ControlManifestExportTests`
  2. Add `contracts/control.platforms.json` rows `{"id":"graphics.playlist.slot.set","mac":"blocked","blockedOn":"GFX"}` and the same for `graphics.slots.settings.set`.
  3. Add `contracts/control.fixtures.json` cases: an unknown slot is refused; a valid slot set succeeds.
  4. `npm run contract:generate`, then `npm run contract:check`.
  5. Revert EOL-only diffs (`git diff --stat` then `git checkout -- <file>` for whitespace-only files).
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsPlayoutSlotsTests.cs` (new; fakes as in `GraphicsPlayoutServiceTests.cs:49`), `native-shell/CoreVideoPro.WinUI.Tests/GraphicsControlResultTests.cs` (new), `native-shell/CoreVideoPro.Control.Tests` (`ControlActionRegistryTests`, `ControlFixtureTests`).

**Interfaces:**
- `GraphicsStripItem` gains `string Held = ""` (`""`, `"suspended"` or `"waiting"`) and `string HeldBy = ""` (the label of the first suspender or awaited occupant), appended.
- `GraphicsStripState.Held : IReadOnlyList<GraphicsStripItem>` holds instances with `Visibility` `suspended` or `waiting-for-slot`.
- In `GraphicsPlayoutService.Slots.cs`:
  - `public sealed record GraphicsShowOutcome(IReadOnlyList<GraphicsStripItem> Replaces, IReadOnlyList<GraphicsStripItem> Hides, string HeldUnder);`
  - `public GraphicsShowOutcome OutcomeOf(GraphicsPlaylistEntry entry)`, read only from core `Slots.Occupancy` and `Strip`. With the target id = `InstanceIdFor(entry)` and `S = Effective(row, template)`:
    - `Replaces` = occupants of `S` minus the target (for `tile-names`, a different group), plus `lower-third` occupants when `S == tile-names`.
    - `Hides` = `lower-third` plus `tile-names` occupants when `S == full-screen`; `tile-names` occupants when `S == lower-third` and `Slots.LowerThirdSuspendsTileNames`.
    - `HeldUnder` = the full-screen occupant's label when `S` is in {`lower-third`, `tile-names`} and another full screen occupies; else `""`.
    - All empty when `S == free`, the core has no `Slots`, or the target is already on Program.
  - `public string HintOf(GraphicsPlaylistEntry entry)`, joining the parts with " · ":
    - `WillReplace(labels joined ", ")`;
    - `WillHide(labels joined ", ")`;
    - `StaysHiddenUnder(HeldUnder)`.
  - `public Task<NativeGraphicsOperationResult> ConfigureSlotsAsync(GraphicsSlotSettings settings, CancellationToken ct = default)` sends `graphics.slots.configure {replaceTiming, lowerThirdSuspendsTileNames: settings.LowerThirdHidesTileNames}`.
  - Auto-configure: in `Observe`, when `slotsEnabled && state.Slots is { Configured: false }` and no configure for this `CoreEpoch` is in flight, start one `ConfigureSlotsAsync(Document.SlotSettings ?? new())`. Remember the epoch, so it never repeats within an epoch (Review Focus 4).
- `GraphicsOperateWords` adds:
  - `WillHide(string label) => $"hides {label} until it ends"`
  - `StaysHiddenUnder(string label) => $"stays hidden under {label}"`
  - `HiddenUnder(string label) => $"hidden under {label}"` (held chip)
  - `WaitingFor(string label) => $"waiting for {label} to leave"`
  - `StackInstead = "Stack instead"`, `Automatic(string slotLabel) => $"Automatic ({slotLabel})"`
- `StudioControlSurface.GraphicsResult`:
  - accepted with any replaced or suspended ids → `ControlInvokeResult.WithData(JsonSerializer.Serialize(new { replaced = r.ReplacedInstanceIds, suspended = r.SuspendedInstanceIds }))`;
  - accepted with none → `Success`;
  - refused → `Fail(reason)`.
  - `graphics.playIn`, `graphics.row.toggle` and `graphics.layout.take` all return through it.
- Control ids:
  - `graphics.playlist.slot.set(rowId, slot, stack?)`: `slot` is `""` (automatic) or one of `GraphicsSlots.All` except `tile-names`. Refusals: "slot must be blank or one of: …", "That playlist row does not exist.", and "Tile names rows always use the Tile names slot." Success saves the row and changes nothing on Program.
  - `graphics.slots.settings.set(replaceTiming, lowerThirdHidesTileNames)` saves `SlotSettings` and calls `ConfigureSlotsAsync`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsPlayoutSlotsTests.CreateCarriesTheFamilyDefaultSlotWhenEnabled`: a Guest row → create body `slot == "lower-third"`, `stack == false`.
  - `GraphicsPlayoutSlotsTests.CreateCarriesNoSlotFieldsWhenDisabled` (vectors stay valid).
  - `GraphicsPlayoutSlotsTests.ASlotChangeIsSentAloneBeforeTheCueUpdate`: the instance has `Slot="free"` and the row has `lower-third`. The sent commands are, in order: `graphics.instance.update {target:"cue", slot:"lower-third", stack:false}` with no other keys, then the cue path.
  - `GraphicsPlayoutSlotsTests.OutcomeNamesTheLowerThirdItWillReplace`: occupancy `lower-third=[playlist-guest-…]` with strip label "Guest name · Ada". `HintOf(title entry)` == `"will replace Guest name · Ada"`.
  - `GraphicsPlayoutSlotsTests.OutcomeForAFullScreenListsWhatItHides`: `"hides Guest name · Ada until it ends"`.
  - `GraphicsPlayoutSlotsTests.OutcomeUnderAFullScreenSaysItStaysHidden`.
  - `GraphicsPlayoutSlotsTests.FreeOrStackOrAlreadyOnAirHasNoHint`.
  - `GraphicsPlayoutSlotsTests.SuspendedIsHeldNotOnProgram`: `Strip.OnProgram` excludes it; `Strip.Held[0].Held == "suspended"`; `HeldBy == "Sponsor card"`; `LowerThirdOnAir == false`.
  - `GraphicsPlayoutSlotsTests.HideCancelsAWaitingInstance`.
  - `GraphicsPlayoutSlotsTests.UnconfiguredCoreIsConfiguredOncePerEpoch` (Review Focus 4): two `Observe` calls with `Configured:false` and one epoch → one `graphics.slots.configure`. A new epoch → a second one.
  - `GraphicsControlResultTests.ReplacedIdsAreReturnedAsData`: `Data == "{\"replaced\":[\"playlist-a\"],\"suspended\":[]}"`.
  - `ControlActionRegistryTests.RegistryExposesTheSlotIds` (exact ids and params).
  - Fixture cases as listed above.
- [ ] **Step 2: Run them and see them fail:**
  - `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter GraphicsPlayoutSlotsTests`
  - `dotnet test native-shell/CoreVideoPro.WinUI.Tests/CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --filter GraphicsControlResultTests`
  - `dotnet test native-shell/CoreVideoPro.Control.Tests`
  - Expected: FAIL.
- [ ] **Step 3: Implement and regenerate the contracts.**
- [ ] **Step 4: Run all three test projects** → 0 failed. `npm run contract:check` → clean.
- [ ] **Step 5: Commit:** `"Playout sends slots, configures the core per epoch, predicts replacements; API returns replaced ids (P2)"`

### Task 7: Manage slot column, show settings, rail slot badge and hint, Slot menu

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.cs` (P1 `Mode`)
  - **`Manage`:** per-row slot `ComboBox`. Items are `Automatic(<default label>)` followed by every `GraphicsSlots.All` label except Tile names. Add a "Stack instead" `CheckBox`. Selection calls `SaveRowSlotAsync`.
    - WebPage/Caption rows show a disabled "Free".
    - TileNames rows show a disabled "Tile names" (Task 8).
  - **`Manage` header:** "When replacing" `ComboBox` ("Overlap (wipe through)" / "Wait for exit") and "Lower third hides tile names" `CheckBox`. Both call `SaveSlotSettingsAsync`, then `ConfigureSlotsAsync`.
  - **`Rail`:**
    - a slot badge (short label, e.g. "LT", "TN", "TL", "TR", "BL", "BR", "SB", "TK", "CLK", "FS"; none for Free) next to the name;
    - a one-line hint `TextBlock` under the row, from `HintOf(entry)`. It is collapsed when empty and recomputed on `StripChanged`, and its `Text` is set only when the string changed (no relayout on a strip tick).
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsOnAirStripControl.cs` (Vertical mode). Render `Strip.Held` chips dimmed with `HiddenUnder(HeldBy)` / `WaitingFor(HeldBy)` and a Hide button.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/GraphicsRowMenuBuilder.cs`. Add the "Slot ▸" submenu after "Edit design…": Automatic, each slot label, separator, Stack instead (checked state). `ActionId` is `graphics.playlist.slot.set`.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/GraphicsWorkspaceLayoutProbe.cs`, `StudioWorkspaceLayoutProbe.cs`. Add the checks below. They inject a `NativeGraphicsState` the way the existing probe fixtures do.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsRowMenuBuilderTests.cs` (new cases) plus the probes.

**Interfaces:**
- Consumes `OutcomeOf`/`HintOf`, `GraphicsSlotDefaults.Effective`, `SaveRowSlotAsync`, `SaveSlotSettingsAsync`, and `Strip.Held` (Task 6).
- `GraphicsRowMenuBuilder.BuildItems` gains a parameter `string effectiveSlot` (appended, default `GraphicsSlots.Free`).

- [ ] **Step 1: Write failing tests:**
  - `GraphicsRowMenuBuilderTests.SlotSubmenuListsAutomaticEverySlotAndStackInstead`, and `SlotItemsNeverChangeProgram` (the action id is not in P1's Program allow-list).
  - Probe checks:
    - `manage-slot-column-shows-family-default` (Guest row shows "Automatic (Lower third)");
    - `manage-slot-change-leaves-program-unchanged`;
    - `rail-hint-says-will-replace-guest-name` (`"will replace Guest name · Ada"`);
    - `rail-slot-badge-present` ("LT" on the Guest row);
    - `rail-held-chip-says-hidden-under-sponsor-card`;
    - `rail-hint-refresh-does-not-rebuild-rows` (row container instance identity unchanged across 10 strip ticks).
- [ ] **Step 2: Run them and see them fail:** the WinUI.Tests filter `GraphicsRowMenuBuilderTests`, then `powershell -File scripts/test-studio-layout.ps1` → new checks FAIL, existing checks PASS.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass.** Save probe screenshots of Manage (slot column and settings) and the rail (hint, badge, held chip) as `ui-quality` evidence.
- [ ] **Step 5: Commit:** `"Manage slot column and show settings; rail slot badge, will-replace hint, held chips, Slot menu (P2)"`

## Phase C: multi-guest layouts become Tile names (slice 2.3, sonnet)

### Task 8: Tile names row stub, one-guest layouts, migration

**What the stub does now (P2), exactly:**
- **Kind** `GraphicsPlaylistRow.TileNames = "tileNames"`, added to `Kinds`.
  - Valid with an empty template, or a template whose family is `lower-third` (P4 uses it for the plates).
  - `Slot` is null or `tile-names`; `Stack` is false; it has no `Variants` and no `DataBinding`. A hotkey is allowed.
- **Manage:** "Tile names" in Add. The slot is fixed and disabled ("Tile names"). A template picker is filtered to lower-third templates.
- **Rail:** the row is listed with the "TN" badge and a thumbnail when it has a template. Cue, Show, the F-key, `graphics.row.toggle`, `graphics.playIn` and `graphics.toPreview` on it are refused with `GraphicsTileNamesStub.NotYet` (`"Tile names arrive with smart tile names; nothing was shown."`), shown inline through P1's refusal path. **No instance is created** and nothing touches the core.
- **Shot layouts:** a TileNames row contributes zero entries. The layout still cues its scene and its other rows, and the success reason gains `" Tile names: not available yet."`.
- **P4** replaces `GraphicsTileNamesStub` refusals with the per-tile Show (one instance per plate, `slot:"tile-names"`, `slotGroup` = row id). The core group rules from Task 2 and Task 4 already serve that.

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsPlaylist.cs` (`:14-15`, `:77`)
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesStub.cs`
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesMigration.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.cs`
  - `CueLayout` (`:216-223`): one Guest entry, TileNames contributes nothing, slot-conflict precheck.
  - `PlayInAsync`/`ToPreviewAsync`/`Cue`: TileNames refusal.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDocumentStore.cs`. Add `GraphicsShowDocument.TileNamesMigrated : bool` (`[JsonIgnore(Condition=WhenWritingDefault)]`).
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsPlayout.cs`. After the library first loads with scenes available, run the migration once when `!Document.TileNamesMigrated`. Save rows, layouts and the flag in one `SavePlaylistAsync(rows, layouts)` write, log each line to `launch.log`, and set the Manage notice.
- Modify: `GraphicsPlayoutControl.cs` (Manage). Show a dismissible notice "Tile names: changed layouts {names}." until dismissed (the dismissal is session-only; the log is permanent).
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsTileNamesMigrationTests.cs`, `GraphicsPlayoutSlotsTests.cs` (layout cases).

**Interfaces:**
- `public static class GraphicsTileNamesStub { public const string NotYet = "Tile names arrive with smart tile names; nothing was shown."; public static bool Is(GraphicsPlaylistRow row) => row.Kind == GraphicsPlaylistRow.TileNames; }`
- `public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<ShotLayout> Layouts, IReadOnlyList<string> Log) GraphicsTileNamesMigration.Migrate(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts, Func<string, int> personRoutesInScene)`. It is pure.
  - A layout qualifies when its `RowIds` contain a Guest row and `personRoutesInScene(layout.SceneId) >= 2`.
  - The Guest row id is replaced in place by the Tile names row id. Order is kept.
  - The Tile names row is created once when absent: `{Id = "tile-names"` (suffix `-2`, `-3` on collision)`, Kind = TileNames, Name = "Tile names", TemplateId/Version = the first migrated Guest row's}`.
  - That Guest row's `RowSettings` entry is dropped and logged.
  - Log lines:
    - `"Layout '{Name}': {GuestRowName} replaced by Tile names."`
    - `"Layout '{Name}': per-layout settings for {GuestRowName} dropped."`
  - The Guest row itself stays in the playlist.
- `personRoutesInScene` in StudioViewModel counts the routes of `GetMutableRoutes(sceneId)` with `Mode != None && Visible` that are a Show Input slot or a Fixed participant (the same filter as `GuestEntriesRoutedIn`, `:66-70`, without requiring a current assignment).
- `CueLayout` Guest rule (spec: Lower third strictly one at a time):
  - a Guest row cues **exactly one** entry: `programSubject` when it is among the scene's routed guests;
  - else the first routed guest in slot order;
  - else `programSubject`;
  - else refused, as today.
- `CueLayout` precheck: two layout rows whose `Effective` slots are equal and capacity-1 are refused before any side effect with `"{layout}: {rowA} and {rowB} share the {Label(slot)} slot; only one can be on air. Set one to Stack instead or edit the layout."`.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsTileNamesMigrationTests.TwoUpAndPanelMoveToTileNamesAndOpenDoesNot`. Input: default rows and `DefaultShotLayouts()` (`GraphicsWorkspaceLibrary.Playlist.cs:39-44`), with `personRoutesInScene` = {interview:2, panel:4, intro:1}.
    - `two-up.RowIds == ["tile-names"]`, `panel.RowIds == ["tile-names","logo"]`, `open` unchanged.
    - One TileNames row is added.
    - The log has exactly 2 "replaced by Tile names" lines.
  - `GraphicsTileNamesMigrationTests.MigrationIsIdempotent` (running it on its own output changes nothing and logs nothing).
  - `GraphicsTileNamesMigrationTests.IdCollisionGetsASuffix`.
  - `GraphicsTileNamesMigrationTests.OneUpLayoutWithAGuestIsKept`.
  - `GraphicsPlayoutSlotsTests.TileNamesRowRefusesShowAndCreatesNothing` (no command sent; reason == `NotYet`).
  - `GraphicsPlayoutSlotsTests.LayoutWithTileNamesCuesItsOtherRowsAndSaysNotYet`.
  - `GraphicsPlayoutSlotsTests.LayoutGuestRowCuesOnlyTheProgramSubject`: 3 routed guests, the subject is the 2nd → exactly one `graphics.instance.cue`, for the subject.
  - `GraphicsPlayoutSlotsTests.LayoutWithTwoLowerThirdRowsIsRefusedBeforeAnySideEffect` (no commands; the reason text is as above).
  - `GraphicsDocumentStoreTests.TileNamesRowIsValidWithoutATemplate` and `TileNamesRowRefusesAnotherSlot`.
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter "FullyQualifiedName~GraphicsTileNamesMigration|FullyQualifiedName~GraphicsPlayoutSlots|FullyQualifiedName~GraphicsDocumentStore"`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run all MediaCore tests** (0 failed; `GraphicsShellVectorTests` unchanged).
  - Run `scripts/test-studio-layout.ps1` with a new probe check, `manage-migration-notice-lists-changed-layouts`, on a fresh profile with the default playlist.
- [ ] **Step 5: Commit:** `"Multi-guest shot layouts move to a Tile names row (stub until P4); layout Guest rows cue one plate (P2)"`

## Phase D: core thumbnails (slice 2.4, opus)

### Task 9: Core render-to-image request for a row's template and fields

**Files:**
- Create: `native/src/graphics/GraphicsInstanceThumbnails.h` and `.cpp` (passive, thread-safe cache and queue).
- Modify: `native/src/graphics/GraphicsThumbnail.h` and `.cpp`
  - Add `graphicsThumbnailSize` (outside the backend `#if`, compiled everywhere) and `renderGraphicsInstanceThumbnail`.
  - The existing `thumbnailInput` scale (`:39-40`) calls `graphicsThumbnailSize(width, height, 320, 180)`, so library thumbnails stay byte-identical.
  - The D3D11 and Metal branches both build the overlay from the same `ThumbnailInput`.
- Modify: `native/src/graphics/GraphicsTemplateRegistry.h` and `.cpp`
  - Own one `GraphicsInstanceThumbnails`.
  - Add `requestInstanceThumbnail`.
  - The worker wait predicate (`:188`) also wakes on pending instance jobs. After library thumbnails (`:198-205`), drain `takeWork()` → render → `complete()` → `publishLocked()`.
  - `Publication` gains `rpc::Json instanceThumbnails`.
- Modify: `native/src/graphics/GraphicsInstances.cpp`
  - `actionKeys`: `{"graphics-template-thumbnail", {"subjectId", "templateId", "templateVersion", "fields", "style", "palette", "image"}}`.
  - Branch `if (type == "graphics-template-thumbnail")` after `graphics-template-list` (`:436-441`).
  - `finish()` adds `"thumbnailKey"` when set.
  - `publish()` adds `{"thumbnails", templatesPublication_->instanceThumbnails}`.
- Modify: `native/CMakeLists.txt`.
  - Add `src/graphics/GraphicsInstanceThumbnails.cpp` to the `corevideo_native` sources next to `GraphicsInstances.cpp` (`:127`).
  - Add `tests/GraphicsInstanceThumbnailsTest.cpp` to both test targets (`:984`, `:1295`).
- Test: `native/tests/GraphicsInstanceThumbnailsTest.cpp` (new), `native/tests/GraphicsSlotsTest.cpp` (one command case).

**Interfaces:**
- In `GraphicsThumbnail.h`:
  - `std::pair<int, int> graphicsThumbnailSize(double width, double height, int maxWidth, int maxHeight);` uses today's formula: `scale = min(maxW/w, maxH/h)`, `lround`, minimum 1.
  - `struct GraphicsThumbnailPng { std::vector<uint8_t> png; int width = 0, height = 0; std::string warning, backend; bool supported = false; };`
  - `GraphicsThumbnailPng renderGraphicsInstanceThumbnail(std::shared_ptr<const GraphicsTemplateInput> input, const compositor::LowerThirdAppearance& appearance, const std::string& name, const std::string& title, int maxWidth, int maxHeight);`
    - A null `input` (compatibility look) uses `appearance` plus name/title, like `thumbnailInput`'s compatibility branch.
    - Stub builds return `supported=false`, warning `"Native library thumbnails are not available on this backend."`.
- `class GraphicsInstanceThumbnails`:
  - `struct Job { std::string key, subjectId; std::shared_ptr<const GraphicsTemplateInput> input; compositor::LowerThirdAppearance appearance; std::string name, title; };`
  - `explicit GraphicsInstanceThumbnails(GraphicsResourceBudget& budget = GraphicsResourceBudget::process());`
  - `std::string submit(Job)` returns `"thumbnail-cached"` (key in cache), `"thumbnail-queued"` or `"thumbnail-queue-full"`. Submitting a subject replaces that subject's previous published entry with `{state:"pending"}`.
  - `std::optional<Job> takeWork();`
  - `void complete(const std::string& key, const GraphicsThumbnailPng&);`
  - `rpc::Json snapshot() const;`: an array, newest request first, of `{subjectId, key, state: "pending"|"ready"|"unavailable"|"unsupported"|"budget-refused", reason, backend, width, height, pngBase64}`.
  - Limits: `static constexpr int kMaxWidth = 160, kMaxHeight = 90; static constexpr size_t kMaxSubjects = 16, kMaxCached = 32, kMaxPending = 8, kMaxPngBytes = 64 * 1024;`
  - Each cached PNG holds `budget.tryRetain(png.size())`. A refusal publishes `budget-refused` and caches nothing. A PNG over `kMaxPngBytes` publishes `unavailable` with reason `thumbnail-too-large`. Cache eviction is LRU at `kMaxCached`, and dropping an entry releases its lease.
  - Lock order: the registry mutex may take the thumbnails mutex, never the reverse.
- `std::string GraphicsTemplateRegistry::requestInstanceThumbnail(GraphicsInstanceThumbnails::Job)`.
- Core command `graphics-template-thumbnail {subjectId, templateId, templateVersion, fields?, style?, palette?, image?}`. No `instanceId`/`expectedRevision`.
  - Template resolution and refusals are those of `graphics-instance-create` (`:548-554`), plus `invalid-thumbnail-subject` for a bad `subjectId`.
  - Build a `Revision` exactly as create does (`:562-571`), call `readRevision`, then `hashRevision`.
  - `key` = lowercase hex of `revision.contentHash`, the template+fields+palette+style+image identity Program uses.
  - Submit `{key, subjectId, revision.templateInput, revision.appearance, revision.name, revision.title}`.
  - Accepted unless the result is `thumbnail-queue-full`. The result carries `thumbnailKey`.

- [ ] **Step 1: Write failing tests** (all backend-independent):
  - `GraphicsInstanceThumbnails.SizeIsBoundedTo160By90KeepingAspect`: `graphicsThumbnailSize(1920,1080,160,90) == {160,90}`, `(1076,192,160,90) == {160,29}`, `(260,70,160,90) == {160,43}`, `(376,168,160,90) == {160,71}`.
  - `GraphicsInstanceThumbnails.LibraryThumbnailSizeIsUnchanged`: `graphicsThumbnailSize(1076,192,320,180) == {320,57}`.
  - `GraphicsInstanceThumbnails.SameKeyHitsTheCacheWithoutASecondRender`: `submit` → `thumbnail-queued`; `takeWork` gives one job; `complete` with a 100-byte PNG; `submit` of the same key → `thumbnail-cached` and `takeWork()` is empty.
  - `GraphicsInstanceThumbnails.PublishesAtMostSixteenSubjectsNewestFirst`: 17 subjects → `snapshot().size() == 16`, and `subject-1` is absent.
  - `GraphicsInstanceThumbnails.QueueRefusesTheNinthPendingRender`.
  - `GraphicsInstanceThumbnails.BudgetRefusalPublishesBudgetRefusedAndCachesNothing`: `GraphicsResourceBudget budget{64}`; a 100-byte PNG → state `budget-refused`; resubmit → `thumbnail-queued`.
  - `GraphicsInstanceThumbnails.OversizedPngIsUnavailable`: 65537 bytes → `unavailable`, reason `thumbnail-too-large`.
  - `GraphicsInstanceThumbnails.EvictionReleasesTheBudget`: after 33 completions, `budget.counters().cpuBytes == 32 * pngSize`.
  - `GraphicsSlots.ThumbnailCommandKeyFollowsFieldsAndNeedsNoInstance`: two `graphics-template-thumbnail` requests for `compact-solid` with names "Ada" and "Bo" → both accepted, `lastResult.thumbnailKey` values differ (64 hex chars), and `instances` stays empty. A repeat of "Ada" gives the first key.
- [ ] **Step 2: Run them and see them fail:** `native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsInstanceThumbnails.*:GraphicsSlots.Thumbnail*`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run the full native suite** (`0 failed`).
  - Check the core size: under 5 MB.
  - Regenerate the Windows raster reference: `$env:COREVIDEO_WRITE_GRAPHICS_REFERENCE=(Get-Location).Path; native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsRasterReference.WriteWindowsReference; git diff --stat contracts/graphics-raster-reference.json` → no diff (library thumbnails unchanged).
  - Run the WSL GCC check from Task 4.
- [ ] **Step 5: Commit:** `"Core renders bounded, cached, budget-charged row thumbnails from template and fields (P2)"`

### Task 10: Rail thumbnails

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsRowThumbnails.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/NativeGraphicsState.cs`
  - `NativeGraphicsState.Thumbnails : IReadOnlyList<NativeGraphicsInstanceThumbnail> = []`.
  - New record `NativeGraphicsInstanceThumbnail { SubjectId, Key, State, Reason, Backend, Width, Height, PngBase64 }`, with `NativeGraphicsThumbnail ToThumbnail()`.
  - `NativeGraphicsOperationResult.ThumbnailKey = ""`.
- Modify: `GraphicsCommandGateway.cs`
  - `Parameters` adds `["graphics.template.thumbnail"] = ["subjectId", "templateId", "templateVersion", "fields", "style", "palette", "image"]`. It is already a library action through the `graphics.template.` prefix (`:142`).
  - Field and style validation (`:224-226`, `:243-244`) treat `graphics.template.thumbnail` like `graphics.instance.create` for the template lookup.
- Create: `native-shell/CoreVideoPro.WinUI/Services/GraphicsThumbnailImageCache.cs`. An LRU of 32 `BitmapImage` keyed by thumbnail key, built on the UI thread from bytes.
- Modify: `GraphicsPlayoutControl.cs` (Rail). Add a 64×36 `Image` (Stretch Uniform) between the F-key badge and the name, as spec 6.1 orders it. On `GraphicsRowThumbnails.ThumbnailChanged(rowId)` only that row's `Image.Source` is set. A row without a ready thumbnail shows an empty 64×36 placeholder, so the layout does not jump.
- Modify: `StudioViewModel.GraphicsPlayout.cs`. Construct `GraphicsRowThumbnails` with `InvokeGraphicsActionAsync`, and feed it from `ObserveGraphicsPlayout` (`:92`). Request on library `Changed`, palette change and core epoch change.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsRowThumbnailsTests.cs`, plus a probe check.

**Interfaces:**
- `public sealed class GraphicsRowThumbnails(GraphicsWorkspaceLibrary library, Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> invoke, Func<NativeGraphicsState?> observe, Func<TimeSpan, CancellationToken, Task>? delay = null)`:
  - `public static string SubjectFor(string rowId) => "row-" + rowId;`
  - `public static Dictionary<string, object?>? RequestFor(GraphicsPlaylistRow row, NativeGraphicsState state, GraphicsShowDocument document, IReadOnlyDictionary<string, string>? palette)`
    - Returns null for WebPage/Caption rows and rows with no template.
    - Otherwise: `{subjectId, templateId: row.Image?.TemplateId ?? row.TemplateId, templateVersion, fields: GraphicsLayoutResolver.CueFields(row, Representative(row), declarative, installed.Fields, document.SourceColumns)}`, plus `style` for compatibility looks, `palette` for declarative ones (`NativeGraphicsDraft.PaletteWire`), and `image` when set.
    - `Representative(row)`: a Guest row uses its first routed guest entry, else `EntryFor(row)`; a names list uses its first variant; anything else uses `EntryFor(row)`.
  - `public void Request(IEnumerable<GraphicsPlaylistRow> rows)`: debounced 300 ms; sends only bodies that differ from the last accepted body for that subject.
  - `public void Observe(NativeGraphicsState? state)`: a new `CoreEpoch` forgets the last bodies, so everything re-requests once (Review Focus 4).
  - `public byte[]? Bytes(string rowId)` returns `GraphicsThumbnailBytes.Decode(entry.ToThumbnail())` for the entry whose `Key` equals the last accepted `ThumbnailKey` of that subject. It decodes once per key (Review Focus 5).
  - `public event Action<string>? ThumbnailChanged;` raises the row id when its decoded key changes.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsRowThumbnailsTests.RequestCarriesTheRowsTemplateFieldsAndPalette`.
  - `GraphicsRowThumbnailsTests.NoRequestForCaptionWebPageOrTemplatelessRows`.
  - `GraphicsRowThumbnailsTests.UnchangedRowsAreNotRequestedAgain` (two `Request` calls → one send).
  - `GraphicsRowThumbnailsTests.EditingAFieldRequestsANewKey`.
  - `GraphicsRowThumbnailsTests.ANewCoreEpochRequestsEveryRowOnce`.
  - `GraphicsRowThumbnailsTests.BytesComeOnlyFromTheAcceptedKeyAndDecodeOnce`. A stale-key entry → null; a ready entry → PNG bytes; a second `Observe` with the same key raises `ThumbnailChanged` zero times.
  - `GraphicsCommandGatewayTests.TemplateThumbnailValidatesDeclarativeFieldsWithoutAnInstance`.
  - Probe: `rail-row-shows-core-thumbnail`. The state carries a ready 160×90 PNG for `row-guest`; the Guest row's `Image.Source` is non-null and its layout box is 64×36.
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter "FullyQualifiedName~GraphicsRowThumbnails|FullyQualifiedName~GraphicsCommandGateway"` and `scripts/test-studio-layout.ps1`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run all .NET test projects and the probe** → 0 failed, every check PASS. Save a rail screenshot with thumbnails populated.
- [ ] **Step 5: Commit:** `"Rail rows show the core-rendered thumbnail of their template and fields (P2)"`

## Phase E: docs and acceptance

### Task 11: Docs, full local gate, acceptance evidence

**Files:**
- Modify: `docs/reference/graphics-playout.md`.
  - Add "Slots" after "Show vs Cue" (`:954`): the table, defaults, Stack instead, Full screen and Lower third suspension, replace timing, Take arbitration, layout conflicts, the API's `replaced`/`suspended` data and held chips.
  - Add "Tile names row (stub until P4)" and "Row thumbnails".
  - Update "Control API" (`:1119`) with `graphics.playlist.slot.set` and `graphics.slots.settings.set`.
  - Update "Rules to keep" (`:1174`): slot rules live in the core only.
- Modify: `CLAUDE.md`, the graphics-playout row: add "**Slots** (P2): core-owned occupancy, `suspended`, replace timing; shell defaults by family; row thumbnails rendered by the core".
- Modify: `docs/reference/volt-native-instances.md`: `graphics-template-thumbnail` (Task 4 covered slots).
- Modify: `CHANGELOG.md` `[Unreleased]` (CRLF on disk; edit as bytes).

- [ ] **Step 1: Run the full local gate** (execution doc table):
  1. `dotnet test` on MediaCore.Tests, Control.Tests and WinUI.Tests (WinUI flags as in Task 6) → 0 failed.
  2. `npm run build:native-dev`, then `native/build-dev/corevideo-native-tests.exe` → `N tests passed, 0 failed.`
  3. The core size check passes (under 5 MB, Release).
  4. The WSL GCC compile builds, or is recorded as skipped.
  5. The raster reference shows zero diff.
  6. `npm run contract:check` → clean.
  7. `scripts/test-studio-layout.ps1` → every check PASS.
  8. The Companion module is untouched, so no Companion run.
- [ ] **Step 2: Fill in the `ui-quality` evidence table.**
  - Screenshots:
    - Manage slot column populated and selected;
    - rail with the hint, badge, held chip and thumbnails;
    - an empty playlist;
    - a refusal (Tile names stub);
    - core reconnecting;
    - 1280×720 and 4K.
  - Keyboard: Shift+F10 → Slot ▸ → choose a slot; focus stays on the row after a strip refresh.
  - List anything unchecked as unverified.
- [ ] **Step 3: Commit:** `"Slots docs and acceptance evidence (P2)"`
- [ ] **Step 4: Owner acceptance on an installed build** (spec 7, P2), after P1-P6 are integrated:
  - showing a second lower third replaces the first;
  - a bug and a clock coexist;
  - a full-screen card (the Sponsor row) hides and restores the lower third;
  - the "will replace …" hint is right before every Show.
