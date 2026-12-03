# C03 Zoom Screen Share and Role-Targeted Layers Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** An operator on Mac or Windows can put a Zoom guest's screen share on air and cue a share scene to Preview in one click, and a Mac operator can point a layer at a production role; CoreVideo Edge is scoped for the same fix in its own repo.

**Architecture:** The shared core gives a Zoom share its own frame slot (`share:<pid>`), its own source-bus kind (`zoom-share`) and a pure hold policy, so a `screen-share` route binds the live share and Program keeps the last picture after the share ends until the Program scene changes. The Mac shell replaces "nil slot means active speaker" with an explicit layer target (slot, active speaker, screen share, role), sends the share route and one share subscription only while a Program or Preview route needs it, and resolves roles to their holder at sync time. Role-targeted layers need no core change and ship first. The Windows shell opts in with one share subscription tier, a held-picture warning and the same cue-to-Preview prompt.

**Tech Stack:** C++20 core (`native/src`, gtest, Metal and D3D11 compositors), Objective-C++ Mac Zoom engine, C++ fake engine, Swift/SwiftUI Mac shell with the in-binary `ShellTests` harness, C#/.NET 9 Windows shell (`CoreVideoPro.MediaCore` library and WinUI 3).

**Spec:** `.superpowers/sdd/parity-inventory/specs/C03-zoom-screen-share.md` (approved 2026-12-02 23:01; owner rulings in `.superpowers/sdd/parity-inventory/DECISIONS.md`). Verified against `origin/main` 8c80791d by `git show` / `git grep` only; nothing was built or run.

Path shorthands: `M/` = `mac-shell/Sources/CoreVideoProShell/`, `N/` = `native/src/`, `E/` = `native/zoom-engine/`, `T/` = `native/tests/`, `MC/` = `native-shell/CoreVideoPro.MediaCore/`, `W/` = `native-shell/CoreVideoPro.WinUI/`.

## Global Constraints

- Owner ruling 2026-12-02 23:12 (relayed by the coordinator): the share must be fixed on **Windows and on CoreVideo Edge too**, not only the Mac. Windows shell work is Tasks 13 to 15 here. Edge is a separate repository and gets the "CoreVideo Edge" section and its own plan.
- Owner rulings (DECISIONS.md, C03): share-on-air is broken on Windows too, so the shared core is fixed for both platforms; **when the share stops while on Program, hold the last picture until the operator changes the scene**; a one-click **cue-to-Preview** button when someone starts sharing, **never auto-Take**; Spotlight target is not applicable; share computer audio is out of scope.
- CLAUDE.md "ONLY SOURCES ARE SUBSCRIBED": the share is subscribed only while a Program or Preview route has mode `screen-share` and a roster member is sharing. No roster fill, no warm-up subscription.
- CLAUDE.md resolution tiers: every in-show camera stays 1080P and a cue or Take changes no camera tier. The share is always requested at 1080P and bypasses the 8-camera cap (`N/modules/ZoomSubscriptionResolutionPolicy.h:115-128`). 8 cameras plus a share is 9 concurrent 1080P streams, one more than was soaked; that is measured in Task 12, never assumed.
- CLAUDE.md "NEVER INVENT A SOURCE" and #480: a layer whose target is missing renders BLANK (transparent). No positional fallback, no substitute guest, no auto-assigned slot. A role with no holder sends no participant id.
- CLAUDE.md empty-plan rule: a scene whose only layer is an unbound share layer still emits that layer (blank); the plan must stay non-empty.
- CLAUDE.md one-shot rule: `set-screen-share-source` rides the repeating scene sync, never a launch-time one-shot.
- CLAUDE.md lock order: no `ZoomEngineRuntime::mutex_` acquisition under `coreMutex` may be added. The share key is read from the frame group the tick already fetched.
- SHM regions cannot grow: share memory is allocated once at capacity; no task may size a mapping to the current frame.
- Route wire, identical to Windows: `mode: "screen-share"`, `audioRole: "audience"`, no `participantId`. Role routes go out as `mode: "fixed"` with the holder's id, or with no id.
- Share subscription identity `screen-share-<pid>-share` (`N/modules/ZoomEngineRuntime.cpp:522-523`) is unchanged; purpose is not part of it.
- Role ids and labels verbatim from `M/SourcePolicies.swift:44-48`; roles are per session and are not saved.
- Exact copy: `Screen share · <name>`, `Screen share · nobody sharing`, `<Role label> · <name>`, `<Role label> · not assigned`, `Slot N screen share is unavailable.`, `<name> is sharing`, `Cue Speaker + Slides`, `Add a screen share layer in Scenes`, `Cue Screen Share Scene`.
- A share layer defaults to fit mode `fit`.
- Shared `native/src` changes (Tasks 4 to 7) merge only with the Windows native suite green (`native-shell-windows` and `native-production-windows` in `.github/workflows/ci.yml`). On a Windows box always build with `--config Release`.
- The WinUI project cannot be built or tested on a Mac. Tasks 14 and 15 run on the Windows rig and are gated by Windows CI (`native-shell-windows`). Task 13 is in the `CoreVideoPro.MediaCore` library, whose tests also run on the Mac with `~/.dotnet/dotnet`.
- CLAUDE.md StudioViewModel strangler: new Windows behaviour goes in focused types with their own tests, never as new methods on `StudioViewModel`; it gets thin forwarders only.
- CLAUDE.md 0xc000027b rules for WinUI: never replace a bound collection at frame rate, never drive `Selector.SelectedValue` by x:Bind inside an `ItemsRepeater` template, route queued UI work through `UiDispatch`, and give every new control an `AutomationProperties.Name`.
- Mac shell tests live in the app target and are registered in `ShellTests.runAndExit` (`M/ShellTests.swift`) through a `static var ...Cases` list, the way `sourcesPhase2Cases` is (`M/ShellTestsSources2.swift`).
- Never dispatch subagents from inside a task.

Commands used by every task:

```bash
# Mac shell
cd mac-shell && swift build -c release && COREVIDEO_SHELL_TESTS=1 .build/release/CoreVideoProShell
# Native (Metal build dir as in ci.yml native-metal-macos)
cmake --build native/build-metal --target corevideo-native-tests corevideo-zoom-engine-fake
./native/build-metal/corevideo-native-tests --gtest_filter='<Suite>.*'
```

## Review Focus

1. **The sharer changes while the share is on Program.** Expected: Program cuts from the old share to the new one with no camera picture and no blank frame in between, and the old `share:<pid>` slot is not left behind. Test in Task 4 (`ASharerChangeMovesTheShareSlotAndLeavesNoStaleOne`).
2. **The sharer's own camera is also on air.** Expected: camera layer and share layer show different pictures, and retiring either subscription never erases the other's last frame. Tests in Task 4 (`RetiringAShareKeepsTheCameraSlot`) and Task 7.
3. **A held share picture and a Preview cue of another share scene.** Expected: Preview shows empty (nobody is sharing), never the held slides; the held picture exists only on the Program scene it was held for. Test in Task 6 (`AHeldShareIsNeverShownOnAnotherScene`).
4. **A saved show with a role layer opened when nobody holds that role, or a layer whose slot was since unassigned.** Expected: the file loads, the layer renders blank with its warning, and no other guest is substituted. Tests in Task 1 (`testAnOldFileLoadsAsActiveSpeaker`) and Task 2 (`testARoleWithNoHolderSendsNoParticipant`).
5. **The core restarts under a live shell while a guest is sharing.** Expected: the next sync re-sends the share route, the share subscription and `set-screen-share-source`; the share returns without operator action. Test in Task 9 (`testTheShareHintRidesEverySceneSync`).

---

## File Structure

| File | Responsibility | Task |
|---|---|---|
| `M/LayerTarget.swift` (new) | `LayerTarget` enum, its persisted form, the resolved label and warning text | 1, 2 |
| `M/AppModel.swift` | `SceneLayer.target`, route build, share subscription payload, share hint, starter scene, cue action | 1, 2, 9, 10 |
| `M/ShellPrefs.swift` | `PersistedLayer` optional target fields | 1 |
| `M/ZoomSourceBudget.swift` | role holder enters as a fixed route; share subscription decision | 2, 9 |
| `M/SceneCanvas.swift`, `M/StudioSceneEditing.swift`, `M/SourceInspector.swift` | sectioned source menu, overlay sources, "Used by" line | 3, 10 |
| `M/ShellApp.swift` | readiness-strip prompt, Scene menu item | 10 |
| `M/ControlSurface+Scenes.swift` | `scene.route.set` keeps its meaning over the new target | 11 |
| `M/ShellTestsLayerTargets.swift` (new) | every shell test in this plan | 1, 2, 3, 9, 10, 11 |
| `N/modules/ZoomShareFrameKey.h` (new) | pure: stream uuid + participant to decoded-frame key | 4 |
| `N/modules/ZoomEngineRuntime.{h,cpp}` | publish, retire and re-key share frames by that key | 4 |
| `N/core/ZoomShareBus.h` (new) | `ZoomShareSource` (kind `zoom-share`) and `syncZoomShareSources` | 5 |
| `N/core/SourceVideoIngress.cpp` | `zoom-share` frames survive the Zoom roster rebuild | 5 |
| `N/core/ScreenShareHold.h` (new) | pure hold policy | 6 |
| `N/core/RouteSourcePolicy.h`, `N/core/MediaCore.{h,cpp}` | bind `screen-share` routes; observe; snapshot node | 6 |
| `E/fake/fake-engine.cpp` | synthetic share | 8 |
| `scripts/qa/zoom-share-hold.py` (new) | headless record-and-judge of share, hold and release | 12 |
| `MC/Services/ZoomSourceSetPolicy.cs`, `MC/Services/ZoomMediaSpinePayloadBuilder.cs` | Windows share subscription decision and payload | 13 |
| `W/Services/ScreenShareRoutePolicy.cs` (new), `W/Services/SceneRoutingService.cs`, `W/ViewModels/SceneCanvasLayerViewModel.cs` | Windows share layer default fit, held warning | 14 |
| `W/Services/ScreenShareCuePolicy.cs` (new), Studio page XAML | Windows sharing prompt with cue-to-Preview | 15 |

Four PRs: **A** = Tasks 1 to 3 (Mac shell only, roles; ships first). **B** = Tasks 4 to 8 (shared core plus fake engine; needs Windows CI). **C** = Tasks 9 to 12 (Mac shell share, stacked on B). **D** = Tasks 13 to 15 (Windows shell share, stacked on B; needs the Windows rig).

---

### Task 1: Explicit layer target and persistence

**Files:**
- Create: `M/LayerTarget.swift`, `M/ShellTestsLayerTargets.swift`
- Modify: `M/AppModel.swift:117-128` (`SceneLayer`), `:1039` and `:1160` (persist and restore), `:4047` (Preview stamp), `M/ShellPrefs.swift:55` (`PersistedLayer`), `M/ShellTests.swift` (register `layerTargetCases`)

**Route:** implementer sonnet — a Swift model change with the tests written out; reviewer opus — it changes the saved-scene format and every existing `slotId` call site.

**Interfaces:**
- Produces:
  - `enum LayerTarget: Equatable { case activeSpeaker, slot(Int), screenShare, role(String) }`
  - `SceneLayer.target: LayerTarget` (stored, default `.activeSpeaker`); `SceneLayer.slotId: Int?` becomes computed: get returns `n` for `.slot(n)` else `nil`; set `nil` writes `.activeSpeaker`, set `n` writes `.slot(n)`. The memberwise `SceneLayer(id:slotId:...)` call sites keep compiling through an init that takes `slotId: Int?`.
  - `PersistedLayer.follow: String?` (`"screen-share"` or absent) and `PersistedLayer.roleId: String?`. `slotId` keeps its meaning.
  - `LayerTarget.init(slotId: Int?, follow: String?, roleId: String?)` and `var persisted: (slotId: Int?, follow: String?, roleId: String?)`.

- [ ] **Step 1: Write the failing tests** in `M/ShellTestsLayerTargets.swift` (`extension ShellTests`, list `layerTargetCases`):

```swift
static func testAnOldFileLoadsAsActiveSpeaker() {
    let old = #"{"id":"a-layer-0","x":0,"y":0,"width":1,"height":1,"fitMode":"fill","opacity":1}"#
    let layer = try! JSONDecoder().decode(PersistedLayer.self, from: Data(old.utf8))
    expectEqual(LayerTarget(slotId: layer.slotId, follow: layer.follow, roleId: layer.roleId),
                .activeSpeaker, "absent fields still mean active speaker")
}
static func testEveryTargetRoundTrips() {
    for target in [LayerTarget.activeSpeaker, .slot(3), .screenShare, .role("reader")] {
        let p = target.persisted
        expectEqual(LayerTarget(slotId: p.slotId, follow: p.follow, roleId: p.roleId), target, "\(target)")
    }
    expectEqual(LayerTarget.screenShare.persisted.follow, "screen-share", "share stores the follow kind")
    expectEqual(LayerTarget.role("host").persisted.roleId, "host", "role stores the role id")
}
static func testAnUnknownFollowOrRoleFallsBackWithoutInventing() {
    expectEqual(LayerTarget(slotId: nil, follow: "spotlight", roleId: nil), .activeSpeaker, "unknown follow")
    expectEqual(LayerTarget(slotId: 4, follow: nil, roleId: "not-a-role"), .slot(4), "unknown role keeps the slot")
    expectEqual(LayerTarget(slotId: nil, follow: nil, roleId: "not-a-role"), .activeSpeaker, "unknown role, no slot")
}
static func testSlotIdStillReadsAndWritesTheTarget() {
    var layer = SceneLayer(id: "x", slotId: 2)
    expectEqual(layer.target, .slot(2), "init maps slotId")
    layer.target = .screenShare
    expectEqual(layer.slotId, nil, "a share layer has no slot")
    layer.slotId = nil
    expectEqual(layer.target, .activeSpeaker, "nil slot is active speaker, as before")
}
```

- [ ] **Step 2: Run the shell suite.** Expected: build FAILS with "cannot find 'LayerTarget' in scope".
- [ ] **Step 3: Implement the Interfaces above.** Precedence in `LayerTarget.init`: `follow == "screen-share"` wins, then a `roleId` found in `ProductionRoles.roles` (case-insensitive), then `slotId`, else `.activeSpeaker`. Persist and restore at `AppModel.swift:1039` and `:1160` go through `persisted` and that init. Add `follow` and `roleId` to the Preview stamp at `:4047` so a target change re-cues Preview.
- [ ] **Step 4: Run the shell suite.** Expected: the four `layer-target/...` cases PASS and every existing case still passes.
- [ ] **Step 5: Commit** `feat(mac): explicit scene layer target with backward-compatible persistence`.

### Task 2: Role routes, labels and warnings

**Files:**
- Modify: `M/LayerTarget.swift`, `M/AppModel.swift:3672-3712` (edited-canvas route build), `M/ZoomSourceBudget.swift` (callers of `routedZoomPids`), `M/AutomationExtras.swift:209`
- Test: `M/ShellTestsLayerTargets.swift`

**Route:** implementer sonnet — a port of the Windows resolve-at-sync rule with exact wire values; reviewer opus — the output is the on-air route list.

**Interfaces:**
- Consumes: `LayerTarget`, `ProductionRoles.byParticipant` (`[participantId: roleId]`), `RosterParticipant` (`id`, `name`, `sharingScreen`).
- Produces:
  - `struct LayerResolution: Equatable { let label: String; let warning: String?; let participantId: String? }`
  - `static func LayerTarget.resolve(_ target: LayerTarget, slotNumber: Int, slots: [ShowInputSlot], roster: [RosterParticipant], roles: [String: String]) -> LayerResolution` (pure; `slotNumber` is the 1-based layer index).
  - Route wire for `.role(id)`: `mode: "fixed"`, `audioRole: "mix"`, `participantId` = the holder's id when the holder is in `roster`, otherwise the key is absent.

Label and warning table (exact):

| Target | State | `label` | `warning` |
|---|---|---|---|
| `.role("host")` | Dana holds it | `Host · Dana` | nil |
| `.role("host")` | no holder, or holder left | `Host · not assigned` | `Slot N: Host is not assigned.` |
| `.screenShare` | Jordan sharing | `Screen share · Jordan` | nil |
| `.screenShare` | nobody sharing | `Screen share · nobody sharing` | `Slot N screen share is unavailable.` |
| `.slot(n)` / `.activeSpeaker` | any | today's text (`M/SceneCanvas.swift:262-265`) | nil |

The role warning text is this plan's choice; Windows' wording for a role was not verified.

- [ ] **Step 1: Write the failing tests:**

```swift
static func testARoleRouteCarriesItsHoldersId() {
    let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: ["7": "host"])
    model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("host"))])
    let route = model.buildRoutes(for: "s")[0]
    expectEqual(route["mode"] as? String, "fixed", "role goes out as fixed")
    expectEqual(route["participantId"] as? String, "7", "the holder")
}
static func testARoleWithNoHolderSendsNoParticipant() {
    let model = AppModel.forLayerTargetTests(roster: [("7", "Dana"), ("8", "Jordan")], roles: [:])
    model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("reader"))])
    let route = model.buildRoutes(for: "s")[0]
    expectEqual(route["mode"] as? String, "fixed", "still a fixed route")
    expect(route["participantId"] == nil, "nobody is substituted")
    expect(route["captureDeviceId"] == nil, "no capture either")
}
static func testAHolderWhoLeftIsNotSent() {
    let model = AppModel.forLayerTargetTests(roster: [("8", "Jordan")], roles: ["7": "host"])
    model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("host"))])
    expect(model.buildRoutes(for: "s")[0]["participantId"] == nil, "an absent holder binds nothing")
}
static func testARoleHolderEntersTheBudgetAsAFixedRoute() {
    let model = AppModel.forLayerTargetTests(roster: [("7", "Dana")], roles: ["7": "host"])
    model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("host"))])
    expectEqual(ZoomSourceBudget.routedZoomPids(model.buildRoutes(for: "s")), ["7"], "budget sees the holder")
}
static func testTheLabelAndWarningTable() {
    let roster = [RosterParticipant.forTests(id: "7", name: "Dana"),
                  RosterParticipant.forTests(id: "8", name: "Jordan", sharingScreen: true)]
    let host = LayerTarget.resolve(.role("host"), slotNumber: 2, slots: [], roster: roster, roles: ["7": "host"])
    expectEqual(host.label, "Host · Dana", "held role"); expect(host.warning == nil, "no warning")
    let reader = LayerTarget.resolve(.role("reader"), slotNumber: 2, slots: [], roster: roster, roles: [:])
    expectEqual(reader.label, "Reader · not assigned", "free role")
    expectEqual(reader.warning, "Slot 2: Reader is not assigned.", "role warning")
    let share = LayerTarget.resolve(.screenShare, slotNumber: 1, slots: [], roster: roster, roles: [:])
    expectEqual(share.label, "Screen share · Jordan", "sharer named")
    let none = LayerTarget.resolve(.screenShare, slotNumber: 1, slots: [], roster: [roster[0]], roles: [:])
    expectEqual(none.label, "Screen share · nobody sharing", "no sharer")
    expectEqual(none.warning, "Slot 1 screen share is unavailable.", "Windows text")
}
```

`AppModel.forLayerTargetTests(roster:roles:)`, `setLayers(_:_:)` and `RosterParticipant.forTests` are test-only helpers defined in the test file; the scene `"s"` is a non-Tiles scene with layout `single`.

- [ ] **Step 2: Run the shell suite.** Expected: build FAILS on `LayerTarget.resolve`.
- [ ] **Step 3: Implement `LayerTarget.resolve` and the `.role` branch of the route build at `AppModel.swift:3698`.** The role branch runs before the slot branch and never calls `bindSlot`. The first roster member with `sharingScreen` is the sharer. `AutomationExtras.swift:209` switches on `layer.target` so a role layer is not read as an active-speaker layer.
- [ ] **Step 4: Run the shell suite.** Expected: the five cases PASS.
- [ ] **Step 5: Commit** `feat(mac): role-targeted layers resolve to their holder at sync time`.

### Task 3: Source menu, layer warning and "Used by" (roles)

**Files:**
- Modify: `M/SceneCanvas.swift:262-289`, `M/StudioSceneEditing.swift:92-96` and `:281-283`, `M/SourceInspector.swift:205-208`
- Test: `M/ShellTestsLayerTargets.swift`

**Route:** implementer sonnet — SwiftUI menus from a fixed layout; reviewer sonnet — view-only, no wire or persistence change.

**Interfaces:**
- Consumes: `LayerTarget.resolve`, `ProductionRoles.roles`.
- Produces:
  - `struct LayerSourceMenu { struct Section: Equatable { let title: String; let items: [Item] }; struct Item: Equatable { let title: String; let target: LayerTarget } }`
  - `static func LayerSourceMenu.sections(slots: [ShowInputSlot], roster: [RosterParticipant], roles: [String: String], includeScreenShare: Bool) -> [Section]`
  - `enum OverlaySource` gains `case role(String)`; `AppModel.addOverlayLayer` maps it to `.role`.
  - `func AppModel.scenesUsingRole(_ roleId: String) -> [String]` (scene names, rail order).

Sections in order: `Follow` (`Active speaker`, plus `Screen share` only when `includeScreenShare`), `Roles` (all 8, `Host · Dana` or `Reader · not assigned`), `Show inputs` (`Input N · name`, assigned slots only). This task passes `includeScreenShare: false`; Task 10 turns it on.

- [ ] **Step 1: Write the failing tests:**

```swift
static func testTheMenuIsSectionedAndHidesShareUntilTheCoreLands() {
    let sections = LayerSourceMenu.sections(slots: [.forTests(id: 1, name: "Dana")],
        roster: [.forTests(id: "7", name: "Dana")], roles: ["7": "host"], includeScreenShare: false)
    expectEqual(sections.map(\.title), ["Follow", "Roles", "Show inputs"], "section order")
    expectEqual(sections[0].items.map(\.title), ["Active speaker"], "no share entry yet")
    expectEqual(sections[1].items.count, 8, "all eight roles")
    expectEqual(sections[1].items[0].title, "Host · Dana", "held role names its holder")
    expectEqual(sections[1].items[2].title, "Reader · not assigned", "free role says so")
    expectEqual(sections[2].items[0].target, .slot(1), "inputs bind slots")
}
static func testUsedByListsTheScenesThatTargetARole() {
    let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
    model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .role("reader"))])
    expectEqual(model.scenesUsingRole("reader"), [model.scenes.first { $0.id == "s" }!.name], "one scene")
    expectEqual(model.scenesUsingRole("host"), [], "unused role")
}
```

- [ ] **Step 2: Run the shell suite.** Expected: build FAILS on `LayerSourceMenu`.
- [ ] **Step 3: Implement.** The layer row's `Menu` renders the sections with `Section(title)`; the menu label is `LayerTarget.resolve(...).label`; a non-nil `warning` adds an `exclamationmark.triangle.fill` image on the row with `.help(warning)` and `.accessibilityLabel(warning)`. `Add overlay > Live sources` gains a `Roles` submenu. The role row in `SourceInspector` gains `Used by: <names joined by ", ">`, shown only when the list is non-empty.
- [ ] **Step 4: Run the shell suite, then `bash scripts/lint-mac-design.sh`.** Expected: both PASS.
- [ ] **Step 5: Commit** `feat(mac): sectioned layer source menu with roles and missing-target warning`. **PR A ends here.**

### Task 4: Share frames get their own slot in the engine runtime

**Files:**
- Create: `N/modules/ZoomShareFrameKey.h`
- Modify: `N/modules/ZoomEngineRuntime.cpp:633-665` (retire), `:1562-1592` (`enqueueFrameEventLocked`), `:1941-2010` (`publishVideoFrameLocked`), `N/modules/ZoomEngineRuntime.h:144`
- Test: `T/ZoomEngineRuntimeTest.cpp`

**Route:** implementer opus — shared real-time ingest path that can interleave two pictures on air; reviewer opus, adversarial — same reason, and it ships on Windows.

**Interfaces:**
- Produces:
  - `inline constexpr std::string_view kZoomShareKeyPrefix = "share:";`
  - `inline bool isZoomShareStream(std::string_view sourceUuid)` — true when the uuid starts with `screen-share-`.
  - `inline std::string zoomDecodedFrameKey(std::string_view sourceUuid, std::string_view participantId)` — `"share:" + participantId` for a share stream, else `participantId`.
  - Test seams on `ZoomEngineRuntime`: `publishDecodedVideoFrameForTest` gains a leading overload taking `const std::string& sourceUuid` that routes through `zoomDecodedFrameKey`; `void retireDecodedVideoFrameForTest(const std::string& key)`.

Behaviour to implement (each line is one decision):
- `publishVideoFrameLocked` writes `latestDecodedFrames_` and `frameSync_` under `zoomDecodedFrameKey(uuid, frame.participantId)`. The emitted `VideoFrame::participantId` is that key.
- For a share stream it does not write `pendingSourceFormatEvents_` and does not queue a thumbnail event (both are keyed by participant and would overwrite the camera's).
- Retire collects decoded KEYS, not participant ids, and "another active stream" is judged by key, so a camera and a share of one participant retire independently.
- When a share stream's participant changes (`enqueueFrameEventLocked`, `ref.participantId != event.participantId`), the old `share:<old>` entry is erased from `latestDecodedFrames_` and `frameSync_`.
- ISO queues and ring readers stay keyed by the numeric participant id; a share stream never touches them.

- [ ] **Step 1: Write the failing tests** (reuse `FakeZoomEngineProcessClient`, `subscriptionRequest`, `spinePayload`, `ZoomEngineRuntimeTestAccess`):

```cpp
TEST(ZoomShareFrameKey, AShareStreamIsKeyedApartFromTheCamera) {
  using namespace corevideo::modules;
  EXPECT_EQ(zoomDecodedFrameKey("participant-video-42-camera", "42"), "42");
  EXPECT_EQ(zoomDecodedFrameKey("screen-share-42-share", "42"), "share:42");
  EXPECT_FALSE(isZoomShareStream("participant-video-42-camera"));
}

TEST(ZoomEngineRuntime, AShareAndACameraFromOneParticipantStayInSeparateSlots) {
  // runtime configured with the fake process client, frame sync off
  runtime.publishDecodedVideoFrameForTest("participant-video-42-camera", "42", 1, fill(0x40), 4, 4, now);
  runtime.publishDecodedVideoFrameForTest("screen-share-42-share", "42", 1, fill(0xC0), 4, 4, now);
  const auto frames = runtime.latestDecodedVideoFrames(0);
  ASSERT_EQ(frames.size(), 2u);
  EXPECT_EQ(frameFor(frames, "42").i420->front(), 0x40);
  EXPECT_EQ(frameFor(frames, "share:42").i420->front(), 0xC0);
}

TEST(ZoomEngineRuntime, RetiringAShareKeepsTheCameraSlot) {
  // subscribe camera 42 and share 42, publish one frame each, then sync with the camera only
  (void)runtime.syncSpine(spinePayload({subscriptionRequest("42", "participant-video", "program")}), 20.0);
  const auto frames = runtime.latestDecodedVideoFrames(0);
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames.front().participantId, "42");
}

TEST(ZoomEngineRuntime, RetiringACameraKeepsTheShareSlot) {
  // mirror of the test above with the share kept; expects the single frame "share:42"
}

TEST(ZoomEngineRuntime, ASharerChangeMovesTheShareSlotAndLeavesNoStaleOne) {
  // stream "screen-share-42-share" publishes as 42, then a frame beacon for the same uuid names 43
  const auto frames = runtime.latestDecodedVideoFrames(0);
  EXPECT_TRUE(noFrameFor(frames, "share:42"));
  EXPECT_EQ(frameFor(frames, "share:43").i420->front(), 0xC1);
}

TEST(ZoomEngineRuntime, AShareNeverOverwritesTheCamerasFormatFact) {
  // publish camera 42 at 1280x720 then share 42 at 1728x1116 through the SHM path
  const auto format = lastSourceFormatFor(runtime, "42");
  EXPECT_EQ(format.getInt("width"), 1280);
}
```

`fill`, `frameFor`, `noFrameFor`, `lastSourceFormatFor` are small local helpers in the test file.

- [ ] **Step 2: Run** `--gtest_filter='ZoomShareFrameKey.*:ZoomEngineRuntime.*Share*:ZoomEngineRuntime.RetiringA*'`. Expected: build FAILS on `zoomDecodedFrameKey`.
- [ ] **Step 3: Implement the header and the five behaviours above.**
- [ ] **Step 4: Run the filter, then all `ZoomEngineRuntime.*`.** Expected: PASS, and `UnsubscribeRetiresHeldFrameAndFrameSyncQueue` and `AResolutionReSubscribeKeepsTheSourcesLastFrameForTheCompositor` still pass.
- [ ] **Step 5: Commit** `fix(core): key Zoom share frames apart from the sharer's camera`.

### Task 5: A `zoom-share` source on the bus that survives the roster rebuild

**Files:**
- Create: `N/core/ZoomShareBus.h`
- Modify: `N/core/SourceVideoIngress.cpp:36-72` (`gatherSourceVideo`)
- Test: `T/SourceBusTest.cpp`

**Route:** implementer opus — shared `native/src` gather that decides which frames reach every compositor; reviewer opus — same, and a wrong removal rule is the #554 class of regression.

**Interfaces:**
- Consumes: frames whose `participantId` starts with `share:` (Task 4).
- Produces:
  - `class ZoomShareSource final : public ISource` — descriptor kind `"zoom-share"`, `sourceId` = the frame key, `setLatest(modules::VideoFrame)`, `poll` re-emits the latest frame every tick.
  - `inline void syncZoomShareSources(SourceBus& bus, const std::vector<modules::VideoFrame>& shareFrames, std::string_view keepKey)` — adds or updates one source per frame; removes every `zoom-share` source that is absent from `shareFrames` unless its id equals `keepKey`.
  - `gatherSourceVideo` puts `zoom-share` frames in their own bucket and appends them after the Zoom frames in BOTH return paths (the roster-merged path and the plain path).

Why this task exists: `gatherSourceVideo` rebuilds the Zoom frame list from the engine's subscription roster, and that roster lists only `participant-video` subscriptions (`N/modules/ZoomEngineState.cpp:381-384`). A frame under any other key is dropped before a render plan sees it.

- [ ] **Step 1: Write the failing tests:**

```cpp
TEST(ZoomShareBus, AShareFrameSurvivesTheZoomRosterRebuild) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomShareSources(bus, {shareFrame("share:42", 7)}, "");
  const auto frames = corevideo::core::gatherSourceVideo(bus, nullptr,
      {rosterFrame("42"), rosterFrame("43")}, {}, /*engineLive=*/true, 0, 100);
  EXPECT_TRUE(hasContentFrame(frames, "share:42"));
  EXPECT_EQ(frames.size(), 3u);  // two roster entries + the share
}
TEST(ZoomShareBus, AnAbsentShareIsRemovedUnlessItIsTheKeptKey) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomShareSources(bus, {shareFrame("share:42", 7)}, "");
  corevideo::core::syncZoomShareSources(bus, {}, "share:42");
  EXPECT_TRUE(bus.contains("share:42"));
  corevideo::core::syncZoomShareSources(bus, {}, "");
  EXPECT_FALSE(bus.contains("share:42"));
}
TEST(ZoomShareBus, AKeptShareReEmitsTheSameFrameId) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomShareSources(bus, {shareFrame("share:42", 7)}, "");
  corevideo::core::syncZoomShareSources(bus, {}, "share:42");
  const auto frames = corevideo::core::gatherSourceVideo(bus, nullptr, {}, {}, true, 0, 200);
  ASSERT_TRUE(hasContentFrame(frames, "share:42"));
  EXPECT_EQ(frameFor(frames, "share:42").frameId, 7);
}
TEST(ZoomShareBus, SyncNeverTouchesAZoomCameraSource) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomParticipantSources(bus, {cameraFrame("42", 1)}, {"42"});
  corevideo::core::syncZoomShareSources(bus, {}, "");
  EXPECT_TRUE(bus.contains("42"));
}
```

- [ ] **Step 2: Run** `--gtest_filter='ZoomShareBus.*'`. Expected: build FAILS on `syncZoomShareSources`.
- [ ] **Step 3: Implement.** `ZoomShareSource` follows `ZoomParticipantSource` (`N/core/ZoomParticipantSource.h`) without the audio half.
- [ ] **Step 4: Run** `--gtest_filter='ZoomShareBus.*:SourceBus*:ZoomBusRoster.*'`. Expected: PASS.
- [ ] **Step 5: Commit** `feat(core): zoom-share bus source that survives the Zoom roster rebuild`.

### Task 6: Hold policy, route binding and core wiring

**Files:**
- Create: `N/core/ScreenShareHold.h`, `T/ScreenShareHoldTest.cpp` (add to `native/CMakeLists.txt` next to `tests/RouteSourcePolicyTest.cpp`, line 1059)
- Modify: `N/core/RouteSourcePolicy.h`, `N/core/MediaCore.h` (member next to `followSpeakerHold_`, line 1230), `N/core/MediaCore.cpp:5596-5628` (bus tap), `:4849` (route binding), `:820` area (snapshot)
- Test: `T/RouteSourcePolicyTest.cpp`, `T/TilesRenderPlanTest.cpp`

**Route:** implementer opus — decides what Program shows after a share ends, under `coreMutex`; reviewer opus, adversarial — a wrong hold puts stale or wrong video on air on both platforms. Escalate either seat to fable after two failed rounds.

**Interfaces:**
- Consumes: `syncZoomShareSources` (Task 5), `kZoomShareKeyPrefix` (Task 4).
- Produces:

```cpp
// N/core/ScreenShareHold.h — pure; MediaCore owns it under coreMutex.
class ScreenShareHold {
 public:
  // Once per render tick, before any plan is built.
  // liveShareKey: the share frame key decoded THIS tick, "" when none.
  void observe(std::string_view programSceneId, bool programHasShareRoute, std::string_view liveShareKey);
  // What a screen-share route in `sceneId` binds: the live key; else the held
  // key when `sceneId` is the Program scene it was held for; else "".
  [[nodiscard]] std::string bind(std::string_view sceneId) const;
  // The bus must keep this source alive ("" = nothing held).
  [[nodiscard]] const std::string& heldKey() const;
  [[nodiscard]] bool holding() const;   // held key in use because nothing is live
  [[nodiscard]] const std::string& liveKey() const;
  [[nodiscard]] const std::string& heldSceneId() const;
};
```

  - `RouteSourcePolicyInput` gains `std::string_view screenShareFrameKey = {};` as its last member. For mode `screen-share` (and no media asset), `resolveRouteSource` sets `kind = "screen-share"` and `participantId = sourceId = screenShareFrameKey`; an empty key binds nothing. A `participantId` on a `screen-share` route is ignored: a share route never binds a camera.
  - `sessionState()` gains, unconditionally: `"screenShare": {"liveFrameKey", "heldFrameKey", "heldSceneId", "holding"}`.

Hold rules (the whole policy):
1. A changed `programSceneId` clears the held key.
2. `programHasShareRoute == false` clears the held key.
3. A non-empty live key becomes the held key when the Program scene has a share route, and records that scene id.
4. With no live key the held key stands. It is not cleared by time, by leaving the meeting, or by Engine off: the owner's rule is "until the operator changes the scene".

Core wiring (one decision per line):
- Live key: with an engine configured, the first frame in this tick's decoded group whose id starts with `share:` and has content. With no engine, `"share:" + shellScreenShareParticipantId_` when a content frame with that id is in the gather, else `""` (this is the remaining job of `set-screen-share-source`).
- The bus tap splits `share:` frames out of the Zoom frames, calls `screenShareHold_.observe(sceneId_, <any Program route with mode "screen-share">, liveKey)`, then `syncZoomShareSources(*sourceBus_, shareFrames, screenShareHold_.heldKey())`.
- `buildRenderPlanForScene` passes `screenShareHold_.bind(sceneId)` as `screenShareFrameKey`. It needs no frames, so the frameless builds (`armTakeRecord`, `sessionState`, the audio worker) name the share too and the take record's source list carries `share:<pid>` with no extra code.
- A share layer whose key is empty takes the existing #480 blank branch.

- [ ] **Step 1: Write the failing policy tests** in `T/ScreenShareHoldTest.cpp`:

```cpp
using corevideo::core::ScreenShareHold;
TEST(ScreenShareHold, ALiveShareBindsOnEveryScene) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42");
  EXPECT_EQ(hold.bind("pgm"), "share:42");
  EXPECT_EQ(hold.bind("pvw"), "share:42");
  EXPECT_FALSE(hold.holding());
}
TEST(ScreenShareHold, AnEndedShareIsHeldOnTheProgramSceneOnly) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42"); hold.observe("pgm", true, "");
  EXPECT_EQ(hold.bind("pgm"), "share:42");
  EXPECT_EQ(hold.bind("pvw"), "");
  EXPECT_TRUE(hold.holding());
  EXPECT_EQ(hold.heldKey(), "share:42");
}
TEST(ScreenShareHold, ChangingTheProgramSceneReleasesTheHold) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42"); hold.observe("pgm", true, "");
  hold.observe("other", true, "");
  EXPECT_EQ(hold.bind("other"), ""); EXPECT_EQ(hold.bind("pgm"), ""); EXPECT_EQ(hold.heldKey(), "");
}
TEST(ScreenShareHold, AProgramSceneWithoutAShareLayerHoldsNothing) {
  ScreenShareHold hold; hold.observe("pgm", false, "share:42"); hold.observe("pgm", false, "");
  EXPECT_EQ(hold.heldKey(), ""); EXPECT_EQ(hold.bind("pgm"), "");
}
TEST(ScreenShareHold, ANewSharerReplacesTheHeldPicture) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42"); hold.observe("pgm", true, "");
  hold.observe("pgm", true, "share:43");
  EXPECT_EQ(hold.bind("pgm"), "share:43"); EXPECT_EQ(hold.heldKey(), "share:43"); EXPECT_FALSE(hold.holding());
}
TEST(ScreenShareHold, TheHoldDoesNotExpireWithTime) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42");
  for (int tick = 0; tick < 36000; ++tick) hold.observe("pgm", true, "");
  EXPECT_EQ(hold.bind("pgm"), "share:42");
}
```

- [ ] **Step 2: Write the failing binding tests.** In `T/RouteSourcePolicyTest.cpp`, replace `ScreenShareRetainsFrameKind` and extend the unassigned-route test:

```cpp
TEST(RouteSourcePolicy, AScreenShareRouteBindsTheShareFrameNeverTheSharersCamera) {
  const auto bound = resolveRouteSource({"screen-share", {}, {}, {}, "guest-7", {}, "share:42"});
  EXPECT_EQ(bound.kind, "screen-share");
  EXPECT_EQ(bound.participantId, "share:42");
  EXPECT_EQ(bound.sourceId, "share:42");
  const auto nobody = resolveRouteSource({"screen-share", {}, {}, {}, "guest-7", {}, {}});
  EXPECT_EQ(nobody.kind, "screen-share");
  EXPECT_TRUE(nobody.participantId.empty());
  EXPECT_TRUE(nobody.sourceId.empty());
}
TEST(RouteSourcePolicy, AShareKeyNeverLeaksIntoAnotherMode) {
  for (const auto* mode : {"fixed", "active-speaker", "capture-input"}) {
    const auto binding = resolveRouteSource({mode, {}, {}, {}, {}, {}, "share:42"});
    EXPECT_TRUE(binding.sourceId.empty()) << mode;
  }
}
```

In `T/TilesRenderPlanTest.cpp`, using the configured-runtime pattern of `AFollowSpeakerRouteShowsTheDirectedSpeakerNotTheFirstFrame`:

```cpp
TEST(ScreenShareRoute, AShareRouteDrawsTheShareAndTheCameraRouteDrawsTheCamera) {
  // scene: route "cam" fixed participant 42, route "slides" screen-share; publish camera 42 and share 42
  const auto& plan = core.lastRenderPlanForTest();
  EXPECT_EQ(findLayer(plan, "route:cam")->participantId, "42");
  EXPECT_EQ(findLayer(plan, "route:slides")->participantId, "share:42");
  EXPECT_EQ(findLayer(plan, "route:slides")->kind, "screen-share");
}
TEST(ScreenShareRoute, WithNobodySharingTheLayerIsBlankAndThePlanIsNotEmpty) {
  const auto& plan = core.lastRenderPlanForTest();
  ASSERT_FALSE(plan.layers.empty());
  const auto* slides = findLayer(plan, "route:slides");
  ASSERT_NE(slides, nullptr);
  EXPECT_TRUE(slides->participantId.empty());
  EXPECT_EQ(slides->opacity, 0.0);
}
TEST(ScreenShareRoute, AShareThatEndsOnProgramIsHeldUntilTheSceneChanges) {
  // publish share 42, tick, retireDecodedVideoFrameForTest("share:42"), tick 120 times
  EXPECT_EQ(findLayer(core.lastRenderPlanForTest(), "route:slides")->participantId, "share:42");
  EXPECT_TRUE(state.get("screenShare")->get("holding")->asBool());
  // load-scene-graph "other" (also has a screen-share route), tick
  EXPECT_TRUE(findLayer(core.lastRenderPlanForTest(), "route:other-slides")->participantId.empty());
}
TEST(ScreenShareRoute, AHeldShareIsNeverShownOnAnotherScene) {
  // Program "pgm" holds share:42; set-preview-scene "pvw" with a screen-share route
  EXPECT_TRUE(findLayer(previewPlan(core), "route:pvw-slides")->participantId.empty());
}
TEST(ScreenShareRoute, TheTakeRecordNamesTheShareAmongItsSources) {
  // share live on Preview scene "b"; Take a -> b
  EXPECT_TRUE(contains(lastTakeRecord(core).fromSourceIds, "share:42"));
  EXPECT_EQ(lastTakeRecord(core).verdict.word, "cut");
}
TEST(ScreenShareRoute, TheSnapshotNodeIsPresentWithNoEngine) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  const auto state = core.applyCommands(corevideo::rpc::Json::Array{});
  ASSERT_NE(state.get("screenShare"), nullptr);
  EXPECT_FALSE(state.get("screenShare")->get("holding")->asBool());
}
```

- [ ] **Step 3: Run** `--gtest_filter='ScreenShareHold.*:RouteSourcePolicy.*:ScreenShareRoute.*'`. Expected: build FAILS on `ScreenShareHold`.
- [ ] **Step 4: Implement `ScreenShareHold`, the `RouteSourcePolicy` change and the core wiring above.**
- [ ] **Step 5: Run the filter, then the whole native suite.** Expected: PASS; `RouteSourcePolicy.AnUnassignedRouteBindsNothingNeverAPositionalGuest` and every `FollowSpeakerHold.*` still pass.
- [ ] **Step 6: Commit** `feat(core): bind screen-share routes to the live share and hold the last picture on Program`.

### Task 7: Pixel proof on both compositors

**Files:**
- Test: `T/ProgramPixelContinuityTest.cpp`, `T/MetalCompositorTest.cpp`

**Route:** implementer opus — GPU readback tests in the shared test target that must be valid on Metal and D3D11; reviewer opus — the assertions are the only pixel evidence before the live session.

**Interfaces:**
- Consumes: everything from Tasks 4 to 6. Produces no product code.

- [ ] **Step 1: Write the tests.** Fills are chosen outside the placeholder colour range, the way the existing file's `0x10` fill is.

```cpp
TEST(ProgramPixelContinuity, AShareLayerShowsTheSharesPixelsNotTheSharersCamera) {
  // camera 42 = solid Y 0x30; share 42 = solid Y 0xD0. Scene: left half fixed 42, right half screen-share.
  EXPECT_NEAR(lumaAt(program, 0.25, 0.5), 0x30, 6);
  EXPECT_NEAR(lumaAt(program, 0.75, 0.5), 0xD0, 6);
}
TEST(ProgramPixelContinuity, AHeldShareKeepsItsPixelsAfterTheShareEnds) {
  // as above, then retire share:42 and render 120 ticks
  EXPECT_NEAR(lumaAt(program, 0.75, 0.5), 0xD0, 6);
}
TEST(MetalCompositor, AnOddAspectShareFitsInsideItsLayer) {
  // share frame 1728x1116 (Y 0xD0) in a full-canvas screen-share layer, fitMode "fit", 1920x1080 output
  EXPECT_NEAR(lumaAt(program, 0.5, 0.5), 0xD0, 6);   // picture
  EXPECT_LT(lumaAt(program, 0.02, 0.5), 0x20);       // pillarbox, not stretched
}
TEST(MetalCompositor, A4KShareFrameRendersAt1080pOutput) {
  // share frame 3840x2160, same layer
  EXPECT_NEAR(lumaAt(program, 0.5, 0.5), 0xD0, 6);
}
```

- [ ] **Step 2: Run** `--gtest_filter='ProgramPixelContinuity.*Share*:MetalCompositor.*Share*'` on the Metal build. Expected: PASS. A failure here is a compositor finding; stop and report it rather than editing the compositor inside this task.
- [ ] **Step 3: Push the branch and confirm `native-shell-windows` and `native-production-windows` are green** (the `ProgramPixelContinuity` cases run on D3D11 there).
- [ ] **Step 4: Commit** `test(core): pixel proof that a share layer draws the share on Metal and D3D11`.

### Task 8: Synthetic share in the fake engine

**Files:**
- Modify: `E/fake/fake-engine.cpp:1-50` (header comment), `:203-221` (`Target`), `:325-345` (`send_participants_locked`), `:1012-1045` (subscribe handler), the frame writer loop
- Test: `scripts/qa/fake-share-smoke.py` (new)

**Route:** implementer sonnet — test infrastructure with every wire value given; reviewer sonnet — native code, but never shipped to operators.

**Interfaces:**
- Produces env knobs:
  - `COREVIDEO_FAKE_SHARE_PARTICIPANT_ID` — baseline participant id who shares; absent or `0` = nobody.
  - `COREVIDEO_FAKE_SHARE_START_MS` (default `0`) and `COREVIDEO_FAKE_SHARE_STOP_MS` (default `0` = never), measured from `joined`.
  - `COREVIDEO_FAKE_SHARE_SIZE` — `WxH`, default `1728x1116`.
- Behaviour:
  - While sharing, the roster reports `"is_sharing_screen":true` for that participant and re-sends the roster at start and stop.
  - A `subscribe` with `"mode":"screenshare"` creates a share target. It writes a solid frame (Y `0xD0`, U `0x60`, V `0xA0`) only while sharing, emits `{"cmd":"frame","source_uuid":<uuid>,"participant_id":<sharer>,"w":..,"h":..}`, never retires the participant's camera target, and allocates its region once at the configured size.
  - The achieved-rate log line states the share target separately from camera targets.

Today a `screenshare` subscribe is treated as a camera target and retires the auto camera target (`fake-engine.cpp:1018-1040` never reads `mode`); the header comment at line 18 says otherwise. Fix both.

- [ ] **Step 1: Write `scripts/qa/fake-share-smoke.py`.** It starts the core with the fake engine (`COREVIDEO_FAKE_ENGINE_FPS=30`, `COREVIDEO_FAKE_SHARE_PARTICIPANT_ID=1`, `COREVIDEO_FAKE_SHARE_STOP_MS=4000`), joins, sends a spine sync with one `screen-share` subscription for participant `1`, and asserts from snapshots: within 2 s `screenShare.liveFrameKey == "share:1"`, the `sources[]` node has a `zoom-share` row sized `1728x1116`, the camera row for `1` keeps advancing `framesIngested`; after 5 s the roster entry for `1` has `sharingScreen == false`. Exit 0 on pass, 1 with the failed assertion named.
- [ ] **Step 2: Run it.** Expected: FAIL at `screenShare.liveFrameKey`.
- [ ] **Step 3: Implement the knobs and behaviour.**
- [ ] **Step 4: Run it, then `python3 scripts/mac-show-drill.py --seconds 25`.** Expected: the smoke passes; the drill's delivery and fps gates are unchanged (no share knob set, so no share target exists).
- [ ] **Step 5: Commit** `test(fake-engine): synthetic screen share with start and stop`. **PR B ends here.**

### Task 9: Mac shell sends the share route, subscription and hint

**Files:**
- Modify: `M/AppModel.swift:3497-3528` (`spineSubscriptionPayloads`), `:3672-3712` (route build), `syncScenes` (`:4406`), `M/ZoomSourceBudget.swift`
- Test: `M/ShellTestsLayerTargets.swift`

**Route:** implementer sonnet — exact wire values and a pure decision function; reviewer opus — it changes the on-air route list and the engine subscription set.

**Interfaces:**
- Consumes: `LayerTarget.screenShare`, `RosterParticipant.sharingScreen`, the core's `screenShare` snapshot node (Task 6).
- Produces:
  - `static func ZoomSourceBudget.shareSubscription(sharerId: String?, programRoutes: [JSONObject], previewRoutes: [JSONObject]) -> (participantId: String, purpose: String)?` — nil unless `sharerId` is non-nil and a route in either list has `mode == "screen-share"`; purpose `"program"` when a Program route has it, else `"preview"`.
  - `spineSubscriptionPayloads` gains a parameter `share: (participantId: String, purpose: String)?` and emits `["participantId": id, "kind": "screen-share", "purpose": purpose, "priority": 5]` after `meeting-audio` and before the camera entries.
  - Share route wire: `["routeId": ..., "mode": "screen-share", "audioRole": "audience", "fitMode": layer.fitMode, "opacity": ..., "zIndex": index, "rect": ...]` with no `participantId` and no `captureDeviceId`.
  - Every scene sync includes `["type": "set-screen-share-source", "participantId": <sharer id or "">]`.
  - `var AppModel.currentSharer: RosterParticipant?` — the first roster member with `sharingScreen`.
  - `LayerTarget.resolve` gains `holding: Bool`: a `.screenShare` layer on the Program scene while the core reports `holding` reads `Screen share · held picture` with warning `Slot N screen share ended. Program is holding the last picture.` (this plan's text; the spec has none for the owner's hold ruling).

- [ ] **Step 1: Write the failing tests:**

```swift
static func testTheShareRouteMatchesTheWindowsWire() {
    let model = AppModel.forLayerTargetTests(roster: [("8", "Jordan")], roles: [:], sharing: "8")
    model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .screenShare, fitMode: "fit")])
    let route = model.buildRoutes(for: "s")[0]
    expectEqual(route["mode"] as? String, "screen-share", "mode")
    expectEqual(route["audioRole"] as? String, "audience", "audio role")
    expect(route["participantId"] == nil, "the shell names no participant")
    expectEqual(route["fitMode"] as? String, "fit", "share fits")
}
static func testTheShareIsSubscribedOnlyWhenRoutedAndSomeoneShares() {
    let share: [JSONObject] = [["mode": "screen-share"]]
    expect(ZoomSourceBudget.shareSubscription(sharerId: nil, programRoutes: share, previewRoutes: []) == nil, "nobody sharing")
    expect(ZoomSourceBudget.shareSubscription(sharerId: "8", programRoutes: [], previewRoutes: []) == nil, "not routed")
    expectEqual(ZoomSourceBudget.shareSubscription(sharerId: "8", programRoutes: [], previewRoutes: share)?.purpose, "preview", "preview only")
    expectEqual(ZoomSourceBudget.shareSubscription(sharerId: "8", programRoutes: share, previewRoutes: share)?.purpose, "program", "Program first")
}
static func testTheSharePayloadSitsBeforeTheCamerasAndSpendsNoCameraBudget() {
    let entries = (1...8).map { ZoomSourceBudget.Entry(participantId: "\($0)", purpose: "program") }
    let payloads = AppModel.spineSubscriptionPayloads(entries, audioParticipantIds: [],
        meetingHasParticipants: true, share: ("8", "program"))
    expectEqual(payloads[1]["kind"] as? String, "screen-share", "after meeting-audio")
    expectEqual(payloads[1]["participantId"] as? String, "8", "the sharer")
    expectEqual(payloads.filter { $0["kind"] as? String == "participant-video" }.count, 8, "all eight cameras stay")
}
static func testTheShareHintRidesEverySceneSync() {
    let model = AppModel.forLayerTargetTests(roster: [("8", "Jordan")], roles: [:], sharing: "8")
    for _ in 0..<2 {
        let hint = model.sceneSyncCommandsForTests().first { $0["type"] as? String == "set-screen-share-source" }
        expectEqual(hint?["participantId"] as? String, "8", "sent on every sync, not once")
    }
    model.setSharingForTests(nil)
    let cleared = model.sceneSyncCommandsForTests().first { $0["type"] as? String == "set-screen-share-source" }
    expectEqual(cleared?["participantId"] as? String, "", "cleared when the share ends")
}
static func testChoosingScreenShareSetsFit() {
    var layer = SceneLayer(id: "x", slotId: 1)   // fill by default
    layer.applyTarget(.screenShare)
    expectEqual(layer.fitMode, "fit", "share content is not 16:9")
}
static func testAHeldShareSaysSo() {
    let held = LayerTarget.resolve(.screenShare, slotNumber: 1, slots: [], roster: [], roles: [:], holding: true)
    expectEqual(held.label, "Screen share · held picture", "held label")
    expectEqual(held.warning, "Slot 1 screen share ended. Program is holding the last picture.", "held warning")
}
```

`sceneSyncCommandsForTests()` returns the command array `syncScenes()` would send; `applyTarget(_:)` is the single mutator the menu uses (sets `target`, and `fitMode = "fit"` for `.screenShare`).

- [ ] **Step 2: Run the shell suite.** Expected: build FAILS on `shareSubscription`.
- [ ] **Step 3: Implement.** The Program and Preview route lists passed to `shareSubscription` are the same ones the camera budget already uses, so a share layer on neither bus subscribes nothing.
- [ ] **Step 4: Run the shell suite.** Expected: the six cases PASS.
- [ ] **Step 5: Commit** `feat(mac): send the screen-share route, one share subscription and the share hint`.

### Task 10: Screen share in the menu, the strip prompt and the Speaker + Slides starter

**Files:**
- Modify: `M/SceneCanvas.swift`, `M/StudioSceneEditing.swift:281-283`, `M/ShellApp.swift:115` (commands) and `:713-750` (`ReadinessStrip`), `M/AppModel.swift:596-600` (`starterScenes`), `:3591` (`layoutRects`), `:4508` (`directorSceneMap`)
- Test: `M/ShellTestsLayerTargets.swift`, `M/ControlApiTestsRC7.swift:371` (starter catalog expectation)

**Route:** implementer sonnet — views and one pure decision from a fixed layout; reviewer sonnet — the cue goes to Preview only, and the test pins that it never Takes.

**Interfaces:**
- Consumes: `LayerSourceMenu.sections(includeScreenShare:)`, `currentSharer`, `selectPreviewScene(_:)` (`M/AppModel.swift:4070`).
- Produces:
  - `struct SharePrompt: Equatable { let text: String; let buttonTitle: String; let sceneId: String? }`
  - `static func SharePrompt.decide(sharerName: String?, scenes: [SceneDef]) -> SharePrompt?` — nil when nobody shares. Otherwise `text = "<name> is sharing"`; `sceneId` is the first scene in rail order with a `.screenShare` layer; `buttonTitle = "Cue Speaker + Slides"` when one exists, else `"Add a screen share layer in Scenes"` with `sceneId == nil` (the button is disabled).
  - `func AppModel.cueScreenShareScene()` — calls `selectPreviewScene` with that scene id; does nothing when there is none. It never calls Take.
  - Starter scene `SceneDef(id: "speaker-slides", name: "Speaker + Slides", layout: "speaker-slides")` with two authored layers: layer 0 `.screenShare`, rect `(0, 0, 1, 1)`, fit `fit`; layer 1 `.activeSpeaker`, rect `(0.68, 0.68, 0.28, 0.28)`, fit `fill`. `directorSceneMap["speaker-slides"]` becomes `"speaker-slides"`.
  - `CommandMenu("Scene")` with one item `Cue Screen Share Scene`, disabled when `SharePrompt.decide(...)?.sceneId == nil`. No keyboard shortcut (C18 owns the key map).
  - `OverlaySource` gains `case screenShare`.

- [ ] **Step 1: Write the failing tests:**

```swift
static func testThePromptNamesTheSharerAndTheFirstShareScene() {
    let scenes = [SceneDef.forTests(id: "a", layers: []),
                  SceneDef.forTests(id: "b", layers: [SceneLayer(id: "b-0", target: .screenShare)]),
                  SceneDef.forTests(id: "c", layers: [SceneLayer(id: "c-0", target: .screenShare)])]
    let prompt = SharePrompt.decide(sharerName: "Jordan", scenes: scenes)
    expectEqual(prompt?.text, "Jordan is sharing", "names the sharer")
    expectEqual(prompt?.buttonTitle, "Cue Speaker + Slides", "button copy")
    expectEqual(prompt?.sceneId, "b", "first share scene in rail order")
    expect(SharePrompt.decide(sharerName: nil, scenes: scenes) == nil, "no sharer, no prompt")
}
static func testWithNoShareSceneThePromptPointsAtScenes() {
    let prompt = SharePrompt.decide(sharerName: "Jordan", scenes: [SceneDef.forTests(id: "a", layers: [])])
    expectEqual(prompt?.buttonTitle, "Add a screen share layer in Scenes", "guidance copy")
    expect(prompt?.sceneId == nil, "nothing to cue")
}
static func testTheCueGoesToPreviewAndNeverTakes() {
    let model = AppModel.forLayerTargetTests(roster: [("8", "Jordan")], roles: [:], sharing: "8")
    model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .screenShare)])
    let programBefore = model.programSceneId
    model.cueScreenShareScene()
    expectEqual(model.previewSceneId, "s", "cued to Preview")
    expectEqual(model.programSceneId, programBefore, "Program untouched")
}
static func testTheSpeakerSlidesStarterIsARealTwoLayerScene() {
    let starter = AppModel.starterScenes.first { $0.id == "speaker-slides" }
    expectEqual(starter?.layers.map(\.target), [.screenShare, .activeSpeaker], "share full-frame, speaker inset")
    expectEqual(starter?.layers.first?.fitMode, "fit", "share fits")
    expectEqual(AppModel.directorSceneMap["speaker-slides"], "speaker-slides", "no longer an alias of pip")
}
static func testTheMenuNowOffersScreenShare() {
    let sections = LayerSourceMenu.sections(slots: [], roster: [], roles: [:], includeScreenShare: true)
    expectEqual(sections[0].items.map(\.title), ["Active speaker", "Screen share"], "Follow section")
}
```

- [ ] **Step 2: Run the shell suite.** Expected: build FAILS on `SharePrompt`.
- [ ] **Step 3: Implement.** In `ReadinessStrip`, when `SharePrompt.decide` is non-nil, show an `arrow.up.square` image, the prompt text and a bordered button before the `Spacer()`; the button is a normal focusable control with `.accessibilityLabel(prompt.buttonTitle)`. Update the starter catalog expectation at `ControlApiTestsRC7.swift:371` to `["fullscreen", "two-up", "pip", "speaker-slides"]`. An operator who removed a starter keeps it removed (`removedStarterSceneIds`); an existing install gains the new starter through the existing restore-starters path only.
- [ ] **Step 4: Run the shell suite and `bash scripts/lint-mac-design.sh`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(mac): screen share source, sharing prompt with cue-to-Preview, real Speaker + Slides starter`.

### Task 11: Remote control stays as it is

**Files:**
- Modify: `M/ControlSurface+Scenes.swift:285-292` (`applyPreviewRoutes`) only if a test below fails
- Test: `M/ShellTestsLayerTargets.swift`

**Route:** implementer sonnet — characterization tests over an existing action; reviewer sonnet — no new action, feedback or manifest entry may appear.

**Interfaces:**
- Consumes: `SceneLayer.slotId` computed setter (Task 1), `SceneRouteMap`.
- Produces: no new control action, feedback, variable or manifest entry. Windows has none for share or role targeting, and `ControlManifest.generated.swift` must be byte-identical after this plan.

- [ ] **Step 1: Write the tests:**

```swift
static func testRouteSetWithASlotReplacesAShareOrRoleTarget() {
    let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
    model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .screenShare),
                          SceneLayer(id: "s-layer-1", target: .role("host"))])
    _ = model.applyPreviewRoutes(sceneId: "s", routes: SceneRouteMap([("s-layer-0", 2), ("s-layer-1", nil)]))
    let layers = model.scenes.first { $0.id == "s" }!.layers
    expectEqual(layers[0].target, .slot(2), "a slot replaces the share target")
    expectEqual(layers[1].target, .activeSpeaker, "null still means active speaker")
}
static func testAnUnnamedShareLayerIsLeftAlone() {
    let model = AppModel.forLayerTargetTests(roster: [], roles: [:])
    model.setLayers("s", [SceneLayer(id: "s-layer-0", target: .screenShare), SceneLayer(id: "s-layer-1", slotId: 1)])
    _ = model.applyPreviewRoutes(sceneId: "s", routes: SceneRouteMap([("s-layer-1", 3)]))
    expectEqual(model.scenes.first { $0.id == "s" }!.layers[0].target, .screenShare, "untouched")
}
```

- [ ] **Step 2: Run the shell suite.** Expected: PASS without a product change (Task 1's computed `slotId` already gives this). If either fails, fix `applyPreviewRoutes`, not the test.
- [ ] **Step 3: Run `git diff --stat origin/main -- mac-shell/Sources/CoreVideoProShell/ControlManifest.generated.swift contracts/`.** Expected: no output.
- [ ] **Step 4: Commit** `test(mac): scene.route.set keeps its meaning over share and role layers`.

### Task 12: Headless share judge and the live session

**Files:**
- Create: `scripts/qa/zoom-share-hold.py` (modelled on `scripts/qa/zoom-gap-hold-ab.py`)

**Route:** implementer opus — measurement on a quiet Mac where a wrong reading becomes a wrong ship decision; reviewer none — the controller reviews the recorded numbers.

**Interfaces:**
- Consumes: the fake-engine knobs (Task 8), the `screenShare` snapshot node and `takeRecords` (Task 6).

- [ ] **Step 1: Write `scripts/qa/zoom-share-hold.py`.** With `COREVIDEO_FAKE_ENGINE_FPS=60`, `COREVIDEO_FAKE_SHARE_PARTICIPANT_ID=1`, `COREVIDEO_FAKE_SHARE_STOP_MS=8000`: load scene A (camera only) on Program and scene B (share full-frame, fit, plus a camera inset) on Preview, Take at 3 s, record Program to MP4 for 16 s, load scene A again at 13 s. Judge with `ffmpeg signalstats` on a crop of the share region and print each number:
  - 4 s to 8 s (share live): mean Y within 6 of `0xD0`;
  - 8 s to 13 s (share ended, hold): mean Y within 6 of `0xD0` on every sampled frame, and `screenShare.holding == true`;
  - after 13 s (scene changed): the crop no longer reads `0xD0`, `screenShare.heldFrameKey == ""`;
  - the take record for A to B has verdict `cut`, lists `share:1` in its sources and shows a subscription-churn delta of 0 for cameras.
- [ ] **Step 2: Run it on the Metal build.** Expected: `PASS` with the four blocks printed. Record the machine, build and numbers in the PR.
- [ ] **Step 3: Run `python3 scripts/mac-show-drill.py --seconds 40 --load 8` with the share knob set.** Expected: every gate passes; report delivery, fps and underruns next to a run without the share.
- [ ] **Step 4: Live session (required, cannot be automated).** A real meeting with a **second Zoom account on a second device** that shares. Run `python scripts/qa/live-check-sources-audio.py` before and after. Check and record each:
  1. A shared window with odd dimensions, a full screen, and a 4K display each reach Preview and then Program at the right aspect (the engine log shows `share_frame_cropped_to_even`).
  2. The sharer's camera layer and share layer show different pictures at the same time.
  3. Stop sharing while on Program: the last picture stays; the layer label reads `Screen share · held picture`; cutting to another scene releases it; cutting back shows empty.
  4. A different participant starts sharing: Program moves to the new share with no camera frame and no blank frame between.
  5. The strip shows `<name> is sharing`; the button cues Preview and Program does not change.
  6. 8 cameras at 1080P plus the share for 30 minutes: zero underruns, no monitor shedding, `zoomSubscriptionChurn.totalChurn` flat across cue and Take, take verdict `cut`.
  7. Kill `corevideo-native` while a guest shares: the share returns after the respawn with no operator action.
  8. Raw share disabled in the SDK: the shell shows "screen-share callbacks are not enabled in the Zoom SDK helper."
- [ ] **Step 5: Commit** `test(qa): headless screen-share hold judge` and attach the live results to the PR. **PR C ends here.**

---

### Task 13: Windows share subscription (MediaCore library)

**Files:**
- Modify: `MC/Services/ZoomSourceSetPolicy.cs` (after `AudioParticipantIds`, line 211), `MC/Services/ZoomMediaSpinePayloadBuilder.cs:96-126` (`Build`) and `:323-377` (`BuildSubscriptions`)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/ZoomMediaSpinePayloadBuilderTests.cs`

**Route:** implementer sonnet — a port of Task 9's decision to C# with the same test vectors; reviewer opus — it changes the engine subscription set of a shipped Windows product.

**Interfaces:**
- Consumes: the core from PR B. `MediaCoreParticipantWire.IsScreenSharing` (already serialised as `sharingScreen`, `ZoomMediaSpinePayloadBuilder.cs:310`), `MediaCoreSceneRouteWire.Mode`.
- Produces:
  - `public sealed record ShareSubscription(string ParticipantId, string Purpose);`
  - `public static ShareSubscription? ZoomSourceSetPolicy.ResolveShare(string? sharerParticipantId, IReadOnlyList<MediaCoreSceneRouteWire> programRoutes, IReadOnlyList<MediaCoreSceneRouteWire> previewRoutes)` — null unless a sharer is given and a route in either list has mode `screen-share`; purpose `program` when a Program route has it, else `preview`.
  - `BuildSubscriptions` gains a `ShareSubscription? share` parameter and emits `{participantId, kind: "screen-share", purpose, priority: 5}` after `meeting-audio` and before the camera entries. The sharer is the first participant in `input.Participants` with `IsScreenSharing` (the rule `MediaCoreCommandBuilder.cs:411-417` already uses for `set-screen-share-source`).
  - The share never enters `ZoomSourceSetPolicy.Resolve`, the video cap, the audio source set or `sourceParticipantIds`: a sharer is not made a camera or audio source by sharing.

- [ ] **Step 1: Write the failing tests** (xUnit, the file's existing `BuildInput` helpers):

```csharp
[Fact]
public void TheShareIsSubscribedOnlyWhenRoutedAndSomeoneShares()
{
    var share = new[] { Route("slides", "screen-share") };
    Assert.Null(ZoomSourceSetPolicy.ResolveShare(null, share, []));
    Assert.Null(ZoomSourceSetPolicy.ResolveShare("8", [], []));
    Assert.Equal("preview", ZoomSourceSetPolicy.ResolveShare("8", [], share)!.Purpose);
    Assert.Equal("program", ZoomSourceSetPolicy.ResolveShare("8", share, share)!.Purpose);
}

[Fact]
public void TheSharePayloadSitsBeforeTheCamerasAndSpendsNoCameraBudget()
{
    var payload = ZoomMediaSpinePayloadBuilder.Build(InputWithEightCamerasOneSharing(sharer: "8",
        programRoutes: [Route("slides", "screen-share")]));
    var subscriptions = Subscriptions(payload);
    Assert.Equal("screen-share", subscriptions[1]["kind"]);
    Assert.Equal("8", subscriptions[1]["participantId"]);
    Assert.Equal(8, subscriptions.Count(s => (string)s["kind"]! == "participant-video"));
    Assert.Empty(Shortfall(payload));
}

[Fact]
public void AShareRouteAloneMakesNobodyACameraOrAudioSource()
{
    var payload = ZoomMediaSpinePayloadBuilder.Build(InputWithNoWall(sharer: "8",
        programRoutes: [Route("slides", "screen-share")]));
    Assert.DoesNotContain(Subscriptions(payload), s => (string)s["kind"]! is "participant-video" or "participant-audio");
}

[Fact]
public void NoShareRouteMeansNoShareSubscriptionEvenWhileSomeoneShares()
{
    var payload = ZoomMediaSpinePayloadBuilder.Build(InputWithEightCamerasOneSharing(sharer: "8", programRoutes: []));
    Assert.DoesNotContain(Subscriptions(payload), s => (string)s["kind"]! == "screen-share");
}
```

- [ ] **Step 2: Run** `~/.dotnet/dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter "FullyQualifiedName~ZoomMediaSpinePayloadBuilderTests"`. Expected: build FAILS on `ResolveShare`.
- [ ] **Step 3: Implement the Interfaces above.**
- [ ] **Step 4: Run the same filter, then the whole `CoreVideoPro.MediaCore.Tests` project.** Expected: PASS, including every `LiveCase478_*` case unchanged.
- [ ] **Step 5: Commit** `feat(windows): subscribe the Zoom share when a Program or Preview route needs it`.

### Task 14: Windows share layer default and held-picture warning (WinUI, Windows rig)

**Files:**
- Create: `W/Services/ScreenShareRoutePolicy.cs`, `native-shell/CoreVideoPro.WinUI.Tests/ScreenShareRoutePolicyTests.cs`
- Modify: `W/Services/SceneRoutingService.cs:260-345` (`GetRouteWarnings`), `W/ViewModels/SceneCanvasLayerViewModel.cs` (mode change handler; fit default at `:327`), the typed snapshot in `MC/` (add the `screenShare` node), `W/ViewModels/StudioViewModel.cs` (one forwarder only)

**Route:** implementer sonnet — a pure policy with its tests plus two call sites, built on the Windows rig; reviewer opus — WinUI binding changes sit in the 0xc000027b crash class and the warning describes on-air state.

**Interfaces:**
- Consumes: `sessionState().screenShare` (`liveFrameKey`, `heldFrameKey`, `heldSceneId`, `holding`) from Task 6.
- Produces:
  - Typed snapshot: `NativeScreenShareState(string LiveFrameKey, string HeldFrameKey, string HeldSceneId, bool Holding)` on the native state snapshot, null when the node is absent (an older core).
  - `public static class ScreenShareRoutePolicy`:
    - `public static string FitModeOnModeChange(string newMode, string currentFitMode)` — returns `"fit"` when `newMode == "screen-share"`, else `currentFitMode`. Applied only when the operator changes a layer's mode, never on load, so a saved share layer keeps its saved fit.
    - `public static string? Warning(int slotNumber, bool anyoneSharing, bool holdingOnThisProgramScene)` — `"Slot N screen share ended. Program is holding the last picture."` when holding; `"Slot N screen share is unavailable."` when nobody shares and nothing is held; null otherwise.
  - `GetRouteWarnings` calls `ScreenShareRoutePolicy.Warning` in place of its inline share check (`SceneRoutingService.cs:314-318`).
- The existing menus already offer the share (`AddSourceOptions` "Screen Share", `SceneRoutingService.cs:47`; "Automatic - Screen Share", `SceneCanvasLayerViewModel.cs:662`). No new menu entry is added, and "Spotlight" is left as it is (owner: not applicable).

- [ ] **Step 1: Write the failing tests:**

```csharp
[Fact]
public void ChoosingScreenShareSetsFitAndOtherModesKeepTheirFit()
{
    Assert.Equal("fit", ScreenShareRoutePolicy.FitModeOnModeChange("screen-share", "fill"));
    Assert.Equal("fill", ScreenShareRoutePolicy.FitModeOnModeChange("fixed", "fill"));
    Assert.Equal("stretch", ScreenShareRoutePolicy.FitModeOnModeChange("active-speaker", "stretch"));
}

[Fact]
public void TheWarningDistinguishesHeldFromUnavailable()
{
    Assert.Null(ScreenShareRoutePolicy.Warning(2, anyoneSharing: true, holdingOnThisProgramScene: false));
    Assert.Equal("Slot 2 screen share is unavailable.",
        ScreenShareRoutePolicy.Warning(2, anyoneSharing: false, holdingOnThisProgramScene: false));
    Assert.Equal("Slot 2 screen share ended. Program is holding the last picture.",
        ScreenShareRoutePolicy.Warning(2, anyoneSharing: false, holdingOnThisProgramScene: true));
}

[Fact]
public void AnOlderCoreWithoutTheNodeReadsAsNotHolding()
{
    // Parse a sessionState with no "screenShare" node through the parser test entry point the
    // existing snapshot tests in this project use; the typed ScreenShare member must be null.
    Assert.Null(ParseSessionState("{}").ScreenShare);
}
```

- [ ] **Step 2 (Windows rig): Run** `dotnet test native-shell/CoreVideoPro.WinUI.Tests -c Release -p:Platform=x64 --filter "FullyQualifiedName~ScreenShareRoutePolicyTests"`. Expected: build FAILS on `ScreenShareRoutePolicy`.
- [ ] **Step 3: Implement.** `holdingOnThisProgramScene` is `snapshot.ScreenShare is { Holding: true } s && s.HeldSceneId == <Program scene id>`.
- [ ] **Step 4 (Windows rig): Run the filter and the full WinUI test project; build the shell** with `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64`. Expected: PASS and a clean build.
- [ ] **Step 5: Commit** `feat(windows): share layers default to fit and say when Program holds the last picture`.

### Task 15: Windows sharing prompt with cue-to-Preview (WinUI, Windows rig)

**Files:**
- Create: `W/Services/ScreenShareCuePolicy.cs`, `native-shell/CoreVideoPro.WinUI.Tests/ScreenShareCuePolicyTests.cs`
- Modify: the Studio page XAML that shows `ShowReadinessSummary` (`W/ViewModels/StudioViewModel.cs:2891`); `W/ViewModels/StudioViewModel.cs` (forwarder properties and one `[RelayCommand]` forwarder next to `ScreenShareLabel`, line 1274)

**Route:** implementer sonnet — the same pure decision as Task 10 in C# plus one bound button; reviewer opus — a new bound control on the Studio page, and the command must be proven to cue Preview only.

**Interfaces:**
- Produces:
  - `public sealed record ScreenSharePrompt(string Text, string ButtonTitle, string? SceneId);`
  - `public static ScreenSharePrompt? ScreenShareCuePolicy.Decide(string? sharerName, IReadOnlyList<(string SceneId, bool HasScreenShareRoute)> scenes)` — the same rules and copy as `SharePrompt.decide` in Task 10: null with no sharer; `"<name> is sharing"`; the first scene in rail order with a share route; `"Cue Speaker + Slides"` or `"Add a screen share layer in Scenes"` with a null scene id.
  - `StudioViewModel` forwarders: `ScreenSharePromptText`, `ScreenSharePromptButtonTitle`, `ScreenSharePromptVisible`, `CanCueScreenShareScene`, and `CueScreenShareSceneCommand`, which calls the existing `SelectScene(sceneId)` (`StudioViewModel.cs:4094`, Preview only). It never calls Take.
  - The prompt properties are raised from the two places `ScreenShareLabel` is already raised (`StudioViewModel.cs:11059`, `:11165`), so they change on roster change, not per frame.

- [ ] **Step 1: Write the failing tests:**

```csharp
[Fact]
public void ThePromptNamesTheSharerAndTheFirstShareScene()
{
    var prompt = ScreenShareCuePolicy.Decide("Jordan", [("a", false), ("b", true), ("c", true)]);
    Assert.Equal("Jordan is sharing", prompt!.Text);
    Assert.Equal("Cue Speaker + Slides", prompt.ButtonTitle);
    Assert.Equal("b", prompt.SceneId);
    Assert.Null(ScreenShareCuePolicy.Decide(null, [("b", true)]));
}

[Fact]
public void WithNoShareSceneThePromptPointsAtScenes()
{
    var prompt = ScreenShareCuePolicy.Decide("Jordan", [("a", false)]);
    Assert.Equal("Add a screen share layer in Scenes", prompt!.ButtonTitle);
    Assert.Null(prompt.SceneId);
}
```

- [ ] **Step 2 (Windows rig): Run** the WinUI tests filtered to `ScreenShareCuePolicyTests`. Expected: build FAILS on `ScreenShareCuePolicy`.
- [ ] **Step 3: Implement the policy, the forwarders and the XAML:** a `TextBlock` and a `Button` beside the readiness summary, `Visibility` bound to `ScreenSharePromptVisible`, `IsEnabled` to `CanCueScreenShareScene`, `AutomationProperties.Name="Cue screen share scene to Preview"`.
- [ ] **Step 4 (Windows rig): Run the WinUI test project and prove the command with the control API.** With the fake engine sharing (`COREVIDEO_FAKE_SHARE_PARTICIPANT_ID=1`), invoke the button by UI Automation name, then read `GET http://127.0.0.1:8011/snapshot`: the Preview scene id is the share scene and `programFrame.sceneId` is unchanged. Then run the scripted close-cycle check: no new `CoreVideoPro.WinUI.exe.*.dmp`.
- [ ] **Step 5 (Windows rig): Live check with a second account** — items 1 to 8 of Task 12 Step 4 on Windows 1.2 (`origin/main`) and again after the branch is rebased onto `origin/feat/graphics-operate` (1.3). Run `python scripts/qa/live-check-sources-audio.py` on the previous build first, then the new one.
- [ ] **Step 6: Commit** `feat(windows): sharing prompt that cues the share scene to Preview`. **PR D ends here.**

---

## Windows engine parity notes

No Windows engine change is planned. One core behaviour change reaches Windows before Task 13: a `screen-share` route that carries a `participantId` used to bind that participant's camera and now binds the share or nothing. `SceneRoutingService.cs:401-412` nulls the id, so no shipped Windows path sends one. Verified by reading only:
- The Windows engine already routes `mode == "screenshare"` to its share path (`E/engine/main.cpp:1650-1653`) and emits share frames with `participant_id` = the sharing user (`E/engine/engine-share.cpp:383`), the same shape as the Mac engine (`E/engine/main-macos.mm:1557-1559`, `:1660-1663`, `:2715-2716`). Tasks 4 to 6 therefore apply to both engines unchanged.
- Both engines report `is_sharing_screen` on the roster (`main.cpp:509`, `main-macos.mm:551`).
- Both engines subscribe to "whatever share is viewable"; the `participant_id` in a share subscribe is used only for the stream uuid.
- Not checked on Windows: that share SHM is allocated at 4K capacity in `engine-share.cpp`, and that a share frame beacon never carries `participant_id` 0 (the runtime rejects that, `ZoomEngineRuntime.cpp:1563`).

## CoreVideo Edge (separate repository, separate plan)

Inspected read-only with `gh api` on `iamfatness/CoreVideoEdge` `main` (pushed 2026-11-28). `gh search code` returned nothing for that repo, so findings come from files read directly: `SPEC.md`, `CLAUDE.md`, `native/zoom-engine/README.md`, `native/src/edge/SubscriptionPolicy.h`, `EdgeController.cpp`, `FeedTargets.h`, `native/zoom-engine/engine/main.cpp`, `native/src/modules/ZoomEngineClient.cpp`, `app/CoreVideoEdge.Core/EdgeState.cs`.

**What Edge shares with Pro.**
- It vendors Pro's Windows Zoom engine, including `engine-share.cpp` and `engine-share.h`, and that engine already routes `subscribe` with `mode == "screenshare"` to the share path (Edge `native/zoom-engine/engine/main.cpp:1702-1706`) and reports `is_sharing_screen` on the roster (`:551`, `:785`).
- It also vendors `ZoomEngineClient`, `ZoomEngineProcess` and `rpc/Json` from Pro's `native/src`.
- It does **not** contain Pro's `MediaCore`, `ZoomEngineRuntime`, `RouteSourcePolicy`, source bus or compositor. It has its own controller (`native/src/edge/`). So **none of Tasks 4 to 7 reaches Edge**; Edge needs its own change.

**What Edge does today.** It never asks for a share. `EdgeController::sendSubscribe` (`EdgeController.cpp:429-439`) builds a camera subscribe and an isolated-audio subscribe and never sets `mode`. `SubscriptionPolicy.h` models a slot as one participant's camera (`edge-s1..edge-sN`, cap 8, height 1080/720/360). The desktop app's roster model was not seen to carry a sharing flag (`EdgeState.cs` has no "sharing" field), although the engine client parses `is_sharing_screen` (`ZoomEngineClient.cpp:296`).

**How a share sent from Edge arrives in Pro.** Edge sends each slot to Pro as an NDI source named `CoreVideo Edge <node> S<slot>` or as an SRT caller to Pro's listener port `10000 + slot - 1` (`FeedTargets.h:37-51`). Pro sees those as ordinary NDI or SRT **capture inputs** assigned to a show input slot. So an Edge share reaches Pro as a `capture-input` route, not as a Zoom `screen-share` route:
- It needs no Pro core change and no Pro subscription.
- In Pro the operator points a layer at that Input (Mac: `Show inputs`; Windows: `Input N`). The "Screen share" follow target, the sharing prompt and the hold-last-picture rule in this plan do **not** apply to it; Pro's existing capture dropout policy does.
- Pro does not know that input is a share, so it does not default to fit and graphics automation does not see kind `screen-share`.

**What must change in Edge (for the Edge plan).**
1. A share slot in `SubscriptionPolicy` and `EdgeController`: a subscribe with `mode: "screenshare"` under a slot uuid, following "whoever is sharing" rather than a picked participant, with its own rule for the 8-subscription cap.
2. Roster: surface `is_sharing_screen` to the desktop app and show who is sharing.
3. Feeds: NDI and SRT senders, the ISO recorder and the preview publisher must accept share frame sizes (odd-aspect, up to 4K) instead of camera sizes; decide the SRT encode size for a share.
4. Behaviour when the share ends: the feed must keep a defined picture (hold or black) so Pro's input does not flap; the owner's hold rule should be confirmed for Edge.
5. Fake engine: Edge vendors its own `fake-engine.cpp`; Task 8's synthetic share has to be ported there for headless tests.
6. Optional, Pro side: a way to mark an NDI or SRT input as "share content" so it defaults to fit. Not planned here.

**Unknown from reading (state exactly, do not assume).**
- Whether Edge's vendored `engine-share.cpp` is the same revision as Pro's, including the 4K-capacity SHM allocation and the limited-range expansion.
- How Edge's slot readers bound frame size (`readZoomEngineI420Frame` takes `maxWidth`/`maxHeight`); whether a 4K or odd-size share frame is accepted or rejected.
- Whether `FeedSender`, `SrtFeedSink`, `IsoMp4Writer` and `PreviewPublisher` assume 16:9 at 1080p or below.
- Whether the Edge desktop UI (Avalonia `RoutingView`, `FeedsView`) has any share affordance; no file read mentioned one.
- Whether Pro's NDI and SRT inputs accept a non-16:9 or 4K source without rescaling artefacts; not checked in this plan.
- Nothing in Edge was built or run.

A separate Edge plan is needed. It depends on nothing in this plan except, optionally, Task 8's fake-engine share design.

## Needs a live meeting with a second account

Everything in Task 12 Step 4 (Mac) and Task 15 Step 5 (Windows 1.2 and 1.3). Specifically not provable headlessly: that the Mac engine's share frames reach the core end to end, odd-size and 4K handling of real share content, sharer hand-over timing, the SDK's behaviour when a share pauses on static content, and the cost of 8 cameras plus a share. The cost of a 4K share on the smallest supported Apple Silicon chip needs that hardware.

## Spec corrections found during verification

1. **The spec's core work list is incomplete.** Re-keying share frames to `share:<pid>` is not enough: `gatherSourceVideo` rebuilds Zoom frames from the engine's `participant-video` roster (`N/core/SourceVideoIngress.cpp:60-72`, `N/modules/ZoomEngineState.cpp:381-384`), so a frame under a new key is dropped before any plan. Task 5 covers it.
2. **The owner's hold ruling conflicts with the runtime's retire rule** (a decoded frame must not outlive its subscription, `ZoomEngineRuntime.cpp:644-665`). The spec's "no sharer or no frame binds nothing" would blank Program the moment the share ends. Task 6 holds the frame on the bus instead.
3. **The fake engine does not ignore `screenshare` subscribes.** Its handler never reads `mode` (`fake-engine.cpp:1018-1040`): it creates a camera-style target and retires the participant's auto camera target. Only the header comment (line 18) says it is ignored.
4. **Share frames also overwrite the camera's source-format fact and thumbnail** (`pendingSourceFormatEvents_` and the thumbnail event are keyed by participant, `ZoomEngineRuntime.cpp:1949-1968`), not only the decoded slot.
5. **`AppModel.swift:4047-4049` is the Preview stamp, not persistence.** Layers are saved at `:1039`, restored at `:1160`, with `PersistedLayer` in `ShellPrefs.swift:55`.
6. **There is no Scene menu in the menu bar today** (`ShellApp.swift:115` has only `CommandGroup(replacing: .newItem)`); "Cue Screen Share Scene" needs a new `CommandMenu`.
7. **The Mac shell sends no `set-screen-share-source` at all** (no occurrence under `M/`); the spec's "as Windows does" is a new command for the Mac.
8. **Windows' "Active/Off" share label is not shown anywhere.** `ScreenShareLabel` (`StudioViewModel.cs:1274`) has no XAML or other consumer under `native-shell/`; the spec says Windows shows it.
9. **Windows already offers role and share targets in its menus** (`SceneRoutingService.cs:29-60`, `SceneCanvasLayerViewModel.cs:662`); its gap is the subscription and the core, not the menu.
10. Minor line drift: the "keyed by the sharer" comment is at `main-macos.mm:1557-1559`, not `:1562-1564`.

## Decisions this plan made that the spec did not

- A held share survives leaving the meeting and Engine off; only a Program scene change (or a Program scene with no share layer) releases it.
- A held share shows on the Program scene only; Preview of any other scene shows empty.
- A `participantId` on a `screen-share` route is ignored by the core.
- The role-missing warning text and the held-share label and warning text (Tasks 2 and 9).
- Windows gets the same prompt copy and the same held-picture warning text as the Mac.
- The share is one bus source of kind `zoom-share`; a lower third bound to the sharer as a guest is not drawn over their share layer, because the share layer's frame key is `share:<pid>`.

## Not verified (confirm at the start of the owning task)

- Task 14: the file and type name of the Windows typed core snapshot (searched for `class NativeMediaCoreStateSnapshot` under `native-shell/` and did not find it by that declaration), and the parser entry point its tests use. `ParseSessionState` in the test above stands for that entry point.
- Task 15: which XAML file binds `ShowReadinessSummary`; the WinUI test command line is the project's usual one and was not run.
- Tasks 13 to 15: the 1.3 branch (`origin/feat/graphics-operate`) was not read for this plan; the spec says the shared service files do not differ.
- Task 4: whether the Mac engine allocates the share region at 4K capacity up front (`share_ensure_shm`, `main-macos.mm` near line 1540, was read only in part). Live item 1 in Task 12 covers a size change mid-share.
- Spec line references `main-macos.mm:1094-1097` and `:758`, and `main.cpp:584`, were not opened.
- Test helper names inside test bodies that are described as "local helpers" or "the file's existing fixture" are to be matched to the file when the task starts; the assertions are the contract.
