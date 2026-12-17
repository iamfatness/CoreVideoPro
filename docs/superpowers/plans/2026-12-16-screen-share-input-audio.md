# Plan — #1460 Zoom screen share as a Show Input, with its own audio strip

Owner rulings, 2026-12-16:
1. A new Show Input kind, "Zoom screen share", follows whoever is sharing. Its picture can go in any layer, and it gets its own A1 strip. The Automatic – Screen Share layer mode stays.
2. Share audio is always in the mix while someone shares with sound. The A1 fader and mute apply.

Decided defaults (not owner-ruled):
- One Zoom screen share input per show.
- In `programMix`, the Program sends for the share strip wait on the live mixed-audio check (Task 8).

Researched read-only at 0c50ed80 (base 2b7ab479).

## Findings

- **Engine (Windows).**
  - Callbacks:
    - `EngineAudio::onShareAudioRawDataReceived` (`engine-audio.cpp:266`) is an empty stub.
    - `AudioTarget` is at `engine-audio.h:52-63`.
    - `main.cpp:1630-1640` parses `subscribe_audio`.
  - Change:
    - Add a `share_audio` target flag.
    - The share callback writes to every share target, whatever `user_id` is, so a sharer change continues on the same ring with no re-subscribe.
    - The mixed callback (`:232`) skips share targets.
  - Beacon: `participant_id` stays the synthetic `0`. Add `sharer_id` for diagnostics only. Never use the sharer's id: `ZoomEngineState.cpp:200-205` and `:476-480` would put a placeholder frame on the sharer's own strip.
- **Engine (Mac).** `main-macos.mm`:
  - stubs at `:2202-2203` (use the `userID` variant);
  - `audio_init` at `:2242-2253`;
  - parse at `:2830-2837`;
  - mixed skip at `:2174`.
- **Fake engine.** In `fake-engine.cpp:1245-1265`, a uuid starting `screen-share-audio-` creates an `AudioToneTarget` at 880 Hz (the mix tone is 330 Hz).
  - It produces only while `share_sharer_now_locked()` != 0.
  - Reset `startedAt` and `packetsWritten` when a share starts, or the time with no share comes out as a catch-up burst.
- **Contract.**
  - Subscription kind `screen-share-audio`: `{participantId:"0", kind, purpose:"program", priority:1}`, which becomes uuid `screen-share-audio-0-program`.
  - The shell adds it whenever there is a sharer (`ZoomMediaSpinePayloadBuilder.cs:350-364`), never tied to a share route or share input.
  - Core changes:
    - `ZoomEngineRuntime.cpp:571` treats it as audio;
    - `:615` sets `command.shareAudio` (`ZoomEngineClient.h:41-42`);
    - `ZoomEngineClient.cpp:214-223` writes `"share_audio":true`.
  - Fixture: a sharer case in `contracts/tiles-spine.fixtures.json`, checked by Mac `ShellTestsTiles.swift:733` and Windows `TilesSpineFixtureTests.cs:23`.
- **Core mixing.**
  - `ingestAudioEventLocked` (`ZoomEngineRuntime.cpp:2277-2323`) sets the share uuid's `pendingKey = "zoom-share-audio"`, allowing pid 0. Keep a single share stream, like `mixStreamUuid_`.
  - `pollCompositorAudioFrames` (`:747-770`) sends the frame to MediaCore (`:7480`), which applies the fader law (`:7826-7860`): no strip or sends means the frame is dropped.
  - So the `zoom-share-audio` strip must always exist.
- **Double audio.** It is unknown whether Zoom's mixed callback already includes share audio; the SDK header `rawdata_audio_helper_interface.h:15-18` doesn't say.
  - `perGuestIso` (the default) is safe: `zoom-mix` has no Program sends (`StudioViewModel.cs:9709-9715`).
  - `programMix` needs a live check with `COREVIDEO_AUDIO_DEBUG_DIR`: compare `tap-ring-zoom-mix.f32` with `tap-ring-zoom-share-audio.f32`.

## Tasks (TDD)

1. **Core wire and ingest.**
   - Failing tests first, in `native/tests/ZoomEngineRuntimeTest.cpp`:
     - `ShareAudioUsesDedicatedShareAudioSubscription`;
     - `IngestsShareAudioPcmAsZoomShareAudio`;
     - `ShareAudioSurvivesSharerChange`;
     - `ShareAudioResumesAfterResubscribe`.
   - Code: `ZoomEngineClient.h/.cpp`, and `ZoomEngineRuntime.cpp` at `:571`, `:615` and `:2286-2321`. Close the share ring reader on unsubscribe (`:648-680`). `ZoomEngineState.cpp:204` tags stats by uuid kind, with no placeholder frame for share audio.
   - Verify: `corevideo-native-tests.exe --gtest_filter=ZoomEngineRuntime.*Share*`, then `scripts/test-native.ps1`.
2. **Windows engine.**
   - Code: `engine-audio.h/.cpp` and `main.cpp:1630-1640`.
   - Review against Task 1's wire tests; the live check is in Task 8.
3. **Fake engine, end to end through Program.**
   - Failing test first: a `--share-audio` leg in `scripts/validate-record-audio.mjs`, modelled on `--media`. Pass only if the recording is non-silent and mostly 880 Hz; a mute leg passes only if silent.
   - Optionally extend `scripts/qa/fake-share-smoke.py` to cover a stop and a sharer switch.
   - Code: `fake-engine.cpp`.
4. **Mac engine.**
   - Code: `main-macos.mm` at `:2174`, `:2202-2203`, `:2242-2253` and `:2830-2837`.
   - Verify: Mac CI and `scripts/macos-engine-live-test.py`.
5. **Windows shell: subscription and strip.**
   - Failing tests first:
     - `ZoomMediaSpinePayloadBuilderTests`: one `screen-share-audio` entry when someone shares, none otherwise.
     - The fixture case.
     - `MixerChannelSetPolicyTests`: `zoom-share-audio` is not a participant channel.
     - `StudioViewModel`: the routing matrix always has the row, and its Program sends are seeded in `perGuestIso`.
   - Code:
     - `ZoomMediaSpinePayloadBuilder.cs:350` and `MixerChannelSetPolicy.cs:17`.
     - `StudioViewModel.cs`: the row at `:4584` ("Zoom screen share"); `EnsureDefaultZoomShareAudioRoutingSends` beside `:9272`, separate from the participant seeder, which returns early at `:9701`; the label at `:11775`.
     - Exclude the id in `GuestAvSyncController.cs:46` and `JsonRpcServer.cpp:356`.
6. **Windows shell: the `ZoomScreenShare` Show Input kind.**
   - Failing tests first:
     - the roster round-trips the kind by name;
     - `IsAssigned` is true with no participant or device;
     - a layer using this input gets `Mode == ScreenShare`;
     - `IsShowInputAudioSource` is true, with routing id `zoom-share-audio`;
     - with the input in the show and someone sharing, share video is subscribed at `preview` even when no layer uses share mode.
   - Code:
     - `ShowInputModels.cs`: append the kind last; label `:108-118`; assigned checks `:125-130`.
     - `ShowInputRosterService.cs`: `:24-34`, a single "Current sharer" option at `:459`, and the switch cases at `:331`, `:550`, `:648`, `:749` and `:880-897`.
     - `SceneCanvasLayerViewModel.cs:452-461`.
     - `StudioViewModel.cs`: `:4620` and `:11737`.
     - `ShowInputSlotViewModel.cs`: `:219`, `:396` and `:526`.
     - `SourcesWorkspaceState.cs:23`.
     - The builder's "share input in show" flag.
7. **Mac shell (parity).**
   - Failing tests first: `ShellTestsLayerTargetsShare.swift`, `ShellTestsAudioPhase4.swift`, and the shared fixture.
   - Code:
     - `AppModel.swift`: slot kind `"zoom-share"` (`:230`), `bindSlot` (`:4396`, mirroring `:4588-4594`), `spineSubscriptionPayloads` (`:4249-4290`), and the routing rows (`:6172`).
     - `ZoomSourceBudget.swift:155`.
     - `AudioConsolePolicy.swift`: `shareAudioId` strip and default sends, near `:72` and `:175-200`.
     - The kind picker (`:3315`).
8. **Live check and docs.**
   - A guest shares a tab with sound, on Windows and Mac. Check the A1 meter, fader and mute; the Program recording; the virtual camera; and NDI. Change sharer mid-share, then stop the share.
   - Run the `programMix` mixed-audio tap check.
   - Docs: `docs/zoom-audio-spec.md`, `docs/reference/source-bus.md`, `docs/reference/gotchas.md:301`, `docs/mac-parity-plan.md`, `docs/superpowers/parity-2026-12/03-audio-comms.md:30,89`, `docs/superpowers/specs/2026-12-02-mac-parity-C03-zoom-screen-share.md:230`, `docs/BACKLOG.md`, and CLAUDE.md if a reference doc is added.

## Risks

- **Video subscribe for an audio kind.** If `:571` is not extended, the core sends a video subscribe; Task 1's first test covers this.
- **Stale ring reader after a re-share.** The core never closes the reader, the write counter restarts at 0, and the second share is silent. Covered by the `Resumes` test.
- **Fader law.** The strip must exist even when there is no share input, or ruling 2 fails.
- **Lip sync.** Share audio and share video lip sync is not measured; out of scope.
- **Mac signatures.** No Mac SDK headers are on this box; the callback signatures come from the existing stubs.
