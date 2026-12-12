# Clean On-Screen Names from Mukana Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** When an input matches a Mukana registration (PIN link, else a registered PIN in the Zoom name), its on-air name and
location line come from the registration. Operator-typed Sources text always wins, and drawn graphics change only on Update.

**Architecture:**
- MediaCore reads the full Mukana registry (`all-hands`) next to the online list.
- A pure WinUI resolver turns the roster, links and registry into per-input matches. A pure "book" layers operator text
  over those defaults, in memory only.
- A strangler partial recomputes the book on change, and the existing display readers consume it. Program is reached only
  through the existing Guest-row and Tile-names Update paths.

**Tech Stack:** C# / .NET 9, WinUI 3, CommunityToolkit MVVM, xUnit (`CoreVideoPro.MediaCore.Tests`,
`CoreVideoPro.WinUI.Tests`, `CoreVideoPro.Control.Tests`), control contract (`npm run contract:check`).

**Spec:** `docs/superpowers/specs/2026-12-12-mukana-clean-names-design.md`

**Prerequisite:** phase A (#1424, OHG retired) is merged. Branch from main after it. Do not reference any `Ohg*` type.

## Global Constraints

- Resolution order per field: operator-typed → Mukana registration (switch on) → cleaned Zoom name
  (`GraphicsTileNames.NameOnly(GraphicsTileNames.Clean(raw))`) → raw.
- The secondary line is operator custom or hidden → Mukana location (switch on, non-blank) → today's default. It is never
  parsed from Zoom text.
- Match: a PIN link first. A linked PIN belongs only to its linked input. Otherwise one distinct **registered** PIN token
  in the Zoom name. A token is a standalone ASCII digit run of 3 or more digits, optional leading `#`. Two or more
  distinct registered PINs mean no match ("ambiguous"). Local inputs match by link only.
- Registry lookup: `Registry` (from `all-hands`) by PIN, then `Panelists` (online). The name "Unknown" or blank counts as
  no name.
- Never write Mukana values into `_sourceDisplayNames`, `_sourceSecondaryLines` or `ProductionOutputPreferences
  .SourceDisplayNames/SourceSecondaryLines`.
- The hands wall keeps raw Zoom names (`MukanaHandCandidates`, `StudioViewModel.MukanaHands.cs:116`). Do not touch it.
- No new path to Program. On-air Guest rows and drawn Tile names plates go amber; armed undrawn plates follow the
  existing `whileUndrawn` rule.
- Switch "Use Mukana names on screen", default on: `ProductionOutputPreferences.MukanaNamesEnabled` (absent = true).
- Operator words (exact):
  - "from Mukana"
  - "From Mukana · PIN {pin} (in Zoom name)" / "From Mukana · PIN {pin} (linked)"
  - "Typed in Sources (Mukana: {name})"
  - "Zoom name: {raw}"
  - "Mukana location"
  - "Mukana PIN"
  - "Connect Mukana to use registered names."
  - "Join the Zoom meeting to link panelists."
  - "Could not save the link."
  - "Use Mukana names on screen"
  - " · names for {n} inputs"
- Log prefix `mukana-names: `. Registry and refresh cadence: 60 s.
- Test commands:
  - `dotnet test native-shell/CoreVideoPro.MediaCore.Tests/CoreVideoPro.MediaCore.Tests.csproj --filter <Name>`
  - `dotnet test native-shell/CoreVideoPro.WinUI.Tests/CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --filter <Name>`
    (written as `WINUI_TEST --filter <Name>` below)
  - the full gate is `npm run test:native-shell` plus `npm run contract:check`.

## Review Focus

1. **The online list blinks** (a guest closes their Mukana tab, or a refresh returns identical rows). Expect no name change
   and no amber. Pinned by `Registry_survives_online_list_loss` (Task 4) and `SetRegistry_identical_rows_raises_no_change`
   (Task 2).
2. **The operator applies the flyout without editing while a Mukana name shows.** Expect no override to be stored, and a
   later registry change to still flow. Pinned by `DisplayName_set_to_default_stores_no_override` (Task 6).
3. **The secondary line is hidden by the operator but the guest is matched.** Expect it to stay hidden. Pinned by
   `Hidden_line_beats_mukana_location` (Task 4).
4. **Disconnect mid-show while plates are drawn.** Expect the names to fall back as drafts only (the row goes amber).
   Pinned by `Disconnect_clears_registry` (Task 2) and `Book_change_after_disconnect_falls_back_to_cleaned_zoom` (Task 4).
   The amber itself is the existing Update path; check it in Task 9's real-app step.
5. **The hands wall after names are cleaned.** Expect it to still match by the PIN in the raw Zoom name. Pinned by
   `Hand_candidates_keep_raw_zoom_name` (Task 6).

---

### Task 1: Parse the Mukana registry (`all-hands`)

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MukanaApi.cs` (constants ~51-59, `ParseMessage` ~136-143, add
  `ParseRegistry` next to `ParsePanelists` ~168)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/MukanaApiProtocolTests.cs`

**Interfaces:**
- Produces:
  - `MukanaApi.RegistryRequest` (const string, `{"type":"request","id":"cvp-registry","endpoint":"all-hands"}`)
  - `MukanaApi.ParseRegistry(string body) -> IReadOnlyList<MukanaPanelist>?`
  - `MukanaApiMessageKind.Registry`
  - `MukanaApiMessage.Registry` (`IReadOnlyList<MukanaPanelist>?`, a new optional record parameter)
  - Rows are `MukanaPanelist(Pin, Name: PanelName, Location: PanelLoc, Online: false)`.

- [ ] **Step 1: Write failing tests**
  - `ParseRegistry_reads_name_pin_location`:
    `{"status":"success","data":{"panelists":[{"PanelName":"Bill Davis","PanelPIN":1685,"PanelLoc":"Austin"}]}}`
    gives one row `(1685,"Bill Davis","Austin",false)`.
  - `ParseRegistry_accepts_string_pin_and_skips_rows_without_pin`: `"PanelPIN":"42"` is kept, and a row with no PIN is
    dropped.
  - `ParseRegistry_null_for_error_reply`: `{"status":"error"}` gives null.
  - `ParseMessage_all_hands_response_is_registry`: the WS form
    `{"type":"response","endpoint":"all-hands","data":{"status":"success","data":{"panelists":[…]}}}` gives Kind Registry
    with 1 row.
  - The existing `[InlineData("""{"type":"response","endpoint":"all-hands","data":{}}""")]` (line 162) is still Ignored.
- [ ] **Step 2: Run, expect FAIL.** `dotnet test …MediaCore.Tests… --filter MukanaApiProtocolTests` fails to compile
  (missing members).
- [ ] **Step 3: Implement.** Mirror `PanelistRows` unwrapping: the socket wraps the REST body in `data`. Read
  `PanelName`/`PanelPIN`/`PanelLoc`.
- [ ] **Step 4: Run, expect PASS** (the whole class).
- [ ] **Step 5: Commit** `feat(mukana): parse the all-hands registry (#1425)`

### Task 2: Keep the registry in `MukanaQuestionSource`

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MukanaQuestionSource.cs` (properties ~52-54, `Start` ~186-191,
  `ReadRestAsync` ~285-300, socket opening and refresh ~340-372, `Apply` ~380-394)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MukanaApi.cs` (append `RegistryRequest` to `OpeningMessages`)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/MukanaApiLoopbackTests.cs` (the fixture gains `RegistryBody`, served
  at `/api/all-hands`), `MukanaQuestionSourceTests.cs`

**Interfaces:**
- Consumes: Task 1.
- Produces:
  - `MukanaQuestionSource.Registry` (`IReadOnlyList<MukanaPanelist>`, empty until known)
  - `MukanaQuestionSource.TryRegistration(int pin, out MukanaPanelist row) -> bool`: the registry first, then
    `Panelists`. A row whose trimmed name is blank or `"Unknown"` is treated as having no name, but still counts as
    registered for matching.
  - `MukanaQuestionSource.RegistryRefresh` (`TimeSpan`, 60 s)

- [ ] **Step 1: Write failing tests**
  - `Socket_registry_response_sets_Registry` (loopback): the server sends the all-hands response, then `Registry.Count ==
    1` and `changed` fired.
  - `Polling_reads_api_all_hands` (loopback, polling mode): `Registry` is filled from `RegistryBody`.
  - `SetRegistry_identical_rows_raises_no_change`: the same body twice gives a `changed` count of 1.
  - `Registry_kept_when_socket_drops`: close the server socket, then `Registry` is unchanged.
  - `Disconnect_clears_registry`: `Close()` gives an empty `Registry`.
  - `TryRegistration_prefers_registry_then_online`: the registry has 1685 "Bill Davis" and the online list has 1685 "B.
    Davis" and 77 "Ann". `TryRegistration(1685)` is "Bill Davis", `TryRegistration(77)` is "Ann", and 9 is false.
  - `Opening_messages_request_registry`: `MukanaApi.OpeningMessages` contains `RegistryRequest`.
- [ ] **Step 2: Run, expect FAIL** (`--filter "MukanaApiLoopbackTests|MukanaQuestionSourceTests|MukanaApiProtocolTests"`).
- [ ] **Step 3: Implement.**
  - Clear `Registry` alongside `Panelists` on a new endpoint.
  - Use a separate `registryDue` in polling mode (60 s).
  - On the socket, extend `RefreshPanelistsAsync` (or add a sibling loop) to send `RegistryRequest` every 60 s.
  - A failed REST read keeps the last list and writes one `Trace` line per failure streak.
  - The MediaCore `Trace` is fine: the WinUI side logs to launch.log in Task 6.
- [ ] **Step 4: Run, expect PASS.**
- [ ] **Step 5: Commit** `feat(mukana): keep the panelist registry with the online list (#1425)`

### Task 3: Pure PIN matcher for names (`MukanaNames`)

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/MukanaNames.cs`
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MukanaNamesTests.cs`

**Interfaces:**
- Produces:
  - `record MukanaNameCandidate(string SourceId, string RawName, bool IsZoom)`
  - `enum MukanaNameHow { Linked, PinInName }`
  - `record MukanaNameMatch(string SourceId, int Pin, string Name, string Location, MukanaNameHow How)` (Name and
    Location are cleaned with `GraphicsTileNames.Clean`; "Unknown" becomes "")
  - `record MukanaNameResult(IReadOnlyDictionary<string, MukanaNameMatch> Matches, IReadOnlyDictionary<string,
    IReadOnlyList<int>> Ambiguous)`
  - `static IReadOnlyList<int> MukanaNames.PinTokens(string rawName)`: distinct ints of standalone ASCII digit runs of
    length ≥ 3, with an optional `#`, in order.
  - `static MukanaNameResult MukanaNames.Resolve(IReadOnlyList<MukanaNameCandidate> candidates,
    IReadOnlyDictionary<int, string> links, Func<int, MukanaPanelist?> registration)`

- [ ] **Step 1: Write failing tests.** `registration` is backed by a dictionary with 1685 → ("Bill Davis","Austin"),
  1383 → ("J.J. Mc Kenna","Santa Venetia, CA"), 4242 → ("Bee","X") and 1234 → ("Unknown","").
  - `PinTokens_finds_standalone_runs`: `"Bill Davis | 1685 | Austin"` gives [1685]; `"#1685"` gives [1685]; `"Room 12"`
    gives []; `"12345"` gives [12345]; `"Ann1685"` gives [1685] (only touching digits disqualify a run);
    `"1685 | 1685"` gives [1685]; `"١٦٨٥"` (Arabic-Indic digits) gives [].
  - `Pin_in_name_matches_registered_pin`: `zoom:a` "Bill Davis | 1685 | Austin" gives Match(1685, "Bill Davis",
    "Austin", PinInName).
  - `Pin_only_name_matches`: "1685" gives a match.
  - `Unregistered_pin_does_not_match`: "J.J. | 9999 | Town" gives no match.
  - `Two_registered_pins_are_ambiguous`: "Ann 1383 Bee 4242" gives no match, and `Ambiguous["zoom:a"] == [1383,4242]`.
  - `Unregistered_extra_number_does_not_make_ambiguous`: "Bill 1685 | 555" gives a match on 1685.
  - `Link_beats_pin_in_name`: link 1685 → `zoom:a` whose name carries 4242 gives a match on 1685, Linked.
  - `Linked_pin_belongs_only_to_its_input`: link 1685 → `zoom:a`, and `zoom:b` named "Bill | 1685" gives no match for b.
  - `Same_pin_on_two_inputs_both_match` (no link): both get 1685.
  - `Local_input_matches_by_link_only`: `capture:x` named "Cam 1685" with IsZoom false gives no match; linked, it matches.
  - `Unknown_registry_name_counts_as_blank`: 1234 gives Match with Name "".
  - `Two_links_to_one_input_lowest_pin_wins`.
- [ ] **Step 2: Run, expect FAIL** (`WINUI_TEST --filter MukanaNamesTests`).
- [ ] **Step 3: Implement.** Use `char.IsAsciiDigit` (not `\d`). No regex is needed.
- [ ] **Step 4: Run, expect PASS.**
- [ ] **Step 5: Commit** `feat(names): resolve Mukana registrations by PIN link or PIN in name (#1425)`

### Task 4: Pure on-air name book (`OnAirNames`)

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/OnAirNames.cs`
- Test: `native-shell/CoreVideoPro.WinUI.Tests/OnAirNamesTests.cs`

**Interfaces:**
- Consumes: Task 3 (`MukanaNameMatch`, `MukanaNameCandidate`).
- Produces:
  - `enum NameOrigin { Typed, Mukana, Zoom }`
  - `sealed record OnAirNameBook(IReadOnlyDictionary<string, string> DefaultNames, IReadOnlyDictionary<string, string>
    DefaultLines, IReadOnlyDictionary<string, MukanaNameMatch> Matches, string Signature)` with:
    - `static OnAirNameBook Empty`
    - `string DefaultName(string? sourceId, string raw)`: the default if present, else raw
    - `string DefaultLine(string? sourceId, string derived)`
    - `NameOrigin Origin(string? sourceId, IReadOnlyDictionary<string,string> typed)`
    - `IReadOnlyDictionary<string,string> Effective(IReadOnlyDictionary<string,string> typed)`: typed over
      `DefaultNames`, blank typed ignored
  - `static OnAirNameBook OnAirNames.Build(IReadOnlyList<MukanaNameCandidate> candidates, MukanaNameResult mukana, bool
    enabled)`
    - `DefaultNames` holds, for each Zoom candidate, `Mukana name` when enabled, matched and non-blank, else
      `NameOnly(Clean(raw))`. The entry is stored only when it differs from raw.
    - For a local candidate it holds the Mukana name only (enabled and linked).
    - `DefaultLines` holds the Mukana location only (enabled, matched, non-blank).
    - `Matches` is empty when disabled.
  - `static IReadOnlyList<string> OnAirNames.LogLines(OnAirNameBook before, OnAirNameBook after, MukanaNameResult
    result)`: the spec §5.5 shapes, for example `mukana-names: zoom:a -> PIN 1685 (pin-in-name) "Bill Davis" /
    "Austin"`, `mukana-names: zoom:a lost PIN 1685`, `mukana-names: zoom:a ambiguous PINs 1383,4242`.

- [ ] **Step 1: Write failing tests**
  - `Mukana_name_and_location_are_defaults`
  - `Typed_name_wins_and_mukana_line_still_applies`: `Effective(typed{zoom:a:"Dr. Bill"})["zoom:a"] == "Dr. Bill"`, and
    `DefaultLine` is "Austin".
  - `Hidden_line_beats_mukana_location`: resolve through `SourceLowerThirdText.Resolve(overrides{zoom:a:""}, …)` with
    `DefaultLine` as the derived title. The title is "".
  - `Unmatched_zoom_name_is_cleaned`: "J.J. Mc Kenna | 1383 | Santa Venetia, CA" (not registered) gives "J.J. Mc Kenna",
    with no line.
  - `Plain_name_has_no_entry`: "Ann Lee" gives no `DefaultNames` entry.
  - `Disabled_uses_cleaned_zoom_and_no_lines`
  - `Registry_survives_online_list_loss`: build with the registry only (no online rows) and the result equals the build
    with both.
  - `Book_change_after_disconnect_falls_back_to_cleaned_zoom`: an empty registration gives "Bill Davis" from the cleaned
    Zoom text and no "Austin".
  - `Signature_equal_for_equal_inputs`
  - `Origin_reports_typed_mukana_zoom`
  - `LogLines_report_gain_change_loss_ambiguous`
- [ ] **Step 2: Run, expect FAIL** (`WINUI_TEST --filter OnAirNamesTests`).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run, expect PASS.**
- [ ] **Step 5: Commit** `feat(names): on-air name book layering typed text over Mukana and cleaned Zoom names (#1425)`

### Task 5: Tile names accept a registered name

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNames.cs` (record line 11, `OriginText` line 36,
  `Pick` lines 87-93)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsOperateWords.cs:19` (add `OriginMukana = "from Mukana"`)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsTileNamesTests.cs`

**Interfaces:**
- Produces:
  - `GraphicsTileNameCandidate(..., bool IsSelf = false, string? RegisteredName = null)`, with the new parameter last so
    existing calls compile.
  - Origin string `"mukana"`.

- [ ] **Step 1: Write failing tests**
  - `Registered_name_used_when_no_sources_name`: the registered name is "Bill Davis", `SourcesTitle` is "Austin" and the
    Zoom name is "Bill Davis | 1685 | Austin". The plate is ("Bill Davis", "Austin", "mukana") and `HasTitle` is true.
  - `Sources_name_beats_registered`.
  - `Registered_name_names_a_local_input`: `NeedsSourcesName` true with only a registered name gives a plate.
  - `Zoom_fallback_still_has_no_title`: with no registered name and a `SourcesTitle` of "X", the Zoom origin plate title
    is "" (ruling 7 unchanged).
  - `Person_origin_text_mukana` is "from Mukana".
- [ ] **Step 2: Run, expect FAIL** (`--filter GraphicsTileNamesTests`).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `--filter "GraphicsTileNames|GraphicsPlayoutTileNames"` **and expect PASS** (the existing suites
  are unchanged).
- [ ] **Step 5: Commit** `feat(tile-names): registered Mukana name with location line (#1425)`

### Task 6: Wire the book into the Studio view model and its readers

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.MukanaNames.cs`
- Modify:
  - `native-shell/CoreVideoPro.WinUI/Services/ProductionOutputPreferencesStore.cs` (~191-197: add `MukanaNamesEnabled`,
    default true)
  - `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.cs`:
    - `ResolveSourceDisplayName` (12008)
    - `BuildSourcePolicyWires` (5146)
    - `BuildMultiviewLayoutSources` (9274, 14950)
    - save and restore of the preference (12147, 12466)
  - `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsCommands.cs:11-29` (the `GraphicsSourceText`
    title default; the automation name)
  - `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsPlayout.cs:17-19` (Mukana `changed` → recompute)
    and `:493-538` (`TileNameCandidates` passes `RegisteredName` and the effective title; `TileNameCurrent` starts from
    the on-air name)
  - `native-shell/CoreVideoPro.WinUI/ViewModels/ShowInputSlotViewModel.cs` (constructor gains
    `Func<string?, string, string>? defaultName` and `Func<string?, string, string>? defaultLine`; `DerivedSourceName()`
    and `DefaultSecondaryLine` go through them; `DisplayName` setter and `ApplyLowerThirdText` compare against the
    effective default)
  - `native-shell/CoreVideoPro.WinUI/ViewModels/ShowInputs/IShowInputsHost.cs:60` and `ShowInputsCoordinator.cs:197-206`
    (pass the two delegates)
- Test:
  - `native-shell/CoreVideoPro.WinUI.Tests/ShowInputSlotViewModelTests.cs`
  - `ProductionOutputPreferencesStoreTests.cs`
  - `native-shell/CoreVideoPro.WinUI.Tests/MukanaNamesWiringTests.cs` (pure helpers only; the view model is not
    constructible in tests)

**Interfaces:**
- Consumes: Tasks 2-5.
- Produces, on `StudioViewModel`:
  - `internal OnAirNameBook NameBook { get; }`
  - `internal bool MukanaNamesEnabled { get; }`
  - `internal void SetMukanaNamesEnabled(bool on)` (persists, then recomputes)
  - `internal void RecomputeMukanaNames()` (UI thread, signature-gated)
  - `internal IReadOnlyDictionary<string,string> EffectiveSourceDisplayNames`
  - `public string DefaultSourceDisplayName(string? sourceId, string raw)`
  - `public string DefaultSourceSecondaryLine(string? sourceId, string derived)`
  - `internal NameOrigin SourceNameOrigin(string? sourceId)`
  - `internal MukanaNameMatch? SourceMukanaMatch(string? sourceId)`
- Produces: `static IReadOnlyList<MukanaNameCandidate> MukanaNameCandidates.From(IEnumerable<Participant> room,
  IEnumerable<(string Id, string Name)> locals)` in `MukanaNames.cs`. It is pure and is used by the partial.

- [ ] **Step 1: Write failing tests**
  - `DisplayName_returns_mukana_default` (ShowInputSlotViewModel built with the delegate stubs): a Zoom slot whose raw
    name is "Bill Davis | 1685 | Austin" gives `DisplayName == "Bill Davis"` and `DefaultDisplayName == "Bill Davis"`.
  - `DisplayName_set_to_default_stores_no_override`: setting `DisplayName = "Bill Davis"` calls `setDisplayName(id,
    null)`.
  - `ApplyLowerThirdText_default_name_stores_no_override`.
  - `DefaultSecondaryLine_is_mukana_location`.
  - `Preferences_MukanaNamesEnabled_defaults_true_and_round_trips` (`"{}"` gives true; false survives a save and load).
  - `Typed_names_never_include_mukana_values`: `OnAirNameBook.Effective(typed)` leaves the `typed` dictionary unchanged
    (a reference and count check).
  - `Hand_candidates_keep_raw_zoom_name`: `MukanaNameCandidates.From` keeps `RawName` raw, and
    `MukanaHandsMatcher.ResolveOne` for PIN 1685 still matches the raw "Bill Davis | 1685 | Austin" candidate
    (NumberInName). This guards the hands wall.
- [ ] **Step 2: Run, expect FAIL** (`WINUI_TEST --filter "ShowInputSlotViewModelTests|ProductionOutputPreferencesStoreTests|MukanaNamesWiringTests"`).
- [ ] **Step 3: Implement the partial.**
  - Recompute from `RoomParticipantsForInputs`, `TilesLocalVideoSources()`, `PanelistLinks.Resolve(TilesIdentityRoster(),
    CurrentTilesMeetingId())` and `MukanaQuestions.TryRegistration`.
  - Wrap it in try/catch: on failure, log `mukana-names: resolve failed` and keep the old book.
  - On a signature change, write `OnAirNames.LogLines` to `LaunchLog`, then run `ScheduleShowInputRefresh()` and the same
    graphics refresh a typed rename triggers.
  - Call it from the Mukana `changed` callback (already marshalled with `RunOnUiThread`), from `PanelistLinks.Changed`
    (defer like `DeferMukanaHandsChanged`), from the roster-change path that refreshes show inputs, and from
    `SetMukanaNamesEnabled`.
- [ ] **Step 4: Switch the readers** listed under Files to `EffectiveSourceDisplayNames` / `DefaultSource*`. Persistence
  and `SetSourceDisplayName` keep `_sourceDisplayNames`. `MukanaHandCandidates` is untouched.
- [ ] **Step 5: Run the WinUI and MediaCore suites, expect PASS** (`npm run test:native-shell`).
- [ ] **Step 6: Commit** `feat(names): Studio uses Mukana registrations under typed Sources text (#1425)`

### Task 7: Sources Text flyout: origin caption, Mukana location, Mukana PIN field

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Views/SourceLowerThirdFlyout.cs`
- Create: `native-shell/CoreVideoPro.WinUI/Services/SourceNameWords.cs`
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/ShowInputSlotViewModel.cs` (expose `NameOriginCaption`,
  `ZoomNameCaption`, `MukanaPin`, `CanLinkMukanaPin`, `MukanaPinDisabledReason` through one host delegate
  `Func<string?, SourceNameInfo>`)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/SourceNameWordsTests.cs`

**Interfaces:**
- Consumes: Task 6 (`SourceNameOrigin`, `SourceMukanaMatch`, `PanelistLinks`).
- Produces:
  - `record SourceNameInfo(NameOrigin Origin, MukanaNameMatch? Match, string RawZoomName, bool Connected, bool
    HasMeeting)`
  - `static class SourceNameWords` with:
    - `Caption(SourceNameInfo) -> string` (the Global Constraints words)
    - `ZoomLine(string raw) -> string` ("" when raw equals the shown name)
    - `DefaultModeLabel(SourceNameInfo) -> string` ("Mukana location" when matched with a location, else "Source
      default")
    - `PinRefusal(SourceNameInfo) -> string?`
    - `ParsePin(string text) -> (bool Ok, int? Pin)` (blank means unlink; a whole number of 1-9 ASCII digits, else
      refused)
  - Host: `StudioViewModel.LinkMukanaPin(string sourceId, int? pin) -> string?` returns an error sentence or null. It
    uses `PanelistLinks.Link`/`Unlink` and catches save failures into "Could not save the link.".

- [ ] **Step 1: Write failing tests**
  - `Caption_pin_in_name`: "From Mukana · PIN 1685 (in Zoom name)".
  - `Caption_linked`.
  - `Caption_typed_shows_mukana_name`: "Typed in Sources (Mukana: Bill Davis)".
  - `Caption_zoom_is_empty`.
  - `DefaultModeLabel_mukana_location`.
  - `PinRefusal_not_connected`: "Connect Mukana to use registered names.".
  - `PinRefusal_no_meeting`: "Join the Zoom meeting to link panelists.".
  - `ParsePin_blank_unlinks_and_rejects_text`.
- [ ] **Step 2: Run, expect FAIL** (`WINUI_TEST --filter SourceNameWordsTests`).
- [ ] **Step 3: Implement the words and the flyout.**
  - Add the caption and Zoom line under Name (12 px muted, like `notice`).
  - Relabel ComboBox item 0 with `DefaultModeLabel`.
  - Add the "Mukana PIN" `TextBox`, disabled with its refusal as the header note when needed.
  - Set the Sources input row's tooltip (the overview name) to `SourceNameWords.Caption`.
  - On Apply, call `LinkMukanaPin` before `ApplyLowerThirdText`. Show an error in `notice` and do not hide the flyout on
    failure. Nothing is bound to a collection, so 0xc000027b is not a risk. Still defer the link-change refresh, as the
    hands panel does.
- [ ] **Step 4: Run, expect PASS**, then `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c
  Release -p:Platform=x64` succeeds.
- [ ] **Step 5: Commit** `feat(sources): show where a name comes from and link a Mukana PIN (#1425)`

### Task 8: Switch in the Mukana dialog, status suffix, People-list origin, control actions

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailData.cs:350-378` (a `ToggleSwitch` "Use Mukana names on
  screen" in the connection dialog; the status line gets `" · names for {n} inputs"` at lines 396-397)
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs` (two actions next to `tiles.hands.*` ~149)
- Create: `native-shell/CoreVideoPro.WinUI/Services/MukanaNamesControl.cs` (pattern of `MukanaHandsControl.cs`)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs` (~103 id list, ~407 dispatch)
- Modify: `contracts/control.manifest.json`, `contracts/control.fixtures.json`, and the Mac generated manifest (via
  `npm run contract:generate`)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MukanaNamesControlTests.cs`; the Control.Tests manifest parity suite
  (existing)

**Interfaces:**
- Consumes: Task 6.
- Produces:
  - `mukana.names.set {enabled: bool, required}` replies `{"message":"Mukana names on"|"Mukana names off"}`.
  - `mukana.names.state` (no params) replies `{enabled, connected, registryCount, inputs:[{sourceId, slot, zoomName, name,
    title, origin, pin, how}]}` (origin `"typed"|"mukana"|"zoom"`, how `"linked"|"pin-in-name"|null`).
  - `interface IMukanaNamesControlHost { bool Enabled; void SetEnabled(bool); MukanaNamesStateView State(); }`
- Neither id goes in `ContextMenuSafety.ProgramChangingIds`.

- [ ] **Step 1: Write failing tests**
  - `Set_requires_bool`: `"yes"` fails with "enabled must be true or false.".
  - `Set_true_calls_host_and_replies_message`.
  - `State_lists_inputs_with_origin_and_pin` (a fake host with one Mukana input and one typed input). Assert the JSON
    fields and values.
  - `StudioControlSurface_routes_mukana_names_ids`.
- [ ] **Step 2: Run, expect FAIL** (`WINUI_TEST --filter "MukanaNamesControlTests"`).
- [ ] **Step 3: Implement.** If phase A's Settings page has a Mukana or show section, add the same toggle there,
  bound to `SetMukanaNamesEnabled`. Then run `npm run contract:generate` and add the fixtures for both ids (follow the
  `tiles.hands.state` fixture shape).
- [ ] **Step 4: Verify.** `npm run contract:check` exits 0. Run `dotnet test
  native-shell/CoreVideoPro.Control.Tests/CoreVideoPro.Control.Tests.csproj` and the WinUI filter, and expect PASS.
- [ ] **Step 5: Commit** `feat(control): mukana.names.set/state and the Use Mukana names switch (#1425)`

### Task 9: Docs, full gate, isolated real-app check, PR

**Files:**
- Modify: `docs/reference/graphics-playout.md`:
  - "Hands." paragraph (~2426): add Registry and `all-hands`; the online list is online-only.
  - "Smart tile names (P4)": the name source becomes Sources → Mukana → cleaned Zoom.
  - New subsection "Clean names from Mukana (#1425)": spec §5.2 rules, §5.3 table (short form), the Update note,
    `mukana.names.*` and the log prefix.
- Modify: `docs/reference/tiles-composed-source.md` (~464, "Links are per meeting"): links also feed on-air names; the
  Sources Text flyout's Mukana PIN field.
- Modify: `CLAUDE.md` graphics row: "Sources then Zoom names" becomes "Sources, then Mukana registration (#1425), then
  cleaned Zoom names".
- Modify: `docs/BACKLOG.md` (#1425 row: in review).

- [ ] **Step 1: Write the doc updates above.**
- [ ] **Step 2: Full gate.** `npm run test:native-shell` and `npm run contract:check`. Expect all green.
- [ ] **Step 3: Isolated real-app check** (control API only, no input injection, never the owner's profile).
  - Set `COREVIDEO_APP_DATA_DIR` to a scratch folder and run a local MukanaAPI loopback. The `MukanaApiLoopbackTests`
    fixture shape or `MukanaAPI-local` on a non-3001 port both work; serve `all-hands` with 1685 → Bill Davis / Austin.
  - Use the fake Zoom engine (CLAUDE.md "Synthetic meeting setup"; back up and restore the `*.realbak` files), with one
    participant renamed to "Bill Davis | 1685 | Austin" if the fake engine supports names. If it does not, record this
    step as UNVERIFIED for Zoom names and verify with a PIN-linked local input instead.
  - `mukana.names.state` shows origin `mukana`, pin 1685, title "Austin".
  - Show Tile names, then change the registry to "William Davis", then wait 60 s. The row is amber,
    `graphics.row.update` is required, and Program `programFields` change only after it.
  - `mukana.names.set false` behaves the same way (amber, not live).
  - Record what was and was not verified in the PR body.
- [ ] **Step 4: Commit** `docs: clean names from Mukana (#1425)`
- [ ] **Step 5: Open the PR** to main, titled "Clean on-screen names from Mukana registration (#1425)". The body lists
  the spec calls and the verified/unverified items, and ends with the attribution line.
