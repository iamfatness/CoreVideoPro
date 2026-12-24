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
(the main fake's is 330 Hz).

## Not yet

Lane L2 (the engine's feed mode: external video source, virtual mic and pacer in `engine/feed/`, original sound),
lane L3 (core outbound media, B's audio as `zoom-feed`, the return's automatic exclusion) and lane L4 (Outputs row,
`state.zoomFeed`, the Show Input and A1 strip). Mac: `docs/mac-parity-plan.md` §4 item 8.
