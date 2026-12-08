# Tiles from Mukana Raised Hands Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A Tiles scene can choose "Mukana raised hands" membership. Its wall fills from panelists whose Mukana hand is raised or queued, matched to Zoom participants or other inputs. It is live off air and frozen while on Program.

**Architecture:** Everything is shell-side (.NET). The MukanaAPI client (`MukanaQuestionSource`) learns the panelist list and keeps the last known hands list. A pure matcher turns hands into ordered member source ids. A per-meeting link store holds operator links. A pure freeze holds the Program wall. `TilesLayerPayloadBuilder` takes the hands members as one more input. Feeds need no new code: wall members already get Zoom video through the `program-tiles` / `preview-tiles` tiers in `ZoomSourceSetPolicy` (8-feed budget, Program first). No native/core change is needed: the core treats any `fillMode` other than `"manual"` as auto (`MediaCore.cpp:1912`).

**Tech Stack:** C# / .NET 9, WinUI 3, xUnit. Projects `CoreVideoPro.MediaCore` (+`.Tests`) and `CoreVideoPro.WinUI` (+`.Tests`).

**Spec:** `docs/superpowers/specs/2026-12-08-mukana-hands-tiles-design.md`. Read it and its "Owner answers" and "Calls" sections before starting.

## Global Constraints

- Membership mode value: `"mukana-hands"`. UI label: **"Mukana raised hands"**.
- Hand states that put someone on the wall: `MukanaHandStatus.Raised` and `MukanaHandStatus.Queued` only.
- Match order: operator link → panelist number in the input name → unique normalised-name match (a guess).
- One tile per input; the first hand in server order wins.
- Excluded from the wall: the Zoom host (`ParticipantRole.Host`), `IsMe`, Show Inputs with `ExcludeFromSpeakerDirector` (`ReservedSpeakerParticipants()`), and the scene's `ExcludedSourceIds`. Mukana's own `host` flag is **never** used.
- Links last for the current Zoom meeting only. They survive a panelist rejoining and a CVP restart within the same meeting.
- Frozen while the scene is Program (`scene.Id == ActiveSceneId`). Preview is live. A frozen member who leaves is dropped; the core's existing 4 s leave hold applies.
- "No data" never empties a wall: polling without hands data, a disconnect, or just after a socket ends all keep the last list. A real empty hands list empties it.
- Operator copy: `"Mukana hands paused: <status>"`, `"Connect Mukana (MukanaAPI) to use raised hands."`, `"Raised hands need the live connection"` (polling mode), `"Frozen while on Program"`, and the badges `✓ Linked`, `# Number`, `≈ Guess`, `Unmatched`, `No video`.
- Don't add to `StudioViewModel.cs`. New VM code goes in a new partial `StudioViewModel.MukanaHands.cs` (`docs/reference/studioviewmodel-strangler.md`). XAML follows `docs/reference/winui-crash-class-0xc000027b.md`: replace bound collections wholesale on the UI thread, and no TwoWay `Selector.SelectedValue` echo loops.
- MukanaAPI facts (verified 2026-12-08 against `http://c4008o4gg4sswccokwwgwkc8.162.55.189.252.sslip.io`):
  - `GET /api/panelist` → `{status, data:{panelists:[{id, displayName, host, loc, online, pin, ts_off}]}}`.
  - `GET /api/active-hands` → `{status, data:{panelists:[{PanelName, PanelPIN, PanelLoc, Status}]}}`. It never includes `r`.
  - WS endpoint request `{type:"request", endpoint:"panelist", id}` → `{type:"response", endpoint:"panelist", data:{…same as REST data…}}`.

## Review Focus

1. **The same person has hands under two numbers, or two statuses.** For example, Josh Kaufman is #1027 both `a` and `q`, and J.J. Mc Kenna has three numbers. They must get exactly one tile. Test in Task 2: `OnePersonWithSeveralHandsGetsOneTile`.
2. **Two different inputs share a name** (two "Robert Green"). Never guess; the hand is `Unmatched`. Test in Task 2: `TwoInputsWithTheSameNameAreNeverGuessed`.
3. **A number that is also a substring of another number** ("#1062" must not match "John 10620"). Test in Task 2: `NumberInNameMatchesWholeNumbersOnly`.
4. **The socket drops while the scene is on Preview.** The wall keeps its list, not empty. Test in Task 1 (`SocketEndKeepsTheLastHands`) and Task 5 (`NoHandsDataKeepsTheLastMembers`).
5. **A link from yesterday's meeting is loaded today.** It must not resolve. Test in Task 3: `LinksFromAnotherMeetingAreDropped`.

---

### Task 1: Mukana source knows panelists and keeps the last hands

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MukanaApi.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MukanaQuestionSource.cs` (hands clearing at ~line 163 and ~217; WS message switch ~297; poll loop)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/MukanaApiProtocolTests.cs`, `MukanaApiLoopbackTests.cs`

**Interfaces:**
- Produces:
  - `public sealed record MukanaPanelist(int Pin, string Name, string Location, bool Online);`
  - `public static IReadOnlyList<MukanaPanelist>? MukanaApi.ParsePanelists(string body)`, for the REST body. The WS `response` for endpoint `panelist` yields `MukanaApiMessageKind.Panelists` carrying `IReadOnlyList<MukanaPanelist>? Panelists` (a new field on `MukanaApiMessage`).
  - `public static MukanaHands? MukanaApi.ParseRestHands(string body)`, for `/api/active-hands`. It reuses `ParseHands` on `data`.
  - On `MukanaQuestionSource`:
    - `IReadOnlyList<MukanaPanelist> Panelists`, empty until known.
    - `MukanaHands? Hands`, now kept after a socket ends; cleared only by `Start(null)` or a new endpoint.
    - `bool HandsLive`: true while the hands came from a live socket or the latest successful REST read; false after a socket ends until new data.
    - `bool HandsIncludeRaised`: false in polling mode.

- [ ] **Step 1: Write failing protocol tests** in `MukanaApiProtocolTests.cs`:
  - `ParsePanelistsReadsPinNameLocationOnline`: body `{"status":"success","data":{"panelists":[{"id":"x","displayName":"Adrian Watkins","host":true,"loc":"Wellington, NZ","online":true,"pin":1237,"ts_off":1}]}}` → one `MukanaPanelist(1237,"Adrian Watkins","Wellington, NZ",true)`.
  - `ParsePanelistsSkipsRowsWithoutPin` → a row with no `pin` is skipped.
  - `ParseRestHandsReadsActiveHandsBody`: the `/api/active-hands` body with two rows (`"Status":"a"`, `"Status":"q"`) → statuses `Active`, `Queued`, pins parsed.
  - `WsPanelistResponseIsPanelistsMessage`: `{"type":"response","endpoint":"panelist","data":{"panelists":[…]}}` → `Kind == Panelists`.
- [ ] **Step 2: Run** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter "FullyQualifiedName~MukanaApiProtocolTests"`. Expected: compile failure (new members missing).
- [ ] **Step 3: Implement the parsers and message kind** in `MukanaApi.cs`.
- [ ] **Step 4: Write failing loopback tests** in `MukanaApiLoopbackTests.cs`, using the existing in-process server helper:
  - `LiveSocketRequestsPanelistsOnConnect`: the server sees a `panelist` request after the subscribe, and `source.Panelists` fills from its reply.
  - `SocketEndKeepsTheLastHands`: the server sends `hands-state-all` with one queued hand, then closes the socket → `source.Hands` still has that hand and `source.HandsLive == false`.
  - `PollingReadsQueuedHandsFromRest`: WS refused → polling. The server answers `/api/active-hands` → `source.Hands` is filled, `HandsLive == true`, `HandsIncludeRaised == false`.
- [ ] **Step 5: Run the loopback tests.** Expected: FAIL.
- [ ] **Step 6: Implement in `MukanaQuestionSource`:**
  - Live mode: request `panelist` on connect and every 30 s.
  - Polling mode: GET `/api/active-hands` after each poll reply, and `/api/panelist` every 30 s.
  - Replace both `Hands = null` on socket end with `HandsLive = false`.
  - Raise `changed()` only when hands, panelists or the flags actually change.
- [ ] **Step 7: Run the full `CoreVideoPro.MediaCore.Tests` suite.** Expected: all pass. Then commit: `feat(mukana): panelist list and kept hands for raised-hands Tiles`.

### Task 2: Pure hands-to-members matcher

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/MukanaHandsMatcher.cs`
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MukanaHandsMatcherTests.cs`

**Interfaces:**
- Consumes: `MukanaHand`, `MukanaHandStatus` (Task 1 / existing).
- Produces:
  - `public sealed record MukanaHandCandidate(string SourceId, string Name, bool HasVideo);`
  - `public enum MukanaMatchKind { Linked, NumberInName, NameGuess, Unmatched, NoVideo, Excluded }`
  - `public sealed record MukanaHandMatch(MukanaHand Hand, MukanaMatchKind Kind, string? SourceId);`
  - `public static IReadOnlyList<MukanaHandMatch> MukanaHandsMatcher.Match(IReadOnlyList<MukanaHand> hands, IReadOnlyDictionary<int,string> links, IReadOnlyList<MukanaHandCandidate> candidates, IReadOnlySet<string> excluded)`: one row per counted hand, in input order.
  - `public static IReadOnlyList<string> MukanaHandsMatcher.Members(IReadOnlyList<MukanaHandMatch> matches)`: distinct `SourceId` of `Linked`/`NumberInName`/`NameGuess` rows, in order.
  - `public static string MukanaHandsMatcher.NormalizeName(string name)`.

Rules:
- Count only `Raised` and `Queued`.
- A `links` value that isn't among `candidates` is ignored and matching falls through.
- Number in name: a whole-number match, regex `(?<!\d){pin}(?!\d)`. It must match exactly one candidate.
- `NormalizeName`: FormD-decompose and drop non-spacing marks, lower-case, drop a trailing `#?\d+` panelist-style number, keep only letters and digits (spaces removed). "J.J. Mc Kenna" and "JJ McKenna" both → `jjmckenna`.
- A name guess needs exactly one candidate with an equal normalised name.
- A matched candidate in `excluded` → `Excluded`. A matched candidate without video → `NoVideo`.
- Once a source has a row, later hands mapping to the same source become duplicates and are dropped from the result.

- [ ] **Step 1: Write the failing tests:**
  - `OnlyRaisedAndQueuedHandsCount`: hands `[a #1, q #2, c #3, r #4]`, all named matches → rows for #2 and #4 only.
  - `LinkBeatsNumberBeatsName`: hand #1180 "Andy Carluccio". Link 1180→`capture:edge-3` wins over candidate `zoom:9` "Andy Carluccio #1180".
  - `NumberInNameMatchesWholeNumbersOnly`: hand #1062, candidates "Guy 1062" (`zoom:1`) and "John 10620" (`zoom:2`) → `NumberInName`, `zoom:1`.
  - `NameGuessFoldsAccentsAndPunctuation`: hand "André Doelle" vs candidate "andre doelle" → `NameGuess`. Hand "J.J. Mc Kenna" vs "JJ McKenna" → `NameGuess`.
  - `TwoInputsWithTheSameNameAreNeverGuessed`: two candidates "Robert Green" → `Unmatched`, `SourceId` null.
  - `OnePersonWithSeveralHandsGetsOneTile`: hands `q #1383`, `q #1022`, both "J.J. Mc Kenna", one candidate → `Members` has one id.
  - `MatchedButNoVideoIsNotAMember`: a candidate with `HasVideo=false` → `NoVideo`, not in `Members`.
  - `ExcludedPeopleNeverBecomeMembers`: the matched id is in `excluded` → `Excluded`.
  - `StaleLinkFallsThrough`: a link to an id that isn't a candidate → the name match is used.
- [ ] **Step 2: Run** `dotnet test native-shell/CoreVideoPro.WinUI.Tests --filter "FullyQualifiedName~MukanaHandsMatcherTests"`. Expected: compile failure.
- [ ] **Step 3: Implement `MukanaHandsMatcher`.**
- [ ] **Step 4: Run the tests.** Expected: PASS. Commit: `feat(tiles): match Mukana hands to inputs`.

### Task 3: Per-meeting panelist links

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/MukanaPanelistLinks.cs`
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MukanaPanelistLinksTests.cs`

**Interfaces:**
- Consumes: `TilesIdentityPolicy.Persist(string liveSourceId, IReadOnlyList<Person> roster)` and `TilesIdentityPolicy.ResolveLiveSourceId(key, roster, currentMeetingId, boundMeetingId)`.
- Produces `public sealed class MukanaPanelistLinks`, with:
  - `void Load(string folder)`, reading `mukana-panelist-links.json` with shape `{ "meetingId": string, "links": { "<pin>": "<persisted key>" } }`;
  - `void Link(int pin, string liveSourceId, IReadOnlyList<TilesIdentityPolicy.Person> roster, string? meetingId)`;
  - `void Unlink(int pin)`;
  - `IReadOnlyDictionary<int,string> Resolve(IReadOnlyList<TilesIdentityPolicy.Person> roster, string? meetingId)`, returning pin → live source id;
  - `event Action? Changed`.
- Saving uses the same temp-file-then-move pattern as `MukanaQuestionSource.Save`. Local ids (`capture:`/`media:`) persist unchanged.

- [ ] **Step 1: Write the failing tests:**
  - `LinkSurvivesRejoinWithinTheMeeting`: link #1180 → `zoom:5`, whose person has persistent id P. The roster changes so P is now `zoom:9` → `Resolve` gives 1180→`zoom:9`.
  - `LinksFromAnotherMeetingAreDropped`: save in meeting "111", reload, resolve with "222" → empty.
  - `LocalInputLinksPersistUnchanged`: link #1442 → `capture:ndi-edge-1` → it resolves to the same id after a reload.
  - `UnlinkRemovesAndSaves`.
- [ ] **Step 2: Run the tests.** Expected: compile failure.
- [ ] **Step 3: Implement `MukanaPanelistLinks`.**
- [ ] **Step 4: Run the tests.** Expected: PASS. Commit: `feat(tiles): per-meeting Mukana panelist links`.

### Task 4: Membership mode and Program freeze

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Services/TilesMembershipPolicy.cs` (`NormalizeMode`, `Resolve`)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/TilesLayerPayloadBuilder.cs` (`Build`)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/SceneWorkspaceMembershipPolicy.cs` (member states)
- Create: `native-shell/CoreVideoPro.WinUI/Services/TilesHandsFreeze.cs`
- Test: `TilesMembershipPolicyTests.cs`, `TilesLayerPayloadBuilderTests.cs`, new `TilesHandsFreezeTests.cs`

**Interfaces:**
- `TilesMembershipPolicy.NormalizeMode("mukana-hands") == "mukana-hands"`.
- `TilesMembershipPolicy.Resolve(..., IReadOnlyList<string>? handMembers = null)`: in mode `mukana-hands` it returns `handMembers` minus excluded ids, capped at `MaxTiles`, with null treated as empty.
- `TilesLayerPayloadBuilder.Build(..., IReadOnlyList<string>? mukanaHandMembers = null)` passes them through. `FillMode` on the wire stays `NormalizeMode(...)`; the core reads non-"manual" as auto.
- `public sealed class TilesHandsFreeze` with `IReadOnlyList<string> Members(string sceneId, bool onProgram, IReadOnlyList<string> live, IReadOnlyCollection<string> present)`:
  - not on Program → drop any hold for the scene and return `live`;
  - on Program with no hold → hold `live` and return it;
  - on Program with a hold → return the hold filtered to `present`.
- `SceneWorkspaceMembershipPolicy`: in `mukana-hands` mode, selected = the resolved members, and nothing is editable.

- [ ] **Step 1: Write the failing tests:**
  - `MukanaHandsModeUsesHandMembersOnly`: eligible `[zoom:a, zoom:b, zoom:c]`, hand members `[zoom:c, zoom:a]` → `[zoom:c, zoom:a]`.
  - `MukanaHandsModeHonoursExcludedAndMaxTiles`: `MaxTiles=1`, hand members `[zoom:x, zoom:a]`, x excluded → `[zoom:a]`.
  - `OtherModesIgnoreHandMembers`: `eligible` mode with hand members supplied → the result is unchanged from today.
  - `FreezeHoldsWhileOnProgram`: Preview live `[a,b]`, then Program `[a,b]`, then a Program call with live `[c]` → `[a,b]`.
  - `FreezeDropsMembersWhoLeave`: held `[a,b]`, present `{a}` → `[a]`.
  - `FreezeReleasesOnCutAway`: after `onProgram=false` with live `[c]` → `[c]`; a later Program call holds `[c]`.
  - `FreezeIsPerScene`: scene X frozen does not affect scene Y.
- [ ] **Step 2: Run the tests.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run the full `CoreVideoPro.WinUI.Tests` Tiles tests (`--filter FullyQualifiedName~Tiles`).** Expected: all pass, including existing ones. Commit: `feat(tiles): mukana-hands membership mode with Program freeze`.

### Task 5: Wire it into Studio

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.MukanaHands.cs`
- Modify (minimal hook lines only):
  - `StudioViewModel.cs` `BuildTilesLayerWire` (~line 13529): pass `mukanaHandMembers: MukanaHandMembersFor(scene)`.
  - `StudioViewModel.GraphicsPlayout.cs` `MukanaQuestions` constructor: the changed callback also calls `OnMukanaHandsChanged()`.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MukanaHandsMembershipTests.cs`, for a pure helper below.

**Interfaces:**
- Consumes: Tasks 1–4.
- Produces:
  - `internal static IReadOnlyList<string> MukanaHandsMembership.Resolve(MukanaHands? hands, bool handsKnown, IReadOnlyList<string> lastMembers, IReadOnlyDictionary<int,string> links, IReadOnlyList<MukanaHandCandidate> candidates, IReadOnlySet<string> excluded)`, a pure static class in `Services/MukanaHandsMembership.cs`:
    - `hands == null` or `!handsKnown` → `lastMembers`;
    - otherwise `MukanaHandsMatcher.Members(Match(...))`.
  - VM members:
    - `private IReadOnlyList<string> MukanaHandMembersFor(Scene scene)`:
      - It builds candidates: every `RoomParticipantsForInputs` participant (`zoom:` id via `ShowInputRosterService.ZoomSourceId`, `HasVideo = Health != VideoOff`), plus `TilesLocalVideoSources()` (`HasVideo = true`).
      - It builds `excluded` from host, `IsMe` and `ReservedSpeakerParticipants()`.
      - It resolves, then applies `_handsFreeze.Members(scene.Id, scene.Id == ActiveSceneId, live, present)`, where `present` is the candidate ids with video.
      - It remembers the last live list per scene.
    - `MukanaPanelistLinks PanelistLinks`, loaded from the same app folder as the Mukana source.
    - `internal IReadOnlyList<MukanaHandMatch> MukanaHandRows` for the UI.
    - `void OnMukanaHandsChanged()`: it recomputes the rows. If `PreviewScene` is in `mukana-hands` mode and its resolved members changed, it calls `_ = SyncActiveSceneAsync("mukana-hands")`. Program is never resynced from a hands change.

- [ ] **Step 1: Write the failing tests:**
  - `NoHandsDataKeepsTheLastMembers`: `handsKnown=false` → it returns `lastMembers`.
  - `EmptyHandsEmptiesTheWall`: `handsKnown=true` and zero hands → empty.
  - `KnownHandsResolveThroughTheMatcher`: one queued hand matching a candidate → that id.
- [ ] **Step 2: Run the tests.** Expected: compile failure. Then **Step 3: implement** the helper and the VM partial, and **Step 4: run** the tests to PASS.
- [ ] **Step 5: Verify feeds come for free.** Add `TilesLayerPayloadBuilderTests.MukanaHandMemberWithoutShowInputIsAWireMember`: a video-on participant with no Show Input, given as a hand member → present in `payload.Members`. The `preview-tiles` / `program-tiles` tier subscribes wire members. Run it to PASS.
- [ ] **Step 6: Build WinUI** with `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64`. Expected: 0 errors. Commit: `feat(tiles): Studio drives raised-hands walls from Mukana`.

### Task 6: Operator UI in the scene's Tiles settings

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.Tiles.cs` (`GalleryMembershipModeOptions` ~line 111: add `{ Value = "mukana-hands", Label = "Mukana raised hands" }`)
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/MukanaHandRowViewModel.cs`
- Modify: `native-shell/CoreVideoPro.WinUI/Views/SourcesPage.xaml` (under the Membership mode ComboBox, ~line 297) and its code-behind
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MukanaHandRowViewModelTests.cs`

**Interfaces:**
- `MukanaHandRowViewModel(MukanaHandMatch match, string? sourceName)` exposes:
  - `Name`, `NumberText` (`"#1180"`), `Location`;
  - `StatusText` (`"Queued"` / `"Raised"`);
  - `BadgeText`, one of the Global Constraints badges;
  - `IsGuess` (drives amber);
  - `CanUnlink`;
  - `MatchedName`.
- VM members (in `StudioViewModel.MukanaHands.cs`):
  - `bool ShowMukanaHandsPanel`: the Preview scene's mode is `mukana-hands`.
  - `string MukanaHandsHeader`, one of:
    - `"Frozen while on Program"` when the Preview scene is also the Program scene;
    - `"Mukana hands paused: <Status>"` when `!HandsLive`;
    - `"Raised hands need the live connection"` when `!HandsIncludeRaised`;
    - `"Connect Mukana (MukanaAPI) to use raised hands."` when there's no endpoint;
    - else `"<N> hands · <M> on the wall"`.
  - `ObservableCollection<MukanaHandRowViewModel> MukanaHandRowItems`, replaced wholesale.
  - `void LinkMukanaPanelist(int pin, string sourceId)`, `void UnlinkMukanaPanelist(int pin)`.
- The link picker reuses `TilesMemberChoicePolicy.Build(RoomParticipantsForInputs, TilesLocalVideoSources())` choices (Zoom and local inputs, grouped), in a `MenuFlyout` built in code-behind on click. No bound Selector.

- [ ] **Step 1: Write the failing tests** for `MukanaHandRowViewModel`:
  - badge text per `MukanaMatchKind`;
  - `NumberText` is `"#1180"`;
  - `IsGuess` only for `NameGuess`;
  - `CanUnlink` only for `Linked`.
- [ ] **Step 2: Run the tests** (FAIL), **implement**, then **run** (PASS).
- [ ] **Step 3: Add the panel XAML:**
  - the header text;
  - an `ItemsRepeater` of rows (name, number, location, status, badge with amber for guesses, and a "Link to…" / "Unlink" button);
  - visibility bound to `ShowMukanaHandsPanel`.

  Only OneWay bindings.
- [ ] **Step 4: Build WinUI.** Expected: 0 errors. Run the full `CoreVideoPro.WinUI.Tests`. Expected: all pass, apart from the known `PreferenceIsolationTests.WithoutTheOverrideTheDefaultsStayUnderLocalAppData` failure, and only when a scratch `COREVIDEO_APP_DATA_DIR` is set.
- [ ] **Step 5: Docs:**
  - `docs/reference/tiles-composed-source.md`: add a "Mukana raised hands" section covering the mode, the freeze, matching, links per meeting, and no data versus empty.
  - `docs/reference/graphics-playout.md`, Mukana section: panelist list, hands kept on socket end, polling hands are queued-only.
- [ ] **Step 6: Commit:** `feat(tiles): raised-hands panel with link picker`.

### Task 7: Live check against the owner's MukanaAPI

**Files:** none (verification only).

- [ ] **Step 1:** Build the native core if needed (`npm run build:native-dev` with `ZOOM_SDK_DIR` set) and launch with `npm run app -- -StubOnly`. Confirm `GET http://127.0.0.1:8011/snapshot` has `"renderer":"d3d11"`.
- [ ] **Step 2:** Connect Mukana to `http://c4008o4gg4sswccokwwgwkc8.162.55.189.252.sslip.io/`. Set a Tiles scene to "Mukana raised hands" and put it on Preview. Expected: the hands panel lists the server's queued hands (e.g. Laura Thompson #1050, Mitchell Hill #1062) with badges. With no meeting joined, every hand shows `Unmatched`.
- [ ] **Step 3:** Report what was and wasn't verified. A real meeting (matching, freeze on Take, feeds) is the owner's test.

---

## Deferred (tell the owner)
- Right-click a participant → "Link Mukana panelist…" (spec, Operator UI). Linking from the hands panel covers the need. The participant context-menu entry is a follow-up so this plan doesn't touch the menu builders.
