# The Zoom feed (#1538 phase 2)

Spec: `docs/superpowers/specs/2026-12-23-audio-return-zoom-feed-design.md` §6.3, §7 phase 2, §8. Plan:
`docs/superpowers/plans/2026-12-23-audio-return-phase2.md`. Returns: `docs/reference/audio-returns.md`.

CVP joins a second Zoom meeting (meeting B) itself, sends Program and a return bus as its camera and mic, and
brings B's sound back as the "Zoom feed" Show Input with its own A1 strip.

## The feed's engine slot (lane L1)

- **Its own process.** `MediaCore::zoomFeed_` (`modules/ZoomFeedController`) owns a second `ZoomEngineRuntime` built
  with `ZoomEngineRole::Feed`. That runtime starts the same `corevideo-zoom-engine` executable with
  `--ipc-token <its own token> --feed` (`ZoomEngineRuntime::engineArgumentsForRole`,
  `ZoomEngineProcessOptions::extraArguments`), in its own kill-on-close job. Pipes and SHM names derive from the token,
  so nothing is shared with the main meeting's engine. The main runtime (`zoomEngineRuntime_`) is unchanged.
- **Isolation.** The controller has its own mutex and its own worker thread (the blocking join runs there, never
  on the main join worker or the command loop). A feed engine that crashes, hangs or exits can only turn the feed's
  state to `error` ("Feed engine stopped."): `ZoomFeedRuntime.FeedEngineCrashLeavesMainRuntimeUntouched` (the main
  runtime's state, process and pipe are byte-for-byte unchanged) and `FakeFeedEngineKilledMidShowLeavesMainEngine`
  (two real synthetic engine processes; the feed's is terminated and the main one still answers).
- **Identity** (owner ruling 2026-12-23). The feed joins as a guest with a display name (`SDK_UT_WITHOUT_LOGIN`:
  SDK auth (JWT or the public app key) authorises the app, not a user). For a meeting that requires sign-in, the
  join payload may carry a second Zoom account's `userZak`. The feed role never reads the operator's
  `COREVIDEO_ZOOM_USER_ZAK` / `ON_BEHALF_TOKEN` / `APP_PRIVILEGE_TOKEN` (`loadConfigForRole`) and never sends
  `end_other_meeting`: the operator's own account would hit `account-busy-elsewhere`.
- **Engine join line.** `"feed":true` on the `join` command (`ZoomEngineJoinCommand::feed`).

## Commands (shell -> core, answered without coreMutex)

- `zoom-feed-join {meetingUrl | meetingNumber, passcode?, displayName, returnBusId, sdkJwt?, userZak?}`. A bare
  meeting id in `meetingUrl` is accepted. Validated at once (`Enter a Zoom meeting link or ID.`,
  `Enter a display name.`, `Display name is too long.` (64), `Pick a return bus.`, `Leave the Zoom feed before
  joining again.`): a refused join changes nothing. A valid one answers `{ok, zoomFeed}` with status `joining` and
  runs on the worker.
- `zoom-feed-leave {}`: leaves, or cancels a join in progress (the join's cancellation check is the request
  generation). Idempotent.
- `JsonRpcServer::handleZoomFeedWithoutCore` answers both beside the `comms-*` lane; failures are
  `zoom-feed-refused`.

## State

Session snapshot top-level `zoomFeed` (copied at capture from the controller's published copy; the snapshot never
touches the feed engine):
`{status: off|joining|waiting_room|live|error, error, meetingId, displayName, returnBusId, account: guest|signed-in,
engineRunning}`. The worker re-reads the feed runtime every 250 ms while the feed is not off: a meeting that ends
under the feed reads `error` "Left the meeting."; a runtime error reads its last warning.
`contracts/observation.schema.json`: `zoomFeed` is in the qualification and control views (the typed shell model
binds it in lane L4).

## Synthetic engine

`corevideo-zoom-engine-fake --feed`: meeting B has no roster, no video and no churn; the meeting-mix tone is 550 Hz
(the main fake's is 330 Hz). Once joined it runs the real feed send path (below).

## The engine's feed mode (lane L2)

`corevideo-zoom-engine --feed` (`engine/engine-feed.{h,cpp}`, SDK side; `engine/feed/`, SDK-free and shared with the
synthetic engine and the tests):

- **No Comms.** A feed process never starts `EngineComms` and never routes `comms_*` lines (the comms files are
  untouched and stay byte-identical with CoreVideo Edge).
- **Before the join** (`EngineFeed::install`): original sound on the feed's own SDK instance (`IAudioSettingContext`:
  `EnableMicOriginalInput(true)`, then `EnableStereoAudio(true)`, `EnableHighFidelityMusicMode(true)`,
  `DisableEchoCancellation(true)` (all three valid only after original input), `EnableAutoAdjustMic(false)`,
  `EnableAutoJoinAudio(true)`; each code logged as a `feed_audio_setting` debug line), then
  `setExternalAudioSource(&FeedMic)` and `setExternalVideoSource(&FeedCamera, FrameDataFormat_I420_LIMITED)` (Meeting
  SDK 7.1.5 declares the frame format here, not on `sendVideoFrame`; the Program tap is BT.709 limited). The join uses
  `isMyVoiceInMix = false`, so B's mixed audio never carries our own send. In the meeting the engine unmutes its own
  audio and video (`feed_joined` codes logged); a host who blocks self-unmute wins.
- **The send path** (`feed::Runner`): opens the core's two feed regions by the engine's IPC token
  (`shared/feed-ipc.h`, below), retrying until they exist.
  - **Mic** (`feed::Pacer`, copied from the talkback pacer pattern, not shared with it): an absolute 20 ms grid
    (tick n at start + n x 20 ms; a late tick never shifts the next); 960 stereo 16-bit frames at 48 kHz per send
    (`ZoomSDKAudioChannel_Stereo`); primes 40 ms before playing; a dry ring sends silence, counts one underrun and
    each silent tick, and primes again; sends only inside `onMicStartSend`..`onMicStopSend` (a tick outside it is
    counted and its block dropped); a backlog above 120 ms is trimmed to 40 ms (oldest dropped, counted).
  - **Camera**: reads each new Program picture, keeps the send rate by timestamp, scales (area average, never up) to
    the send size, and hands it to `feed::AvAligner`. **Send size** (`feed::ChooseSendSize`): 1920x1080 at 30 fps,
    capped by `onInitialize` / `onPropertyChange`'s `suggest_cap` (16:9 kept, even dimensions; 640x480 -> 640x360).
  - **Lip-sync** (`feed::AvAligner`): a picture goes to Zoom in the pacer tick that sends the audio block whose 20 ms
    span holds the picture's timestamp: never before its sound, at most one block after. With no audio moving for
    200 ms (mic window shut), pictures go by the clock 60 ms after they arrived. Queue cap 8 (oldest dropped).
  - **`feed_state`** line once a second and on a change of mic, camera or suggestion: `mic`, `video`
    (`off|ready|sending`), `send_*`, `suggest_*`, `audio_ticks`, `audio_sends`, `audio_underruns`,
    `audio_underrun_ticks`, `audio_gated`, `audio_dropped`, `audio_lost`, `audio_send_errors`, `audio_max_late_ms`,
    `video_read`, `video_sent`, `video_skipped`, `video_dropped`, `video_send_errors`, `av_offset_ms`.
- **Feed SHM** (`shared/feed-ipc.h`; the core creates and writes, the engine opens read-only):
  `<prefix>feed_out_audio`, a 64-slot ring of 20 ms stereo 48 kHz int16 blocks stamped with the Program tick clock
  (per-slot seqlock; a lapped or torn slot is skipped and counted), and `<prefix>feed_out_video`, one I420 picture up to
  1920x1080 with its timestamp (single seqlock). `<prefix>` is `ipc_shm_prefix(<the feed engine's token>)`.
- **Synthetic engine**: `--feed` runs the same `feed::Runner` over sinks that accept everything once joined
  (`COREVIDEO_FAKE_FEED_SUGGEST=WxHxF`, default 1920x1080x30), so `feed_state` and its counters are real.
- **Core**: `ZoomEngineEventKind::FeedState` keeps the line (`ZoomEngineRuntime::feedEngineState`, cleared on Leave and
  engine loss); the controller publishes it in `zoomFeed` (`mic`, `video`, `sendWidth`, `sendHeight`, `sendFps`,
  `suggest*`, `audio {...}`, `videoFrames {...}`, `avOffsetMs`).
- **Proof**: `ZoomFeedPacerTest.cpp` (absolute grid with a 15 ms late tick, silence on underrun, priming, gating,
  backlog trim, send errors, the ring and slot layouts, send size, scaling) and `ZoomFeedAvAlignTest.cpp` (release
  with the matching block, the clock fallback, the queue cap, and end to end through the real regions and threads: a
  flash picture and a beep block stamped in the same tick leave within one block, picture never first).

## Core wiring (lane L3)

- **Outbound regions** (`modules/ZoomFeedOutbound`): once the feed is in meeting B, the controller's worker creates the
  two feed regions named from the feed engine's IPC token (a new engine process, a new token, new regions), and
  `MediaCore` writes them while the feed is `live`:
  - **Picture**: a live feed arms the Program NV12 tap (`renderPlan.fullProgramReadback`, Windows) like the virtual
    camera does, and `renderVideoOutputTick` (the 60 Hz output tick, which counts the live feed as a wanted output and
    skips the sender sync on a feed-only tick) hands
    the Program NV12 tap (the same 1080p BT.709-limited tap the recorder, NDI and the virtual camera read, so the
    trial watermark applies) and its `timelineTimestamp100ns` to `ZoomFeedOutbound::offerVideo`, latest-wins. The
    outbound's own writer thread keeps 30 fps by timestamp, converts NV12 to I420 and writes the slot: never the render
    thread, never `coreMutex`.
  - **Sound**: `runAudioOutputWork` takes the feed's return bus (`returnBusId`) after the return block, delays it with
    `zoomFeedAudioDelay_` exactly as Program recording audio is delayed (`ProgramAudioDelay`, the Program buffer's 2
    or 3 frames, so it lines up with the buffered picture), and writes it with the tick's `outputTimestamp100ns`
    (`pushAudio`: int16 stereo, 960-frame blocks, each stamped with its own first frame). A ring write, never a wait.
- **Meeting B's sound** (`ZoomFeedController::pollAudio`, called from `MediaCore::pollZoomAudioUnlocked`, outside
  `coreMutex`): the feed runtime's meeting mix (`zoom-mix`; our own voice is not in it) becomes mixer source
  **`zoom-feed`**; the feed's roster placeholders are dropped. In the meeting the controller syncs the feed runtime's
  spine with `startCapture` and one `meeting-audio` program subscription (raw media; B's host may have to grant
  recording first). `zoomFeed.audioBack`: `receiving` while B's mix arrived in the last second, else `waiting`.
- **Automatic exclusion**: while the feed is live, `gatherAudioOutputWork` adds `zoom-feed` to the exclude list of the
  return that feeds B (Program-minus mirroring and the aux rule then keep it out), and `runAudioOutputWork` drops any
  crosspoint from the `zoom-feed` strip into that return (manual mode). Other returns and Program are unchanged.
- **State additions**: `zoomFeed.audioBack`, `audio.blocksWritten`, `videoFrames.written` (the core's writer counters).
- **Proof**: `ZoomFeedToneTest.cpp` (the spec tone proof for the feed: 1 kHz on a guest and 440 Hz on `zoom-feed`,
  both in Program; the feed's return carries the guest within 0.1 dB of Program and the feed at or below -90 dBFS with
  nothing excluded by the operator; manual mode; an aux carrying the feed; other returns keep it; the feed's ring carries
  the return as 960-frame blocks stamped with the tick clock), `ZoomFeedOutboundTest.cpp` (ring stamps and PCM,
  a partial tick carried over, NV12 to I420, 60 to 30 fps by timestamp, an offer never waits on a busy writer),
  `ZoomFeedRuntimeTest.FeedMixAudioArrivesAsZoomFeedSource`, `ZoomFeedTone.LiveFeedArmsTheProgramTap`. A retired writer
  (Leave, a new engine token) is destroyed outside the controller's lock, since `gatherAudioOutputWork` reads it under
  `coreMutex`.

## Not yet

Lane L4 (Outputs row, credentials, `state.zoomFeed`, the Show Input and A1 strip). Mac: `docs/mac-parity-plan.md` §4
item 8.
