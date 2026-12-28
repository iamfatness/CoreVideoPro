# Media is a persistent source (slice 1, 2026-09-10)

_Moved verbatim from `CLAUDE.md` (#737). Paths are relative to the repo root._

Slice 1 of `docs/superpowers/specs/2026-09-10-persistent-sources-design.md`: a
media asset is now one decoder with one clock, not one per bus.

**READ THIS FIRST: parts of this section were REPLACED by #535 slice 3b
(merged 2026-09-21, [#567](https://github.com/iamfatness/CoreVideoPro/pull/567)).**
The `preview:media:<id>` cue-poster namespace, the
`media:<id>:live:<n>` go-live generation, `MediaGoLiveLedger`'s operator-paused
set and the cue→Program decoder hand-off are all DELETED code — play/pause/cue
state lives in the core now, one source per asset. The paragraphs below are kept
because their reasoning is why the replacement has the shape it does; each one
says what its rule WAS and what took its place. The live rules are in "Slice 3b"
in the source-bus section below. **The T1.2 "pause is a clock state, not a new
decoder" reasoning is unchanged and still true.**

- **Same source id on both buses.** `buildPreviewCompositorRenderPlan` no longer
  renames every Preview media layer to `preview:<id>` — Program and Preview
  address the SAME source: `media:<assetId>` for a routed asset or still,
  `background:<assetId>` for a scene background. So the decoder owner runs one
  decoder (and `StillMediaFrameCache` one entry) for a background or still
  shared by both scenes, and a Take cannot restart it. (That owner was
  `modules::OwnedMediaFrameSource` until slice 3b; it is `core::MediaTransports`
  now, and the ids are unchanged.) **There WAS one exception,
  retired by slice 3b:** a paused, non-still `media-video` layer (a clip cue
  poster) still got a `preview:` key, because its paused poster frame was a
  different playback position from Program's rolling copy and the two must never
  replace each other in the frame set. Slice 3b removed the difference instead of
  the collision — a cue and its live clip are ONE entry with ONE clock, so the
  `preview:` namespace and the `pausedClipCue` re-key in
  `buildPreviewCompositorRenderPlan` are deleted and a clip on both buses shows
  one rolling picture by construction.
- **Route stills never reach a decoder.** A still on both buses arrives playing
  on Program and paused on Preview; the decoder owner skips `media-video` stills
  (`isStillImageMediaAsset`, the MF adapter's own filter), so they are served only
  by `StillMediaFrameCache` — no dead decoder threads, no false "two playback
  identities" warning. Background stills keep the decoder path. **Still true after
  slice 3b, one level up:** the filter now lives in
  `MediaCore::syncMediaTransportsDesired()`, which never puts a still in the
  desired set, so a still can never mint a `media:<assetId>` transport that would
  shadow the cache's own bus source.
- **The route wire carries the loop flag** (`mediaAssetLoop`, from
  `MediaRoutePlaybackService.IsLoopingAsset`), parsed at BOTH scene parse sites
  onto `SceneRouteState` and the layer — without it a looping route asset played
  once and froze. The preview-scene dedup signature includes the media path,
  playback key, playing and loop flags, so a change to any of them is applied.
  **Slice 3b:** `mediaAssetLoop` is still parsed and is now an input to the
  transport's desired row; the playback-key and playing halves of that signature
  went with the fields themselves.
- **Loop vs clip go-live policy — THIS WAS THE SHELL'S JOB UNTIL SLICE 3B, and
  is now the core's.** Slice 3b deleted the playback key, the generation and
  `MediaGoLiveLedger` outright: the core decides go-live from scene membership at
  command time ("enters Program → roll from 0", "stays on Program across a Take →
  nothing"), and the shell keeps only `AssetsEnteringProgram` + `ChooseAssetToPromote`
  to move the bin SELECTION. The rule as it stood, and why it was shaped that way
  (shell, `MediaRoutePlaybackService` /
  `TransportCoordinator` / `StudioViewModel`): a looping background asset (kind
  "background") plays under key `media:<id>` on both buses, identical to Program,
  matching §2 of the spec ("nothing" on go-live for loops; the one exception today
  is a loop only on the incoming scene of a held cold Take, which waits Cued, see
  "A cold loop or background waits Cued" below). A clip (non-loop)
  plays under `media:<id>:live:<n>` — paused on first frame while only in
  Preview, rolling from 0 with audio on only when it actually GOES LIVE. `n` is
  the `MediaGoLiveLedger` generation for that asset, which advances only when
  the asset enters Program for the first time — never on every Take, and never
  from Pause/Play on an already-live clip (pause is a clock state, below) — so a
  clip already playing on Program stays rolling across an unrelated cut. `ChooseAssetToPromote` /
  `ITransportHost.RecordProgramMediaGoLive` ran promotion only for the assets
  that actually went live, and never for a still (`SupportsPlayback` filter).
  `ChooseAssetToPromote` and the `SupportsPlayback` filter survive 3b;
  `RecordProgramMediaGoLive` does not.
  **Operator pause is PER-ASSET state, not "is it the selection"** — the rule
  survives slice 3b, its owner does not: pause is now the CORE's per-source
  transport state, set by the one-shot `set-media-transport` gesture and read back
  from `mediaSources[]`, so there is no shell-side paused set to keep in step with
  anything. As it was:
  `MediaGoLiveLedger` kept an operator-paused set — pausing a Program-routed clip
  added it, playing it removed it, the clip GOING LIVE cleared it — and
  `ShouldPlaySceneMediaRoute` / `ResolveSceneRoutePlayback` read that set (loops
  always play). Promotion only moves the selection, so a paused clip that stays
  on Program stays paused when another asset goes live; selecting a Program clip
  in the bin reports its real state instead of pausing it. Both of those
  properties still hold in slice 3b, for a better reason: the pause is a property
  of the core's transport, so nothing the shell does to the selection can disturb
  it, and the bin reads the state back rather than asserting one.
- **PAUSE IS A CLOCK STATE, NOT A NEW DECODER (T1.2, 2026-09-10).** `playing` used
  to be part of the decoder's identity in two places — the owned source's request
  key and the MF adapter's playback identity — so promoting another asset (or a
  bin-row tap) that flipped a clip's `playing` flag opened a fresh decoder: Pause
  cut to the clip's first frame, Play restarted it from 0. **Both identities now
  EXCLUDE `playing`.** `MediaPlaybackTimeline::configure` only resets (new epoch,
  `++generation`) on an identity change; a playing→paused transition freezes
  elapsed time at its current value, and paused→playing resumes from exactly
  that value (the epoch shifts by the paused duration). A paused clip HOLDS its
  on-air frame (same `frameId`, no read) rather than showing a poster; audio
  emits nothing while paused (not even silence) and resumes at the clock
  position — `MediaAudioWindows` keeps 200 ms of decoded-ahead history so the
  windows that would otherwise become a silent hole at the pause point are
  replayed instead of dropped, and resume re-times the already-prepared frames
  by the paused duration rather than snapping them to "now". The FFmpeg fallback
  path (ProRes, which cannot pause a running process in place) is stopped on
  Pause and restarted AT THE FROZEN CLOCK POSITION on Play — never from the top
  — with frame ids kept rising; a restart that fails keeps the resume pending
  and retries at the clock position on a bounded ladder (250 ms, 500 ms, 1 s,
  2 s, give up after 5 attempts), holding the paused frame and warning every
  poll, and a fresh operator Pause re-arms a resume that gave up (the FFmpeg
  tests self-skip with a `[ SKIPPED ]` stderr line, not a silent pass, when
  `C:\ffmpeg\bin` is absent from the build machine). In
  `MediaCore::renderSyntheticTick`, Program's media layers are gathered BEFORE
  Preview's are appended — Program-first ordering is what keeps Program
  authoritative when a shared source id (same clip on both buses) arrives
  paused on Preview: the Program request always wins the one shared clock (the
  owner let the FIRST request for a key win). **Slice 3b retired that whole
  race:** nothing is derived from the plan any more, so there is no per-tick
  request ordering to get right — the desired row for a source id carries
  `onProgram`/`onPreview` together and the state machine decides once, at command
  time. **Restart from the top used to happen ONLY via the go-live generation**
  (`media:<id>:live:<n>` advancing) — never from Pause, Play or a bin-row tap.
  Slice 3b keeps the property and drops the generation: a restart happens only on
  a transition the desired set names (entering Program from absent, leaving
  Program while cued, a path change). The Preview cue-poster exception named
  above is gone with it.
  **The shell surfaces the real on-air state, not "is it the selection"**
  (`MediaRoutePlaybackService.IsPlayingOnAir` / `ResolveTap`): the media bin
  row shows a rolling Program clip as playing even when it is not the current
  selection (`ApplyMediaSelection` calls `IsMediaAssetPlaying` per row), and
  tapping that row pauses it. That rule is unchanged; what carries it is not.
  It USED to be the ledger (`MediaGoLiveLedger.RecordPause`/`RecordPlay`, with
  `PlayMediaAsset` no longer restarting anything and `RecordRestart` deleted as
  dead code once its one caller was removed). **Since slice 3b the row reads
  `mediaSources[]` and the tap sends the one-shot `set-media-transport` gesture;
  the ledger is gone entirely.** **The transport toggle (`MediaPlaybackButtonLabel`,
  "Pause Program"/"Resume Program"/"Audition") still only reflects the
  SELECTED asset** — `FormatMediaPlaybackActionLabel` reads
  `SelectedMediaAssetPlaying`, not the tapped bin row's id, so it does not (yet)
  show an unselected rolling clip's state; only the bin row does. A tap on a
  looping asset (kind `background`) is always just a selection
  (`MediaTapAction.Select`) — a loop is always playing and has no useful pause
  state (since 3b, `decideMediaOperator` refuses pause/play for a loop outright). `TransportCoordinator.TakeAsync` (and
  `StudioViewModel.UpdateScene`) also calls
  `ITransportHost.RefreshMediaBinPlaybackIndicators` so a clip that LEAVES
  Program on a Take stops reading "playing" — `PromoteProgramMediaRouteToPlayback`
  only rebuilds the bin when something ENTERED — and it clears
  `SelectedMediaAssetPlaying` when the SELECTED clip itself is the one that
  left, so the transport toggle cannot keep reading "Pause Program" for a clip
  no longer on air. **It is called CONDITIONALLY, not on every Take** (folded
  in from a review pass): only when the Program media SET actually changed
  (`StudioViewModel.BuildProgramMediaRouteSignature` before vs after) AND
  `PromoteProgramMediaRouteToPlayback` did NOT already run (that call's own
  `ApplyMediaSelection` rebuild already gives every row — not just the
  promoted one — its current on-air state, so a second rebuild in the same
  Take would be pure waste). This is what keeps an automated Magic Scene Take
  between two non-media scenes from rebuilding `MediaBinGroups` on every cut.
  **A ROLLED-BACK TAKE RESTORES THE MEDIA SELECTION TOO (T1.3, #430).** The #286
  rollback (`CaptureTakeRollback`) only ever put the SCENES back. A failed Take
  kept the selection Promote had moved to a clip that went live. That clip was
  still marked playing and kept auditioning locally with audio, and the status
  said it was on Program. Worse, a Program clip X that LEFT on the failed Take
  had its playing flag cleared. The rollback put X back on air, still rolling,
  yet the toggle read "Resume Program", and pressing it paused X ON AIR.
  `TransportCoordinator.TakeAsync` now captures the selection
  (`ITransportHost.CaptureMediaSelection`) before and after the local mutations.
  On a SUCCESSFUL scene rollback the pure `TakeMediaSelectionRollback.Resolve`
  decides what stands: the pre-Take selection, unless the operator moved it
  while the sync was pending (their choice is kept, like the scene rollback's
  newer-edits rule); and for a clip on the restored Program, the playing flag
  and status come from the real on-air state (`IsPlayingOnAir`, which since slice
  3b reads the core's `mediaSources[]` rows rather than a shell-side paused set),
  never from the saved flag. One more case: if the operator picked a clip
  on the ATTEMPTED Program and the rollback takes it off air, it reads "<name> left
  Program" and is not playing. `RequestTakeReconciliation` runs right after the scene
  rollback, before `RestoreMediaSelectionAfterRollback`, so a throwing restore
  cannot skip it. The restore then rebuilds the bin ONCE. A refused rollback
  restores nothing. The go-live
  ledger and the paused set were deliberately NOT rewound — and since slice 3b
  there is neither: the core's transport state is the only play state, so a
  rollback has nothing of the kind left to rewind. Tests:
  `TransportCoordinatorTests.Take_Rollback*` and
  `Take_RefusedRollbackLeavesTheSelectionAlone`.
  Tests: `native/tests/MediaPlaybackTimelineTest.cpp`
  (`MediaPlaybackTimeline.PauseFreezesElapsedAndResumeContinues`,
  `MediaTransports.PauseAndResumeKeepOneDecoder` /
  `PauseHoldsTheOnAirFrame` / `NoAudioWhilePausedAndAudioResumes` — the
  `OwnedMediaFrameSource.*` cases under their post-3b owner),
  `native/tests/MediaCoreCommandTest.cpp`
  (`AFailedFfmpegResumeRetriesAtTheClockPositionNeverFromTheTop`), and
  `MediaRoutePlaybackServiceTests` (`ResolveTap_*`, `IsPlayingOnAir_*`,
  `SelectedAssetLeftProgram_*`) / `TransportCoordinatorTests`
  (`Take_RefreshesTheMediaBinWhenAClipLeavesProgramWithNothingGoingLive`,
  `Take_DoesNotDoubleRefreshWhenPromoteAlreadyRebuiltTheBin`,
  `Take_DoesNotRefreshTheMediaBinWhenTheProgramMediaSetIsUnchanged`) on the
  shell side.
- **A CUED CLIP HANDS ITS WARM DECODER TO PROGRAM (T1.11 / #449, 2026-09-12) —
  REPLACED BY SLICE 3B, 2026-09-20.** The hand-off, `modules/MediaCueHandoff.h`,
  `adoptCuedDecoders` and `Entry::everPlayed` are all DELETED. What replaced it:
  a cue and its live clip are ONE source id and ONE entry, so entering Program is
  an in-place **Resume** of the decoder that was already posting frame 0 — there
  is no arriving request to match, nothing to re-key, and none of the five
  conditions below to get right. The reasoning is kept because it is why the
  replacement is shaped the way it is (and trap 2 below — dropping the queued
  frames scheduled against the paused epoch — survives inside the Resume action).
  As it was:
  The Preview cue poster (`preview:media:<id>`) and the rolling Program source
  (`media:<id>`) are two decoders, because a clip changes identity TWICE on
  go-live: the `preview:` namespace collapses, and `MediaGoLiveLedger` advances
  the generation baked into the playback key (`media:<id>:live:<n>` ->
  `:live:<n+1>`). So the arriving request matched no entry, a cold decoder
  opened, and for the ticks before its first frame `resolveLayers` painted
  `colorFromParticipantId` over PROGRAM — the placeholder flash. Now
  `OwnedMediaFrameSource::adoptCuedDecoders` RE-KEYS the cue's entry onto the
  live request instead of retiring it. `Entry` is a `shared_ptr` whose worker
  holds its own reference, so the hand-over is a map re-key: the decoder and its
  held poster never notice. **This is not an exception to the go-live contract,
  it IS the contract** — the cue poster sits paused at frame 0
  (`MediaVideoPresentation::hold` shows the first prepared frame and never
  advances), so resuming it is exactly "roll from 0, audio on".
  **The decision is pure** (`modules/MediaCueHandoff.h`, the
  `CaptureReaderStallPolicy`/`TakeRecordPolicy` shape) and every condition is
  required: same asset id AND same path (a repointed bin row holds the old
  file's pictures), same loop flag, the retiring `sourceId` is exactly
  `"preview:" + arriving.sourceId`, the arriving generation is exactly the
  retiring one +1, and — the load-bearing one — **the cue NEVER ROLLED**
  (`Entry::everPlayed`). A decoder that has played is at an arbitrary position,
  and adopting it would put a clip on air mid-roll while the take record still
  read `cut`. Two candidates for one arrival is refused loudly and cold-starts:
  never guess which cue is the predecessor.
  **Three traps, each found by a test that failed first:**
  1. **It runs on the REQUEST path (`selectVideo` / `pollMediaAudioFrames`),
     never in `manage()`.** That is the difference between one flashed frame and
     none — the request set changes on the take tick, but `manage()` is a
     separate thread on a 2 ms wait, so an adoption deferred to it lands a tick
     late. Adoption starts no thread and does no I/O, which is what makes it
     safe on the caller's path where creating a worker would not be.
  2. **The queued frames are DROPPED (`MediaVideoPresentation::dropQueued`),
     `current_` is kept.** They were scheduled against the cue's paused epoch
     and can never come due on the go-live clock, so keeping them freezes the
     clip on its poster forever. The held poster is what covers the refill.
  3. **The OWNER names the source, not the decoder.** Every decoder stamps
     `participantId` from the layer it was handed, so `selectVideo` re-stamping
     it is normally a no-op — but an adopted poster was decoded under the
     `preview:` id, and the compositor looks a media layer up by the LIVE source
     id. Without the re-stamp the hand-off delivered a frame nothing could
     match and Program painted the placeholder anyway.
  The take record now reads `missingSources=[]` for this case because the cold
  start stopped happening — **the judge was not touched, and must not be**.
  Tests, as they were: `MediaCueHandoffTest.cpp` (every refusal),
  `OwnedMediaFrameSource.ACuedClipHandsItsWarmDecoderToProgram` /
  `ACueThatAlreadyRolledIsNeverHandedOver` /
  `AnAdoptedCueRollsInsteadOfFreezingOnItsPoster` / `AnAdoptedCueTurnsItsAudioOn`
  — all deleted with the hand-off. What survives and now covers the property is
  `MediaTransports.ACuedClipEnteringProgramRollsTheSameDecoderWithAudio` /
  `LeavingProgramWhileCuedRestartsBehindTheHeldFrame` and
  `ProgramPixelContinuity.ACuedClipTakenToProgramNeverShowsThePlaceholder` (the
  end-to-end pixel proof, unchanged as a test, now driven by a REAL
  `core::MediaTransports` over a real decoder factory).
  **A clip never cued in Preview** has no warm decoder to adopt; the cold-cut
  hold below (#449 step 1, then the lossless cold cut of 2026-12-11) keeps the
  outgoing picture on Program until it is ready. `scripts/qa/media-take-ab.py
  --skip-cue` was the control run for that gap; Task 9 re-ran it against the hold
  (2026-12-12, new `--record-only` mode, commit `0be63fc2`, real clips, Program
  recorded): see "Real-app check" below.
- **The 16-decoder cap warning names the refused source** instead of just stating
  the count, and a loud, once-per-id `[media-playback]` warning fired when two
  different playback identities requested one source id — a real risk once media
  sources outlived buses (spec §5 risk called out up front). **Slice 3b:** the cap
  and its rate-limited `[media-decoder]` refusal moved into `MediaTransports`; the
  two-identities warning is gone because the collision is impossible by
  construction — one source id is one entry with one identity.
- **A clip ends when its decoder says its audio ended, not on an empty poll
  (#1321, #1323, 2026-12-05).** `MediaTransports` ends a non-looping clip once the
  video reader is at EOS, every prepared frame is on air, and the audio tail is
  delivered. `IMediaVideoPrefetch::mediaAudioEnded()` says whether the decoder's
  audio reader has reported its end. `MediaClipDecoder` (Mac) and the Windows Media
  Foundation adapter both report it; a reader that is open and has not reported end
  of stream is behind (asynchronous, Pending), not finished. With no reader (not
  opened, failed open, no audio track) it is true and the old rule applies. Audio
  that outlasts the picture (a music tail, a VO over a held end card) keeps the clip
  Live while windows keep arriving: `kEndedAudioDrainCapMs` (500 ms) then measures
  from the last window delivered, and that audio also counts as progress for the
  6 s no-new-frame backstop. A reader that stops producing without reporting its end
  is still ended 500 ms after its last window. A decoder that cannot say keeps the
  cap from the video's EOS. Tests: `MediaTransports.AClipWhoseAudioOutlastsItsVideo*`,
  `AnAudioReaderThatStallsForeverAfterTheVideoEndsStillEndsTheClip`,
  `MediaFrameSourceCompatibility.MediaFoundationReportsTheRealEndOfClipAudio`
  (Windows production build only: the hosted Windows job compiles but does not run
  it).
- **A cued clip is heard from its first audio sample on the Take (#1322,
  2026-12-05).** While a clip is cued (not playing, never rolled) the transport
  worker calls `IMediaVideoPrefetch::primeMediaAudio()` every pass: `MediaClipDecoder`
  and the Windows Media Foundation adapter open the audio reader at 0 and buffer up
  to eight 20 ms windows, emitting nothing (failures stay silent there; the playing
  poll warns as before). At the first roll the clip clock starts on the next audio
  grid slot not yet taken (`entry->audioNextTime`, from 20 ms before to 40 ms after now), so that
  slot is media sample 0; the picture moves by the same at most 20 ms. Before: a
  Take lost the reader's open time plus 0-20 ms of grid phase (lockstep: 74 ms with
  a 60 ms open). A **cold cut** (never cued) is cued and primed the same way during
  the cold-cut hold below, so it is heard from its first sample too. A clip opened
  Live with no hold (a scene load that is not a Take) still loses its reader's
  open time, stated at the transport level by `AColdCutLosesOnlyTheAudioReadersOpenTime`
  (60 ms with a 60 ms open; was 80). Tests:
  `MediaTransports.AClipCuedInPreviewIsHeardFromItsFirstAudioSampleOnTheTake`,
  `MediaFrameSourceCompatibility.MediaFoundationPrimedWhileCuedIsHeardFromItsFirstSample`
  (real MF decoder; fails with priming disabled).
- **A clip's sound plays with its picture: the Windows decoder applies the MP4/MOV edit
  list (#1409, 2026-12-14).** Media Foundation's MPEG-4 source ignores `elst`: it reports
  an AAC track's encoder priming (FFmpeg 1024 samples, Apple 2112) as the first 21-48 ms of
  the clip, shows a B-frame H.264 track's first picture at its composition delay (66.7 ms
  for two B-frames at 30 fps), and does not apply empty edits. FFmpeg and AVFoundation
  apply edit lists, so the file plays in sync everywhere except our Windows clip path, and
  Program (and every Program recording) carried the clip's audio 21 ms late on FFmpeg
  AAC, 48 ms late on an iPhone MOV, or 26-45 ms EARLY on a B-frame H.264 file. The four
  2026-12-12 Program recordings of `flash-beep.mp4` measured +13.6 to +22.9 ms; less the
  21.3 ms priming that leaves -7.7 to +1.6 ms, inside one 60 fps frame (inferred: the app
  run was not repeated, see the #1409 PR).
  `Mp4EditList` (portable) reads each first `vide`/`soun` track's edit by walking box
  headers (no `mdat` or sample tables read); `MediaFoundationMediaFrameSourceAdapter` maps
  every video and audio sample time through it (`presentation = media - mediaStart +
  emptyLead`), seeks the audio reader in media time, drops audio before the edit (the
  priming) and after its end (so a loop repeats at the edit's length, the same period as
  its video; before, `flash-beep.mp4`'s 673,792 decoded samples made each audio loop
  37 ms longer than its 14.000 s video loop, computed, not measured on air). One edit per track is
  modelled; more edits are logged loudly (`[media-edit-list] ... MORE EDITS THAN
  SUPPORTED`) and only the first media edit applies. Each open logs the edit it applied.
  Measured through the decoder on a synthetic clock (opt-in
  `MediaFrameSourceCompatibility.MeasureAvSyncOfRealFlashBeepClips`,
  `COREVIDEO_MEASURE_AVSYNC_CLIP=<path>|...`): `flash-beep.mp4` audio +21.354 ms before,
  +0.021 ms after on all eight flashes; a two-B-frame clip -45.250 ms before, +0.083 ms
  after; `IMG_8393.MOV` first audible 47.979 ms before, 0.083 ms after. The recording
  writers add nothing: Program and ISO files written with a flash and a beep at the same
  timeline instant read back at 1000.000 ms / 1000.000 ms in both (ffmpeg agrees), no
  edit list in the file, so the Media Foundation AAC encoder leaves no priming in them.
  Tests: `Mp4EditList.*` (parser and chunk trim),
  `MediaFoundationMediaFrameSource.ContainerEditListsKeepAClipsFlashAndBeepTogether`
  (embedded FFmpeg fixture; flash 566.667 ms and beep 521.396 ms before, both 500 ms
  after), `EncoderRecordingSession.MediaFoundationProgramAndIsoKeepAFlashAndBeepTogether`
  (a guard: the writers were already exact). The Mac decoder (AVFoundation) applies edit
  lists itself and is unchanged.
- **Audio Media Foundation refuses plays from an FFmpeg copy; the A1 strip says why a clip
  is silent (#1577, fixes #1407, 2026-12-25).** Owner report on beta 6755e98: "every media
  clip plays silent". The two clips played were an OBS recording (AV1 video, **float PCM**
  `pcm_f32le` audio in MP4) and a ProRes `.mov` with no audio track. Media Foundation opens
  the OBS file's video but its audio open fails (`openAudioReader`), and there was no audio
  fallback (the FFmpeg fallback was video only), so the clip played silent; the ProRes clip is
  silent by nature. In both cases the A1 media strip just sat flat: the decoder warning
  reached only snapshot diagnostics.
  **The fix keeps the one audio path.** When Media Foundation refuses a clip's audio for any
  reason other than "no audio stream" (`MF_E_INVALIDSTREAMNUMBER`), the Windows decoder asks
  `MediaAudioProxyCache` (portable, `native/src/modules/`) for a converted copy: FFmpeg
  (`ffmpegExecutablePath()`, the same resolution as the video fallback) runs
  `-map 0:a:0 -vn -af aresample=first_pts=0 -ar 48000 -c:a pcm_f32le -f wav` ONCE on
  the cache's single background thread (never on a media worker, never blocking a poll; the
  channel layout is kept so Media Foundation maps it to stereo as for its own decodes, where
  FFmpeg's mono upmix was 3 dB lower), into
  `<cache>/<key>.wav.tmp`, renamed into place when done. The Media Foundation audio reader then
  plays the WAV, so priming (#1322), loops, pause, resume and seek are the code they were.
  The cache is `%LOCALAPPDATA%\CoreVideoPro\media-cache\audio\` (`COREVIDEO_APP_DATA_DIR\media-cache\audio`
  in an isolated run, `COREVIDEO_MEDIA_CACHE_DIR\audio` to override; the native test main points
  it under `%TEMP%`). The key is a hash of the normalized lower-case path, the size and the
  last-write time: a changed file converts again, an unchanged one is reused across sessions.
  The folder is bounded at 4 GiB, oldest-used WAV first (a WAV open in a reader is skipped).
  **Edits are not applied twice:** FFmpeg applies the container's edit list while decoding
  (priming trimmed; `aresample=first_pts=0` pads a delayed track's lead with silence so WAV
  sample 0 is presentation 0; without it a track starting 0.478 s in lost its lead, measured),
  so audio read from the proxy uses an identity edit in the chunk trim, the seek and the loop
  end (`audioEdit(state)`); the video keeps the MP4 edit.
  **Conversion is kicked at cue time** (`primeMediaAudio`) as well as by the playing poll, so it
  is usually ready before the Take. While it runs the clip's audio status is `converting`: the
  clip is silent, `mediaAudioReady()` is true (a conversion never holds a Take) and
  `mediaAudioEnded()` is false (its audio is coming). When the WAV is ready the next poll opens
  it at the clip clock's position, so a clip taken mid-conversion gains its sound mid-clip.
  "matches no streams" from FFmpeg means no audio track (status `none`, no warning, as for
  Media Foundation). FFmpeg missing, failing, or a WAV that will not open: status
  `unavailable`, the existing "could not be opened for Program audio" warning now carries the
  reason, and it is not retried until the clip is cued again. Every step is one `[media-audio]`
  line in `media-core.log` (refusal with its HRESULT, ffmpeg start with pid and resolution,
  converted with time and bytes, no audio track, AUDIO UNAVAILABLE with FFmpeg's stderr tail).
  **Status, end to end:** `IMediaVideoPrefetch::mediaAudioStatus()` (`MediaAudioStatus`:
  `ok`, `none`, `converting`, `unavailable`, `unknown` when the decoder cannot say, which is
  every decoder but the Windows one today) -> `MediaTransports` entry/row -> snapshot
  `mediaSources[].audioStatus` -> `NativeMediaCoreMediaSource.AudioStatus` ->
  `MediaAudioStripStatus` (shell): the "media" strip reads the clips on Program, else those cued
  in Preview (a `media:<assetId>` strip reads its own clip; backgrounds ignored), worst first
  (unavailable, converting; `none` only when every clip read has no audio) -> the strip's
  amber label under the gain (`No audio`, `Converting audio`, `Audio unavailable`; nothing
  when ok) and `state.audioStrips[].audioStatus` for remote A1 pages.
  Tests: `MediaAudioProxyCache.*` (one conversion, reuse across sessions, size/mtime key,
  failures, the bound), `MediaFrameSourceCompatibility.FloatPcmMp4PlaysThroughTheFfmpegAudioProxy`,
  `NoAudioTrackIsNoneAndAacNeedsNoProxy`, `AudioNoDecoderCanPlayIsUnavailable` (real Media
  Foundation decoder, FFmpeg-made fixtures; they print and pass without FFmpeg),
  `MediaTransports.PublishesTheDecodersClipAudioStatus`, shell `MediaAudioStripStatusTests`,
  the `audioStatus` round trip in `NativeMediaCoreStateMapperTests`. Opt-in evidence on real
  files: `MediaFrameSourceCompatibility.MeasureAudioPeakOfRealClips`
  (`COREVIDEO_MEASURE_AUDIO_PEAK=<path>|...`, `COREVIDEO_MEASURE_AUDIO_SECONDS`).
  Measured 2026-12-25 on the owner's clips (Windows dev build, Release): Media Foundation
  refuses the OBS file's audio with `MF_E_TOPO_CODEC_NOT_FOUND` (0xC00D5212); its 3:24 of
  stereo float audio converted in 607 ms to a 78 MB WAV; through the decoder its whole length
  peaks at -6.1 dBFS and its first 10 s at -56.6 dBFS, matching FFmpeg's `volumedetect` on
  the source (-6.1 / -56.7 dB), so "silent" in a short test of that clip is its quiet opening.
  `flash-beep.mp4` (H.264 + AAC) plays through Media Foundation, no proxy, first 10 s peak
  -5.9 dBFS. `OH2_EarthBG_03-HQ.mov` reports `none`. Not yet verified in the running app on
  a live show (the A1 label and the Program mix with a converted clip).
- **Windows clips decode on the GPU into GPU frames (#1590, 2026-12-25).** Owner report on beta
  260543d: an AV1 1080p29.97 clip (`stinger\2025-03-08 16-06-22.mp4`, an OBS recording,
  about 15 Mbit/s) stuttered on Program. Two control-API snapshots 10 s apart: decoded 29.09/s,
  presented 17.71/s, `lastDecodedAgeMs` up to 116 ms. Cause: the Media Foundation video reader
  had no D3D device manager (no DXVA, so AV1 decoded in software) and asked for RGB32 with
  `MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING` (a CPU colour conversion per frame), then a CPU
  alpha pass and a CPU→GPU upload.
  **The path now** (`native/src/modules/MediaGpuVideoFrames.{h,cpp}`):
  - **One decode device per adapter, shared.** The Program compositor's adapter is the first
    non-monitor `D3DVideoConsumer` (frames are shared by handle, which only works on one adapter).
    A process-wide registry holds one D3D11 video device per adapter (multithread-protected,
    behind an `IMFDXGIDeviceManager`), with its video processors and BGRA targets cached per
    conversion shape (at most 8). Every clip decoder on the adapter uses it through its own device
    handle; `LockDevice` serializes each clip's short sequences with each other and with Media
    Foundation's decoder threads. Measured: two 4K60 clips run the same on the shared device as
    on a device each (4-6 skipped vs 0-5 in 60 s).
  - **The reader** (`openGpuVideoReader`) gets the manager (`MF_SOURCE_READER_D3D_MANAGER`), has
    converters disabled (`MF_READWRITE_DISABLE_CONVERTERS`, so no CPU conversion can be slipped
    in) and asks for NV12, then P010 (10-bit).
  - **Conversion.** Each sample's `IMFDXGIBuffer` surface goes through the GPU video processor
    (driver auto-processing off, opaque alpha, cropped to the display aperture, so a 1920x1088
    H.264 surface gives 1920x1080) into BGRA, then `CopyResource` into the clip's shared
    `D3DVideoFramePool` (the WGC capture leases). **Colour is converted the way the CPU path
    converts it: YCbCr matrix and range only, never primaries or transfer.** BT.601/BT.709 use
    the D3D11.0 colour-space description, which carries no primaries, so no driver gamut-maps
    SD. Unlabelled video: BT.709 from 720 lines, BT.601 below, studio range. **BT.2020** (needs
    `ID3D11VideoContext1`) keeps its primaries and transfer in the output: an HDR10 (PQ) clip is
    shown PQ-coded on the SDR Program, **not tone-mapped** (washed out, as on the CPU path);
    without `ID3D11VideoContext1` a BT.2020 clip takes the CPU path. **Full range is honoured:**
    the GPU matches FFmpeg within 1 level on a full-range H.264 file; Media Foundation's CPU
    converter does not (it expands it as studio range: up to 18 levels off, measured).
  - **Pools sized to what a clip holds: 5 production slots** (the playout queue takes a frame
    only while it holds fewer than 3, so queue + the frame being written are 3; + the frame on
    air; + one older frame still in a Program GPU read or the compositor's per-source texture
    cache) and **5 monitor slots** while a monitor consumer exists (queued frames carry their
    monitor copy; the monitor cache keeps one last-good image). 1080p: 40 MiB per pool; 4K:
    158 MiB. With every production slot lent the decoder waits (back-pressure, never loss); a
    frame that finds no free monitor slot has no monitor copy and monitors hold their last
    picture of the clip (`MonitorInputCache`), never blank. A pool is rebuilt only when its size
    or its own consumer set (this adapter's production, or monitor, consumers) changes; a
    rebuild the budget refuses while the old pool still fits keeps the old pool. **The budget is
    checked before any allocation, and a failed build is not retried until its consumer set or
    size changes or 2 s pass (#1602).** Before, a refused build was retried on every frame: each
    try created shared textures, opened them on every consumer and made queries until the
    budget tripped, all under the device lock that every clip and every Media Foundation decoder
    thread waits on. Consumer sets are recomputed only when `D3DVideoConsumers::revision()`
    moves.
  - **Completion wake, short waits.** A frame's GPU work is fenced (`ID3D11Fence`, the fence
    after the copies) and the fence's event is a thread-pool wait that calls the clip's
    `mediaWake_`. The clip's worker blocks at most 3 ms polling; a frame not done by then is
    published by the pass the wake starts, and the next frame is started as soon as one is
    published, so decode, conversion and presentation overlap. (A 50 ms blocking wait worked
    for video but held that clip's audio and control polling; a 4 ms wait with no wake left
    frames waiting for the next render tick: 54-78 skipped per 60 s. The short wait must poll,
    never wait on the event: an auto-reset event consumed there lost the wake, 14 skipped.)
    `MF_LOW_LATENCY` made AV1 worse (400 ms gaps) and is not set. No D3D11 fence (pre-1703
    drivers): polled, with the render tick's wake, logged once. A clip whose wake cannot be set
    up (`CreateEventW` / `RegisterWaitForSingleObject` failing) is refused, loudly. At teardown
    the wait is unregistered (blocking on a running callback: safe, because the callback takes
    only the entry's mutex and the decoder is destroyed on its worker with that mutex free) and
    the event is closed only once the shared fence has passed the clip's last value (else it is
    left open, logged, rather than signalled after reuse).
  - **Loops seek, they do not reopen.** A GPU reader loops by `SetCurrentPosition` to the start
    (the edit list's media start), keeping its DXVA decoder; reopening cost a 4K decoder 250+ ms
    (`[media-decoder] ... GPU reader open took N ms`, logged from 250 ms) and held the picture at
    every loop point. The CPU path still reopens.
  Presentation is otherwise unchanged: the frame's due time is the same edit-list presentation
  time (#1409) the CPU path stamps, and pause/resume, posters and the cold-cut paths are the same
  code. Audio is untouched (#1577's WAV proxy stays).
  **Fallback, loud and visible.** The CPU path (RGB32 through Media Foundation, else FFmpeg)
  runs when there is no GPU compositor, the device cannot be made, the codec has no NV12/P010
  decoder output, the decoder returns system-memory frames, the frame budget refuses the pool,
  or a device step fails. One line per change of path or reason per clip identity (a loop is
  silent): `[media-decoder] <path>: software decode (<reason>)`, or `hardware decode (GPU frames
  on <adapter>)`. A budget refusal reads `residency-budget: 3840x2160 needs 158 MB, 400 MB of 512
  MB GPU frame budget in use`. A mid-clip switch (either way) reopens at the last frame shown
  (seek, then skip frames already shown); never from the top, never a repeat.
  **Retry.** A codec refusal holds for the clip's identity. A refusal that can go away (no GPU
  compositor, the budget, a removed device, a step failure) is retried while the clip plays: on
  any change of GPU consumers (the Program compositor registering after the clip opened) or every
  2 s, after a cheap check (a compositor exists, the budget has room for the pool **and one
  rebuild of it**), so a cause that persists never costs a reopen. A GPU attempt that passed the
  check and still failed before publishing a frame doubles the wait, up to 60 s (a 4K GPU
  reopen costs 250 ms to 1.4 s, so a clip at the edge of the budget must not flap). A removed device, or a Program compositor now on another
  adapter, makes the clip leave its frame source and take a new one on the right device.
  **Status:** `IMediaVideoPrefetch::mediaVideoDecode()` (`hardware`, `software`, `unknown` before
  the first frame, for a still, or on a decoder that cannot say) and `mediaVideoDecodeReason()`
  -> `MediaTransports` row -> snapshot `mediaSources[].videoDecode` / `videoDecodeReason` ->
  `NativeMediaCoreMediaSource.VideoDecode` / `VideoDecodeReason`. The Media page's clip row shows
  "Software" for it (#1670, below). "Hardware" means the decoder handed D3D11 frames:
  on an RTX 4090 Media Foundation does that even for MPEG-4 Part 2 and Motion JPEG.
  **Measured 2026-12-26, RTX 4090, Release dev build, isolated harness** (opt-in
  `MediaFrameSourceCompatibility.MeasureRealTimePlaybackOfConfiguredClips`:
  `COREVIDEO_MEASURE_PLAYBACK=<path>|...`, `COREVIDEO_MEASURE_PLAYBACK_SECONDS` (60),
  `COREVIDEO_MEASURE_PLAYBACK_CPU=1` for the CPU path, `COREVIDEO_MEASURE_PLAYBACK_TOGETHER=1` to
  play them at once; the media worker, a 20 ms audio pacer and a 60 Hz `selectVideo` tick, 60 s
  after a 2 s warm-up; "audio late" = a pacer slot with no window once the clip's audio started):

  | Clip | Path | decoded/s | presented/s | skipped | queue empty | audio late | process CPU (one core) |
  |---|---|---|---|---|---|---|---|
  | owner AV1 1080p29.97 | CPU (before) | 29.28-29.75 | 28.57-28.92 | 45-52 | 469/1800 | n/m | 139-146 % |
  | owner AV1 1080p29.97 | GPU | 29.97 | 29.97 | 0 | 0/1800 | 0 of 2999 | 29 % |
  | 4K60 H.264 (generated, 30 s loop) | CPU (before) | 17.13 | 17.10 | 2 | n/m | none | 188 % |
  | 4K60 H.264 | GPU | 60.00 | 59.98 | 0 | 0/1800 | none | 6 % |
  | 4K60 HEVC (generated, 30 s loop) | CPU (before) | 16.58 | 16.55 | 2 | n/m | none | 189 % |
  | 4K60 HEVC | GPU | 60.00 | 59.98 | 0 | 0/1800 | none | 5 % |
  | all three at once: AV1 | GPU | 29.98 | 29.97 | 0 | 0/1800 | 0 of 2999 | 40 % (all) |
  | all three at once: 4K60 H.264 | GPU | 59.88 | 58.17 | 103 | 86/1800 | none | |
  | all three at once: 4K60 HEVC | GPU | 60.00 | 58.48 | 90 | 79/1800 | none | |

  **That last case was #1602, fixed:** each clip's video and audio source readers left every
  stream of the file selected, and Media Foundation queues a selected stream's unread samples
  without bound. The owner's AV1 clip has float PCM audio (one MP4 sample per audio frame, 48000 a
  second), so its video reader grew the process by ~34 MB/s; an AAC clip's audio reader queued its
  video (~4 MB/s). The growing queues slowed every reader in the process: the 4K readers' first
  frame after each loop seek took 295-679 ms (normally 4-10 ms), longer as the run went on. Each
  reader now selects only its own stream (`selectOnlyStream`); `AVideoReaderDoesNotQueueTheClipsUnreadAudio`
  guards it (+130 MB before, +0-2 MB after, CPU and GPU paths), and
  `MeasureRealTimePlaybackOfConfiguredClips` fails when a GPU clip skips 1% or more of its frames.
  Three clips together after the fix, 3 x 60 s on a quiet box: AV1 29.97/s with 0 skipped and 0 late audio windows; 4K H.264 1-3 and 4K HEVC 1-2 skipped per run (under 0.1 %), no hold over 1 tick.
  Raw decode speed through the production decoder (`MeasureDecodeSpeedOfConfiguredClips`,
  `COREVIDEO_MEASURE_DECODE_SPEED=<path>|...`): the AV1 clip 61 fps on the CPU, 111 fps on the
  GPU. The harness has no compositor load, so the in-app numbers (17.7/s presented on the owner's
  box) were worse than the harness CPU row; the live check on Program is owed.
  **Scale:** two 4K and four 1080p clips open at once, each holding a queue's worth of frames:
  all six on the GPU, GPU frame residency peak 474 MB of the 512 MB budget (no other sources).
  A WGC capture or a monitor pool on top refuses the last clip's pool loudly
  (`residency-budget`); the clip retries with back-off (2 s doubling to 60 s after a failed
  attempt) only when the budget has room for the pool and one rebuild.
  Tests: `MediaFrameSourceCompatibility.H264DecodesOnTheGpuToGpuFramesMatchingTheCpuPath`,
  `Av1DecodesOnTheGpuToGpuFramesMatchingTheCpuPath`, `Bt601StudioRangeH264MatchesTheCpuPathOnTheGpu`
  (640x480 SMPTE 170M), `TenBitHevcMatchesTheCpuPathOnTheGpu` (P010) (FFmpeg-made ramps, B-frames
  for H.264: GPU frames with no CPU pixels, read back through the consumer's own view; same 60
  frames, same due times, every channel within 4 of the CPU path, measured worst 1; a machine
  whose decoder cannot give GPU frames for the codec skips with the reason),
  `FullRangeH264MatchesTheCpuPathOnTheGpu` (GPU within 2 of FFmpeg at four frames; the CPU path's
  error printed), `CodecWithoutAGpuDecoderFallsBackToSoftwareAndSaysSo` (ProRes through FFmpeg, and
  "no GPU compositor"), `AClipOpenedBeforeTheCompositorMovesToTheGpuWhenItRegisters` (GPU from the
  frame after registration, no frame lost or repeated), `AGpuLoopCrossesItsLoopPointWithoutLosingAFrame`,
  `TwoUhdAndFourHdClipsAtOnceStayOnTheGpu`, `MediaTransports.PublishesTheDecodersVideoDecodePath`,
  the `videoDecode`/`videoDecodeReason` round trip in `NativeMediaCoreStateMapperTests`. They print
  and pass with no FFmpeg, no encoder or only the Basic Render Driver.
- **Clips the GPU cannot decode: a GPU copy on import, and the software path at the clip's own
  size (#1670, owner ruling 2026-12-27).** Found in #1669: the OH2 Earth background
  (`OH2_EarthBG_03-HQ.mov`, ProRes 422 HQ, 834 MB, on 15 scenes) has no Media Foundation decoder
  (0xC00D5212), so it ran on the FFmpeg fallback, which decoded **every** clip at a fixed
  1920x1080 BGRA: on a 4K canvas the compositor upscaled it 2x (soft), about 2.8 CPU cores for one
  background loop. Ruling: "We should ask on import and provide the ability to convert to
  something that can run on the GPU."
  - **Software decode size.** The FFmpeg path decodes at the clip's own size, capped at the Program
    canvas (`modules/MediaSoftwareDecodeSize.h`, `mediaSoftwareDecodeSize`): a clip that fits keeps
    its size (never padded up), a larger one is scaled down to fit with its aspect kept (DCI 4K on
    1080p gives 1920x1013, portrait 4K gives 608x1080). The clip's size is the container's coded
    size (Media Foundation parses the ProRes container even with no decoder:
    `GetNativeMediaType` → `MF_MT_FRAME_SIZE`); when the container gives none, the decode is the
    canvas size, fitted and letterboxed, as before but at the canvas instead of 1080p. **Rotation:**
    FFmpeg rotates a clip whose video track has a 90/270 degree display matrix (a portrait phone
    recording stored landscape), so the size is computed from the DISPLAY size: the container parse
    (`Mp4EditTimings::videoRotationDegrees`, read from `tkhd`) swaps the coded width and height
    (`mediaDisplaySize`). **The filter always ends in an explicit `scale=W:H`** to exactly the decode
    size (a no-op at the clip's own size), because the pipe reader cuts frames by that byte count:
    a size misread from the container can distort a picture but never shear the stream. The canvas
    reaches the decoder in its request (`MediaDecodeRequest::canvasWidth/canvasHeight`, set by
    `MediaTransports::setDecodeCanvas` from `MediaCore` at start and on every `set-output-profile`;
    0 means the core's default 1920x1080). **A canvas change never restarts a clip on air** (owner
    rule: canvas changes apply live): a playing clip keeps the size it opened at until its next
    open (a pause and resume, or a new transport after a cut); a paused Preview poster is decoded
    again at once at the new size, the old poster staying on screen until the new one arrives
    (`applyCanvasChangeAtSafePoint`, logged `canvas now WxH; the paused clip's software decode reopens
    at WxH`). One line per start:
    `[media-decoder] <path>: software decode size 3840x2160 (clip 3840x2160 rotation 0, canvas 3840x2160)`;
    the reason reads `FFmpeg fallback at 3840x2160; <GPU refusal>`. Cost, stated: a 4K clip on a
    4K canvas now moves 4x the bytes through the pipe that the 1080p decode did; the GPU copy is
    the fix for that, the size rule is the fix for the soft picture.
  - **Which clips.** The shell reads the clip's MP4 / MOV sample description
    (`MediaVideoCodecProbe`, header-only, the same `moov` read as the display size;
    `IsoBmffBoxes`) and classifies it (`MediaGpuDecodePolicy.Classify`): GPU-decodable is H.264
    8-bit 4:2:0 (profiles 66/77/88/100), HEVC 4:2:0 up to 10-bit, AV1 Main, VP9 profile 0/2 (what
    the GPU reader's NV12/P010 request accepts); everything else (ProRes, DNxHD, Motion JPEG,
    MPEG-4, 10-bit or 4:2:2/4:4:4 H.264, 4:2:2/4:4:4 or 12-bit HEVC) needs a copy. A file the probe
    cannot read (WebM) is unknown: no prompt. At run time the core decides: a clip whose
    `mediaSources[].videoDecode` is `software` for a codec reason (FFmpeg fallback, no NV12/P010
    decoder output, system-memory frames; `CoreReasonNeedsConversion`) is offered Convert from its
    menu too; a full GPU frame budget or no compositor yet is not (the core retries those itself).
  - **Alpha.** Nothing the GPU path decodes keeps alpha: it decodes NV12/P010 and the video
    processor makes the picture opaque (#1590), and neither Media Foundation's HEVC nor VP9 decoder
    returns an alpha plane. The software path does keep alpha (FFmpeg BGRA). So a clip whose sample
    description has depth 32 (QuickTime's alpha convention: ProRes 4444 with alpha, PNG, Animation;
    FFmpeg writes it so, `MediaGpuConversionRealFfmpegTests`) is `SoftwareAlpha`: it stays on the
    software path, its row says Software, and it is never offered a conversion that would drop its
    alpha. Not built: a GPU path with alpha. The smallest option is a packed-alpha copy (colour on
    top, alpha as luma below, one double-height HEVC Main stream) recombined by the GPU reader's
    conversion step into BGRA; it needs a shader stage in `MediaGpuVideoFrames` and a marker in the
    copy's manifest.
  - **The import asks.** After an import, the clips that need a copy (and can take one) are listed
    once in a dialog over the Media page (`MediaConvertDialog`: title the clip's name or "N clips",
    a line per clip "Name · ProRes 422 HQ · 3840x2160", buttons **Convert** (focused) and **Keep
    original**; no explanatory copy). GPU-decodable, alpha and unknown clips never prompt
    (`MediaGpuDecodePolicy.ImportConversionCandidates`). The choice is logged
    (`[media-gpu-copy] import: Convert for ...`). If another dialog is open (WinUI shows one at a
    time) the choice waits for it to close and is then shown, never dropped (`ContentDialogQueue`,
    up to 30 minutes, then a logged timeout).
  - **The clip's menu.** Each Media bin row has a menu button (⋯) with **Convert**, enabled when the
    clip plays in software for a reason a copy fixes, has no copy, is not converting and has no
    alpha (`MediaAsset.CanConvertForGpu`). This is how clips already in shows (the OH2 Earth
    background) get their copy.
  - **The conversion** (`MediaGpuConversionService`, one at a time in the background,
    `FfmpegJobRunner`: ffmpeg.exe from the same resolution as streaming, below-normal priority, in a
    kill-on-close job; .NET cannot start a process suspended, so the child is assigned the moment it
    starts, and if the job cannot be made or the assignment fails the child is killed and waited
    for (5 s) before the partial is deleted, and the conversion fails loudly: FFmpeg never runs
    outside the job). Target (`MediaGpuConvertArguments`): **HEVC in MP4** (`hvc1`, `+faststart`)
    at the clip's own size and frame rate (no scale, no rate option), **Main 10 (P010) from a source
    deeper than 8 bits** (ProRes is 10-bit) and Main (NV12) otherwise. HEVC because the GPU reader
    decodes HEVC Main / Main 10 on DXVA on every GPU it supports (#1590 measured 4K60 HEVC at 5 %
    CPU), it keeps 10-bit, and it needs fewer bits than H.264 for the same picture. Encoders,
    hardware first so a conversion during a show takes no CPU from the core: `hevc_nvenc` (CQ 19),
    `hevc_amf` (CQP 18/20), `hevc_qsv` (ICQ 20), `hevc_mf` (40 Mb/s at 4K by area, hardware only),
    then the same four for **H.264 High 8-bit 4:2:0** (60 Mb/s at 4K for the bitrate encoders); the
    last, `h264_mf`, has Windows' own software H.264 encoder behind it, so a machine with no
    hardware encoder still gets a copy. The pinned runtime is the LGPL FFmpeg build, which has no
    libx264/libx265. Audio: copied when it is AAC, AAC 320 kb/s otherwise (Media Foundation plays
    AAC without the #1577 WAV proxy); `-an` when there is no audio track. An encoder that exits
    before encoding anything falls to the next; a run that fails after it started encoding (a full
    disk, a read error) is reported, not retried on every encoder. The output is written as
    `<copy>.partial`, its header must classify GPU-decodable or it is a failure, then it is moved
    into place. **The original's size and write time are captured before FFmpeg starts** and
    checked again when it exits: an original changed mid-conversion is a failure (`the original
    changed while it was converting; no copy kept`), never a copy of the old bytes recorded under
    the new stamp; the manifest records the captured stamp. **An original removed mid-conversion**
    leaves nothing and no failure (the status returns to none; `removed while it was converting; no
    copy kept`). Removing a clip from the bin first cancels its conversion (`Cancel`: a queued one
    never runs; a running one's FFmpeg is killed and waited for, so it lets go of the file before
    it moves to `.trash`; `MediaAssetRemoval`). The start and the commit check the cancel under the
    same lock `Cancel` takes, so a cancel that lands any time before the commit wins (no copy, no
    manifest), and a cancelled queued clip leaves the queue at once, so it can be converted again.
  - **Where the copy lives.** `<media root>\.gpu\<relative dir>\<file name>.gpu.mp4` beside the
    library, keeping the original's extension so `earth.mov` and `earth.mp4` never share a copy
    (`earth.mov.gpu.mp4`); a dot-folder, so the bin never lists it. Beside it `.gpu.mp4.json`
    records the original's size, last-write time and the encoder (`MediaGpuCopyStore`). The
    original is never written. A changed original no longer uses its old copy. Removing the clip
    moves its copy, manifest and any partial to `.trash` with it. Partial copies and temporary
    manifests a previous session left (closed or crashed mid-conversion) are deleted at startup
    (`DeleteStalePartials`, from the bin service).
  - **The source uses the copy once it is ready.** `MediaAsset.PlaybackPath` is the copy (else
    `FilePath`); the core's routes and scene backgrounds, the selected clip and the local previews
    play it, while the asset id, removal and every other identity stay the original's, so scenes and
    Inputs keep their reference. A copy finished while its clip is on Program (any `mediaSources`
    row for it with `onProgram`) is **held**: the original keeps playing until the clip leaves
    Program, because a path change restarts the clip (never a jump on air); the row says "Copy
    ready" meanwhile, and the log says `held until the clip leaves Program` / `left Program; now
    plays its GPU copy`.
  - **Row status** (labels and values only, amber under the clip's name; the failure's own words
    in its tooltip): `Queued`, `Converting 42%`, `Convert failed`, `Copy ready`, `Software` (the
    header says it needs a copy or has alpha, or the core reports `software`), nothing on the GPU
    path. Progress and the core's decode path are written into the row in place (no bin rebuild at
    progress or snapshot rate).
  - **Loud failures.** A failed conversion shows `Convert failed` on the row (FFmpeg's words in the
    tooltip), sets the command status `<clip>: convert failed`, and logs one `[media-gpu-copy]` line
    per encoder tried plus `CONVERT FAILED - <every encoder's reason>` in `launch.log`. No FFmpeg is
    a failure too. Convert stays available on the clip's menu to try again.
  - **Not covered.** The Mac decodes ProRes in hardware through VideoToolbox, so it has no
    conversion. The issue's other observations are left as they are: a clip restarting on a cut is
    the owner's ruling of 2026-09-19, and decoding while only in Preview is not part of this ruling.
  - Tests (review additions: `Mp4EditList.ReadsTheVideoTracksDisplayRotation`,
    `MediaSoftwareDecodeSize.AQuarterTurnClipUsesItsDisplaySize`,
    `MediaFrameSourceCompatibility.ARotatedClipDecodesAtItsDisplaySizeOnTheSoftwarePath` (ProRes with a
    90 degree display matrix: 360x640, and 135x240 on a 320x240 canvas),
    `ACanvasChangeReachesTheSoftwarePathOnlyAtASafePoint` (a cued poster re-decoded without going
    blank; a playing clip keeps its size and keeps rolling; the resume takes the new canvas); shell
    `MediaGpuConversionTests` for an original changed or removed mid-conversion, the captured stamp,
    cancel (running and queued), the copy name, stale partials, and `ContentDialogQueueTests`):
    native `MediaSoftwareDecodeSize.*` (portable), `MediaTransports.HandsTheDecoderTheProgramCanvas`,
    `MediaFrameSourceCompatibility.SoftwareFallbackDecodesAtTheClipsSizeCappedAtTheCanvas` (FFmpeg-made
    ProRes 640x360: 640x360 on a 1080p canvas, 320x180 on a 320x240 canvas; prints and passes
    without FFmpeg); shell `MediaGpuDecodeTests` (classification from synthetic headers, the
    core-reason rule, the import candidates, the row labels), `MediaGpuConversionTests` (copy
    written and played, original untouched, a changed original, remove, the encoder ladder, every
    failure loud, a failure after encoding started, an output the GPU cannot decode, no FFmpeg,
    shutdown, the arguments and the progress), `MediaGpuConversionRealFfmpegTests` (real FFmpeg:
    a ProRes clip converts to a GPU-decodable copy at its own size with AAC audio; ProRes 4444
    with alpha reads as alpha and without does not; prints and passes without FFmpeg).
- **A cold cut of a new source starts on the audio grid too (#1404, 2026-12-11).** The
  rule above needs the entry's demand clock. A source the pacer had never seen got it
  only from `popAudio()`'s first tick after the cut, up to 20 ms later, while the
  transport worker starts the instant `apply()` admits the entry. Rolling first, it
  found no grid, started the clip clock at the cut instant, and 0-19 ms of the clip's
  first audio were never heard, plus a window decoded for target 0 that the first tick
  discarded (lockstep: 28 ms lost). The audio worker ticks on one fixed 20 ms deadline
  grid, so `popAudio()` now records its tick (`lastDemandMs_`) and admission creates a
  new source's demand clock on the next tick of that grid. No wait, no timeout; with no
  pacer yet the first tick creates it as before. The acceptance range is up to 40 ms
  ahead (was 20) because `nowMs` is read at the top of the worker pass and can trail a
  tick that lands during it. Tests (both model a pacer already ticking before the cut):
  `MediaTransports.AColdCutOfANewSourceIsHeardFromItsFirstSampleWhenTheDecoderRollsBeforeThePacer`
  (20/20 fail before, heard from 0 ms in 100/100 after) and
  `AColdCutLosesOnlyTheAudioReadersOpenTime` (60 ms in 50/50; it had caught the race on
  CI as a "flake", 81 ms).
- **A cold cut holds the old shot until the clip's first picture AND first sound are
  ready (lossless cold cut, owner ruling 2026-12-11: "Hold the previous shot until the
  clip is ready ... and the clip's sound always starts at its beginning").** On a
  Take (`begin-take-transition` of any mode, then `load-scene-graph`), `loadSceneGraph`
  arms the hold for every clip, scene background and audio bed in the incoming scene
  (`takeTransition_.coldMediaSourceIds` / `coldAudioOnlySourceIds`). Program keeps the
  outgoing scene while the incoming clip's transport opens it **Cued**, which decodes
  its poster and primes its audio (#1322). The render tick releases the cut
  (`MediaCore::coldMediaReady`) when every clip has a content frame in that tick AND
  `MediaTransports::firstAudioReady` (one 20 ms window buffered from its start), and
  every bed is `firstAudioReady` (a bed draws nothing, so it has no picture to wait
  for). The clip then Resumes from media 0 on the audio grid (#1404). **The release takes
  two render ticks (#1416 Finding A, 2026-12-14):** the tick that finds the sources ready
  (or reaches the cap) Resumes their transports and still draws the outgoing shot
  (`takeTransition_.coldReleaseDue`); the next tick cuts, promotes riders and runs the
  scene-tie cut. That is the warm Take's shape (Resume at the press, cut on the next
  tick): before, the clip's clock started on the same tick its frame 0 first went on air,
  so frame 0 stayed on air one extra output frame (61 vs 60 frames of `flash-beep` black).
  Test: `ProgramPixelContinuity.AColdCutResumesTheClipOneTickBeforeItsFirstFrameGoesOnAir`;
  real core, 4 cold runs against a warm control: `docs/qa/lossless-cold-cut-measurements-2026-12-12.md`
  section 3 (first black run 59-61 frames, warm 60; audio vs first frame +5.6..+22.9 ms, warm +19.2,
  was +33..+40). **A picture counts only if it is this decoder's (#1413, 2026-12-14):** a clip that left
  Program for Preview (`RestartCued`) or was replayed after it ended keeps its held frame on
  screen while a NEW decoder opens at 0, but `MediaVideoPresentation::markStale()` (set in
  `MediaTransports::apply`, under the entry lock with `restartRequested`) marks that frame as
  the earlier run's: `firstPictureReady()` and the render-tick predicate do not count it,
  the worker drops frames the old decoder delivers after the restart was requested, and the
  new decoder's first frame replaces it (`hold()`). So Take A, Take away, Take A again
  starts at A's frame 0, never at the frame A last showed. Tests:
  `ProgramPixelContinuity.ARetakenClipStartsFromItsFirstFrameNotTheEarlierRunsLastFrame`,
  `ARestartedClipsHeldFrameIsNotAReadyPicture`. Audio-ready
  without waiting: a clip with no audio track, an audio open that failed, audio still
  being converted (#1577: the clip cuts silent and its audio joins when ready), a
  decoder that cannot say (the Mac `AVFoundationMediaDecoderAdapter` today), a clip
  that already rolled, and a scene background (silent on every decoder, never primed,
  so it waits for its picture only). A clip already cued in Preview is primed before
  the Take and cuts on the next render tick; since Task 7 rounds 2-3 it is not held at
  all: after the Take's desired rows are applied (so a relinked clip that Reopens is
  judged on its new decoder), a source whose transport has a selected picture
  (`firstPictureReady`; a queued-only poster does not count) and its first audio is left
  out of the hold, a bed needs a transport and its first audio, and a Take with nothing
  left re-syncs without the hold in the same command and reports no `warming`.
  Test: `ProgramPixelContinuity.ARelinkedCuedClipStillHoldsUntilItsNewDecoderIsReady`. **Cap:** `kMaxColdMediaHoldNs` = 750 ms
  (covers the measured 498 ms worst first picture); at the cap the cut lands with
  whatever is ready and logs one line per source not ready:
  `[take-cold-hold] cap source=<id> waiting=<picture|audio|picture+audio>`
  (`MediaCore::coldHoldCapLinesForTest()` holds the same lines for tests). A guarded
  Shot Layout Take (`GuardedLayoutTake.cpp`) uses the same predicate on
  `take.coldSources` / `coldAudioOnlySources`: its receipt stays `warming` until it is
  true or its 750 ms warmup ends (the warmup adds the nominal frame interval per render
  tick, not wall time; at its end it logs the same `[take-cold-hold] cap` lines, #1416),
  and while it warms the snapshot's `takeTransition` reports it like a cold Take: status
  `warming`, the layout's operation id and mode, `coldSourceIds` the sources still
  waiting (empty once ready, until the replay commits it), so the shell shows "Taking…"
  (#1417, `MediaCoreCommand.AColdShotLayoutTakeReportsWarmingAndNamesTheClipItWaitsFor`,
  `AGuardedShotLayoutFallbackLogsTheColdHoldCapLine`), for **every** Take mode (final fix wave,
  2026-12-12: it armed for `cut` only, so a fade, dip or wipe layout to a never-cued
  clip committed at once and showed the warming slate). The warmup runs before the
  commit, so the transition starts at the commit; the commit itself skips the ordinary
  hold (`committingLayoutTake_`). While an ordinary Take is holding
  (`waitingForColdMedia`), a guarded layout Take of any mode is refused with
  `an-earlier-take-is-warming`; while a layout is warming, another is refused with
  `another-layout-take-is-pending` and any other scene load or transition batch is a
  `guarded-layout-take-pending` protocol failure. Test:
  `MediaCoreCommand.GuardedShotLayoutFadeWaitsForTheColdClip` (receipt `warming` while
  the clip's picture, then its audio, is pending; `ready`, then `committed` on the
  replay; no warming-slate frame in the fade; first heard media ms 0). **Fades, dips and wipes hold too
  (lossless cold cut Task 5, 2026-12-12).** The hold arms for every
  `takeTransition_.mode`, not only `cut`: before, a fade or wipe to a never-cued clip
  started at once and revealed the clip's warming slate (and lost its first sound)
  until the decoder opened. While the hold is on, `applyTakeTransition` returns the
  outgoing plan and `advanceTakeTransition` does not add `elapsedMs`, so the
  transition starts at the release tick: `elapsedMs` is 0 on the first released frame
  (the incoming layers at opacity 0 / zero reveal) and the operation completes
  `durationMs` after the release. The snapshot's `takeTransition.status` reads
  `warming` during the hold (progress 0), then `active`, then `completed`. Tests:
  `MediaCoreCommand.AFadeToANeverCuedClipStartsAfterItsFirstPictureAndAudio`,
  `AWipeToANeverCuedClipNeverShowsTheWarmingSlate`; unchanged and green:
  `TakeTransitionTracksOneEdgeTriggeredOperationToCompletion`. Cut-hold tests:
  `ProgramPixelContinuity.NeverCuedClipHoldsOutgoingProgramUntilItsFirstAudioIsReady`,
  `AColdClipWithoutAudioCutsOnItsFirstPicture`, `ACuedClipTakenToProgramCutsOnTheNextTick`,
  `SecondTakeDuringAnAudioWarmupStartsFromTheSceneStillOnAir`,
  `AColdBackgroundCutsOnItsFirstPictureWithoutWaitingForSound`,
  `FailedColdClipCannotHoldOutgoingProgramForever` (the cap line),
  `MediaCoreCommand.ANeverCuedClipIsHeardFromItsFirstSampleAtTheCut`,
  `GuardedShotLayoutWaitsForTheColdClipsFirstAudio`,
  `AudioBedDrawsNothing.ABedCutColdHoldsTheOutgoingSceneUntilItsSoundIsReadyAndIsHeardFromItsFirstSample`
  (a real `MediaClipDecoder` over the gated readers in `native/tests/ColdCutClipFixture.h`).
- **While a cold cut holds, everything that reports Program describes the held shot
  (lossless cold cut Task 6, 2026-12-12).** The multiview tally, the speaker floor's
  capture-person links and the snapshot's new top-level `onAirSceneId` read the
  outgoing scene until the release (`MediaCore::onAirRoutes()` / `onAirSceneId()`);
  `sceneId` stays the loaded (incoming) scene, as the shell's sync expects. The held
  clip's `mediaSources[]` row is `onProgram: false` until the release (its transport is
  desired on Preview, held Cued) and `true` after. Graphics cued to ride the Take
  (riders) are promoted at the release, not at the press, so they never draw over the
  held shot and appear in the first released frame; a Take with nothing cold promotes
  them in the same command batch as before. Fade To Black is not a rider and covers the
  held frames when pressed during a hold. Details: `docs/reference/take-tracing.md`.
  Tests: `MediaCoreCommand.ColdTakeKeepsTheMultiviewTallyOnTheSceneStillOnAir`,
  `ColdTakeReportsOnAirSceneIdAtTheRealCut`,
  `ColdTakeKeepsTheIncomingClipOffProgramInMediaSourcesUntilTheCut`,
  `ColdTakeKeepsTheSpeakerFloorOnTheSceneStillOnAir`,
  `ACuedGraphicsRiderAppearsAtTheRealCutNotOverTheHeldShot`,
  `ASecondTakeDuringAColdHoldKeepsTheCuedRiderForTheRealCut`.
- **The shell shows a Take that is waiting (lossless cold cut Task 7, 2026-12-12).**
  The snapshot's `takeTransition.coldSourceIds` lists the cold sources the hold still
  waits for (whole cold list at the Take, narrowed each held render tick by
  `MediaCore::coldSourcesWaiting`, empty unless warming). While `takeTransition.status`
  is `warming` the Take button reads "Taking…" and the status names exactly those
  sources ("Waiting for Intro.mp4 to be ready", "... and N more ...", or "Waiting for
  media to be ready"); the scene rail's Program tally follows `onAirSceneId`, so it
  stays on the held shot until the shell sees the cut. The shell sees it at once (#1415,
  2026-12-14): the core stages a `program-tally-fact` on the tick the delivered Program
  first shows the incoming scene (the panelist tally page reads the same fact), and
  `MediaCoreBridgeService` polls the snapshot as soon as a fact shows Program on another
  scene (`ProgramCutSnapshotTrigger`; no new timer). A Mac cold cut holds
  for the first picture only until the AVFoundation decoder reports first-audio
  readiness (follow-up issue). Details: `docs/reference/take-tracing.md`.
- **A fade, dip or wipe keeps the outgoing clip on Program until it completes (#1410,
  2026-12-14).** `syncMediaTransportsDesired` adds the transition's outgoing routes and
  background as Program rows while `takeTransition_.active` (and on a cold hold's release
  tick), and `syncStillMediaDesired` keeps the outgoing stills; `advanceTakeTransition`
  re-syncs when the transition completes. Before, the outgoing clip left Program at the
  press: one going back to Preview restarted Cued behind a frozen picture (an ended clip
  showed the warming slate in the real app), one leaving both buses was released and its
  layer drew the warming slate after the 750 ms release grace. The outgoing clip now rolls
  (or holds its last frame once ended) to the end of the transition, and its sound plays at
  full level until the transition completes, then stops (there is still no audio
  crossfade, #1411). Tests: `MediaCoreCommand.AFadeAwayFromAClipKeepsItOnProgramUntilTheFadeCompletes`,
  `AFadeAwayFromAClipLeavingBothBusesNeverDrawsTheWarmingSlate`.
- **A loop already rolling on Preview is warm (decided 2026-12-14, #1416).** A Take to a
  scene that carries it and a cold clip does not hold it: it keeps rolling through the
  hold and goes on air at its running position, like a shared background; restarting it
  would jump the picture the operator is watching on Preview. Test:
  `ProgramPixelContinuity.ALoopRollingOnPreviewKeepsRollingThroughAColdHold`.
- **A cold loop or background waits Cued and starts from its beginning at the cut
  (lossless cold cut Task 4, 2026-12-12).** A loop is live on any bus
  (`wantsLive = onProgram || loop`), so before this a looping clip or a background
  that was only on the incoming scene of a held cold Take opened LIVE during the hold:
  it rolled, and a looping clip was heard, before the cut, and was not at its start
  when the cut landed. Now, while the hold is up, `syncMediaTransportsDesired` adds
  the outgoing Program rows and the Preview rows first, then the incoming rows; an
  incoming id neither of those added gets `MediaTransportDesired::holdCued`. The
  policy is `wantsLive = onProgram || (loop && !holdCued)`: a held loop opens
  **Cued** (poster at its first frame, silent; a looping clip primes its audio like
  any cued clip, so `firstAudioReady` gates it), stays parked across re-syncs, and
  **Resumes** from media 0 when the hold releases (or when an abandoned hold leaves
  it on Preview). A loop already rolling on the outgoing scene or on Preview is never
  `holdCued`, so a shared background keeps its continuity across the Take. A
  background has no audio on either decoder, so only its first frame is asserted.
  Tests: `MediaTransportPolicy.AHeldIncomingLoopOpensCuedAndResumesAtTheCut`,
  `AHoldNeverParksALoopThatIsAlreadyRolling`,
  `ProgramPixelContinuity.AColdLoopingClipIsSilentDuringTheHoldAndStartsFromItsBeginningAtTheCut`,
  `AColdBackgroundShowsItsFirstFrameAtTheCut`; unchanged and green:
  `ASharedBackgroundDoesNotFlickerAcrossATake`,
  `MediaCoreCommand.ALoopBackgroundIgnoresPauseAndSurvivesATake`.
- **How long a cold cut waits: the decoder's open time (measured 2026-12-11).** Before
  the hold waited for audio, the clip clock started at the cut, so whatever played
  while the file opened was skipped; now the hold absorbs it and the Take lands that
  much later. `MediaFrameSourceCompatibility.MeasureColdCutOpenTimesOfRealClips` (opt-in:
  `COREVIDEO_MEASURE_CLIP_OPEN` = `|`-separated paths) cold-cuts real files through
  MediaTransports + Media Foundation with a 20 ms pacer. On the owner's clips (Windows
  dev build, files cached after the first run): first audio 30-50 ms after the cut
  (110 ms on a file's first open); first picture 35-60 ms for small H.264, 178 ms for
  1080p H.264 High 10 Mbps, 223-277 ms for 4K ProRes HQ, 173-498 ms for 1080p AV1. Sound
  can lead the picture by over 100 ms. An OBS MP4 with float PCM (`fpcm`) audio opened
  with no audio at all ("could not be opened for Program audio", #1407); since #1577 it
  plays from an FFmpeg audio copy (below). Cueing in Preview first (#1322) avoids the wait.
- **Measured through the hold path (lossless cold cut Task 8, 2026-12-12).** The same test with
  `COREVIDEO_MEASURE_CLIP_MODE=hold` models what the app now does: the clip is opened Cued
  (Preview, not Program) with the 20 ms pacer running, the render tick's `selectVideo` runs in
  the poll loop, and the Take lands when `firstPictureReady` (a selected picture) AND
  `firstAudioReady` both hold, capped at 750 ms (`take_lands_ms`, `capped=1` if the cap is hit).
  Then the clip goes Live (Resume) and the pacer times, from the Resume, the first popped
  window (`first_window_ms_after_live`) and the first window with a non-zero sample
  (`first_audible_ms_after_live`). The test reads `resumeAt` just **before** the
  `transports.apply()` that turns the clip Live, so the after-Resume times include that apply.
  **What is reported and why:** real files carry no timecode marker, so the media position of
  a window cannot be read back from the PCM. These are times only: they say when a window was
  popped or first carried a non-zero sample, never which part of the clip it carried. Windows
  dev build (Release), files cached, 5 runs each. The raw lines are in
  `docs/qa/lossless-cold-cut-measurements-2026-12-12.md`. The old live-open numbers (Windows dev
  build, `mode=live`, re-run the same day) are kept beside them. **End-to-end** is
  `take_lands_ms` + first audible after Resume, per run (Take to first non-zero window,
  approximately: the few statements between the ready poll and `resumeAt` are in neither
  number):

  | clip | HOLD: take_lands_ms | HOLD: first window / first audible after Resume | HOLD end-to-end: Take to first audible | LIVE: first picture / first audible after the cut |
  |---|---|---|---|---|
  | `flash-beep.mp4` | 38-79 | 10-12 / 1010-1012 | 1050-1089 (first second of the file is silent) | 41-77 / 1009-1010 |
  | `v12044gd0000cu65vpfog65m1t1hn0jg.mov` | 32-40 | 10-19 / 49-59 | 89-91 | 32-38 / 49-52 |
  | `IMG_8393.MOV` | 36-45 | 4-15 / 45-55 | 89-91 | 39-43 / 49-50 |
  | `Thank You Jesus for the Blood.mp4` | 60-65 | 3-10 / 3-10 | 68-71 | 176-179 / 29-30 |
  | `2025-03-08 16-06-22.mp4` (#1407, float PCM) | 142-214 | none / none (no audio) | no audio | 158-196 / none |
  | `OH2_EarthBG_03-HQ.mov` (no audio track) | 104-119 | none / none | no audio | 207-217 / none |

  No run hit the 750 ms cap. The #1407 file landed on its picture (take_lands 142-214 ms):
  every one of its runs printed `audio_ready=1` together with the warning "could not be opened
  for Program audio", and none waited for sound. (That is what was observed; the test does not
  show the mechanism.) `flash-beep.mp4` is silent for its first second (its beep is at about
  1010 ms in both modes), so its first audible time says nothing about lost sound; its first
  window popped 10-12 ms after the Resume. **Not explained:** on the two phone-style `.mov`
  clips the first non-zero window comes 45-59 ms after the Resume, two windows after the first
  popped one in hold mode (one window in live mode). This harness cannot tell leading silence
  in the file from a skipped window. `Thank You...mp4` had a non-zero sample in its first
  popped window (3-10 ms after the Resume); that shows when sound started, not which media
  position it came from.
- **Real-app check (lossless cold cut Task 9, 2026-12-12).** Which part of the clip is heard
  and seen was measured on recordings, not inferred from timing: the real core over its IPC
  (`scripts/qa/media-take-ab.py --skip-cue --record-only`, the shell's Take batch, Program
  recorded) and the full WinUI app over the control API, on an isolated profile. Evidence
  folder `D:\CoreVideo-QA\cold-cut-20261212\` (not in the repo); per-run numbers, judges and
  recording paths in `docs/qa/lossless-cold-cut-measurements-2026-12-12.md`. What it showed:
  - Cold cut to `IMG_8393.MOV` (loud from sample 0, looping): cross-correlating the source
    against the recording places the source's t=0 at 1.21248 s (correlation 0.999), and the
    recording's first eight 10 ms windows match the source within 0.1 dB, from -40.5 dBFS in
    0-10 ms. Nothing was heard before the cut (-84.8 dBFS in the 0.3 s before). The take frame
    reads YAVG 101.75 (source frame 0) and the next runs map one-to-one onto source frames 0-6.
    In this run the clip's sound and picture started at their beginning. (This recording also
    carries IMG_8393's first 80 ms, so the 45-55 ms in the harness table above was not lost
    sound in this run; the harness gap itself is still not explained.)
  - Cold cut to `flash-beep.mp4` (2 runs): no frame in the 35-46 luma band (no warming or
    failed slate); the clip's picture runs 60/6/24/12/30/18 are all present after the take
    frame; cross-correlation 1.0, beep onsets spaced as in the source.
  - 1000 ms fade to cold 4K ProRes `OH2_EarthBG_03-HQ.mov`: `warming` for 198-229 ms, then the
    fade starts at progress 0.03 and rises smoothly; chroma shows no slate-to-clip step.
  - Full app: `warming` with `onAirSceneId` on the outgoing scene at +91 ms, `active` at
    +160 ms; a warm Take never reported `warming`.
  - **Finding A (fixed 2026-12-14, two-tick release above):** on a cold cut the clip's frame 0 stayed on air one extra output frame
    (16.7 ms at 60 fps): 61 frames of `flash-beep` frame-0 black in both cold runs against 60
    warm, and `IMG_8393` frame 0 for 3 output ticks instead of 2. It is frame 0, not a black
    or slate frame. Cause (from the code, not separately measured): the hold releases inside
    a render tick, so the clip clock starts one output frame after frame 0 is first shown. A/V
    alignment from the clip start (audio against the picture clock, the flash) matched a warm
    Take within one frame (-1.8..+4.4 ms); measured from the first displayed frame cold reads
    about one frame later than warm, because of the extra frame 0.
  - Every recording, warm ones included, has an absolute audio-late offset (+18.5 ms at
    48 kHz, +46 ms at 44.1 kHz); it is not caused by the cold cut and was not investigated.
  - Not checked in the real app: a cold scene background, dips and wipes, the 750 ms cap
    path (the cap during a fade and a dip are covered in unit tests since 2026-12-14:
    `MediaCoreCommand.AColdFadeReleasedByTheCapStartsTheFadeFromZero`,
    `ADipToANeverCuedClipHoldsThenDipsWithoutTheWarmingSlate`).

Tests: `native/tests/MediaCoreCommandTest.cpp` (media identity across buses),
`native/tests/MediaPlaybackTimelineTest.cpp` (the `OwnedMediaFrameSource.*` cases
were migrated onto `MediaTransports.*` by slice 3b and live in the same file),
`native/tests/ProgramPixelContinuityTest.cpp` (dark 0x10 fill placed outside the
placeholder colour range — fails against the old per-bus rename),
`MediaRoutePlaybackServiceTests` (incl. the per-asset pause rules) /
`TransportCoordinatorTests` / `MediaCoreCommandBuilderTests.SerializesTheRouteLoopFlagNextToPlaying`
(shell), `MediaCoreCommand.ARouteLoopFlagReachesTheMediaSourceOnBothBuses`,
`TakeRecord.AMetadataOnlyZoomFrameDoesNotCountAsHavingAFrame`, and
`scripts/qa/take-verdict-judge.test.mjs`. Not yet run: `scripts/qa/live-meeting-soak.mjs
--takes N [--background <file>]` against a real meeting. Its Takes mirror the
shell's Take (one sync: `load-scene-graph` incoming + `set-preview-scene` outgoing),
both scenes carry the same Tiles wall over the live Zoom members (plus the same
media background with `--background`), and Program is primed to scene B before the
floor is read so N takes score N records. **Remaining limits:** cuts only (no fade
Takes); no clip or still routes, so the go-live cold start above is not exercised;
without `--background` it proves Zoom/wall continuity only; no pixel probe across
the take (the record is the only judge); and the synthesized scenes are not the
shell's own scene payloads.
