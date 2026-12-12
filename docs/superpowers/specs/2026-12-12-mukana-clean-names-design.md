# Clean on-screen names from Mukana registration (#1425): Written Design

Status: draft for owner approval (2026-12-12). Phase B of the December 12 phases. It runs after phase A (OHG retired, #1424)
and depends on no OHG code.

## 1. Intent and the why

Office Hours guests join Zoom with their Mukana PIN in their name, for example `Bill Davis | 1685 | Austin`. Today that text
reaches air almost unchanged:

- A **Guest lower third** prints the Sources name. A Sources name is what the operator typed, or else the raw Zoom name
  (`ShowInputRosterService.ResolveDisplayName`, `ShowInputRosterService.cs:335-346`; `StudioViewModel.GraphicsSourceText`,
  `StudioViewModel.GraphicsCommands.cs:11-20`).
- A **Tile names plate** already strips `| PIN | Place` from a Zoom name (`GraphicsTileNames.NameOnly`,
  `GraphicsTileNames.cs:107-119`). But it then shows no location line: Zoom names never become titles (ruling 7,
  `GraphicsTileNames.cs:89-93`).
- Nothing reads the person's **registered** name or location. `MukanaQuestionSource.Panelists` is used only to match hands.

Owner ruling, 2026-12-12 (issue #1425): **"clean names on air, automatic when the PIN matches."** The issue's example: the
Zoom name `Bill Davis | 1685 | Austin` becomes the on-screen name "Bill Davis" with the location line "Austin". Both are
taken from the Mukana registration, not parsed from the text, whenever a registration matches.

Also from #1425:

- "When an input matches a Mukana panelist (PIN link first, else a PIN in the Zoom name), fill its Sources name and title
  (location line) from the MukanaAPI panelist list."
- "On air it waits for Update, like any Sources edit."
- "Operator edits in Sources win over Mukana."

This replaces OHG capabilities 1, 2 and 18 (gap analysis §2, rows 1, 2 and 18). Row 3, the OHG override table, is not
rebuilt: Sources editing is the override.

## 2. Goals, non-goals, anti-goals

**Goals**
- Every on-air name of a matched guest is the registered Mukana name, with the registered location as the second line. This
  covers Guest lower thirds, Tile names (solo and multi-up), the dropout slate name and multiview labels.
- It is automatic. Nobody presses anything for a guest whose Zoom name carries a registered PIN.
- When the operator types a name or secondary line in Sources, that field always wins.
- A drawn graphic on Program changes only when the operator presses Update. This is the existing rule.
- The operator can see where each name came from ("From Mukana · PIN 1685", "Typed", "Zoom name"). The operator can turn
  the feature off for the whole show with one switch.
- With no registration (feed disconnected, guest not registered, legacy feed), the `| PIN | Town` decoration is still
  stripped from on-air names (see §8 Q1).

**Non-goals**
- No name guessing. A registration is applied only by a PIN link or a PIN in the Zoom name, never by name similarity.
- No change to how the hands wall matches people. It keeps reading raw Zoom names (`StudioViewModel.MukanaHands.cs:116`).
- No Mukana-sourced role or "host" badge, and no new show roles.
- No registry kept on disk across app restarts.
- No Mac work in this phase (see §5.9).
- No change to the legacy hoka PHP question feed.

**Anti-goals** (any of these means the work failed, even if it "works")
- A Mukana arrival, refresh or flap changes text that is drawn on Program without Update.
- A Mukana value is written into the operator's saved Sources names (`_sourceDisplayNames` / `SourceDisplayNames` in the
  preferences file). That would make it look typed, freeze it across meetings, and make "operator wins" impossible to keep.
- A name flickers on a monitor or plate because the online list blinks. This happens when a guest closes their Mukana tab.
- One guest's registered name lands on another guest because of a stray number, such as "Room 12" or a phone number.
- The hands wall stops matching because the name it reads lost its PIN.

## 3. Constraints

- `/api/panelist` lists **online panelists only** (MukanaAPI `API.md:301-320`; `src/server.ts` `fetchPanelists` reads
  `panel_onlinelist`). The full registration is `/api/all-hands`: every registered panelist, as `{PanelName, PanelPIN,
  PanelLoc}` (`API.md:276-297`, `src/server.ts` `fetchAllHands` reads `panel_list`). The hosted Cloudflare worker serves
  both endpoints (`worker/src/restHandlers.ts:42-45`). The WebSocket accepts `all-hands` as a request endpoint (`API.md:580`).
- The app already reads `panelist` over the socket (on open and every 30 s) and over REST in polling mode
  (`MukanaQuestionSource.cs:285-300, 343-372`; `MukanaApi.cs:51-59`).
- Known Mukana data survives a socket drop and is cleared only by a new endpoint or by Disconnect
  (`MukanaQuestionSource.cs:186-191`).
- Sources text model (`SourceLowerThirdText.cs`, `StudioViewModel.SourceLowerThirdText.cs`):
  - A name override is stored per canonical source id (`zoom:<pid>`, `capture:<id>`). Blank resets it.
  - A secondary line has three states: missing means the source default, `""` means hidden, any other text is custom.
  - Both are persisted in production output preferences (`StudioViewModel.cs:12147-12151`).
- Zoom source ids are per participant id, so they change when a guest rejoins. PIN links persist through rejoin through
  `TilesIdentityPolicy` (`MukanaPanelistLinks.cs:57-107`).
- The Update rule:
  - A Guest row is dirty against `AirEntries`, which is the projected Sources text. A Sources rename turns an on-air row
    amber, and Program changes only on Update (`graphics-playout.md:135-160`, `StudioViewModel.GraphicsPlayout.cs:43-46`).
  - A Tile names plate that is drawn takes a rename as a draft only, so the row goes amber. An armed plate that is not
    drawn takes it straight away (`graphics-playout.md:2642-2643, 2721`).
  - This design adds no new path to Program.
- WinUI: no bound-collection swaps inside a click (0xc000027b, `docs/reference/winui-crash-class-0xc000027b.md`). Changes
  that arrive from Mukana are applied on the UI thread through the existing `_changed` callback.
- The control contract: a new action goes in `ControlActionRegistry.cs`, then `npm run contract:generate`, and must pass
  `npm run contract:check`.
- Windows first. The Mac shell has no Mukana source today (search of `mac-shell/` finds only the generated manifest).

## 4. Approaches considered

**A. Write Mukana values into the operator's Sources names.** When a match appears, call `SetSourceDisplayName` and
`SetSourceSecondaryLine`.
- For: smallest change, because every consumer already reads those maps.
- Against: Mukana values become indistinguishable from typing, so the operator never wins after the first write. They are
  saved to disk under a `zoom:<pid>` that dies at rejoin, and they go stale across meetings.
- Rejected (anti-goal 2).

**B. A derived "default name" layer under the operator layer (picked, my call).** Each name resolves as:

1. operator-typed;
2. else Mukana registration (by link, else PIN in name);
3. else cleaned Zoom name;
4. else raw.

The VM computes one in-memory map of default names and locations whenever the roster, the Mukana data, the links or the
switch change. Every display reader consumes "operator over default". Nothing new is persisted except the switch.
- For: operator-wins is structural, nothing leaks to disk, a rejoin re-matches automatically, and there is one place to
  test.
- Against: touches about six reader sites that today take `_sourceDisplayNames` directly.

**C. Tile names only.** Add a registered name to `GraphicsTileNameCandidate` and leave everything else alone.
- For: tiny.
- Against: Guest lower thirds, the slate and multiview keep showing `Bill Davis | 1685 | Austin`, and Sources disagrees with
  air.
- Rejected: the owner asked for clean names on air, not on one graphic.

**Data source: online list only vs. registration (my call: registration first, online list merged in).**
- Using `Panelists` alone would drop a guest's name the moment their Mukana tab closes, so the plate would go amber
  mid-answer. That breaks anti-goal 4.
- `/api/all-hands` is the registration the owner named. It is one extra request every 60 s.

## 5. The design

### 5.1 What the operator sees and does

**Sources, Text flyout (`SourceLowerThirdFlyout`)**, for an input with a Mukana match and nothing typed:
- Name box: "Bill Davis". Under it, in muted text: "From Mukana · PIN 1685 (in Zoom name)" or "(linked)", and "Zoom name:
  Bill Davis | 1685 | Austin".
- The Secondary line mode "Source default" now reads **"Mukana location"**, and the preview shows "Austin". "Custom text"
  and "Hide secondary line" are unchanged and win.
- "Reset name to source default" puts back the Mukana name.
- New field **"Mukana PIN"**. It shows the matched PIN.
  - Typing a PIN and pressing Apply links that PIN to this input (`MukanaPanelistLinks.Link`). This is the same link as
    the hands panel's Link to…
  - Clearing a linked PIN unlinks it.
  - With no Zoom meeting id, the field is disabled and reads "Join the Zoom meeting to link panelists." (the existing
    refusal words).
  - With no Mukana server connected, the field is disabled and reads "Connect Mukana to use registered names."
- When the operator types a name, the caption reads "Typed in Sources (Mukana: Bill Davis)", so the registered name is
  still visible.

**Sources input row / overview:** the name shown is the on-air name. The row tooltip gives the origin line.

**Tile names People list:** a new origin text, "from Mukana" (`GraphicsOperateWords.OriginMukana`), next to the existing
"from Sources" and "from Zoom" (`GraphicsOperateWords.cs:19`). Fix name… starts from the on-air name.

**The switch:** "Use Mukana names on screen", on by default.
- Where: a toggle in the Mukana connection dialog (graphics rail Q&A DATA card, `GraphicsRailData.cs:350-378`).
- If phase A's Settings page has a Mukana or show section, the same toggle appears there.
- Control action: `mukana.names.set {enabled}`.
- When off, every input behaves as today, except the decoration strip (§5.2 step 3), which belongs to the on-air name
  rules and not to the switch.

**Status:** the Mukana status line in the DATA card gains " · names for N inputs" when the switch is on and N > 0.

### 5.2 Resolution rules (pure, `MukanaNames` + `OnAirNames`)

For each candidate input: every Zoom participant in `RoomParticipantsForInputs` (raw `participant.Name`), plus every local
video source in `TilesLocalVideoSources()` (with its derived device name).

1. **PIN link.**
   - If a link resolves to this input (`PanelistLinks.Resolve(roster, meetingId)`), that PIN is the input's PIN.
   - A linked PIN belongs only to its linked input. No other input can claim it from its name.
   - If an input has two links (it was linked twice), the lowest PIN wins and a warning is logged.
2. **PIN in the Zoom name** (Zoom participants only; local inputs match only by link).
   - Tokens are runs of ASCII digits `0-9`, optionally led by `#`, that are not touching another digit. Runs shorter
     than 3 digits are ignored.
   - A token counts only if it is a **registered PIN** (in the registration or the online list).
   - Exactly one distinct registered PIN means a match. Zero means no match. Two or more distinct registered PINs mean no
     match, logged as ambiguous.
   - Two inputs that carry the same PIN both match. This is the same person on two devices. Each still shows only its
     own text.
3. **On-air default name.**
   - Switch on and matched with a non-blank registered name: the registered name. Origin `mukana`.
   - Else, for a Zoom participant: `GraphicsTileNames.NameOnly(GraphicsTileNames.Clean(raw))`, which removes the `| PIN |
     Town` decoration (Q1). Origin `zoom`.
   - Else the raw derived name.
4. **On-air default secondary line.**
   - Switch on, matched, and the registered location is non-blank: the location.
   - Otherwise today's default: the Zoom title or role label for Guest rows, and nothing for Tile names (ruling 7 stands).
   - Nothing is ever parsed from the Zoom text as a location.
5. **Operator layer** (per field, unchanged storage).
   - A typed name beats the default name.
   - A stored secondary line (custom or hidden) beats the default line.
   - So "typed name + Mukana location" and "Mukana name + typed title" both happen when that is what was typed.

Registration lookup: `MukanaQuestionSource.Registry` (from `all-hands`) by PIN first, then `Panelists` (online) by PIN.
Whitespace is trimmed and control characters are removed (`GraphicsTileNames.Clean`). A registry name of "Unknown" counts
as blank, because MukanaAPI's own fallback (`src/server.ts:157`) writes `displayName || 'Unknown'`.

### 5.3 Behaviour in every case

| Case | Result |
|---|---|
| `Bill Davis \| 1685 \| Austin`, PIN 1685 registered as "Bill Davis", "Austin" | Name "Bill Davis", line "Austin", origin Mukana |
| Registered as "William Davis", "Austin, TX" | "William Davis" / "Austin, TX": the registration wins over the Zoom text |
| `J.J. Mc Kenna \| 1383 \| Santa Venetia, CA`, 1383 not registered | "J.J. Mc Kenna", no Mukana line (cleaned Zoom fallback) |
| `Bill Davis 1685` (no pipes), registered | Matched (a token needs no separators) |
| `1685` alone, registered | Matched: "Bill Davis" / "Austin" |
| `Ann 1383 Bee 4242`, both registered | Ambiguous: no match, cleaned fallback, one log line |
| `Room 12`, or `Bill \| 555-1234` (no registered token) | No match. The fallback strips after the first `\|` |
| Name with no PIN (a host) | Unchanged except the decoration strip. A host who is registered and carries a PIN is cleaned like anyone else |
| PIN linked to input X, input Y's name carries the same PIN | X gets the registration. Y falls back |
| Input linked to PIN 1685 but its name carries 4242 | The link wins: 1685 |
| Operator typed "Dr. Bill Davis" | "Dr. Bill Davis" plus the Mukana location unless a line was typed or hidden |
| Operator cleared the typed name | Back to the Mukana name. If the person is on air, it waits for Update |
| Guest renames in Zoom (adds or removes the PIN) | Re-resolved on the roster change. On air, it waits for Update |
| Guest leaves and rejoins (new participant id) | The PIN in the name re-matches at once. A link re-resolves through `TilesIdentityPolicy`. A typed name keyed by the old id is lost, as today |
| Mukana socket drops or polling fails | The last known registration and online list are kept (same endpoint). Names do not change |
| Operator presses Disconnect, or connects a different server | The registry is cleared. Names fall back to cleaned Zoom names. A drawn plate goes amber and waits for Update |
| Legacy hoka PHP feed connected | No registration (that feed has none in the app, and it is closed at show time). Cleaned fallback only |
| `all-hands` fails but `panelist` works | The online rows are used. Status shows nothing new; one log line per failure streak |
| Registry rows refresh with identical data | No change event, no re-resolve, no amber |
| The self view (`IsMe`) | Name resolved like anyone. It still never gets a Tile names plate (existing rule) |
| Switch off | Defaults are the cleaned Zoom name and today's line. Typed text is unchanged. On air, the change waits for Update |

### 5.4 On air: Update

No new rule. The resolved defaults flow through the existing projections:
- `GuestEntries` / `AirEntries` signatures change, so an on-air Guest row turns amber, and Update carries the new text
  with no entrance replay.
- Tile names candidates change, so a drawn plate takes a draft update (amber) and an armed plate that is not drawn
  updates directly through `whileUndrawn` (the existing rule).

The slate name in the source policy wire is not a graphic. It takes the new name at the next sync, as a typed rename does
today. Multiview labels follow the same way.

### 5.5 Data and contract changes

**MediaCore `MukanaApi`:**
- `RegistryRequest = {"type":"request","id":"cvp-registry","endpoint":"all-hands"}`.
- `ParseRegistry(string body)`: `{status:"success", data:{panelists:[{PanelName, PanelPIN, PanelLoc}]}}` becomes rows. It
  returns null when the body is not a success reply. Rows with no integer PIN are skipped.
- `ParseMessage`: a `response` for `all-hands` with rows becomes the new `MukanaApiMessageKind.Registry`. An empty or
  shapeless one stays `Ignored`, so the existing `MukanaApiProtocolTests.cs:162` case still holds.
- It reuses `MukanaPanelist(Pin, Name, Location, Online:false)`.

**MediaCore `MukanaQuestionSource`:**
- `Registry` (`IReadOnlyList<MukanaPanelist>`, empty until known).
- It is requested with `panelist` on the opening messages, then every 60 s on the socket. In polling mode it is read over
  REST `api/all-hands` every 60 s.
- It is cleared exactly where `Panelists` is cleared.
- `SetRegistry` raises `_changed` only on a real change (`SequenceEqual`).
- `TryRegistration(int pin, out MukanaPanelist row)`: the registry first, then the online list.

**WinUI:**
- `Services/MukanaNames.cs` (pure): `MukanaNameCandidate(SourceId, RawName, IsZoom)`; `MukanaNameMatch(SourceId, Pin, Name,
  Location, MukanaNameHow How)`; `enum MukanaNameHow { Linked, PinInName }`; `PinsInName(string)`; `Resolve(...)`.
- `Services/OnAirNames.cs` (pure): `DefaultName(...)`, `DefaultLine(...)`, `Origin(...)`. These are the §5.2 steps 3-5.
- `ViewModels/StudioViewModel.MukanaNames.cs` (strangler partial):
  - Holds `_mukanaNameMatches`.
  - Recomputes on roster change, on the Mukana `_changed` callback, on `PanelistLinks.Changed` and on a switch change.
    Recomputation is signature-gated.
  - On change: one `launch.log` line per input that gained, changed or lost a match (`mukana-names: zoom:<pid> -> PIN
    1685 (pin-in-name) "Bill Davis" / "Austin"`; `... lost PIN 1685`; `... ambiguous PINs 1383,4242`), then
    `ScheduleShowInputRefresh()` and the existing graphics refresh.
  - Exposes `DefaultSourceDisplayName(sourceId, raw)`, `DefaultSourceSecondaryLine(sourceId, derived)`,
    `SourceNameOrigin(sourceId)` and `EffectiveSourceDisplayNames` (operator over default, rebuilt with the matches).
- Readers switched to the effective layer:
  - `ResolveSourceDisplayName` (`StudioViewModel.cs:12008`).
  - `GraphicsSourceText` secondary (`StudioViewModel.GraphicsCommands.cs:16-18`).
  - `TileNameCandidates` (`StudioViewModel.GraphicsPlayout.cs:493-524`). Here `SourcesName` stays operator-only, the new
    `RegisteredName` is the Mukana name, and the title is the effective line.
  - The three `BuildMultiviewLayoutSources` / `BuildSourcePolicyWires` calls (`StudioViewModel.cs:5146, 9274, 14950`).
  - `ShowInputSlotViewModel.DerivedSourceName` / `DefaultSecondaryLine` through two new constructor delegates.
  - `GraphicsAutomationConfiguration` name (`StudioViewModel.GraphicsCommands.cs:27`): a non-capture name is the effective
    name when it differs from raw.
  - Writes (`SetSourceDisplayName`, `ApplySourceLowerThirdText`, persistence) still touch only the operator maps.
- **MediaCore `GraphicsTileNames`:**
  - `GraphicsTileNameCandidate` gains an optional `string? RegisteredName = null`.
  - `Pick` order: Sources (operator) → Registered (`origin "mukana"`, title = `SourcesTitle`) → Zoom `NameOnly`, with no
    title.
  - `NeedsSourcesName` candidates accept a registered name.
  - `GraphicsTilePerson.OriginText` maps `"mukana"` to `GraphicsOperateWords.OriginMukana = "from Mukana"`.

**Persistence:** `ProductionOutputPreferences.MukanaNamesEnabled` (`bool`, default `true`; absent means true). No migration.

**Control (`ControlActionRegistry.cs`, `control.manifest.json`, `control.fixtures.json`):**
- `mukana.names.set {enabled: bool}` replies `{message}`.
- `mukana.names.state` replies `{enabled, connected, registryCount, inputs:[{sourceId, slot, zoomName, name, title, origin:
  "typed"|"mukana"|"zoom", pin, how: "linked"|"pin-in-name"|null}]}`.
- Neither is a Program-changing id: an on-air change still waits for Update.
- The Mac generated manifest is regenerated by `npm run contract:generate`.

### 5.6 Migration and compatibility

- Shows saved with typed names keep them, and typed names win.
- A show where the operator had typed the cleaned name by hand ("Bill Davis") now gets the Mukana location under it, which
  is wanted.
- Nothing is rewritten on disk. With the switch off, the app behaves as before, except that Guest lower thirds,
  multiview and the slate show the cleaned Zoom name (the Q1 fallback). Tile names already did that.

### 5.7 Failure behaviour

- A registry read failure keeps the last list. One `launch.log` line starts the failure streak and one ends it. No
  operator-visible noise beyond the existing Mukana status line.
- A malformed registry row is skipped. A body over the 256 KB cap (`MukanaQuestionSource.cs:17, 20`) fails the read, which
  is logged, and the last list is kept.
- A failed link save shows the existing "Could not save the link." in the flyout and does not throw into XAML.
- An exception while resolving names is caught, logged (`mukana-names: resolve failed`), and keeps the previous matches.
  It never blanks names.

### 5.8 Docs to update in the same change

- `docs/reference/graphics-playout.md`:
  - the "Hands." paragraph near 2426 (Registry, `all-hands`, online vs registered);
  - "Smart tile names (P4)", the "Who gets a plate"/name source text (the Mukana origin);
  - a new subsection "Clean names from Mukana (#1425)" with the §5.2 rules and the Update note.
- `docs/reference/tiles-composed-source.md` "Links are per meeting" (~464): links also feed names, and the flyout's Mukana
  PIN field.
- `CLAUDE.md` graphics row: change "Sources then Zoom names" to "Sources, then Mukana registration (#1425), then cleaned
  Zoom names".
- `docs/BACKLOG.md`: the #1425 row status.

### 5.9 Mac

The Mac shell has no Mukana source, PIN links or Tile names resolver in C#. Mac gets nothing in this phase except the
regenerated control manifest: its two new ids are listed, and the Mac side does not implement them. Follow-up issue:
"Mac: Mukana source + clean names", opened when the Mac lane picks up Mukana.

## 6. Left to the builder

- Exact placement and styling of the origin caption and the PIN field in the flyout. Follow the existing flyout's 12 px
  muted notes.
- Whether the registry refresh shares the panelist timer or uses its own 60 s timer.
- The log line wording, within the shapes given.
- Which existing refresh method to call after a match change. Use the same one a typed rename triggers
  (`ScheduleShowInputRefresh` and its downstream).

## 7. Calls I made (not ruled by the owner)

1. Approach B: an in-memory default layer under the operator layer. Mukana values are never saved as typed names.
2. Registration source is `/api/all-hands` (the full registry), with the online `/api/panelist` merged in. The online list
   alone would drop names when a guest closes Mukana.
3. A PIN link beats a PIN in the name. A linked PIN belongs only to its linked input.
4. A PIN in the name counts only if it is a registered PIN, 3 or more ASCII digits, standalone. Two different registered
   PINs in one name mean no match.
5. No name-similarity guessing for names. That rule is for hands only.
6. Per-field precedence: a typed name and a typed or hidden secondary line each win separately.
7. A location is never parsed from Zoom text. It comes only from the registration.
8. A socket drop keeps the last registry. Disconnect or a new server clears it, and drawn plates wait for Update.
9. One global switch, "Use Mukana names on screen", on by default, in the Mukana dialog plus `mukana.names.set`. There is
   no per-input toggle: typing a name is the per-input override.
10. A "Mukana PIN" field in the Sources Text flyout to link an input whose Zoom name lacks the PIN. It reuses
    `MukanaPanelistLinks`.
11. Hosts and other non-guests get no special case. A registered host with a PIN is cleaned too, and the self view still
    gets no plate.
12. The legacy PHP feed gets no registration support (it is closed at show time).
13. The slate name and multiview labels take the clean name without Update (they are not graphics), like a typed rename
    today.
14. Mukana name "Unknown" (the server's placeholder) counts as no name.
15. No registry cache on disk across app restarts.
16. Mac: nothing this phase; a follow-up issue.

## 8. Questions only the owner can answer

1. **When there is no registration match, should on-air names still drop the `| PIN | Town` part of the Zoom name?**
   This happens with the feed disconnected, a guest who is not registered, or a typo in the PIN. Tile names already do
   this; Guest lower thirds, the slate and multiview would start doing it too.
   *Recommended: yes. Show only the part before the first `|`, with no location line.*
2. **Should a registered guest's location show on their Tile names plate?** That makes a two-line plate where today it is
   one line. Ruling 7 kept Zoom role labels off plates. This would be the registered location, not a role.
   *Recommended: yes, because this is the issue's "location line".*

## 9. Owner answers and approval (2026-12-12)

The owner approved this design and its plan on 2026-12-12 through the phase review page. Answers to §8:

1. No registration match: **yes, show the name only** (the part before the first `|`, no location) on Guest lower thirds, the slate and multiview, as Tile names already do.
2. **Yes, a registered guest's location shows as a second line on their Tile names plate.**
