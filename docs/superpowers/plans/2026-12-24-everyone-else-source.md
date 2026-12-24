# Everyone else (unrouted active speaker, isolated floor audio) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A new Show Input, "Everyone else", that shows whichever unrouted participant is talking and carries every unrouted voice, summed, on one A1 strip. Every voice reaches Program exactly once. Active Speaker also follows unrouted talkers through it.

**Architecture:**
- **Audio.** The engine's existing `audience_audio` target already receives every one-way frame that no isolate target claims. A pure `AudienceMix` sums overlapping talkers before the ring and drops kept-off users. It also writes paired fade markers whenever a voice moves between the floor and an isolate target. The core's steady feed lines the two strips up on those markers, so the move is sequential and never overlaps.
- **Video.** A core `EveryoneElseDirector` is a second speaker director built on `ZoomActiveSpeakerDirector`. Its candidates are inverted: unrouted, eligible participants. It marks a talker pending and promotes them only on their first fresh frame. The core reports `floor` state. The shell spine then subscribes the current and pending people's video, re-syncing at once on a floor change.
- **Binding.** Route mode `everyone-else`, the Tiles member `zoom-floor`, the wall kind `zoom-floor` and the ISO source `zoom-floor` all bind the floor's current person. Active Speaker adds the floor's candidates when the input exists, and treats an unrouted person as presentable only while the floor shows them.

**Tech Stack:**
- C++20 media core (`native/`), Zoom engine (`native/zoom-engine/engine/`, Meeting SDK 7.1.5, Windows) and the fake engine.
- Vendored gtest (`corevideo-native-tests`).
- WinUI 3 / .NET 9 shell, xUnit (MediaCore, WinUI and Control test projects), and the Node contract generator.

**Spec:** `docs/superpowers/specs/2026-12-24-everyone-else-source-design.md` (owner rulings R1-R7, 2026-12-24). Recon on `96241516a` (spec commit on `113cb3d31`).

## Recon findings that shape the plan

- **The audience target exists but is never used.**
  - `ZoomEngineSubscribeCommand::audienceAudio` (`ZoomEngineClient.h:44`) is written by `ZoomEngineClient.cpp:214,225` and parsed by `main.cpp:1658-1666`.
  - `ZoomEngineRuntime.cpp:629-636` never sets it. `ingestAudioEventLocked` (`:2331-2391`) accepts only the `participant-audio-`, `meeting-audio-` and `screen-share-audio-` prefixes.
  - `EngineAudio::onOneWayAudioRawDataReceived` (`engine-audio.cpp:255-284`) writes each talker's frame into the audience ring separately. That is the R4 gap.
- **Ring slot.** `ShmAudioRingSlot` (`native/zoom-engine/shared/engine-ipc.h:107-114`) is int16 PCM with an unused `uint16_t reserved`. The core reads it in `readZoomEnginePcmAudioRing` (`ZoomEngineClient.h:216`).
- **Mixer feed.** Every Zoom stream goes through `steadyAudioFrameFeed` (`native/src/modules/AudioDsp.h:730-830`). It primes at `kZoomAudioPrimeTicks`, keeps a two-tick reserve, applies a 5 ms resume fade-in, and keeps one FIFO per source. Two strips line up only if the feed aligns them. Nothing does that today.
- **Director.** `ZoomActiveSpeakerDirector.h` has the timing, #1387 hold, exclusion, freshness gate and `isSource` filter. `fillVacancy` promotes without a fresh frame, and the floor must never do that. `ZoomEngineRuntimeState` owns one director (`ZoomEngineState.h:195`). It feeds freshness from `refreshSpeakerFrameReadiness` (`ZoomEngineState.cpp:365-376`) and gets sources and exclusions from the spine (`ZoomEngineRuntime.cpp:516-536`). `speakerControl` actions are generation-scoped (`ZoomEngineState.cpp:248-282`).
- **Name collisions.** "floor" is already taken in the core: `core/SpeakerFloor.h` (the person-slot ledger) and `ZoomEngineRuntimeState::floorParticipants()` (the roster). The new C++ type is therefore `EveryoneElseDirector`. Spec wire names keep "floor": the `floor` state node, the `zoom-floor` strip, the `floor` purpose and `floor-audio`.
- **`zoom:` means "participant".**
  - The shell parses every `zoom:<x>` as a participant id: `StudioControlSurface.AssignInput` (`:1255-1259`), `ZoomSourceSetPolicy.BareZoomId`, and Tiles members.
  - The core does the same: `normalizeIsoSourceId` (`MediaCore.cpp:3370-3376`) turns any id without a colon into `zoom:<id>`, and the Tiles slot strip is at `:5912`.
  - Precedents use bare ids: `zoom-share` and `zoom-feed` (`ShowInputRosterService.cs:73,81`). See ruling C1.
- **Show Input precedents.** `ShowInputKind.ZoomScreenShare` (#1460) and `ZoomFeed` (#1538) are the patterns. See `ShowInputModels.cs:3-25,125-161`, `ShowInputRosterService.cs:37,73-108,454,646,676,1001,1033`, `ShowInputRosterStore.cs:125,164` and `ShowInputSlotViewModel.cs:276-333,447,582`. Their tests are `native-shell/CoreVideoPro.WinUI.Tests/ZoomScreenShareInputTests.cs` and `ZoomFeedInputTests.cs`.
- **Fixed strips.**
  - `AddFixedAudioRoutingSources` and `BuildAssignedAudioSources` (`StudioViewModel.cs:4617-4762`), with the seeders at `:9405-9430`.
  - `MixerChannelSetPolicy` (`MediaCore/Services/MixerChannelSetPolicy.cs`) lists the non-participant channels.
  - The fader law drops a source that has no strip and no sends.
- **Spine cadence.** `MediaCoreBridgeService.StartSpineSync` runs a 500 ms `Timer` (`:691-714`). `SpineSyncLoopAsync` skips a tick while one is in flight (`:824-862`). There is no "sync now" path.
- **EngineHost refresh.** `EngineHostSpineRefresh.Build` (`MediaCore/Services/EngineHostSpineRefresh.cs:43-73`) rebuilds the payload from a stale `BuildInput`. Floor state must come from the current `RawCaptureSnapshot`, not from the intent.
- **There is no 11-input refusal today.** An 11th Zoom input is accepted and is loudly over budget (`ZoomMediaSpinePayloadBuilder.cs:145-153`). See ruling C3.

## Spec conflicts and gaps ruled here

- **C1 Source id.** The spec gives `zoom:floor` (5.1). This plan uses **`zoom-floor`** for the Show Input source id, the Tiles member id, the wall kind, the ISO source id and the A1 strip id, matching `zoom-share` and `zoom-feed`. Every listed parser treats `zoom:` as "participant <id>". Choosing the source id is a builder detail, not an owner ruling.
- **C2 The pending feed.** The floor counts as one of the 10 feeds (R2). During a switch it holds two subscriptions: the current person, held on air per R5, and the pending one. The pending subscription is **transient**: at most one, ended by promotion or by the pending timeout, never counted against the budget, and never displacing another input. Task 1 confirms that the SDK accepts an 11th concurrent subscription. If it refuses, the floor reserves two budget entries and the operator sees 8 + 2. That is a stop-and-report point for the owner.
- **C3 The 10-feed refusal.** "Exactly like an 11th Zoom participant input" has no existing behaviour to copy. Adding Everyone else is refused when 10 in-show `ZoomParticipant` inputs already exist. The status reads `All 10 Zoom feeds in use`. A later 11th participant input keeps today's loud over-budget path, ranked by slot position.
- **C4 Handover alignment.** "Sequential Z2 fades" (5.3) cannot be done per strip, because each strip has its own feed FIFO and depth. The engine writes a paired fade-out/fade-in on the same Zoom frame, marked in the ring. The steady feed then re-times only the isolate-side strip so the two markers emit on the same sample. The floor strip is never re-timed, because it carries other voices.
- **C5 CoreVideo accounts (R7).** "The same way as CVP's own account" is `isMe`, which cannot identify other machines. Kept off automatically: `isMe`, plus any participant whose Zoom display name equals one of the product join names. Task 1 records those names from each product's default join name, and the per-person toggle covers anyone renamed.
- **C6 ISO.** An Everyone else ISO uses one of the 8 ISO writers. It subscribes nobody as a per-participant ISO guest.
- **C7 Losing the incumbent.** When the incumbent leaves or becomes a source, the floor pends the previous floor speaker if they are still eligible (#1387 rulings 2026-12-08 (2)(3): "previous speaker first"). Otherwise it is empty.
- **C8 Pending timeout.** Pending timeout = `max(3000, roundUp250(1.5 × p99 cold first-frame ms))`, capped at 6000. A p99 above 4000 ms is a stop-and-report point.

## Global Constraints

- **Windows only.** macOS is out of scope (Mac lane on hold, owner 2026-12-23). Mac CI is advisory and never gates a merge. `main-macos.mm` is untouched. New core code must still compile in the portable stub suite.
- **Every voice enters Program exactly once.** A routed panelist is heard only on their own strip. Everyone else, unless kept off, is heard only on the Everyone else strip. A voice is never in both, and never in neither.
- **Routed for the floor** is exactly the audio source set (`ZoomSourceSetPolicy.AudioParticipantIds`), enforced in the engine by isolate claims. A floor person is never in the audio source set or in `sourceParticipantIds`.
- **Handover between strips.** The fade-out finishes before the fade-in starts. The fade is 5 ms (`sampleRate / 200` samples) and the accepted dip is ≤ 10 ms. Overlap is never accepted.
- **Floor video (R3, R5).**
  - It subscribes on demand for the current and pending person only.
  - The previous shot holds until the new person's first fresh frame. It never shows black, and never shows a frozen wrong person.
  - Before anyone unrouted speaks, it gets the empty-source treatment (#480 blank).
- **Exclusions.**
  - Floor candidates exclude routed people, director-excluded people (R1, R6), kept-off people (R7), the host and `isMe`.
  - Excluded but not kept off is still heard (R6).
  - Kept off is never heard and never a floor video candidate (R7).
- **Timing.** The floor uses the Active Speaker sensitivity and hold (defaults 500 / 2000 ms), set by the same `timing` control. The pending timeout is `kEveryoneElsePendingTimeoutMs`, set by Task 1 per C8.
- **Budget.**
  - The floor counts as one of 10 feeds, even when idle, at its slot position in the budget order. The pending feed is transient (C2).
  - Adding the input is refused at 10 Zoom inputs (C3) and refused in `programMix` with the status `Unavailable in meeting mix mode`.
  - One per show.
- **Wire names.**
  - Show Input kind `ZoomFloor`, appended last and stored by name.
  - Source and strip id `zoom-floor`. Route mode `everyone-else`.
  - Subscription kinds: `participant-video` with purpose `floor`, and `floor-audio`, which becomes uuid `floor-audio-0-program` and core mixer source `zoom-floor`.
  - Spine key `everyoneElse: {enabled: bool}`.
  - Engine command: `audience_exclusions {user_ids:[...]}`. The existing `unsubscribe` of an isolate uuid retires it with a handover frame (Task 2).
  - Core snapshot node `floor: {participantId, pendingParticipantId, since, revision}`, where `since` is Unix ms.
  - Control: `zoom.floor.keepOff`, `zoom.floor.allow`, and `state.floor`.
- **UI copy** follows the CLAUDE.md UI rules: labels, values, actions and status only, with no explanatory prose. The input label is `Everyone else`. The strip is `<slot> - Everyone else`. The toggle is `Keep off Everyone else`. The refusal statuses are `All 10 Zoom feeds in use` and `Unavailable in meeting mix mode`.
- **Threading.**
  - The engine does all summing on the SDK callback thread under `m_targets_mtx`, with no allocation in steady state. Buffers are preallocated per user and reused.
  - No new `coreMutex` hold.
  - The floor director runs where the speaker director runs, under the runtime mutex.
- **Native build (always Release, from a VS dev shell):** `cmd /c "\"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat\" -arch=amd64 && cmake --build native\build-dev --config Release --target corevideo-native-tests corevideo-zoom-engine corevideo-zoom-engine-fake"`.
  - Run `native\build-dev\corevideo-native-tests.exe --gtest_filter=<filter>`.
  - After widening `Interfaces.h` or `engine-ipc.h` structs, add `--clean-first`.
  - If a new test is missing from the output, check which binary ran (CLAUDE.md).
- **Managed tests:**
  - `dotnet test native-shell\CoreVideoPro.MediaCore.Tests\CoreVideoPro.MediaCore.Tests.csproj --filter <name>`
  - `dotnet test native-shell\CoreVideoPro.Control.Tests\CoreVideoPro.Control.Tests.csproj --filter <name>`
  - `dotnet test native-shell\CoreVideoPro.WinUI.Tests\CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --filter <name>`
  - Contract: `npm run contract:generate`, then `npm run contract:check`.
- **Shell code** goes in extracted types (`docs/reference/studioviewmodel-strangler.md`). `StudioViewModel*.cs` gets one-line calls only. Read `docs/reference/winui-crash-class-0xc000027b.md` before any XAML edit.
- **Owner-shaped fixture**, used by native, MediaCore and acceptance alike: 5 routed panelists (101-105), 25 unrouted (201-225), host 1 (excluded), `isMe` 900, and `CoreVideo Connect` 901.
  - Native: `native/tests/fixtures/EveryoneElsePanelFixture.h`.
  - Managed: `native-shell/CoreVideoPro.MediaCore.Tests/Fixtures/EveryoneElsePanelFixture.cs`.
- **Landings.** Each landing is one branch from current `main` and one PR, merged before the next starts. Never stacked. Docs for what a landing changes go in that landing.
- **Commit trailer:** `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.

## Review Focus

1. **A person is routed or unrouted mid-sentence.** Expected: no instant where both strips carry their voice, a dip of at most 10 ms, and no lost first words.
   - Task 3 pins it with `AudioDsp.FloorClaimHandoverNeverOverlapsAndDipsAtMostTenMs` and `AudioDsp.FloorReleaseHandoverNeverOverlaps`.
   - Task 10 pins it end to end with `EveryoneElseAudio.EveryVoiceIsOnExactlyOneStripAcrossARoutingChange`.
2. **A scene has both an Everyone else layer and an Active Speaker route, and an unrouted person talks.** Expected: one person per plan. Active Speaker holds its last other speaker instead of duplicating the Everyone else picture. Task 12 pins it with `EveryoneElseRenderPlan.ActiveSpeakerNeverDuplicatesTheEveryoneElseLayer`.
3. **The operator switches Zoom audio to `programMix` while Everyone else exists.** Expected: the floor audio subscription and strip go away, so the meeting mix never doubles a voice. The input's picture keeps working. Task 10 pins it with `ZoomFloorAudioTests.SwitchingToMeetingMixDropsTheFloorAudioAndStrip`.
4. **The engine respawns, the core restarts or the meeting is rejoined while Everyone else exists.** Expected: the floor resets to empty and the audience exclusions are re-sent to the new engine. No stale floor person is bound and no kept-off voice leaks. Task 2 pins it with `ZoomEngineRuntime.AnEngineRespawnResendsAudienceExclusions`, and Task 5 with `ZoomEngineRuntimeState.AMeetingResetClearsTheFloor`.
5. **A `zoom-floor` id reaches code that treats an unknown id as a Zoom participant.** This covers ISO normalisation, Tiles members, control `input.assign`, `BareZoomId` and the multiview label. Expected: it resolves to the floor and is never an id named "zoom-floor" or "floor".
   - Task 7 pins it with `EveryoneElseRenderPlan.IsoSourceZoomFloorIsNeverNormalisedToAParticipant`.
   - Task 8 pins it with `ZoomFloorInputTests.TheSourceIdIsNeverParsedAsAParticipant`.
   - Task 13 pins it with `ControlFloorTests.AssignZoomFloorCreatesTheInputNotAParticipant`.

---

## Landing 1: the spike (PR 1, carries this plan)

### Task 1: Measure on a real Zoom meeting (spec section 7)

**Files:**
- Modify: `native/zoom-engine/engine/engine-audio.cpp`, `engine-audio.h` and `main.cpp`. These add an env-gated trace, `COREVIDEO_EVERYONE_ELSE_SPIKE=1`, and are off by default.
  - With the trace on, the engine creates an internal audience **trace target** at raw-media start. It never writes a ring.
  - It writes one JSON line per event to `everyone-else-spike.jsonl` in `COREVIDEO_ENGINE_HOST_LOG_DIR`, or else `%LOCALAPPDATA%\CoreVideoPro`.
  - Events: one-way frame `{t_us, user_id, byte_len, rate, ch, thread}`, mixed frame `{t_us, byte_len}`, `onUserActiveAudioChange {t_us, ids}`, video subscribe command received `{t_us, user_id, res}`, first frame per subscription `{t_us, user_id, w, h}`, and the subscribe result code.
  - `t_us` comes from QPC.
- Create: `scripts/qa/everyone-else-spike.py` (analysis, prints the table below), and `scripts/qa/everyone-else-spike/` (the bot rig).
  - Bot rig: N Chrome instances on the Zoom web client, run with `--use-fake-device-for-media-stream --use-file-for-fake-audio-capture=<wav> --use-file-for-fake-video-capture=<y4m>`.
  - Each wav is a known talk script: a distinct tone per bot, with spurts at known offsets.
  - Each y4m is a unique solid colour carrying the bot number.
- Create: `docs/qa/everyone-else-spike-2026-12.md` (method, raw numbers, verdicts).
- Create: `native/src/modules/EveryoneElseTiming.h`, holding `inline constexpr std::uint32_t kEveryoneElsePendingTimeoutMs`, set per C8 from the measurement.
- Create: `native/src/modules/CoreVideoAccountNames.h`, holding `inline constexpr std::array<std::string_view, N> kCoreVideoJoinDisplayNames`. These are the exact default display names that CVP (main and Comms), CoreVideo Connect, ZComms and CoreVideo Edge join with. Each is read from that product's code in `D:\dev` and confirmed in a roster where the product can be joined.
- Modify: `docs/BACKLOG.md` (add an intake row: an issue for this feature linking the spec and this plan).

**Interfaces:**
- Produces: `kEveryoneElsePendingTimeoutMs` (consumed by Tasks 4 and 5) and `kCoreVideoJoinDisplayNames` (consumed by Task 2). The doc's verdicts below are consumed by Tasks 2 and 3.

- [ ] **Step 1: Build the engine with the trace.** Run the matched Release core, shell and engine pair (memory: matched build first). Join the owner's test meeting with the full `pwd` link.
- [ ] **Step 2: Stand up the rig.** Owner plus at least 12 bots, all camera on, giving a 10+ participant meeting. Route 4 bots to Show Inputs over the control API (`input.assign`), and leave the rest unrouted. If the web client refuses guest joins or the meeting cannot reach 10, stop and ask the owner for helpers on devices. Never use input injection.
- [ ] **Step 3: Measure one-way coverage and concurrency.** Script K = 1, 2, 3 and 4 unrouted bots talking at once, 60 s each.
  - Record: distinct `user_id`s per 100 ms window; frames per user per second; frame length L (ms) and rate; whether one-way frames for different users arrive back to back; and their order relative to the mixed callback.
  - Pass: every scripted talker appears for K ≤ 3. Record the maximum K Zoom delivers.
- [ ] **Step 4: Measure cold subscribe to first frame.** Assign and unassign an unrouted, camera-on bot 30 times at the floor's tier: 1080p for slots up to 8, 720p for slots 9 and 10. Measure engine subscribe receive → first frame (p50, p95, p99).
  - In the same run, assign an 11th input while 10 are live and record whether the 11th subscribe succeeds (C2).
- [ ] **Step 5: Measure active-audio event lag.** For at least 30 talk spurts that each start after at least 1 s of silence, measure lag = `onUserActiveAudioChange` naming the user − that user's first one-way frame (p50, p95, p99).
- [ ] **Step 6: Record the CoreVideo account names.** Read each product's default join name from its code. Where a product can be joined to the test meeting, confirm the roster display name. Fill `kCoreVideoJoinDisplayNames`.
- [ ] **Step 7: Write `docs/qa/everyone-else-spike-2026-12.md`.** It holds the tables and these verdicts:
  - `AudienceMix flush`: "repeat-or-next-mixed-tick" if one-way frames for one Zoom 10 ms period arrive back to back before the next mixed callback, else "repeat-or-second-mixed-tick".
  - `L ≥ 2 × fade`: yes or no.
  - `11th subscribe`: accepted or refused (C2).
  - The pending timeout value with the C8 arithmetic shown.
  - The face-after-voice delay that the owner will see (p50 of lag + sensitivity + cold first frame).
  - The trace is off by default and is a diagnostic only.
- [ ] **Step 8: Set the constants** in `EveryoneElseTiming.h` and `CoreVideoAccountNames.h` from the doc. Run `--gtest_filter=ZoomEngine*` (no regressions; the trace is off in tests).
- [ ] **Step 9: Commit** `Zoom: Everyone else spike (one-way coverage, cold first frame, event lag)`. Open PR 1 with this plan and merge it.

---

## Landing 2: engine audience summing, keep-off and sequential handover (audio, no UI)

### Task 2: `AudienceMix` in the engine, keep-off, handover markers and the fake engine

**Files:**
- Create: `native/zoom-engine/engine/engine-audience-mix.h` (pure std, no SDK types)
- Modify: `native/zoom-engine/shared/engine-ipc.h`. `ShmAudioRingSlot` gains `uint32_t handover_user_id` after `reserved`. `reserved` becomes the handover flag bits `kAudioSlotHandoverOut = 1u` and `kAudioSlotHandoverIn = 2u`, with a comment that Mac writes 0.
- Modify: `native/zoom-engine/engine/engine-audio.h/.cpp`.
  - The audience path goes through `AudienceMix`, flushed on each `onMixedAudioRawDataReceived`.
  - `init(..., isolate_audio=true)` for user U calls `claim(U)`.
  - `remove(uuid)` of an isolate target makes it **retiring**. Its next U frame is written faded out, with the `Out` flag, while the floor gets the faded-in copy. Then the target is destroyed. If U sends no frame within 100 ms, it is destroyed with no frame.
  - New: `void set_audience_exclusions(std::vector<uint32_t>)`.
- Modify: `native/zoom-engine/engine/main.cpp`. Parse `audience_exclusions` with `json_uint_array(line, "user_ids")` (add the helper beside `json_uint` if it is missing). `unsubscribe` of an isolate uuid calls `EngineAudio::remove`, which retires it (above). Other uuids are unchanged.
- Modify: `native/zoom-engine/fake/fake-engine.cpp`. For an audience target (uuid `floor-audio-*`), each talking, unclaimed, not-excluded participant contributes a tone at `200 + 10 × index` Hz. These are summed through the same `AudienceMix`. Claims and retires write the same markers.
- Modify: `native/src/modules/ZoomEngineClient.h/.cpp`.
  - `ZoomEnginePcmAudioChunk` gains `std::uint16_t handoverFlags` and `std::uint32_t handoverUserId`, filled by `readZoomEnginePcmAudioRing`.
  - New: `std::string buildZoomEngineAudienceExclusionsCommand(const std::vector<std::uint32_t>& userIds)`.
- Modify: `native/src/modules/ZoomEngineRuntime.h/.cpp`.
  - `kind == "floor-audio"` is an audio kind: it sets `command.audienceAudio = true` and is never isolated.
  - `ingestAudioEventLocked` accepts `floor-audio-` as one stream, using the `shareStreamUuid_` handover pattern, with `pendingKey = "zoom-floor"`.
  - A late event after unsubscribe is dropped, like share audio.
  - The runtime keeps an isolate reader open after unsubscribe until it has drained a slot with `kAudioSlotHandoverOut`, or for 200 ms.
  - Audience exclusions: the runtime sends `audience_exclusions` whenever the merged list from `ZoomEngineRuntimeState::floorKeepOffIds()` changes, and again after every engine (re)start.
- Modify: `native/src/modules/ZoomEngineState.h/.cpp`.
  - `std::vector<std::uint32_t> floorKeepOffIds() const` = roster `isMe` ∪ display name in `kCoreVideoJoinDisplayNames` ∪ operator keep-offs.
  - Speaker control actions `keep-off` and `keep-on` (participant and sourceGeneration) are stored in `operatorFloorKeepOffs_` and erased on a generation change, exactly like `operatorSpeakerExclusions_`.
  - `participantsJson` adds `floorKeptOff` per participant.
- Modify: `native/CMakeLists.txt`. Add `tests/EngineAudienceMixTest.cpp` next to `tests/EngineLineRouteTest.cpp` (line 1374), and add the engine include directory to the test target if it is not already there.
- Test: `native/tests/EngineAudienceMixTest.cpp` (new), `native/tests/ZoomEngineRuntimeTest.cpp`, `native/tests/ZoomEngineStateTest.cpp`, `native/tests/fixtures/EveryoneElsePanelFixture.h` (new)

**Interfaces:**
- Consumes: the Task 1 verdicts (flush policy, L) and `kCoreVideoJoinDisplayNames`.
- Produces:
  - `namespace engine_audience { struct MixOutput { const int16_t* pcm; size_t samples; uint32_t rate; uint16_t channels; uint16_t handoverFlags; uint32_t handoverUserId; }; }`
  - `class AudienceMix`:
    - `void configure(uint32_t maxUsers = 64, size_t maxFrameSamples = 2048);`
    - `void setExcluded(std::vector<uint32_t>);`
    - `bool excluded(uint32_t) const;`
    - `void add(uint32_t userId, const int16_t* pcm, size_t samples, uint32_t rate, uint16_t channels);`
    - `void claim(uint32_t userId);`
    - `void release(uint32_t userId);`
    - `bool takeIsolateHandover(uint32_t userId, const int16_t* in, size_t samples, std::vector<int16_t>& out, bool fadeIn);` This writes the isolate side of a handover frame: fade-in (zeros, then a ramp over the last fade) or fade-out (a ramp, then zeros).
    - `void onMixedTick(std::function<void(const engine_audience::MixOutput&)> sink);`
    - `void flushOnRepeat(std::function<void(const engine_audience::MixOutput&)> sink);` It is called inside `add` when a user already in the open slot contributes again.
    - `static size_t fadeSamples(uint32_t rate) { return rate / 200; }` If a frame is shorter than 2 × fade, the fade is `samples / 2`.
  - Summing is int32 accumulation with int16 saturation. A frame of a different rate or channel count than the open slot flushes the slot first.
  - Engine command: `{"cmd":"audience_exclusions","user_ids":[...]}`.
  - Runtime: `pendingAudio_["zoom-floor"]`, and handover chunk metadata carried into `AudioFrame` (Task 3).

- [ ] **Step 1: Write the failing tests.** These use the fixture header `EveryoneElsePanelFixture.h`, which provides `panelRoster()` (the Global Constraints shape) and `toneFrame(userId, hz, ms, rate)`.
  - `EngineAudienceMix.SumsTwoTalkersInOneSlot`: users 201 at +16000 and 202 at +8000 give 24000 in one output. 30000 + 30000 gives 32767.
  - `EngineAudienceMix.ARepeatContributorClosesTheSlot`: adding 201, 202 and then 201 emits `{201+202}` once, then opens a slot holding 201.
  - `EngineAudienceMix.MixedTickFlushesPerSpikeVerdict`: one open slot. After the number of mixed ticks the verdict names, it is emitted exactly once. It is never emitted before that.
  - `EngineAudienceMix.ExcludedUsersNeverReachTheMix`: `setExcluded({900, 901})`. Tones from 900 and 901 with 201 give output equal to 201 alone, sample for sample.
  - `EngineAudienceMix.ClaimFadesOutThenTheUserIsAbsent`: `claim(101)`, then a 101 frame.
    - The output has `handoverFlags == kAudioSlotHandoverOut` and `handoverUserId == 101`.
    - Gain is 1 → 0 over `fadeSamples`, then exactly 0.
    - The next 101 frame contributes nothing.
  - `EngineAudienceMix.HandoverHalvesNeverOverlap`: for the claim frame, the audience gain `a[i]` and the isolate gain `b[i]` (from `takeIsolateHandover(..., fadeIn=true)`) satisfy `a[i] > 0 ⇒ b[i] == 0` for every i. The zero gap is ≤ 10 ms of samples at 32000 and at 48000 Hz.
  - `EngineAudienceMix.ReleaseFadesTheUserBackIn`: `release(101)`, then a 101 frame. The audience gets the fade-in with the `In` flag, and the isolate half is a fade-out.
  - `EngineAudienceMix.AVoiceIsNeverInBothOrNeither`: a seeded random run of 10,000 events over the panel fixture (frames, claims of up to 5 users, releases, keep-off toggles). For every frame of every user that is not kept off, exactly one destination has non-zero gain at each sample outside the ≤ 10 ms handover dip.
  - `ZoomEngineRuntime.FloorAudioUsesTheAudienceSubscription`: request `{participantId:"0", kind:"floor-audio", purpose:"program"}`.
    - The line is `subscribe_audio` with `source_uuid == "floor-audio-0-program"`, `participant_id == 0` and `audience_audio == true`, with no `isolate_audio` and no `share_audio`.
    - A repeat sync sends nothing. Dropping the request sends one `unsubscribe`.
  - `ZoomEngineRuntime.IngestsFloorAudioPcmAsZoomFloor`: written ring slots appear in `pollCompositorAudioFrames` as `participantId == "zoom-floor"`, never as a participant id.
  - `ZoomEngineRuntime.FloorAudioLateEventAfterUnsubscribeIsDropped`
  - `ZoomEngineRuntime.KeepOffSendsAudienceExclusionsOnChange`:
    - Panel roster: 900 is `isMe`, and 901 is named `kCoreVideoJoinDisplayNames[0]`. The first sync sends `audience_exclusions` with `[900, 901]`.
    - A repeat sends nothing.
    - A `keep-off 210` request sends `[210, 900, 901]`.
    - 210 leaving and rejoining with a new generation drops 210.
  - `ZoomEngineRuntime.AnEngineRespawnResendsAudienceExclusions`: after the fake process restarts, the first line after `subscribe_audio floor-audio` is `audience_exclusions` with the same list.
  - `ZoomEngineRuntimeState.KeepOffIsGenerationScopedLikeExclusions`
- [ ] **Step 2: Build and run** `--gtest_filter=EngineAudienceMix.*:ZoomEngineRuntime.Floor*:ZoomEngineRuntime.KeepOff*:ZoomEngineRuntime.AnEngineRespawn*:ZoomEngineRuntimeState.KeepOff*`. Expected: compile failure (header and types missing).
- [ ] **Step 3: Implement.**
  - `AudienceMix` keeps one open slot of per-user preallocated buffers.
  - `onOneWayAudioRawDataReceived` keeps its first pass (isolate claim) and changes in two ways:
    - A user whose isolate target is new (claim pending) or retiring gets one handover frame. It is written to both targets with the paired gains and flags.
    - Unclaimed frames go to `AudienceMix::add` instead of being written per frame.
  - Excluded users are dropped before `add`.
  - `output_audio_frame` gets an overload that writes `MixOutput`, including the flags and user id.
- [ ] **Step 4: Run** the Step 2 filter, then `--gtest_filter=ZoomEngine*:EngineLineRoute*:EngineCommsPolicy*`. Expected: all pass.
- [ ] **Step 5: Run the fake engine smoke.** Fake engine plus `COREVIDEO_SYNTHETIC_ZOOM_JOIN=1`, with the core driven by `scripts/qa/core-harness.mjs` using a payload with `floor-audio`. `COREVIDEO_AUDIO_DEBUG_DIR` must show `tap-ring-zoom-floor.f32` holding the summed tones of the unclaimed talkers and no tone from a claimed one.
- [ ] **Step 6: Commit** `Zoom engine: sum unrouted talkers on the audience target, keep CoreVideo accounts off`.

### Task 3: Line up the two strips on the handover markers (core mixer feed)

**Files:**
- Modify: `native/src/modules/Interfaces.h`. `AudioFrame` (about line 188) gains `std::vector<AudioHandoverMark> handovers;`, with `struct AudioHandoverMark { std::string peerSourceId; bool fadeOut = false; int sampleIndex = -1; };`.
- Modify: `native/src/modules/ZoomEngineRuntime.cpp`. In `drainAudioStreamLocked` and `pollCompositorAudioFrames`, a chunk with handover flags adds a mark at its sample offset in the coalesced frame:
  - for `zoom-floor`, the peer is the user id;
  - for an isolate stream, the peer is `zoom-floor`.
- Modify: `native/src/modules/AudioDsp.h`, `steadyAudioFrameFeed`. When both halves of a pair have been seen (they may be up to 3 ticks apart), only the **isolate** stream is re-timed:
  - Zero samples are inserted or dropped in its FIFO so that its mark emits on the same sample index as the floor's.
  - Inserting is allowed anywhere before the mark. Dropping is allowed only in the faded-to-zero region; past that, the isolate side is cut at the floor's mark with a 5 ms fade.
  - A forward-claim recipient inherits the floor state's `primed`.
  - Counters `handoverAligned`, `handoverUnpaired` and `handoverCutMs` are added to `AudioFeedState` and surfaced in the per-source audio stats.
  - A half unpaired after 3 ticks falls back to the plain stream start (the existing prime plus 5 ms fade-in).
- Test: `native/tests/AudioDspTest.cpp`, `native/tests/ZoomEngineRuntimeTest.cpp`

**Interfaces:**
- Consumes: the chunk flags from Task 2.
- Produces: `AudioFrame::handovers` and `AudioFeedState::handoverAligned / handoverUnpaired / handoverCutMs`. Task 10 asserts these in the shell's audio stats.

- [ ] **Step 1: Write the failing tests.** They drive `steadyAudioFrameFeed` with a floor state primed at depths 2, 3 and 5 ticks and a new isolate state. The floor carries a 1 kHz tone with the `Out` mark at sample k, and the isolate carries the same tone with the `In` mark.
  - `AudioDsp.FloorClaimHandoverNeverOverlapsAndDipsAtMostTenMs`: over the emitted ticks, the floor envelope is > −60 dBFS only before mix sample m and the isolate envelope only after it. The gap is ≤ 480 samples at 48 kHz for every depth.
  - `AudioDsp.FloorReleaseHandoverNeverOverlaps`: the mirror case (isolate `Out`, floor `In`), with the isolate depth 1 tick deeper and 1 tick shallower than the floor. No overlap. `handoverCutMs` is ≤ 20 at the 1-tick skew and is counted.
  - `AudioDsp.HandoverNeverRetimesTheFloor`: the floor's emitted samples are identical to a run with no handover.
  - `AudioDsp.UnpairedHandoverFallsBackToPlainStart`: only the `In` half arrives. After 3 ticks, `handoverUnpaired == 1` and the isolate starts with the normal prime and 5 ms fade-in.
  - `ZoomEngineRuntime.HandoverMarksReachTheCompositorFrames`: rings written with flagged slots produce frames carrying `handovers` with the right peer and sample index.
- [ ] **Step 2: Build and run** `--gtest_filter=AudioDsp.*Handover*:ZoomEngineRuntime.HandoverMarks*`. Expected: FAIL.
- [ ] **Step 3: Implement** as described in Files.
- [ ] **Step 4: Run** `--gtest_filter=AudioDsp.*:ZoomEngineRuntime.*:ProgramAudioDelay*:SourceAudioIngress*`. Expected: all pass, and no existing test changes.
- [ ] **Step 5: Docs.**
  - `docs/zoom-audio-spec.md`: add a section "Everyone else (audience) stream": the summing, the keep-off list, the handover pairs and alignment, and invariant 7 restated as "exactly once".
  - `docs/reference/source-bus.md`: add an "Everyone else audio" subsection.
- [ ] **Step 6: Commit** `Audio: align floor and isolate strips on handover marks (no overlap)`. Open PR 2 (Tasks 2-3) and merge it.

---

## Landing 3: the floor director in the core, state, and bindings

### Task 4: `EveryoneElseDirector`

**Files:**
- Modify: `native/src/modules/ZoomActiveSpeakerDirector.h`. Add `[[nodiscard]] std::uint64_t candidateSinceMs() const`. Add `void setVacancyNeedsFreshFrame(bool all, std::vector<std::uint32_t> ids = {})`: when set for an id, `fillVacancy` and `refillCandidate` promote that id only if `participantFrameFresh(id)`. The default is off, so behaviour is unchanged.
- Create: `native/src/modules/EveryoneElseDirector.h`
- Test: `native/tests/EveryoneElseDirectorTest.cpp` (new, added to `native/CMakeLists.txt` beside `tests/ZoomEngineStateTest.cpp`, line 1315), `native/tests/ZoomEngineStateTest.cpp` (existing director tests unchanged)

**Interfaces:**
- Consumes: `kEveryoneElsePendingTimeoutMs` (Task 1) and `ZoomEngineParticipant` (`ZoomEngineClient.h`).
- Produces (namespace `corevideo::modules`):
  - `struct EveryoneElseState { std::uint32_t participantId = 0; std::uint32_t pendingParticipantId = 0; std::uint64_t sinceMs = 0; std::uint64_t pendingSinceMs = 0; };`
  - `class EveryoneElseDirector`:
    - `void setEnabled(bool);`
    - `bool enabled() const;`
    - `void setTiming(std::uint32_t sensitivityMs, std::uint32_t holdMs);`
    - `void setPendingTimeoutMs(std::uint32_t);`
    - `void setSources(std::vector<std::uint32_t>);`
    - `void setExcluded(std::vector<std::uint32_t>);`
    - `void setKeptOff(std::vector<std::uint32_t>);`
    - `bool updateRoster(const std::vector<ZoomEngineParticipant>&, std::uint32_t rawSpeakerId, std::uint64_t nowMs);`
    - `bool tick(std::uint64_t nowMs);`
    - `void setFrameFresh(std::uint32_t id, bool fresh);`
    - `bool isCandidate(std::uint32_t id) const;`
    - `std::vector<std::uint32_t> candidates() const;`
    - `EveryoneElseState state() const;`
    - `std::uint64_t revision() const;` It increments on any change of current or pending.
    - `void reset();`
  - Built on an inner `ZoomActiveSpeakerDirector`. Its source filter is `candidates()` = roster − sources − excluded − kept off − host − `isMe`, with `setVacancyNeedsFreshFrame(true)`.
  - Pending is the inner candidate once its age is ≥ sensitivity (or at once in a vacancy) while it has no fresh frame. Only one person is pending at a time, and a newer candidate replaces them.
  - Timeout: a person pending with no frame for `kEveryoneElsePendingTimeoutMs` is dropped. They are excluded from candidacy until they are no longer talking (not the raw speaker and not `isTalking`), and only then can a new talk burst pend them again.
  - Incumbent loss (C7): when the incumbent leaves the roster or appears in `setSources`, the current person is cleared within that same call. Then `lastSpeakerId` is pended if they are still a candidate.

- [ ] **Step 1: Write the failing tests** on the panel fixture, with 500 / 2000 ms timing unless stated.
  - `EveryoneElseDirector.CandidatesAreUnroutedNotExcludedNotKeptOffNotHostOrMe`: `candidates()` is exactly 201-225. Ids 101-105, 1, 900 and 901 are not candidates. 901 is excluded because it is kept off (via `setKeptOff`).
  - `EveryoneElseDirector.NothingOnItUntilAnUnroutedPersonSpeaks`: routed 101 talks for 10 s, and `state()` stays all zero.
  - `EveryoneElseDirector.PendsAfterSensitivityAndPromotesOnlyOnFirstFreshFrame`:
    - 201 starts talking at t=1000.
    - At t=1499, pending is 0. At t=1500, pending is 201 and current is 0.
    - At t=2600, with no frame, it is still pending.
    - `setFrameFresh(201)` at t=2700 then `tick(2700)`: current is 201, pending is 0, and `sinceMs == 2700`.
  - `EveryoneElseDirector.HoldsThePreviousShotWhilePending`: 201 is current. 202 talks and becomes pending. Current stays 201 at every tick until 202 is fresh and the hold has passed.
  - `EveryoneElseDirector.PendingTimesOutAndTheIncumbentStays`:
    - At `pendingSince + kEveryoneElsePendingTimeoutMs − 1`, it is pending. At `+ kEveryoneElsePendingTimeoutMs`, pending is 0 and current is 201.
    - 202 still talking is not pended again.
    - 202 stops talking, then talks again past sensitivity: 202 is pended again.
  - `EveryoneElseDirector.ANewerTalkerReplacesThePendingPerson`
  - `EveryoneElseDirector.RoutedPanelistTalkKeepsTheLastUnroutedSpeaker` (R3)
  - `EveryoneElseDirector.HostTalkMuteAndCameraOffKeepTheIncumbent` (#1387)
  - `EveryoneElseDirector.IncumbentWhoBecomesASourceLeavesAtOnce`: 202 is current and 201 was the previous floor speaker. `setSources({101..105, 202}, t)` gives current 0 in that call and pending 201.
  - `EveryoneElseDirector.IncumbentWhoLeavesIsReplacedAtOnce`
  - `EveryoneElseDirector.NeverSwitchesFasterThanHold`: a seeded random talk churn over 201-225 for 120 s, with every pending person going fresh 300 ms later. Successive `sinceMs` values differ by at least `holdMs`, except after incumbent loss.
  - `EveryoneElseDirector.KeptOffAndExcludedPeopleAreNeverPendedOrPromoted`
  - `EveryoneElseDirector.DisabledDirectorReportsNothing`
  - `ZoomEngineRuntimeState.ActiveSpeakerVacancyBehaviourUnchanged`: all existing `ZoomEngineRuntimeState.*` tests pass unmodified.
- [ ] **Step 2: Build and run** `--gtest_filter=EveryoneElseDirector.*`. Expected: compile failure.
- [ ] **Step 3: Implement** both headers as described in Interfaces.
- [ ] **Step 4: Run** `--gtest_filter=EveryoneElseDirector.*:ZoomEngineRuntimeState.*:ZoomEngineRuntime.*Speaker*:ZoomEngineRuntime.ANonSource*`. Expected: all pass.
- [ ] **Step 5: Commit** `core: Everyone else director (on-demand floor, hold until first frame)`.

### Task 5: Floor in the runtime state, the spine key and the `floor` node

**Files:**
- Modify: `native/src/modules/ZoomEngineState.h/.cpp`.
  - Owns `EveryoneElseDirector everyoneElse_`, configured from `kEveryoneElsePendingTimeoutMs`.
  - New: `void setEveryoneElse(bool enabled, std::uint64_t nowMs)` and `[[nodiscard]] EveryoneElseState everyoneElseState() const`.
  - Roster, active-speaker and frame-freshness events feed both directors. `setSpeakerSources` and `refreshSpeakerExclusions` feed it too, as does the keep-off list from Task 2.
  - The `timing` action sets both directors.
  - `reset()`, leave and meeting-generation changes reset it.
- Modify: `native/src/modules/ZoomEngineRuntime.cpp`.
  - Parse `everyoneElse` → `setEveryoneElse(enabled)`. An absent key means disabled.
  - `zoomCapture` gains `{"floor", {participantId, pendingParticipantId, since, revision}}` when enabled. Ids are strings, `""` when 0, and `since` is Unix ms.
  - `advanceActiveSpeaker` ticks the floor too.
- Modify: `native/src/core/CoreStateCapture.cpp:1273`. Copy `floor` beside `speakerControl`.
- Test: `native/tests/ZoomEngineStateTest.cpp`, `native/tests/ZoomEngineRuntimeTest.cpp`

**Interfaces:**
- Consumes: `EveryoneElseDirector` (Task 4).
- Produces: the snapshot node `floor` (consumed by Tasks 8, 9 and 13) and `ZoomEngineRuntimeState::everyoneElseState()` (consumed by Tasks 6, 7 and 11).

- [ ] **Step 1: Write the failing tests.**
  - `ZoomEngineRuntimeState.FloorStateIsReportedOnlyWhenEnabled`
  - `ZoomEngineRuntimeState.FloorFollowsTheSpeakerTimingControl`: `timing` 300 / 1000 pends 201 at 300 ms.
  - `ZoomEngineRuntimeState.AFreshFrameFromTheFloorSubscriptionPromotes`: `recordFrameIngestSuccess("participant-video-201-camera", 201, ...)` promotes the pending 201.
  - `ZoomEngineRuntimeState.AMeetingResetClearsTheFloor`: a `left` event, or a new meeting generation, gives `everyoneElseState()` all zero.
  - `ZoomEngineRuntime.FloorNodeAppearsInTheCaptureSnapshot`: a payload with `everyoneElse:{enabled:true}` and a floor promotion gives `zoomCapture.floor.participantId == "201"`. `revision` increments once per change.
  - `ZoomEngineRuntime.ASyncThatMakesTheIncumbentASourceClearsTheFloorInTheSameSync`
- [ ] **Step 2: Build and run** `--gtest_filter=ZoomEngineRuntimeState.Floor*:ZoomEngineRuntimeState.AMeetingReset*:ZoomEngineRuntimeState.AFresh*:ZoomEngineRuntime.Floor*:ZoomEngineRuntime.ASyncThat*`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `--gtest_filter=ZoomEngine*`. Expected: pass.
- [ ] **Step 5: Commit** `core: report the Everyone else floor (current, pending, since)`.

### Task 6: Engine audience exclusions follow the floor's keep-off list (wire check)

This task has no new code. It verifies that Task 2's keep-off source and the director's kept-off set are the same list.

- [ ] **Step 1: Write the failing test.** `ZoomEngineRuntime.FloorKeptOffSetAndAudienceExclusionsAreOneList`: after any sequence of `keep-off` and `keep-on` requests, roster renames into or out of `kCoreVideoJoinDisplayNames`, and `isMe` changes, the last `audience_exclusions` line equals `everyoneElse_`'s kept-off set.
- [ ] **Step 2: Run it.** It fails if Task 5 wired the director from a different list. Fix by reading `floorKeepOffIds()` in both places.
- [ ] **Step 3: Commit** `core: one keep-off list for floor audio and floor video`.

### Task 7: Bind the floor: route mode, Tiles member, wall slot and ISO

**Files:**
- Modify: `native/src/core/RouteSourcePolicy.h`. `RouteSourcePolicyInput` gains `std::string_view floorParticipantId = {}`. Mode `everyone-else` binds `participant-video` with `participantId = floorParticipantId` and `sourceId = "zoom:" + floorParticipantId`. It binds nothing when that is empty (#480), and ignores a `participantId` riding the route.
- Modify: `native/src/core/MediaCore.h/.cpp`.
  - New: `std::string floorParticipantForPlan() const`, which reads `renderEngineInputs_` (the core's render view gains `floorParticipantId` from `ZoomRenderView`, `ZoomEngineRuntime.cpp:1581`).
  - Pass `floorParticipantForPlan()` into both `resolveRouteSource` calls (`:5545`, `:5560`).
  - Tiles slots (`:5912`) and member frame ages (`:6747`) map `zoom-floor` to the floor person, or to empty.
  - Multiview source kind `zoom-floor` resolves the same way.
  - `normalizeIsoSourceId` returns `zoom-floor` unchanged (`:3370`).
  - An ISO writer for `zoom-floor` takes the floor person's frame each tick and the `zoom-floor` mixer channel as audio. It never arms a per-participant ISO.
  - Test seam: `void setEveryoneElseForTest(std::string participantId)`.
- Modify: `native/src/modules/ZoomEngineRuntime.h/.cpp`. `ZoomRenderView` gains `std::string floorParticipantId`.
- Test: `native/tests/RouteSourcePolicyTest.cpp`, `native/tests/EveryoneElseRenderPlanTest.cpp` (new, in `native/CMakeLists.txt` beside `tests/SpeakerFloorTest.cpp`)

**Interfaces:**
- Consumes: `everyoneElseState()` (Task 5).
- Produces: route mode `everyone-else` (sent by the shell in Task 8) and the ids `zoom-floor` accepted in Tiles members, multiview sources and `isoSourceIds`.

- [ ] **Step 1: Write the failing tests.**
  - `RouteSourcePolicy.EveryoneElseRouteBindsTheFloorPerson`
  - `RouteSourcePolicy.EveryoneElseRouteBindsNothingBeforeAnyoneSpoke`
  - `RouteSourcePolicy.EveryoneElseRouteIgnoresARidingParticipantId`
  - `EveryoneElseRenderPlan.RouteLayerBindsTheFloorPersonFrame`
  - `EveryoneElseRenderPlan.ARouteNeverBindsThePendingPerson`: in state current 201, pending 202, with frames for both, the layer's `participantId == "201"`.
  - `EveryoneElseRenderPlan.TilesMemberZoomFloorResolvesToTheFloorPerson`
  - `EveryoneElseRenderPlan.WallSlotZoomFloorShowsTheFloorPerson`
  - `EveryoneElseRenderPlan.IdleFloorRendersTheEmptySourceTreatment`: an empty `sourceId` gives the #480 blank branch.
  - `EveryoneElseRenderPlan.IsoSourceZoomFloorIsNeverNormalisedToAParticipant`: `normalizeIsoSourceId("zoom-floor") == "zoom-floor"`.
  - `EveryoneElseIso.RecordsWhoeverIsOnTheFloorInSequence`: the fake encoder records the ISO `zoom-floor` frames as participants 201 then 202 across a promotion, with no gap frame.
- [ ] **Step 2: Build and run** `--gtest_filter=RouteSourcePolicy.*:EveryoneElseRenderPlan.*:EveryoneElseIso.*`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `--gtest_filter=RouteSourcePolicy.*:EveryoneElse*:SpeakerFloor*:EmptyRouteBlank*:MediaCoreCommand.*Iso*`. Expected: pass.
- [ ] **Step 5: Docs.** `docs/reference/source-bus.md` gets an "Everyone else" section (binding, hold until first frame, empty treatment, ISO).
- [ ] **Step 6: Commit** `core: bind Everyone else on routes, Tiles, wall and ISO`. Open PR 3 (Tasks 4-7) and merge it.

---

## Landing 4: the shell (input, spine subscriptions, feed budget, A1 strip)

### Task 8: `ShowInputKind.ZoomFloor`

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Models/ShowInputModels.cs`. Append `ZoomFloor` after `ZoomFeed`. Its label is `Everyone else` (`:125`). It is assigned with no binding (`:133`, `:161`).
- Modify: `native-shell/CoreVideoPro.WinUI/Services/ShowInputRosterService.cs`. Add these public members:
  - `ZoomFloorSourceId = MixerChannelSetPolicy.ZoomFloorSourceId` and `ZoomFloorLabel = "Everyone else"`
  - the kind option (`:37`)
  - `HasZoomFloorInShow`, `ZoomFloorSlotNumber`, `IsZoomFloorLayer` and `string? ZoomFloorRefusal(IEnumerable<ShowInputSlot> slots, ZoomAudioMode mode)`
  - source options (`:454`, `:646`, `:676`, `:1001`, `:1033`)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/ShowInputRosterStore.cs`. Add `EnforceOnePerShow(ordered, ShowInputKind.ZoomFloor, "Everyone else")` and a name mapping (`:125`, `:164`).
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/ShowInputSlotViewModel.cs`. The picker offers it once per show and is gated by `ZoomFloorRefusal`. The refusal string is set on the slot status (`:276-333`, `:447`, `:582`).
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/SceneCanvasLayerViewModel.cs:288,472` and `native-shell/CoreVideoPro.WinUI/Services/SceneRoutingService.cs:159,327`. A layer on a ZoomFloor input serialises `Mode = "everyone-else"` with no participant id. Tiles and wall pickers carry `zoom-floor`.
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/SourcesWorkspaceState.cs:23`. `ZoomFloor` is in the "Zoom" group.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MixerChannelSetPolicy.cs`. Add `public const string ZoomFloorSourceId = "zoom-floor";`, which is not a participant channel.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/ZoomFloorInputTests.cs` (new)

**Interfaces:**
- Consumes: route mode `everyone-else` and the `zoom-floor` ids (Task 7).
- Produces: `ShowInputRosterService.HasZoomFloorInShow(slots)`, `ZoomFloorSlotNumber(slots)` and `ZoomFloorRefusal(slots, mode)`. The refusal returns `"All 10 Zoom feeds in use"` at 10 or more in-show `ZoomParticipant` inputs, `"Unavailable in meeting mix mode"` in `ProgramMix`, and null otherwise.

- [ ] **Step 1: Write the failing tests** (`ZoomFloorInputTests`):
  - `TheKindIsAppendedLastAndRoundTripsThroughTheRosterStoreByName`
  - `ItIsAssignedWithNoParticipantOrDevice`
  - `TheLabelIsEveryoneElse`: the label is exactly `Everyone else`, and the strip label is `<slot> - Everyone else`.
  - `ThePickerOffersItOncePerShow`, and `ASecondEveryoneElseIsCollectedLikeAnyDuplicate`.
  - `ALayerUsingItSerialisesModeEveryoneElse`
  - `AddingItWithTenZoomFeedsInUseIsRefused`: 10 in-show Zoom participant inputs give `All 10 Zoom feeds in use`, and the kind is unchanged.
  - `AddingItInMeetingMixModeIsRefused`: `Unavailable in meeting mix mode`.
  - `TheSourceIdIsNeverParsedAsAParticipant`: `ShowInputRosterService.ZoomSourceId`, the participant lookups and `IsShowInputAudioSource` treat `zoom-floor` as the floor, and no slot gets `ParticipantId == "floor"` or `"zoom-floor"`.
- [ ] **Step 2: Run** `--filter ZoomFloorInputTests`. Expected: FAIL (compile).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `--filter "ZoomFloorInputTests|ZoomScreenShareInputTests|ZoomFeedInputTests|ShowInputRoster|ShowInputSlotViewModelTests"`. Expected: pass.
- [ ] **Step 5: Commit** `Shell: Everyone else Show Input (one per show, feed and mode refusals)`.

### Task 9: Spine: floor subscriptions, feed budget and an immediate re-sync

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/ZoomSourceSetPolicy.cs`.
  - `Input` gains `EveryoneElseInput? EveryoneElse`, defined as `public sealed record EveryoneElseInput(int SlotNumber, string? ParticipantId, string? PendingParticipantId);`.
  - `Source` gains `bool IsFloor = false`.
  - The floor entry is added at the first tier that uses it, with the same purposes: Program route `everyone-else`, Program Tiles member, Preview route, Preview Tiles member, wall source kind `zoom-floor` in slot order. Otherwise it goes after the wall at its Show Input slot number.
  - It is added with the current id (or `""` when idle) and `VideoOn = true`.
  - `DecideVideo` counts the floor entry, idle or not.
  - `AudioParticipantIds` and `SpeakerCandidateIds` never include a floor entry.
  - A floor id that is also a real source is dropped from the floor entry.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/ZoomMediaSpinePayloadBuilder.cs`.
  - `BuildInput` gains `EveryoneElseInput? EveryoneElse` and `ZoomAudioMode AudioMode`.
  - `Build` writes `everyoneElse: {enabled}`.
  - `BuildSubscriptions` adds:
    - `participant-video` purpose `floor` for the floor's current person, at its budget position;
    - the pending person as one extra `floor` subscription, never counted (C2);
    - `{participantId:"0", kind:"floor-audio", purpose:"program", priority:2}`, only in `PerGuestIso`.
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/CoreProtocolModels.cs` and `CoreProtocolParser.cs`. `NativeMediaCoreStateSnapshot.Floor` is a `NativeEveryoneElseState(string? ParticipantId, string? PendingParticipantId, long Since, long Revision)`. `RawCaptureSnapshot` carries it too.
- Create: `native-shell/CoreVideoPro.MediaCore/Services/EveryoneElseSpineTrigger.cs`, containing `public static bool ShouldSyncNow(NativeEveryoneElseState? previous, NativeEveryoneElseState? current)`. It is true when `Revision` changed.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MediaCoreBridgeService.cs`. In `PublishSnapshot`, `ShouldSyncNow` calls `_spineSyncTimer?.Change(TimeSpan.Zero, TimeSpan.FromMilliseconds(500))`. A sync in flight sets `_spineResyncRequested`, and the loop runs once more right after.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/EngineHostSpineRefresh.cs`. `Build` takes the floor ids from `current.Floor`, never from the intent.
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.cs:9188-9215`. Add one line: `EveryoneElse = EveryoneElseSpine.Input(ShowInputs, nativeSnapshot)`. Create `native-shell/CoreVideoPro.WinUI/Services/EveryoneElseSpine.cs`.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/ZoomMediaSpinePayloadBuilderTests.cs`, `EngineHostSpineRefreshTests.cs`, `EveryoneElseSpineTriggerTests.cs` (new), `Fixtures/EveryoneElsePanelFixture.cs` (new); `contracts/tiles-spine.fixtures.json` (case `everyone-else-panel`, checked by `TilesSpineFixtureTests`)

**Interfaces:**
- Consumes: the snapshot `floor` (Task 5) and `ShowInputRosterService.HasZoomFloorInShow / ZoomFloorSlotNumber` (Task 8).
- Produces: the payload keys and subscriptions above, plus `ZoomSourceSetPolicy.Source.IsFloor`. Task 10 reads `AudioParticipantIds`.

- [ ] **Step 1: Write the failing tests** on the panel fixture.
  - `NoEveryoneElseInputLeavesThePayloadIdentical`: the serialized payload equals the pre-change baseline built with `EveryoneElse = null`.
  - `FloorSubscribesCurrentAndPendingWithPurposeFloor`: current 201 and pending 202 give exactly two `participant-video` entries with `purpose == "floor"`.
  - `FloorReservesOneFeedEvenWhenIdle`: 9 routed camera-on inputs plus an idle floor gives 9 subscribed and 0 over budget. Adding a 10th routed input in a slot after the floor puts it over budget, named loudly.
  - `FloorRanksAtItsSlotPositionAndNeverTakesVideoFromACuedOrOnAirInput`: the floor on the wall at slot 12, with 10 routed inputs on Program and Preview, is the one left over budget.
  - `FloorPendingIsTransientAndNeverDisplacesAnotherInput`: 9 routed inputs plus the floor (current 201, pending 202) give 11 video subscriptions, and `videoSubscriptionShortfall` is empty.
  - `FloorPeopleAreNeverAudioSourcesOrSpeakerCandidates`: 201 and 202 are absent from `participant-audio` entries and from `sourceParticipantIds`.
  - `FloorAudioIsOneAudienceSubscriptionInPerGuestIso`, and `NoFloorAudioInMeetingMix`.
  - `AFloorPersonWhoBecomesASourceIsSubscribedOnceAsASource`
  - `EveryoneElseSpineTriggerTests.SyncsNowOnlyWhenTheRevisionChanges`
  - `EngineHostSpineRefreshTests.RefreshUsesTheCurrentFloorNotTheIntent`
- [ ] **Step 2: Run** `--filter "ZoomMediaSpinePayloadBuilderTests|EveryoneElseSpineTriggerTests|EngineHostSpineRefreshTests|TilesSpineFixtureTests"`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the same filter plus `MixerChannelSetPolicyTests`. Expected: pass. Then run `npm run contract:check`.
- [ ] **Step 5: Commit** `Shell: Everyone else spine subscriptions, one feed, immediate re-sync`.

### Task 10: The A1 strip, default sends, the exactly-once check and keep-off in the UI

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/ZoomFloorAudio.cs`:
  - `RoutingSource RowSource(string slotLabel)`, labelled `<slot> - Everyone else`;
  - `IReadOnlyList<MediaCoreAudioRoutingSendWire> EnsureDefaultSends(IReadOnlyList<MediaCoreAudioRoutingSendWire> sends, bool floorInShow, ZoomAudioMode mode, bool operatorOwnsRouting)`. In `PerGuestIso` with the input, it seeds `master`, `pgm-l`, `pgm-r`, `stream` and `mon` once, and keeps an operator change. Otherwise it removes every `zoom-floor` send.
- Create: `native-shell/CoreVideoPro.MediaCore/Services/ZoomAudioCoverage.cs`, containing `public static IReadOnlyList<string> Uncovered(IReadOnlyList<string> audioSourceIds, IReadOnlyList<MediaCoreAudioRoutingSendWire> sends)`. It returns the ids with no send row at all, the "neither" case. The shell logs a non-empty result loudly to launch.log as `audio-coverage: uncovered <ids>` on every change.
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.cs`. Add one-line calls in `BuildAssignedAudioSources` (`:4721`, a ZoomFloor input names the one `zoom-floor` row), in `IsShowInputAudioSource` (`:4762`) and in the seeders (`:9418-9430`). The strip exists only while the input is in show and the mode is `PerGuestIso`.
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/SpeakerDirectorDialog.cs`. Add a per-participant toggle, `Keep off Everyone else`, sending `RequestSpeakerControl("keep-off" | "keep-on", guest, 0, 0)`. The candidates are all in-meeting participants except `isMe`. The participant row shows `Kept off` when `floorKeptOff` is set.
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/CoreProtocolModels.cs`. `RawParticipantEvent.FloorKeptOff`.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/ZoomFloorAudioTests.cs` (new), `native-shell/CoreVideoPro.MediaCore.Tests/ZoomAudioCoverageTests.cs` (new), `native-shell/CoreVideoPro.MediaCore.Tests/EveryoneElseAudioTests.cs` (new)

**Interfaces:**
- Consumes: `ZoomSourceSetPolicy.AudioParticipantIds` and `Source.IsFloor` (Task 9), `MixerChannelSetPolicy.ZoomFloorSourceId` (Task 8), and the core keep-off actions (Task 2).
- Produces: the `zoom-floor` strip and its sends, `ZoomAudioCoverage.Uncovered`, and the keep-off UI.

- [ ] **Step 1: Write the failing tests.**
  - `ZoomFloorAudioTests.TheStripIsEveryoneElseWithProgramSends`
  - `ZoomFloorAudioTests.AnOperatorSendChangeIsKept`
  - `ZoomFloorAudioTests.SwitchingToMeetingMixDropsTheFloorAudioAndStrip`: no `zoom-floor` row, no `zoom-floor` sends, and no `floor-audio` subscription in the next payload.
  - `ZoomAudioCoverageTests.EverySourceHasASendRow`: panel fixture, `Uncovered == []`. Removing every send of 103 gives `["103"]`.
  - `EveryoneElseAudioTests.EveryVoiceIsOnExactlyOneStrip`: for each fixture participant P not kept off, P is either in `AudioParticipantIds` (and has its own strip with Program sends) or is a floor-eligible audience voice (not in the audio set, with the `zoom-floor` strip present), never both. Ids 900 and 901 are in neither by design.
  - `EveryoneElseAudioTests.EveryVoiceIsOnExactlyOneStripAcrossARoutingChange`:
    - Route 210 (an input assigned). The next payload has `participant-audio 210`, and 210 is no longer floor-eligible.
    - Unroute it: the reverse.
    - Read back the audio stats from a fake snapshot: `handoverAligned` increments and `handoverCutMs <= 10`.
  - `SpeakerDirectorDialog` request shape: `KeepOffRequestCarriesParticipantAndGeneration` (in `ZoomFloorAudioTests`, through `RequestSpeakerControl`).
- [ ] **Step 2: Run** `--filter "ZoomFloorAudioTests|ZoomAudioCoverageTests|EveryoneElseAudioTests"`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the same filter plus `AudioRoutingMatrix|RoutingMatrixViewModelTests|MixerChannelSetPolicyTests`. Expected: pass.
- [ ] **Step 5: Fake-engine rehearsal.** Swap in the fake engine per CLAUDE.md, back up `*.realbak` and restore afterwards. Then `npm run app -- -StubOnly` with `COREVIDEO_SYNTHETIC_ZOOM_JOIN=1`.
  - Add Everyone else over UIA or the control API, and route two fake participants.
  - Confirm the strip `<slot> - Everyone else` and its meter.
  - Confirm the floor picture follows a fake unrouted talker.
  - Confirm the `audio-coverage` log line never appears.
  - Take a screenshot with the bounds visible (memory: UI probe, visible not just present).
- [ ] **Step 6: Docs.** `docs/reference/source-bus.md` "Everyone else": input, budget, strip, keep-off and `programMix`. `docs/reference/show-input-capacity.md`: the floor counts as one feed, and the pending feed is transient.
- [ ] **Step 7: Commit** `Shell: Everyone else strip, exactly-once audio check, Keep off Everyone else`. Open PR 4 (Tasks 8-10) and merge it.

---

## Landing 5: Active Speaker follows unrouted talkers (R1) and the pending coupling

### Task 11: Widen the Active Speaker candidates through the floor

**Files:**
- Modify: `native/src/modules/ZoomEngineState.cpp`.
  - While the floor is enabled, `speakerDirector_.setSourceFilter(true, sources ∪ everyoneElse_.candidates())` and `speakerDirector_.setVacancyNeedsFreshFrame(false, everyoneElse_.candidates())`.
  - In `refreshSpeakerFrameReadiness`, a non-source id is fresh **only if** it is `everyoneElse_.state().participantId` and that person has a fresh frame.
  - The floor ticks before the Active Speaker director in every event and tick path, so a promotion and the Active Speaker freshness land in one call.
  - Disabled leaves today's code path byte for byte.
- Modify: `native/src/modules/ZoomEngineRuntime.h/.cpp`. `ZoomRenderView` gains `bool directedSpeakerOnFloor` (the directed speaker is not a source and the floor is enabled).
- Test: `native/tests/ZoomEngineStateTest.cpp`, `native/tests/ZoomEngineRuntimeTest.cpp`

**Interfaces:**
- Consumes: `EveryoneElseDirector::candidates()` and `state()` (Task 4).
- Produces: `ZoomRenderView::directedSpeakerOnFloor` (consumed by Task 12).

- [ ] **Step 1: Write the failing tests** on the panel fixture with the floor enabled.
  - `ZoomEngineRuntimeState.ActiveSpeakerFollowsAnUnroutedTalkerOnlyOnceTheFloorPromotesThem`: 210 talks. The directed speaker stays on routed 103 while 210 is pending. On 210's first fresh frame, both directors move in the same `tick`.
  - `ZoomEngineRuntimeState.ActiveSpeakerStaysOnItsBindWhilePending`: across the pending window, at every tick, `activeSpeakerId` is 103.
  - `ZoomEngineRuntimeState.NoSecondSensitivityWaitAfterFloorPromotion`: 210 talks from t=1000, and its frame lands at t=2600. Active Speaker directs 210 at t=2600, not t=3100.
  - `ZoomEngineRuntimeState.ARoutedTalkerStillBindsTheirOwnSource`
  - `ZoomEngineRuntimeState.ExcludedOrKeptOffUnroutedTalkerIsNeverDirected`
  - `ZoomEngineRuntimeState.WithoutEveryoneElseUnroutedTalkersAreIgnoredAsToday`, plus the existing `ZoomEngineRuntime.ANonSourceWhoTalksFirstIsReleasedAndNeverDirected` unchanged.
  - `ZoomEngineRuntime.RenderViewSaysWhenTheDirectedSpeakerIsOnTheFloor`
- [ ] **Step 2: Build and run** `--gtest_filter=ZoomEngineRuntimeState.ActiveSpeaker*:ZoomEngineRuntimeState.NoSecond*:ZoomEngineRuntimeState.ARouted*:ZoomEngineRuntimeState.Excluded*:ZoomEngineRuntimeState.Without*:ZoomEngineRuntime.RenderView*`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `--gtest_filter=ZoomEngine*:EveryoneElse*`. Expected: pass.
- [ ] **Step 5: Commit** `core: Active Speaker follows unrouted talkers through Everyone else`.

### Task 12: Active Speaker route binding and one person per plan

**Files:**
- Modify: `native/src/core/RouteSourcePolicy.h`. `RouteSourcePolicyInput` gains `bool directedSpeakerOnFloor = false`. For an `active-speaker` route with it set, the binding is the `everyone-else` binding of `floorParticipantId`. With no floor person, it binds nothing.
- Modify: `native/src/core/MediaCore.cpp:5520-5562`. Pass `directedSpeakerOnFloor`. When the scene has an `everyone-else` layer (or a `zoom-floor` Tiles member), add the floor person to `boxedGuests`. The follow spot then holds its last other speaker (#1387 one person per plan).
- Test: `native/tests/RouteSourcePolicyTest.cpp`, `native/tests/EveryoneElseRenderPlanTest.cpp`

**Interfaces:**
- Consumes: `ZoomRenderView::directedSpeakerOnFloor` (Task 11) and `floorParticipantForPlan()` (Task 7).

- [ ] **Step 1: Write the failing tests.**
  - `RouteSourcePolicy.ActiveSpeakerOnAnUnroutedTalkerBindsTheFloor`
  - `EveryoneElseRenderPlan.ActiveSpeakerOnTheFloorShowsTheFloorsCurrentPerson`: the floor moves from 210 to 211 while Active Speaker still directs 210, and the route shows 211 (it follows the floor).
  - `EveryoneElseRenderPlan.ActiveSpeakerNeverDuplicatesTheEveryoneElseLayer`: a scene with both layers and talker 210 on the floor gives the Active Speaker layer the previous routed speaker, and no "Duplicate person slot refused" warning.
  - `EveryoneElseRenderPlan.ActiveSpeakerNeverBindsThePendingPerson`
- [ ] **Step 2: Build and run** `--gtest_filter=RouteSourcePolicy.*:EveryoneElseRenderPlan.*:SpeakerFloor*`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the Step 2 filter plus `ZoomEngine*`. Expected: pass.
- [ ] **Step 5: Docs.** `docs/reference/source-bus.md`: Active Speaker and Everyone else.
- [ ] **Step 6: Commit** `core: Active Speaker binds Everyone else for unrouted talkers`. Open PR 5 (Tasks 11-12) and merge it.

---

## Landing 6: control API and docs

### Task 13: Control actions and state, plus the doc pass

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs`.
  - `AssignInput` (`:1255`) checks `zoom-floor` **before** `zoom:`. It assigns `ShowInputKind.ZoomFloor`, or fails with the `ZoomFloorRefusal` text.
  - Add `zoom.floor.keepOff` and `zoom.floor.allow (participantId)` through `SetZoomSpeakerAsync` with actions `keep-off` and `keep-on`.
  - `zoom.speaker.status` includes `floor`.
  - Add the ids to the allowed-action list (`:76`).
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs`. Register the two actions. `input.assign` gets `sourceId` described as `zoom:<pid> | capture:<id> | media:<id> | zoom-floor`.
- Modify: `native-shell/CoreVideoPro.Control/ControlState.cs`. Add `public ControlFloorState? Floor { get; init; }`, with `public sealed record ControlFloorState(string? ParticipantId, string? PendingParticipantId, long? Since);`, mapped from the snapshot `floor`.
- Modify: `contracts/control.manifest.json` and `contracts/control.platforms.json` (Mac `blocked`, `blockedOn: "RC2"`, like `zoom.speaker.*`), plus `contracts/control.fixtures.json` (a `state.floor` sample). Regenerate.
- Modify the docs:
  - `CLAUDE.md`: the reference-table row for `source-bus.md` names "Everyone else (`zoom-floor`, floor director, audience strip, keep-off)".
  - `docs/reference/source-bus.md`: the final pass, including the control API.
  - `docs/zoom-audio-spec.md`: confirm the Task 3 section against the code.
  - `docs/BACKLOG.md`: the row from Task 1 gets its status and PR links.
- Test: `native-shell/CoreVideoPro.Control.Tests/ControlFloorTests.cs` (new), `ControlActionRegistryTests`, `ControlManifestExportTests`, `ControlPlatformRowsTests`

**Interfaces:**
- Consumes: the Tasks 8-10 shell types and the snapshot `floor`.
- Produces: `zoom.floor.keepOff`, `zoom.floor.allow`, `state.floor {participantId, pendingParticipantId, since}`, and `input.assign zoom-floor`.

- [ ] **Step 1: Write the failing tests.**
  - `ControlFloorTests.AssignZoomFloorCreatesTheInputNotAParticipant`
  - `ControlFloorTests.AssignZoomFloorIsRefusedAtTenFeedsAndInMeetingMix` (the exact status strings)
  - `ControlFloorTests.ASecondZoomFloorIsRefused`
  - `ControlFloorTests.StateFloorMirrorsTheSnapshot`
  - `ControlFloorTests.KeepOffAndAllowRoundTripThroughTheCore` (fake surface, serial acknowledged)
  - The manifest and platform-row tests pass after `npm run contract:generate`.
- [ ] **Step 2: Run** `--filter "ControlFloorTests|ControlActionRegistryTests|ControlManifestExportTests|ControlPlatformRowsTests"` and `npm run contract:check`. Expected: FAIL.
- [ ] **Step 3: Implement**, then regenerate the contracts.
- [ ] **Step 4: Run** the same commands. Expected: pass.
- [ ] **Step 5: Commit** `Control: Everyone else input, keep-off actions and state.floor; docs`. Open PR 6 and merge it.

---

## Landing 7: installed acceptance on the owner's PC

### Task 14: A real panel-shaped meeting on an installed build

**Files:**
- Create: `docs/qa/everyone-else-acceptance-2026-12.md` (rig, timeline, raw numbers, verdicts, the exact build and hardware)
- Create: `scripts/qa/everyone-else-verdict.py`. It reads the Program recording, the ISO `zoom-floor` file and the `COREVIDEO_AUDIO_DEBUG_DIR` per-source taps, and prints the verdicts below. Bot identity in each frame is the bot's solid colour from Task 1.
- Modify: `docs/BACKLOG.md` (result row)

- [ ] **Step 1: Package and install.** Build the matched shell, core and engine from `main`, package them (`docs/reference/beta-release-runbook.md`; memory: beta packaging), and install over the current version. Confirm that `--verify-licence-policy` says `enforced`.
- [ ] **Step 2: Rehearse it myself first** (memory: list gaps before the owner tests). Use the Task 1 bot rig on the test meeting with the owner-shaped fixture: 5 routed bots on Show Inputs, 25 unrouted, the host marked *Exclude from speaker director*, and one bot renamed to a `kCoreVideoJoinDisplayNames` entry. Run the scripted show below and the verdict script. Write down every gap before asking the owner.
- [ ] **Step 3: Run the scripted show (20 min).**
  - Everyone else is at slot 6, on the wall and in one scene. An Active Speaker scene is on Program, and the ISO `zoom-floor` is armed.
  - The script: single unrouted talkers; two and three unrouted talking at once; routed or unrouted interleaving; routing a talking bot mid-sentence and unrouting it; a pending bot whose camera is frozen (pending-timeout path); the floor incumbent leaving; and keep-off toggled on a talking bot.
- [ ] **Step 4: Check the verdicts.** Each is pass or fail.
  - **Exactly once:** no 10 ms window where a bot's tone is above −50 dBFS on both its strip tap and the `zoom-floor` tap. Each handover's dip is ≤ 10 ms. Each `handoverCutMs` value is reported.
  - **Kept off:** the renamed bot and the toggled bot are never on the `zoom-floor` tap. The host is on it (R6).
  - **Picture:** every Program frame around each floor switch is the previous bot or the new bot. There is no black frame and no third bot. The cut comes on the new bot's first frame.
  - **Timing:** measure the face-after-voice delay against the Task 1 prediction, and confirm no floor switch is faster than the 2000 ms hold.
  - **Budget:** 10 feeds at most, plus the pending feed (C2). No routed input loses video.
  - **ISO:** the `zoom-floor` file shows the bots in on-air order.
  - **Frames:** the per-frame delivery gate (CLAUDE.md) passes for Program and every output.
- [ ] **Step 5: Owner live test.** Hand over the gap list, the rehearsal numbers and the known limits (memory: list gaps). The owner runs a real panel-shaped meeting. Record the owner's verdict verbatim. Never claim stability beyond the window that was measured.
- [ ] **Step 6: Commit** `QA: Everyone else installed acceptance`. Open PR 7 and merge it.

---

## Self-review

- **Spec coverage.**
  - R1: Tasks 11 and 12.
  - R2: Tasks 8 and 9 (one per show, 10 feeds, slot position).
  - R3: Tasks 4 and 9.
  - R4: Task 2 (summing).
  - R5: Tasks 4, 7 and 12 (hold, and never binding the pending person).
  - R6: Tasks 2 and 4 (excluded still heard).
  - R7: Tasks 2, 6, 10 and 13 (automatic keep-off, toggle, engine drop before the ring).
  - Spec sections:
    - 5.1, including ISO: Tasks 7 and 8.
    - 5.2: Tasks 4 and 5.
    - 5.3: Tasks 2, 3, 9 and 10.
    - 5.4: Tasks 11 and 12.
    - 5.5: Task 10.
    - 5.6: Task 13.
    - 6 anti-goals: Tasks 3, 4, 9 and 14.
    - 7: Task 1.
    - 8: Task 4 (wrapper), the slot tier in Task 9, and the fixtures in the Global Constraints.
- **Invariants requested by the brief.**
  - A voice is never summed twice: `EngineAudienceMix.AVoiceIsNeverInBothOrNeither` and `EveryoneElseAudioTests.EveryVoiceIsOnExactlyOneStrip`.
  - Never in neither: `ZoomAudioCoverageTests.EverySourceHasASendRow`.
  - Sequential fades: `AudioDsp.FloorClaimHandoverNeverOverlapsAndDipsAtMostTenMs`.
  - Hold until the first frame: `EveryoneElseDirector.HoldsThePreviousShotWhilePending`.
  - Pending timeout: `...PendingTimesOutAndTheIncumbentStays`.
  - The floor replaced at once: `...IncumbentWhoBecomesASourceLeavesAtOnce` and `...IncumbentWhoLeavesIsReplacedAtOnce`.
  - Never binding while pending: `EveryoneElseRenderPlan.ARouteNeverBindsThePendingPerson` and `...ActiveSpeakerNeverBindsThePendingPerson`.
  - The 10-feed refusal: `ZoomFloorInputTests.AddingItWithTenZoomFeedsInUseIsRefused`.
  - The `programMix` refusal: `...AddingItInMeetingMixModeIsRefused`.
  - One per show: `...ThePickerOffersItOncePerShow`.
- **Type consistency.** These names are the same in every task that uses them: `EveryoneElseState`, `EveryoneElseDirector::candidates/state`, `floorKeepOffIds`, `ZoomRenderView::floorParticipantId / directedSpeakerOnFloor`, `EveryoneElseInput`, `NativeEveryoneElseState`, `ZoomFloorRefusal`, `MixerChannelSetPolicy.ZoomFloorSourceId` and `AudioHandoverMark`.
