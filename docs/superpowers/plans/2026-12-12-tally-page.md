# Panelist Tally Page Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Panelists open `https://tally.iamfatness.us/<show>/<PIN>` and the whole screen shows red (on Program), yellow (on Preview) or green (neither). The colour is fed from the core's composed Program and Preview frames, and the page shows a clear "unknown" state, never green, when it cannot be sure.

**Architecture:** The core gains revisions on its rendered-source attribution and a coalesced `program-tally-fact` stdout line, so the shell learns of a change about one frame after it happens instead of at the next 250 ms poll. The snapshot stays as the backstop. The Windows shell maps source ids to Mukana PINs locally (`PanelistPinDirectory`), reduces them to PIN lists (`PanelistTallyReducer`), and POSTs the full state on every change plus a 2 s heartbeat (`TallyPublisher`). A Cloudflare Worker in `services/tally/` has one Durable Object per show. It keeps the latest state and pushes each viewer's own PIN state over a WebSocket.

**Tech Stack:** C++ core (`native/`), .NET 9 WinUI shell plus the `CoreVideoPro.MediaCore` library, xUnit, GoogleTest (`corevideo-native-tests`), Cloudflare Workers plus Durable Objects (plain `.mjs`), vitest (root config), wrangler via `npx`.

**Spec:** `docs/superpowers/specs/2026-12-12-tally-page-design.md`

## Global Constraints

- Host `tally.iamfatness.us`, Worker name `corevideo-tally`, `workers_dev: false`, `preview_urls: false`. Never touch `corevideo.iamfatness.us` or the site repo.
- Deploying (`wrangler deploy`, `wrangler secret put`, creating the custom domain) needs the owner's explicit yes at execution time. Only Task 9 does it.
- States: `program`, `preview`, `clear`, `not-found`, `stale`, `off`, `no-meeting`, `no-core`, `no-show`, plus page-side `offline`. Only `program`, `preview` and `clear` use a tally colour. Colours: red `#D7191C`, yellow `#FFC20A` with black text, green `#1A9850`. Unknown states are dark grey with diagonal stripes.
- Page words: ON AIR / GET READY / OFF AIR / NOT FOUND / NO SIGNAL / TALLY OFF / WAITING. The small lines are exactly as in spec §5.1.
- Timings: heartbeat 2 s; DO stale alarm 5 s; page watchdog 6 s; publish retry backoff 0.25, 0.5, 1, 2, 2 s; page reconnect 0.5, 1, 2, 4, 5 s; polling fallback 1 s after two failed sockets; Studio warning after 10 s not "Sending".
- Latency target: 250 ms p95 from the core queuing the fact to the page changing colour.
- `<show>` is `[A-Za-z0-9_-]{1,64}`; PIN is `\d{1,8}`; candidate PINs found in names are 3-8 digit whole numbers; publish body at most 16 KB; rate limit 600 per 60 s per IP on `/api/state` and `/api/watch`.
- No names, Zoom ids or source ids are ever sent to the Worker. Only integer PINs.
- The tally key is stored with `DpapiSecretProtector` and has a redaction test (`SupportBundleExportTests` is the template).
- No new work on the render thread beyond comparing revisions; no new `coreMutex` holds.
- Owner-facing text is plain and from the operator's side; status values are measured (`docs/reference/honest-reporting.md`).
- Windows only in the shell. The Mac publisher is a follow-up issue.
- Commit trailer: `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.

## Review Focus

1. **Preview list goes empty when the Studio Preview monitor is not rendering** (window minimised, other page). People on Preview must still read yellow. Task 3 pins it with `PreviewTallySurvivesHiddenPreviewMonitor`.
2. **A late snapshot arrives after a newer fact.** Tally must not flip back. Task 4 pins it with `OlderSnapshotRevisionNeverOverridesNewerFact`.
3. **Core respawn resets revisions to 0.** The new core's lists must be accepted, not ignored as "older". Task 4 pins it with `NewCoreEpochResetsRevisionGate`.
4. **The phone sleeps or switches app and comes back.** It must re-request the wake lock and show NO SIGNAL until a fresh message, never the last colour. Task 2 pins it with the page-logic test `watchdogShowsOfflineAfterSixSecondsWithoutMessage` and `resumeClearsColourUntilFreshMessage`.
5. **A PIN that appears inside a longer number** ("16850") or as a year ("Dana 2024"). There must be no false match for 1685, and a 4-digit year becoming a candidate PIN is harmless. Task 5 pins it with `PinMatchesWholeNumbersOnly`.

---

### Task 1: Worker tally state logic (pure)

**Files:**
- Create: `services/tally/lib/tallyState.mjs`
- Test: `services/tally/lib/tallyState.test.mjs`

**Interfaces:**
- Produces:
  - `validatePublish(body: unknown): {ok:true, value} | {ok:false, status:400|413, error:string}`. Requires `v===1`, a `session` string up to 64 characters, an integer `seq` of 0 or more, `status` in `live|no-core|no-meeting|off`, and `program`/`preview`/`known` as arrays of up to 512 integers each in 0..99999999.
  - `acceptPublish(current: ShowState|null, incoming): {accept:boolean, status:200|409, next:ShowState}`. The newest session wins, an older session gets 409, and an older `seq` in the same session gets `accept:false, status:200`.
  - `stateForPin(show: ShowState|null, pin: number, nowMs: number, staleAfterMs=5000): {state:string, ageMs:number}`.
  - `ShowState = {session, seq, status, program:Set<number>, preview:Set<number>, known:Set<number>, receivedAtMs}`.

- [ ] **Step 1: Write the failing tests**

```js
test("program wins over preview", () => { /* program:[1685], preview:[1685] -> stateForPin(...,1685).state === "program" */ });
test("known but on neither is clear", () => { /* known:[2201] -> "clear" */ });
test("unknown pin is not-found", () => { /* -> "not-found" */ });
test("no publish yet is no-show", () => { expect(stateForPin(null, 1685, 0).state).toBe("no-show"); });
test("older than 5 s is stale even if last was program", () => { /* receivedAtMs 0, now 5001 -> "stale" */ });
test("status off/no-meeting/no-core pass through", () => { /* each status -> same state string */ });
test("newer session supersedes; older session gets 409", () => {});
test("older seq in same session ignored with 200", () => {});
test("rejects non-integer pins, >512 entries, bad status", () => {});
```

- [ ] **Step 2: Run and see them fail.** `npx vitest run services/tally/lib/tallyState.test.mjs`. Expected: FAIL (module missing).
- [ ] **Step 3: Implement the three functions in `tallyState.mjs`.**
- [ ] **Step 4: Run and see them pass.** Same command. Expected: PASS.
- [ ] **Step 5: Commit.** `git add services/tally/lib && git commit -m "feat(tally): pure tally state for the panelist page worker (#1426)"`

### Task 2: Worker, Durable Object, page, config

**Files:**
- Create: `services/tally/worker.mjs` (router plus `export class TallyShow`)
- Create: `services/tally/public/index.html` (one file: inline CSS/JS, no external scripts), `services/tally/public/manifest.webmanifest`
- Create: `services/tally/lib/pageLogic.mjs` (pure page state machine, imported by `index.html` as a module and by tests)
- Create: `services/tally/wrangler.jsonc`, `services/tally/README.md`
- Test: `services/tally/worker.test.mjs`, `services/tally/lib/pageLogic.test.mjs`

**Interfaces:**
- Consumes: Task 1 functions.
- Produces:
  - The HTTP contract in spec §5.6 and §5.7.
  - Socket message `{"state":string,"ageMs":number}`.
  - `pageLogic.mjs`: `createPageState()`, `onMessage(s, msg, nowMs)`, `onTick(s, nowMs)` (watchdog 6000 ms), `onResume(s)`, `render(s) -> {state, word, line, colourClass}`, and `reconnectDelayMs(attempt) -> 500|1000|2000|4000|5000`.

- [ ] **Step 1: Write failing tests.**
  - `worker.test.mjs` calls the default export `fetch` with fake `env` (a stub `SHOWS` namespace whose `get()` returns a `TallyShow` built on a fake `state` with in-memory storage, a fake `acceptWebSocket`, and `setAlarm`). It covers:
    - `publishWithoutKeysConfiguredIs500`
    - `publishWithWrongKeyIs401`
    - `publishOver16KbIs413`
    - `badShowNameIs404`
    - `stateEndpointReturnsOwnPinOnly` (the response JSON has exactly the keys `state` and `ageMs`)
    - `publishPushesEachSocketItsOwnPin` (two fake sockets with attachments 1685 and 2201 get `program` and `clear`)
    - `alarmTurnsStateStaleAndPushes`
    - `storageWrittenOnlyOnChange` (two identical heartbeats cause one `storage.put`)
  - `pageLogic.test.mjs` covers:
    - `watchdogShowsOfflineAfterSixSecondsWithoutMessage`
    - `resumeClearsColourUntilFreshMessage`
    - `unknownStatesNeverUseTallyColour` (for each of the seven non-tally states, `colourClass` is `"unknown"`)
    - `wordsMatchSpec` (ON AIR / GET READY / OFF AIR …)
    - `reconnectBackoffSequence`
- [ ] **Step 2: Run and see them fail.** `npx vitest run services/tally`. Expected: FAIL.
- [ ] **Step 3: Implement `worker.mjs`.**
  - The router validates `<show>` and the PIN.
  - Publish compares `Authorization: Bearer` against `env.PUBLISH_KEYS.split(",")` using a constant-time compare.
  - `idFromName(show)` → the DO.
  - The DO uses `ctx.acceptWebSocket(ws)` with `serializeAttachment({pin})`, `ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping","pong"))`, an alarm 5000 ms after each accepted publish, and an in-memory state that is lazily loaded from `ctx.storage`.
  - Static pages are served through `env.ASSETS`.
- [ ] **Step 4: Implement `index.html` and the manifest** per spec §5.1:
  - wake lock with re-request on `visibilitychange`, plus a banner when refused
  - Fullscreen API on tap
  - `navigator.vibrate(200)` on entering `program`
  - the number pad at `/<show>`, with `localStorage` wrapped in try/catch
  - WebSocket with the polling fallback after two failures
- [ ] **Step 5: Write `wrangler.jsonc`** per spec §5.7: route `tally.iamfatness.us` custom domain, the `SHOWS` DO with `migrations: [{tag:"v1", new_sqlite_classes:["TallyShow"]}]`, assets `./public` with binding `ASSETS` and `run_worker_first: true`, a `ratelimits` binding `RATE_LIMITER` with `simple: {limit:600, period:60}`, `observability.enabled: true`, `compatibility_date: "2026-12-01"`, and a comment naming the secret `PUBLISH_KEYS`. Write `README.md` (API, states, deploy steps, secrets, cost note).
- [ ] **Step 6: Run tests and a dry-run build.** `npx vitest run services/tally`, then from `services/tally`: `npx wrangler deploy --dry-run --outdir ../../artifacts/tally-dry`. Expected: PASS, and the dry run prints the bindings `SHOWS`, `ASSETS` and `RATE_LIMITER` with no upload.
- [ ] **Step 7: Local smoke.** From `services/tally`: `npx wrangler dev --local`. Then `curl -X POST localhost:8787/officehours/api/publish` with a dev key from `.dev.vars` (git-ignored). Open `localhost:8787/officehours/1685` in a browser and check the colour flips on the next publish.
- [ ] **Step 8: Commit.** `git add services/tally && git commit -m "feat(tally): Cloudflare worker, per-show durable object and full-screen page (#1426)"`

### Task 3: Core revisions and `program-tally-fact`

**Files:**
- Modify: `native/src/core/RenderedProgramSources.h` (add `uint64_t revision_` and `revision()`; bump in the `changed` branch of `publish` and in `invalidate`; add `std::vector<std::string> distinctSourceIds() const`)
- Modify: `native/src/core/CoreStateCapture.cpp:758-769, 824-830` (publish `revision` in `programFrame` and `previewFrame`), `native/src/core/CoreStateCapture.h`
- Modify: `native/src/core/MediaCore.h`, `native/src/core/MediaCore.cpp` (after `renderedProgramSources_.publish` at about `:6639-6654` and `renderedPreviewSources_.publish` at about `:6821` / `MediaCoreMonitors.cpp:63`: when either revision differs from the last emitted pair, store one pending `program-tally-fact`, latest wins, and drain it on the same stdout path that carries `zoom-roster-fact`)
- Modify: `contracts/observation.schema.json` (`previewFrame.typed` from `omit` to `include`). Regenerate `native-shell/CoreVideoPro.MediaCore/Services/CoreObservationModel.g.cs` with `node contracts/observation.mjs`.
- Test: `native/tests/RenderedPreviewSourcesTest.cpp`, `native/tests/MediaCoreCommandTest.cpp`

**Interfaces:**
- Produces: the stdout line `{"type":"program-tally-fact","coreEpoch":string,"program":{"revision":n,"sceneId":s,"sources":[sourceId…]},"preview":{…}}`, and `revision` on both snapshot frame nodes.

- [ ] **Step 1: Write failing tests.**
  - `RenderedProgramSources.RevisionMovesOnlyOnBindingChange`: publishing the same plan twice leaves the revision unchanged; a changed `participantId` bumps it by 1; `invalidate` bumps it.
  - `MediaCoreCommand.TallyFactFollowsTheHeldCutNotTheLoadedScene`: reuse the cold-hold fixture from `AHeldTakeListsExactlyItsColdSourcesUntilTheCut`. During the hold, the fact's `program.sources` are the outgoing scene's. After the release, exactly one new fact carries the incoming sources.
  - `MediaCoreCommand.TallyFactListsTilesMembersAndBoundSpeaker`: a Tiles wall with 2 members plus a follow-speaker route gives all three `zoom:` ids in `program.sources`.
  - `MediaCoreCommand.NoTallyFactWhenBindingsUnchanged`: 60 ticks with no change produce zero facts after the first.
  - `MediaCoreCommand.PreviewTallySurvivesHiddenPreviewMonitor`: with a Preview scene set and no Preview monitor surface attached, `previewFrame.videoSources` and the fact's `preview.sources` are non-empty. If this fails, publish the Preview plan's sources from the plan build regardless of the monitor (spec §6).
- [ ] **Step 2: Build and run, and see them fail.** `npm run test:native-media-core` (builds `corevideo-native-tests` with `--config Release`), or directly `native/build-dev/corevideo-native-tests.exe --gtest_filter=*Tally*:*RevisionMoves*`. Expected: FAIL.
- [ ] **Step 3: Implement** as listed under Files. Keep the render-thread cost to a revision compare. Build the string list only when a revision has moved.
- [ ] **Step 4: Run.** Same command, plus `npm run contract:check`. Expected: PASS. Check the binary size against the Release size (CLAUDE.md) before trusting any timing.
- [ ] **Step 5: Commit.** `git commit -m "feat(core): rendered-source revisions and program-tally-fact for panelist tally (#1426)"`

### Task 4: Shell intake of the fact and the frames

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/NativeMediaCoreProtocol.cs:156-178` (add `Revision` to `NativeMediaCoreProgramFrame`, add `NativeMediaCorePreviewFrame { string? SceneId; long Revision; IReadOnlyList<NativeMediaCoreRenderedVideoSource>? VideoSources }`, add `PreviewFrame` to the snapshot)
- Modify: the mapper that fills `ProgramFrame` (`NativeMediaCoreStateMapper`) to fill `PreviewFrame` and `Revision`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/CoreProtocolParser.cs` (add `TryParseProgramTallyFact`), and `MediaCoreSupervisor.cs:1364` (raise `event Action<ProgramTallyFact>? ProgramTallyFactReceived` before the roster-fact check; return after raising)
- Create: `native-shell/CoreVideoPro.MediaCore/Services/ProgramTallyInput.cs`
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/ProgramTallyInputTests.cs`, `NativeMediaCoreStateMapperTests.cs`

**Interfaces:**
- Produces:
  - `public sealed record ProgramTallyFact(string CoreEpoch, TallyBus Program, TallyBus Preview)`
  - `public sealed record TallyBus(long Revision, string? SceneId, IReadOnlyList<string> Sources)`
  - `public sealed class ProgramTallyInput`, which is thread-safe:
    - `bool OfferFact(ProgramTallyFact f)`
    - `bool OfferSnapshot(string coreEpoch, NativeMediaCoreStateSnapshot s)`
    - `(IReadOnlySet<string> Program, IReadOnlySet<string> Preview) Current`
    - `event Action? Changed`
    - `void Reset()` (on core stop)

- [ ] **Step 1: Write failing tests.**
  - `ParsesProgramTallyFact`. `IgnoresLinesWithIdOrWrongType`, the same guard as the roster fact. `MapperFillsPreviewFrameAndRevision`.
  - `OlderSnapshotRevisionNeverOverridesNewerFact`: a fact at rev 5, then a snapshot at rev 4, leaves `Current` at rev 5's sources.
  - `NewCoreEpochResetsRevisionGate`: rev 9 on epoch A, then rev 1 on epoch B, is accepted.
  - `ChangedFiresOnlyWhenSetsDiffer`.
- [ ] **Step 2: Run and see them fail.** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests/CoreVideoPro.MediaCore.Tests.csproj --filter "FullyQualifiedName~ProgramTally|FullyQualifiedName~NativeMediaCoreStateMapperTests"`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run.** Same command. Expected: PASS.
- [ ] **Step 5: Commit.** `git commit -m "feat(shell): take program-tally-fact and preview frame into a revision-gated tally input (#1426)"`

### Task 5: PIN directory and tally reducer

**Files:**
- Create (or consume, if phase B already merged a PIN resolver; see spec §6): `native-shell/CoreVideoPro.WinUI/Services/PanelistPinDirectory.cs`
- Create: `native-shell/CoreVideoPro.WinUI/Services/PanelistTallyReducer.cs`
- Modify: `native-shell/CoreVideoPro.WinUI/Services/MukanaHandsMatcher.cs`: make `ContainsWholeNumber` `internal static` so it can be reused, not copied.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/PanelistPinDirectoryTests.cs`, `PanelistTallyReducerTests.cs`

**Interfaces:**
- Consumes: `ProgramTallyInput.Current` (Task 4); `MukanaPanelist(int Pin, …)`; `PanelistLinks.Resolve(...)` → `IReadOnlyDictionary<int,string>`.
- Produces:
  - `public sealed record PinPerson(string SourceId, string Name)`
  - `public static PanelistPinDirectory Build(IReadOnlyList<PinPerson> zoomPeople, IReadOnlyList<PinPerson> localInputs, IReadOnlyList<int> mukanaPins, IReadOnlyDictionary<int,string> links)`
  - `IReadOnlyDictionary<int, IReadOnlySet<string>> SourcesByPin`, and `IReadOnlyList<PinPerson> PeopleFor(int pin)` (for the settings table)
  - `public sealed record TallyLists(IReadOnlyList<int> Program, IReadOnlyList<int> Preview, IReadOnlyList<int> Known)`. Lists are sorted, so equality is structural.
  - `public static TallyLists PanelistTallyReducer.Reduce(PanelistPinDirectory d, IReadOnlySet<string> program, IReadOnlySet<string> preview)`

- [ ] **Step 1: Write failing tests.**
  - `PinMatchesWholeNumbersOnly`: "Dana 1685" matches 1685; "Lee 16850" does not; "Dana 2024" yields candidate 2024 but not 1685.
  - `TwoDevicesOnePinBothCount`: "Dana 1685" and "Dana phone 1685" both map. Reduce with only the phone on Program gives Program `[1685]`.
  - `LinkedLocalInputGetsPin`: link 1685 → `capture:cam-1`.
  - `UnlinkedLocalInputGetsNoPin`.
  - `MukanaPinWithNoParticipantIsNotKnown`: a Mukana PIN with no matching source is absent from `Known`, so the page reads `not-found`. `PeopleFor(pin)` is empty, so Settings shows "Not in meeting".
  - `ProgramWinsOverPreview`.
  - `CandidatePinsAre3To8Digits`: "Room 12" yields none; "123456789" yields none.
- [ ] **Step 2: Run and see them fail.** `dotnet test native-shell/CoreVideoPro.WinUI.Tests/CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --filter "FullyQualifiedName~PanelistPin|FullyQualifiedName~PanelistTally"`. Expected: FAIL.
- [ ] **Step 3: Implement.** Both are pure, with no UI types.
- [ ] **Step 4: Run.** Same command. Expected: PASS. Also run `--filter MukanaHandsMatcherTests`; it must stay green.
- [ ] **Step 5: Commit.** `git commit -m "feat(shell): panelist PIN directory and tally reducer (#1426)"`

### Task 6: Tally publisher

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/TallyPublisher.cs`
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/TallyPublisherTests.cs`

**Interfaces:**
- Consumes: `TallyLists` shape. Declare it in MediaCore, or pass primitives: `Publish(string status, IReadOnlyList<int> program, IReadOnlyList<int> preview, IReadOnlyList<int> known)`.
- Produces:
  - `public sealed class TallyPublisher : IDisposable`, with `TallyPublisher(HttpMessageHandler handler, TimeProvider time)` for tests and a production constructor.
  - `void Configure(Uri baseUri, string show, string key)`, where `baseUri` defaults to `https://tally.iamfatness.us/`.
  - `void Publish(...)`, which is latest-wins and non-blocking.
  - `Task StopAsync(bool sendOff)`.
  - `TallyPublisherStatus Status`: `{Kind: Off|Sending|Unreachable|KeyRejected|TakenOver|Misconfigured, Viewers:int?, LastSentUtc:DateTimeOffset?, TakenOverAtUtc}`.
  - `event Action? StatusChanged`.

- [ ] **Step 1: Write failing tests** with a fake handler and `FakeTimeProvider`:
  - `PostsFullStateWithBearerAndIncrementingSeq`: checks the body has `v=1`, a stable `session`, and `seq` 1, 2, …
  - `HeartbeatEveryTwoSeconds`.
  - `OnlyLatestStateIsSentAfterSlowRequest`: states A, B and C are offered while A is in flight; the next body is C.
  - `401StopsUntilReconfigured`.
  - `409SetsTakenOverAndStops`.
  - `5xxRetriesWithBackoff250_500_1000_2000_2000`.
  - `400DoesNotRetrySameBody`.
  - `StopWithSendOffPostsStatusOff`.
  - `ViewersFromReplySurfaceInStatus`.
- [ ] **Step 2: Run and see them fail.** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests/CoreVideoPro.MediaCore.Tests.csproj --filter FullyQualifiedName~TallyPublisher`. Expected: FAIL.
- [ ] **Step 3: Implement.** Use one `HttpClient` with keep-alive and an 8 s timeout, and one background loop. A `Channel` of capacity 1 with `DropOldest` holds the latest state.
- [ ] **Step 4: Run.** Same command. Expected: PASS.
- [ ] **Step 5: Commit.** `git commit -m "feat(shell): latest-wins HTTPS tally publisher with heartbeat (#1426)"`

### Task 7: Settings, preferences, control surface, Studio warning, wiring

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/PanelistTallyService.cs`. It owns the directory rebuild on the UI thread (roster, Mukana panelists, links) and subscribes to `ProgramTallyInput.Changed` off the UI thread. It runs `Reduce`, then `TallyPublisher.Publish` when the lists change. It maps core stopped to `no-core` and not in a meeting to `no-meeting`. It writes one `launch.log` line per status change.
- Modify: the preferences store (follow `ProductionOutputPreferencesStore.cs`): add `TallyEnabled` (false), `TallyShowName` (""), `TallyKey` (a DPAPI field via the existing protector delegates). If the store has a version, bump it.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/ProductionSettingsWindow.xaml` (+ `.xaml.cs` / its view model): add a Tally menu button and panel per spec §5.2 (toggle, Show name, Tally key, panelist link + Copy, status line, matched panelists table).
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs` (next to `multiview.showTally.set` at `:370`): add `tally.enabled.set`. Modify `ControlState.cs`: add the `tally` node. Update `contracts/control.manifest.json` and `contracts/control.fixtures.json`, and `StudioControlSurface.cs` dispatch.
- Modify: the Studio warning surface. It is the same status surface the Mukana question source uses for its status (`MukanaQuestionSource.Status`); find its binding in `StudioViewModel`.
- Modify: the wiring in `MainWindow.xaml.cs` / `StudioViewModel` construction. Create the service, connect `MediaCoreSupervisor.ProgramTallyFactReceived` and `SnapshotChanged` to `ProgramTallyInput`, and call `StopAsync(sendOff:true)` on clean app exit, bounded to 1 s.
- Docs: `docs/reference/panelist-tally.md` (new), a `CLAUDE.md` reference-table row, a `docs/reference/production-endpoints.md` row, a `docs/reference/take-tracing.md` line, and the `docs/BACKLOG.md` #1426 row plus follow-up rows (Mac publisher, Companion tally).
- Test: `native-shell/CoreVideoPro.WinUI.Tests/PanelistTallyServiceTests.cs`, `TallyPreferencesTests.cs`, `SupportBundleExportTests.cs` (add the redaction case)

**Interfaces:**
- Consumes: Tasks 4 to 6.
- Produces: control state `tally: {enabled, status, viewers, lastSentAgeMs, program, preview, known}`, and the action `tally.enabled.set [bool]`.

- [ ] **Step 1: Write failing tests.**
  - `ServicePublishesOnFactWithinOneDispatch`.
  - `ServiceSendsNoCoreWhenCoreStops`.
  - `ServiceSendsNoMeetingWhenLeftMeeting`.
  - `DisabledSendsOffOnceThenNothing`.
  - `ShowNameDefaultsFromQuestionsIamfatnessPath`: `https://questions.iamfatness.us/officehours/` gives "officehours"; any other host gives "".
  - `TallyKeyRoundTripsEncryptedAndNeverPlaintextOnDisk`.
  - `SupportBundleRedactsTallyKey`.
  - `StudioWarningAfterTenSecondsNotSending`.
- [ ] **Step 2: Run and see them fail.** The WinUI test command from Task 5 with `--filter "FullyQualifiedName~PanelistTallyService|FullyQualifiedName~TallyPreferences|FullyQualifiedName~SupportBundleExport"`. Expected: FAIL.
- [ ] **Step 3: Implement** the service, preferences, settings UI (read `docs/reference/winui-crash-class-0xc000027b.md` first: the bound table must be updated on the UI thread only), the control action and state, the warning and the wiring. Write the docs.
- [ ] **Step 4: Run.**
  - `npm run contract:check`
  - the WinUI filter above
  - `npm run test:native-shell`
  - `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64`

  Expected: all PASS, and the build has 0 errors.
- [ ] **Step 5: Accessibility scan of the new Tally panel** (memory: run a11y scans on UI), using the repo's existing settings-window a11y probe if present, or the UIA name check every control needs.
- [ ] **Step 6: Commit.** `git commit -m "feat(shell): panelist tally settings, control surface and Studio warning (#1426)"`

### Task 8: Headless end-to-end and latency check (local only, no deploy)

**Files:**
- Create: `scripts/probe-tally.mjs`. It runs `wrangler dev --local` for `services/tally` and opens a WebSocket watcher for each given PIN. It records the arrival time of each state change and parses `launch.log` lines `tally: fact received rev=N at=<QPC-ms>`, which come from the same PC and clock. It prints the p50, p95 and max of fact-to-push.
- Modify: `PanelistTallyService` to log the fact receipt time on each published change (one line per change).

- [ ] **Step 1: Run the app in an isolated profile** (`COREVIDEO_APP_DATA_DIR`) with the fake Zoom engine (CLAUDE.md "Synthetic meeting setup"). Rename two fake participants "Dana 1685" and "Lee 2201". Set the tally base URL to `http://127.0.0.1:8787/` with `COREVIDEO_TALLY_BASE_URL`; add that override to `TallyPublisher`'s production constructor and document it in `panelist-tally.md`. Turn tally on with `tally.enabled.set true` on `127.0.0.1:8011`.
- [ ] **Step 2: Drive 40 Takes through the control API** alternating the two people between Program and Preview, including 5 Takes to a cold clip scene (cold hold), and 5 Takes into a Tiles scene.
- [ ] **Step 3: Check.**
  - Every Take produced the right colour sequence for both PINs.
  - During each cold hold the incoming PIN stayed `preview` until the release.
  - p95 fact-to-push is at most 250 ms.
  - Killing the core gives `no-core` within one publish.
  - Killing the app gives `stale` within 5 s.

  Record the results in `docs/reference/panelist-tally.md` with the hardware and the run time, measured only.
- [ ] **Step 4: Commit.** `git commit -m "test(tally): headless end-to-end and latency probe (#1426)"`

### Task 9: GATED: deploy to Cloudflare (needs the owner's explicit yes at execution time)

Do not start this task until the owner says yes in this session. Approval of the plan does not count.

- [ ] **Step 1: Ask the owner.** Say "Deploy corevideo-tally to tally.iamfatness.us and set the publish key now?" and wait.
- [ ] **Step 2: Deploy.** From `services/tally`:
  - `npx wrangler whoami` (confirm the account that holds the `iamfatness.us` zone and `mukana-questions`)
  - `npx wrangler deploy` (creates the custom domain DNS record)
  - `npx wrangler secret put PUBLISH_KEYS` (a fresh random key; give it to the owner out of band, never commit it)
- [ ] **Step 3: Live check.**
  - `curl -i https://tally.iamfatness.us/` returns 200.
  - `curl -i -X POST https://tally.iamfatness.us/test-1426/api/publish` with no key returns 401.
  - Publish once with the key, then `curl https://tally.iamfatness.us/test-1426/api/state?pin=1685` returns the published state.
  - Open `https://tally.iamfatness.us/test-1426/1685` on a phone and watch it flip.
  - Confirm `https://corevideo.iamfatness.us/oauth/start` still answers as before (the broker is untouched).
- [ ] **Step 4: Record** the deploy version id and date in `services/tally/README.md`, then commit: `git commit -m "docs(tally): record first deploy (#1426)"`

### Task 10: PR

- [ ] **Step 1:** Open the follow-up issues "Mac panelist tally publisher" and "Companion per-PIN tally feedback" (label `backlog`), and link them in `docs/BACKLOG.md`.
- [ ] **Step 2:** `npm run test:gate` (or, at minimum, `npm run contract:check && npm run test:unit && npm run test:native-media-core && npm run test:native-shell`). Expected: all PASS.
- [ ] **Step 3:** Push the branch and open the PR "Panelist tally page at tally.iamfatness.us (#1426)". The body lists what was measured in Task 8, whether Task 9 ran, and the owner questions still open. It ends with the generated-with line from the session attribution.
