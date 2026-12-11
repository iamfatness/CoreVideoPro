# Hands Wall: Pinned, Added, Sticky Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The Mukana hands Tiles wall shows pinned people (host, reader), people the operator added, and
everyone whose hand came up for the current Mukana question. People stay until the question changes, and
Program stays frozen at Take.

**Architecture:**
- A new pure `MukanaHandsSession` keeps per-show memory: who was seen for which question, who was added,
  who was removed.
- `MukanaHandsWall` resolves pinned + added + seen into post-policy members, with a reason for each
  person, and the existing `TilesHandsFreeze` still holds Program.
- The view model feeds the session on every hands update. The Sources page hands panel and the control
  API edit it.

**Tech Stack:** C# / .NET 9, WinUI 3, xUnit (`CoreVideoPro.WinUI.Tests`).

**Spec:** `docs/superpowers/specs/2026-12-10-hands-wall-pinned-and-sticky-design.md` (owner-approved
2026-12-10).

## Global Constraints

- **Order:** pinned (in saved order), then added (in add order), then seen (in first-seen order). Then the
  existing exclusions, dedupe and `MaxTiles` (default 16) apply. Nobody already seated moves when someone
  new arrives.
- **Joining:** a Mukana hand in ANY status (Raised, Queued, Active, Called) for the current question joins
  `Seen`. A deleted hand never removes anyone.
- **Question change:**
  - It counts only when hands data is live (`HandsLive`).
  - It is either a different non-null `QuestionId`, or a null id that has stayed null for at least 5 s.
  - It resets `Seen` and `Removed`. Pinned and Added are kept.
  - A disconnect (data not live) never resets.
- **Keys:**
  - `Seen` and `Removed` for Mukana people are keyed by Mukana PIN (`MukanaHand.Pin`). A hand without a
    PIN falls back to its normalised name.
  - Added and pinned people are keyed by normalised display name (`MukanaHandsMatcher.NormalizeName`).
  - Everything resolves to a tile source id on each build.
- **Exclusions:**
  - Pinning or adding bypasses only the Zoom-host exclusion.
  - Self (`IsMe`), the reserved speaker spot and the scene's own exclusions still apply, and the person's
    reason says so.
- **Ambiguous names:** a pinned or added name that matches two candidates seats neither, with reason
  "ambiguous name".
- **Video off:** a person with no video is not seated, and returns when video returns while still pinned,
  added or seen. Reason "no video".
- **Program:**
  - Unchanged: the freeze, seeded from what Preview last sent. On Program, only leavers drop and nobody
    is added.
  - Pin, add and remove edits while the scene is on Program show in the panel as "applies after the cut".
- **Persistence:**
  - `PinnedPeople` is saved per scene in `DynamicGallerySettings` and its persisted form, through every
    store that already copies `MaxTiles`.
  - Absent means empty, with no migration.
  - `Seen`, `Added` and `Removed` are per show session and are not saved.
- **Unchanged callers:** the panel table and the OHG view keep the Raised/Queued filter. Only the wall uses
  any status.
- **Logging and threads:**
  - One `launch.log` line per wall membership change: `mukana-hands: <scene> +/-<name> (<reason>)`, with no
    question text.
  - UI-thread rules from `docs/reference/winui-crash-class-0xc000027b.md` apply to every bound collection
    change.

## Review Focus

1. **Brief null id between questions** (live data: q1, null for 1 s, then q1 again). The wall keeps
   everyone. Test: Task 2 `NullFlickerUnder5sKeepsSeen`.
2. **Panelist drops out of Zoom and rejoins** with a new participant id and the same name/PIN. Their seat
   returns. Test: Task 3 `RejoinWithNewSourceIdKeepsSeat`.
3. **Two people share a pinned name.** Neither is seated and the reason is "ambiguous name". Test: Task 3
   `AmbiguousPinnedNameSeatsNeither`.
4. **The host deletes a hand or changes the question while the wall is on Program.** The Program wall is
   unchanged. Test: Task 3 `ProgramHoldsThroughQuestionChangeAndHandDelete`.
5. **Mukana disconnects, then reconnects.** On a new question the wall is cleared; on the same question
   everyone is kept. Test: Task 2 `ReconnectSameQuestionKeeps_NewQuestionClears`.

---

### Task 1: Pinned people in scene settings and persistence

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Models/ProductionModels.cs` (`DynamicGallerySettings`, its
  `Clone`)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/ScenePersistenceService.cs` (persisted settings and
  mapping both ways)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/ProductionOutputPreferencesStore.cs` (wherever
  `MaxTiles` is copied)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/ScenePersistenceServiceTests.cs`

**Interfaces:**
- Produces:
  - `public sealed class PinnedPerson { public string Label { get; set; } = "Host"; public string DisplayName { get; set; } = ""; public PinnedPerson Clone(); }`
    in `ProductionModels.cs`.
  - `DynamicGallerySettings.PinnedPeople : List<PinnedPerson>` (default empty).
  - Label values: "Host", "Reader", or free text. Trim it, at most 40 characters.

- [ ] **Step 1: Write failing tests.**
  - `PinnedPeople_RoundTripsThroughPersistence`: Host "Alan Scott" and Reader "Kim Lee" survive
    `ToPersisted` and back, in order.
  - `PinnedPeople_AbsentInOldShowIsEmpty`: a persisted gallery without the field loads as an empty list.
  - `PinnedPeople_CloneIsDeep`: mutating the clone leaves the original unchanged.
  - The same round-trip for `ProductionOutputPreferencesStore` if it serialises gallery settings.
- [ ] **Step 2: Run** `dotnet test native-shell/CoreVideoPro.WinUI.Tests --filter "FullyQualifiedName~ScenePersistenceServiceTests"`.
  Expected: FAIL (`PinnedPeople` missing).
- [ ] **Step 3: Implement** the model, clone, and both persistence paths. Grep for every other place that
  copies `MaxTiles` and add `PinnedPeople` beside it.
- [ ] **Step 4: Run** the same filter. Expected: PASS.
- [ ] **Step 5: Commit** `feat(tiles): pinned people in hands-wall scene settings`.

### Task 2: MukanaHandsSession (per-show memory) and the any-status matcher option

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/MukanaHandsSession.cs`
- Modify: `native-shell/CoreVideoPro.WinUI/Services/MukanaHandsMatcher.cs` (optional parameter)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MukanaHandsSessionTests.cs`,
  `native-shell/CoreVideoPro.WinUI.Tests/MukanaHandsMatcherTests.cs`

**Interfaces:**
- Produces:
  - `MukanaHandsMatcher.Match(hands, links, candidates, excluded, bool anyStatus = false)`. With
    `anyStatus`, Active and Called also match. Existing callers are unchanged.
  - `public sealed record MukanaSeenPerson(string Key, string Name, int? Pin)`, where `Key` is
    `"pin:" + Pin` or `"name:" + normalised`.
  - `public sealed class MukanaHandsSession` with `Func<DateTimeOffset>` time injection:
    - `void Observe(MukanaHands? hands, bool handsLive)`: applies the question-change rule, then appends
      new keys from `hands.Panelists` (any status) in list order.
    - `string? QuestionId { get; }`
    - `IReadOnlyList<MukanaSeenPerson> Seen { get; }`
    - `IReadOnlyList<string> Added { get; }` (normalised names, add order)
    - `bool Add(string displayName)`
    - `bool Remove(string key)`: removes an added name, or puts a seen key in `Removed` for this question.
    - `bool IsRemoved(string key)`
    - `void Reset()`: a new meeting or endpoint.
    - `event Action? Changed`, raised only on a real change.
  - A key in `Removed` is never re-appended for the same question.

- [ ] **Step 1: Write failing tests.** Fixtures replay the recorded transitions from the spec table.
  - `AnyStatusHandJoinsSeen`: q, a, c and r statuses all join.
  - `HandDeletedStaysSeen`: q → a → c → gone stays seated.
  - `RequeueDoesNotDuplicate`: c → q.
  - `NewQuestionIdClearsSeenAndRemoved_KeepsAdded`.
  - `NullFlickerUnder5sKeepsSeen`: null for 1 s, then the same id.
  - `NullFor5sClears`.
  - `NotLiveNeverClears`: data unknown with a different id.
  - `ReconnectSameQuestionKeeps_NewQuestionClears`.
  - `RemoveHoldsForQuestionAndClearsOnChange`.
  - `PinlessHandKeysByName`.
  - `StableOrderOnArrival`.
  - `ChangedFiresOnlyOnRealChange`.
  - Matcher: `AnyStatusMatchesActiveAndCalled`, `DefaultStillRaisedQueuedOnly`.
- [ ] **Step 2: Run** `dotnet test native-shell/CoreVideoPro.WinUI.Tests --filter "FullyQualifiedName~MukanaHandsSession|FullyQualifiedName~MukanaHandsMatcher"`.
  Expected: FAIL.
- [ ] **Step 3: Implement.** The session is pure, with no UI or IO.
- [ ] **Step 4: Run** the same filter. Expected: PASS.
- [ ] **Step 5: Commit** `feat(tiles): per-show Mukana hands session (sticky per question)`.

### Task 3: Wall membership with pinned, added and seen people, and reasons

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Services/MukanaHandsWall.cs`,
  `native-shell/CoreVideoPro.WinUI/Services/MukanaHandsMembership.cs`
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MukanaHandsWallTests.cs`,
  `native-shell/CoreVideoPro.WinUI.Tests/MukanaHandsMembershipTests.cs`

**Interfaces:**
- Consumes: `MukanaHandsSession` and `Match(..., anyStatus: true)` (Task 2); `PinnedPeople` (Task 1).
- Produces:
  - `MukanaHandsWallInput` gains:
    - `IReadOnlyList<PinnedPerson> Pinned`
    - `MukanaHandsSession Session`
    - `IReadOnlySet<string> HostIds`: the host-only exclusions. `Excluded` keeps self, reserved and scene
      exclusions.
  - `public enum MukanaWallReason { Pinned, Added, HandQueued, HandActive, HandCalled, HandRaised, AnsweredEarlier, NotInMeeting, Ambiguous, NoVideo, OnSpeakerSpot, Excluded, RemovedThisQuestion, OverTileLimit }`
  - `public sealed record MukanaWallPerson(string Key, string Name, string? Label, MukanaWallReason Reason, string? SourceId, bool Seated)`
  - `MukanaHandsWall.People(string sceneId) → IReadOnlyList<MukanaWallPerson>`: the last build's
    per-person view, for the panel.
  - `Members(...)` keeps its signature and return (post-policy, frozen on Program).

- [ ] **Step 1: Write failing tests.**
  - `OrderPinnedThenAddedThenSeen`.
  - `PinnedHostIsSeated_UnpinnedHostExcluded`.
  - `PinnedSelfOrSpeakerSpotStaysExcluded` (reason `OnSpeakerSpot` or `Excluded`).
  - `PinnedNotInMeetingSkipped`.
  - `AmbiguousPinnedNameSeatsNeither`.
  - `RejoinWithNewSourceIdKeepsSeat`.
  - `NoVideoNotSeatedThenReturns`.
  - `SeenPersonAfterHandDeletedReasonAnsweredEarlier`.
  - `OverMaxTilesReasonOverTileLimit`.
  - `ProgramHoldsThroughQuestionChangeAndHandDelete` (the existing freeze).
  - `DisconnectedEndpointStillEmptiesWall`: `Endpoint` null gives an empty wall, as today.
  - The existing `MukanaHandsWallTests` still pass, updated only for the new input fields.
- [ ] **Step 2: Run** `dotnet test native-shell/CoreVideoPro.WinUI.Tests --filter "FullyQualifiedName~MukanaHandsWall|FullyQualifiedName~MukanaHandsMembership"`.
  Expected: FAIL.
- [ ] **Step 3: Implement.**
  - Resolve pinned and added people by normalised name against candidates.
  - Resolve seen people by link/PIN through the matcher, then by name.
  - Build the ordered list and apply `TilesMembershipPolicy` and the freeze exactly as now.
  - Record a `MukanaWallPerson` for every considered person.
- [ ] **Step 4: Run** the same filter. Expected: PASS.
- [ ] **Step 5: Commit** `feat(tiles): hands wall seats pinned, added and seen people with reasons`.

### Task 4: View model wiring and the hands panel UI

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.MukanaHands.cs`,
  `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.MukanaHandsPanel.cs`,
  `native-shell/CoreVideoPro.WinUI/ViewModels/MukanaHandRowViewModel.cs` (or a new
  `MukanaWallPersonViewModel.cs`), `native-shell/CoreVideoPro.WinUI/Views/SourcesPage.xaml` (hands panel,
  around line 300)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MukanaHandRowViewModelTests.cs` (plus a new panel test
  file if needed)

**Interfaces:**
- Consumes: Tasks 1-3.
- Produces these view-model members, for Task 5:
  - `PinHandsPerson(string sceneId, string label, string displayName)`
  - `UnpinHandsPerson(string sceneId, string displayName)`
  - `AddHandsPerson(string displayName)`
  - `RemoveHandsPerson(string key)`
  - `IReadOnlyList<MukanaWallPerson> HandsWallPeople(string sceneId)`
  - Each returns `bool` success.

- [ ] **Step 1: Write failing tests.** Use pure view-model tests where possible.
  - `SessionObservesEveryHandsUpdate`, even when no hands scene is on Preview.
  - `NewEndpointOrMeetingResetsSession`.
  - `PinPersistsToSceneAndResyncsPreview`.
  - `EditWhileOnProgramShowsAppliesAfterCut`.
  - `ReasonTextPerPerson`: the exact strings are "Pinned (Host)", "Added", "Hand: queued", "Hand: active",
    "Hand: answered", "Hand: raised", "Answered earlier this question", "Not in meeting", "Ambiguous name",
    "No video", "On the speaker spot", "Excluded in this scene", "Removed for this question",
    "Over the tile limit".
  - `MembershipChangeLogsOneLine`: the format from Global Constraints.
- [ ] **Step 2: Run** `dotnet test native-shell/CoreVideoPro.WinUI.Tests --filter "FullyQualifiedName~MukanaHand"`.
  Expected: FAIL.
- [ ] **Step 3: Implement.**
  - Feed `Session.Observe` from the Mukana source's hands-changed path, on the UI thread.
  - Build `MukanaHandsWallInput` with the pinned list, session and `HostIds`.
  - In the panel, add:
    - a "Pinned" list with label + name and Unpin;
    - a "Pin…" flyout that picks from Zoom participants with a label choice (Host / Reader / free text);
    - an "Add to wall" flyout that picks from Zoom participants;
    - per-row Remove and reason text;
    - an "applies after the cut" note while the scene is on Program.
  - Give every new control an `AutomationProperties.AutomationId`.
- [ ] **Step 4: Run** the filter, then build the WinUI project:
  `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64`.
  Expected: PASS, 0 errors.
- [ ] **Step 5: Commit** `feat(tiles): hands panel pin, add, remove and reasons`.

### Task 5: Control API, docs and app check

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs` (command list near line 100
  and the dispatch switch)
- Modify: `docs/reference/tiles-composed-source.md` (hands wall section),
  `docs/superpowers/specs/2026-12-08-mukana-hands-tiles-design.md` (a pointer to the new design)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/StudioControlSurfaceCoverageTests.cs` plus a new
  `StudioControlSurfaceHandsTests.cs`

**Interfaces:**
- Consumes: the Task 4 view-model members.
- Produces these commands:
  - `tiles.hands.pin {sceneId, label, displayName}`
  - `tiles.hands.unpin {sceneId, displayName}`
  - `tiles.hands.add {displayName}`
  - `tiles.hands.remove {key}`
  - `tiles.hands.state {sceneId}`: returns `[{key, name, label, reason, sourceId, seated}]`.
  - Errors use the surface's existing error shape: an unknown scene, a scene not in hands mode, or a
    missing argument.

- [ ] **Step 1: Write failing tests.**
  - One test per command for success and each error.
  - Coverage: the new commands are listed and documented as the existing coverage test demands.
- [ ] **Step 2: Run** `dotnet test native-shell/CoreVideoPro.WinUI.Tests --filter "FullyQualifiedName~StudioControlSurface"`.
  Expected: FAIL.
- [ ] **Step 3: Implement** the commands and docs.
- [ ] **Step 4: Run** the full WinUI test suite, then the MediaCore suite (unchanged, as a check).
  - Use `dotnet build … --no-incremental` then `dotnet test --no-build`; that order avoids the MSB3030
    trap seen after a clean publish.
  - Expected: all pass.
- [ ] **Step 5: App check (controller).**
  - Launch with an isolated `COREVIDEO_APP_DATA_DIR`, the fake Zoom engine, and the Mukana source pointed
    at `https://questions.iamfatness.us/officehours/` or a scripted MukanaAPI.
  - Pin a host, add one person, and have a hand go q → a → c → gone. Check:
    - the Preview wall keeps the answerer;
    - a question change clears them;
    - Program stays frozen;
    - the panel reasons are right.
  - Capture evidence into the SDD workspace.
- [ ] **Step 6: Commit** `feat(tiles): tiles.hands control API and docs`.
