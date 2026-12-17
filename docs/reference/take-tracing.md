# A Take is traceable, and "what Program rendered" no longer lies (2026-09-10)

_Moved verbatim from `CLAUDE.md` (#737). Paths are relative to the repo root._

Three things, all core-side, all born from the same live show. The first is a
correctness fix; the other two are instruments, deliberately built before any
further fix, because three of that night's wrong conclusions came from a
measurement rather than from the product.

- **THE RENDERED SCENE ID WAS STUCK, NOT LAGGING.** `programFrame.sceneId`
  (snapshot) sat on the pre-take scene for 15+ seconds while Program was
  demonstrably compositing the new one. Root cause, in `MediaCore::renderTick`'s
  buffered branch: it attributed the snapshot from
  `ICompositor::latestDeliveredProgramFrame`, which is a **PEEK** — the program
  buffer hands back the same delivered frame on every call until its delivery
  thread advances `latest_`, and `D3DProgramBuffer` deliberately refuses to
  advance it when the export it is paired with was busy, and CLEARS it when a
  packet expires. So "a frame came back" was never evidence Program moved, and
  when nothing came back there was **no else branch at all** — the attribution
  simply stopped being written and the old scene stood forever. The delivery
  SEQUENCE is now what says a new frame reached air, and the rest is the pure
  `core/RenderedSceneAttributionPolicy.h` (`OutputLifecyclePolicy` shape):
  Follow a new delivery with plan evidence, Hold through <=12 ticks (200ms) of
  delivery jitter, then Forget. `programFrame.sceneIdAttribution` publishes
  `live`/`holding`/`unknown` unconditionally alongside
  `sceneIdAttributionTicks` and `deliverySequence`, so the field can never again
  assert a scene nothing confirmed. **Rule: a peek is not an observation** — if a
  reader republishes the same value, key your freshness on a sequence the
  producer advances, not on the call succeeding.
- **ONE STRUCTURED RECORD PER TAKE**, per operator action and never per frame, so
  it is on by default without flooding the bounded log. Armed in `loadSceneGraph`
  when the scene id actually changes (Take is a client-side scene swap that sends
  ONE sync, so that IS the take on this wire) and completed on the first program
  render tick after it — the only place the "after" half exists. Carries scene id
  and renderPlanId on both sides, the layer ids on both sides, the wall keys,
  whether the wall was **adopted or reset** (since #448: whether the ONE
  `core::TilesWallSource` for that wall id survived the take with its generation
  intact — `wallAdoptedSettled` is computed as `wallExistedBefore &&
  generationAfter == generationBefore`, not from the deleted
  `TilesPlanAnimation::adoptSettledFrom`), whether the
  wall's live background (`tiles-source-bg:`) made the first program frame, and
  the subscription-churn delta across the take. `core/TakeRecordPolicy.h` turns
  those into the one-word answer to "did the wall rebuild or cut" — and it will
  NOT certify a clean cut when the background dropped or a subscription churned
  in the same tick, because both look identical on air. Lands as a `[take]` line
  in the bounded process log (which the support bundle already collects) and as
  a bounded 8-deep `takeRecords` node in `sessionState`. The outgoing plan is
  built once on the command thread; the render tick pays only a layer-id copy.
- **THE SAME SCENE CHANGE DRIVES GRAPHICS SCENE TIES.** The `loadSceneGraph` scene-id
  change that arms the take record also calls `GraphicsInstances::observeProgramScene`
  (graphics operate P3), so tied graphics enter and exit on every cut path, with or
  without `begin-take-transition`. During a cold-media hold the call is unsettled and
  is repeated when the hold ends, so the cut lands when the incoming scene goes on air.
  Every Take mode holds (cut, fade, dip, wipe; lossless cold cut Task 5): the take
  record completes on the release tick, and a fade, dip or wipe starts there
  (`elapsedMs` 0 on the first released frame), so its duration runs from the release.
  The release is two render ticks (#1416 Finding A): the first Resumes the incoming
  clips and still draws the outgoing shot, the second cuts, as a warm Take does.
  Through a fade, dip or wipe the outgoing scene's clips stay Live on Program until the
  transition completes (#1410), so the outgoing picture never freezes or turns into the
  warming slate mid-transition.
  Contract: `docs/reference/volt-native-instances.md`, "Scene ties".
- **EVERYTHING THAT REPORTS PROGRAM FOLLOWS THE REAL CUT** (lossless cold cut Task 6).
  During a cold-media hold Program renders the outgoing plan, so every consumer that
  answers "what is on Program" reads `MediaCore::onAirRoutes()` / `onAirSceneId()`
  (the outgoing routes and id while `takeTransition_.waitingForColdMedia`, else the
  loaded scene): the multiview source tally (`programKeys`), the speaker floor's
  capture-person links, and the snapshot's top-level **`onAirSceneId`**. The top-level
  **`sceneId` keeps meaning the LOADED scene** (the shell's sync and
  `NativeControlEvidence` compare it to what they sent), so during a hold `sceneId` is
  the new scene and `onAirSceneId` the old one; they agree again at the release.
  `mediaSources[]` already followed the cut: the held clip's transport row is
  `onProgram: false` until the release re-syncs the transports. **Take riders** (the
  cued graphics a Take promotes, `promoteCuedForTake`) go at the cut that puts the
  Take's scene on air: the scene load promotes them when nothing is cold (same command
  batch, no added delay), the hold's release otherwise (`promoteRidersAtCut`, cleared by
  `promoteTakeRidersIfDue` just before the scene-tie cut). A second Take during a hold
  keeps the flag, so riders promote once, at the cut that actually happens. A guarded
  layout Take commits its own riders. It never arms the ordinary render-tick hold;
  instead its receipt stays `warming` (`GuardedLayoutTake.cpp`, same readiness
  predicate, 750 ms warmup) until the incoming clips' first picture and audio are
  ready, for every Take mode, and only then commits, so a fade, dip or wipe starts at
  the commit. While it warms, the snapshot's `takeTransition` reports it as `warming`
  with its own operation id, mode and `coldSourceIds` (#1417), so the shell shows
  "Taking…" for it too. While an ordinary Take holds, a guarded layout Take of any mode is
  refused (`an-earlier-take-is-warming`). Details:
  `docs/reference/persistent-media-source.md`. **Fade To Black is not a rider**:
  `programBlackout_` is appended after `applyTakeTransition`, so pressed during a hold
  it covers the held frames.
- **THE PANELIST TALLY READS THE RENDERED SOURCES, NOT THE ROUTES** (#1426). Both
  `RenderedProgramSources` instances (Program and Preview) carry a `revision()` that moves
  only when their bindings change; when either moves in a render tick the core stages one
  latest-wins `program-tally-fact` (`coreEpoch` = `graphics.coreEpoch`, each bus's revision,
  sceneId and distinct `sourceId`s) on the `zoom-roster-fact` stdout lane, and the
  snapshot's `programFrame` (Program) and `tallyPreview` (Preview, same revision counter as the fact) are the backstop; `previewFrame` is only the fallback for older cores. A cold-cut hold keeps the
  outgoing scene on Program; the fact's preview list carries the pending Take's incoming sources (`PendingTakeTally`)
  until the delivered Program shows them, so the incoming people stay yellow until the cut is released.
  See [`panelist-tally.md`](panelist-tally.md).
- **THE SHELL SHOWS A TAKE THAT IS WAITING** (lossless cold cut Task 7). The shell still
  swaps `ActiveSceneId` and `PreviewSceneId` at the press (Take, rollback and sync are
  unchanged), but the scene rail's red Program tally follows the snapshot's
  `onAirSceneId` when the core sends one, else `ActiveSceneId` (older cores, core
  stopped). So during a hold the rail shows the OLD scene as Program while Preview
  already shows the old scene too (PreviewSceneId was swapped at the press), and the new
  scene carries no tally. The core publishes **`takeTransition.coldSourceIds`**: the cold
  sources the hold still waits for (`media:<asset>`, `background:<asset>`; clips, then
  beds). The Take arms every candidate, applies its desired rows under the hold (a
  relinked path or loop change Reopens the transport and discards the old picture and
  primed audio), and only THEN leaves out the sources ready now (Task 7 rounds 2-3: a
  transport with a SELECTED picture, `MediaTransports::firstPictureReady`, which a
  queued-only poster does not satisfy because the Cued->Live resume drops the queue, and
  its first audio, `firstAudioReady`; a bed needs a transport and its first audio). If
  nothing is left it re-syncs without the hold in the same command, so a Take to a clip
  cued in Preview arms no hold at all: no `warming`, an empty list, the cut on the next
  render tick. It is that armed list in the Take's own reply, narrowed on each held render
  tick to the sources still lacking their picture or first audio
  (`MediaCore::coldSourcesWaiting`, the same pass that decides the release), and empty
  unless `status` is `warming`. While warming the Take button reads "Taking…" and
  `CommandStatus` reads "Waiting for <name> to be ready": the first listed source the
  media bin can name leads, every other listed source counts toward "and N more", and
  "Waiting for media to be ready" when none can be named (or the core sends no list).
  The text follows the list as it narrows, only while it is still the text this feature
  set. When the status leaves `warming` the label goes back to "Take" and that text is
  cleared only if nothing else replaced it. Timing: the Take's own sync returns a
  snapshot at once (`MediaCoreBridgeService` publishes it), and that snapshot already
  reports the hold, so every held Take shows "Taking…"; a warm Take arms no hold and
  shows nothing. The RELEASE is seen at once (#1415): the core stages a
  `program-tally-fact` on the tick the delivered Program first shows the new scene, and
  `MediaCoreBridgeService` polls the snapshot as soon as a fact names another Program
  scene (`ProgramCutSnapshotTrigger`, no timer; a poll already in flight runs once
  more). Before, "Taking…" and the old scene's tally could stay up to one 250 ms poll
  after the real cut. Test: `MediaCoreBridgePollTests.AProgramTallyFactShowingANewScenePollsTheSnapshotAtOnce`;
  the core side: `MediaCoreCommand.TheProgramTallyFactMovesAtTheColdHoldReleaseNotAtThePress`. `onAirSceneId` and `takeTransition` are `typed: include` in
  `contracts/observation.schema.json`. Owner: `ColdTakeIndicator`
  (`ViewModels/Transport/`), fed from the UI-thread snapshot apply; the rail list is
  rebuilt only when the on-air scene changes; each rail item's lights come from
  `SceneRailTally.Of`. Tests: `ColdTakeIndicatorTests`,
  `ColdTakeObservationTests`, `MediaCoreCommand.AHeldTakeListsExactlyItsColdSourcesUntilTheCut`.
- **SUBSCRIPTION CHURN IS MEASURED PER SOURCE.** `ZoomEngineRuntime` keeps a
  ledger keyed by sourceUuid — a `generation` that increments on every real
  (re)subscribe or teardown, a cumulative `churn` count, and the REASON
  (`resolution-change` / `cap-eviction` / `unrouted` / `departure` / `resubscribe`),
  decided by the pure `modules/ZoomSubscriptionChurnPolicy.h`. Published unconditionally as
  `sessionState().zoomSubscriptionChurn` (engine:false with empty arrays when there is
  no engine — the multiviewer-node rule). Two things it was built to catch:
  resolution is part of the subscription key, so a raised resolution is a genuine
  engine-side renderer teardown; and a source dropped from the requested set is
  unsubscribed outright. **The ledger deliberately SURVIVES the unsubscribe** — a
  record erased with the subscription cannot answer the question it exists for —
  and is cleared only where `sentSubscriptions_` is (leave / rejoin / a new engine
  process). **The instrument did its job and the churn is now FIXED (#478,
  2026-09-11)**: on a real 12-person show it fired several times a minute
  (`totalChurn` 53->59 in 20 s). See "A SECOND, ENGINE-SIDE CONTRIBUTOR" above:
  resolution is a stable tier (an active-speaker flip sends nothing and moves no
  generation, follow-speaker route or not), and the shell subscribes
  only sources. A `resolution-change` now means a guest was cued onto or left a bus
  (both directions: there is no ratchet). Retire reasons are split so the ledger
  cannot blame the cap for ordinary events: `cap-eviction` ONLY when the shell's
  `videoSubscriptionShortfall` names that participant, `video-off` when the engine
  roster says their camera went off, else `unrouted` (an operator un-route); the
  node carries `lastCapEvictions` / `lastVideoOff` / `lastUnrouted`, plus
  `fullResolutionCap` / `fullResolutionDemoted` for the 1080P cap.
- **PER-SOURCE CONTINUITY IS PART OF THE VERDICT (slice 1 of the persistent-sources
  redesign, 2026-09-10).** The wall-only verdict above missed the owner's actual
  case: a Tiles gallery whose foreground AND media background are on both Preview
  and Program re-rendered on every cut, and the take record still said `cut`,
  because nothing was watching the SOURCES a shared scene depends on.
  `core/SourceContinuityLedger.h` observes every render tick over `videoFrames`
  (keyed by `frame.participantId`) and bumps a per-source `generation` whenever a
  frameId regresses (a decoder reopened) or a source reappears after
  `absentTicksBeforeRestart` (30 ticks, 500 ms at 60 Hz) — a cold start. Only
  frames with CONTENT count (`hasPixels() || hasI420()`): a metadata-only Zoom
  roster frame is neither observed by the ledger nor accepted as "had a frame".
  The take record now carries `fromSourceIds` (the frame keys — participantId,
  else sourceId — of the outgoing Program plan UNION the outgoing Preview plan,
  i.e. the before-set), `sources[]` ({sourceId, generationBefore, generationAfter,
  frameIdBefore, frameIdAfter, restarted}) for every source in that before-set
  that is also in the incoming plan, `restartedSources` + the boolean
  `sharedSourceRestarted`, and `missingSources` + the boolean `sourceMissing` (a
  source the take brought on air with no frame on its first program tick, judged
  only when a frame was EXPECTED — a media layer, or a source that was running
  within the ledger's own restart window when the take was armed). Any restart or
  missing source forces `verdict=rebuilt`, even when the wall itself cut cleanly.
  **A HELD frame counts as continuous.** A source slower than the render rate
  (a 30 fps guest, a still, a paused poster) re-presents the same frameId for
  several ticks; the ledger treats that as the same generation, not a stall. This
  deliberately differs from spec §4.1's "each kept advancing frameId" — requiring
  an advance on the take tick would call every slow source a rebuild. Only a
  regression or a >30-tick absence is a restart.
  **Known low-probability race (documented, not fixed):** the before-set is read
  when the Take's `load-scene-graph` arms the record. If a repeating spine sync
  applies the swapped Preview (the outgoing scene) BEFORE that `load-scene-graph`
  lands, the "outgoing Preview plan" is already the new one and the before-union
  can miss incoming sources that were on the old Preview — so a source can be
  judged missing/unshared rather than continuous. The shell sends both in one
  sync, so this needs an interleaved spine tick. Extends the existing rule "a peek is not an
  observation" one step further: **a counter that only counts submits is not
  continuity** — the ledger has to watch frameId actually advance across the
  take, not just that something arrived.

## Smart move (#1421, phase C, 2026-12-12)

A fifth Take transition beside cut, fade, dip and wipe: `begin-take-transition
{mode: "smart-move", durationMs}` (an older core normalises the mode to `cut`).
Spec: `docs/superpowers/specs/2026-12-12-smart-move-transitions-design.md`.

**Operator picker and control (Task 7).** The Studio footer's Take transition button lists
Cut, Fade, Dip, Wipe, Smart move. While Smart move is chosen the same menu shows **Time**
rows 300, 500, 750 and 1000 ms (default 500, own setting, kept for the session and not
saved; `StudioViewModel.SmartMoveDurationMs`, rules in `TakeTransitionChoice`). Cut, Fade,
Dip and Wipe keep the fixed 300 ms; the button reads `Smart move · 500 ms`. Control:
`transport.transition.set [mode, durationMs?]`; `durationMs` is accepted only with
`smart-move` and one of the four times, else refused ("Transition time applies to Smart
move only." / "Transition time must be 300, 500, 750 or 1000 ms."). The button is 172 px
wide so "Smart move · 1000 ms" does not clip.
The matching and composition are pure (`native/src/compositor/SmartMove.h`,
`smart_move::match` / `compose`); MediaCore only feeds them both sides.

- **Treatments.** Every layer of the outgoing and incoming plan gets one: **Stay**
  (identical visual: drawn once, the incoming layer, untouched), **Move** (a rule gives
  both sides the same unique identity; rule 1 is Tiles: `tile:<member>` by member, the
  wall background `tiles-bg:` as one reserved identity, glow and name line riding their
  tile), **Slide out / Slide in** (a person the other look shows nowhere, through the
  nearest frame edge), **Fade** (anything else, exactly Fade's linear math). Two camera
  scenes match nothing and read `matched=0`: a fade in which identical layers (a shared
  background) stay still at full opacity.
- **Curve.** `s(t) = (1 - (1 + wt) e^-wt) / (1 - (1 + wT) e^-wT)`, `w = 6.6384 / T`,
  clamped to [0, 1]; moves and slides follow it, fades stay linear.
- **Where boxes start.** The outgoing plan is built as for Fade, then the outgoing wall's
  latest sampled geometry is applied read-only (`TilesWallSource::applyLatest`), so a
  wall taken mid-animation glides from where it was drawn, not from its target. Then
  grades are baked and ids namespaced `take-out:` (+0) / `take-in:` (+100000) as today;
  moved and slid-in layers carry `take-in:<incoming id>`.
- **Phases** (`MediaCore::smartMovePhase()`, snapshot `takeTransition.phase`, Smart move
  only): `clearing` while a cold hold waits or `clearRemainingMs > 0` (Program draws
  the outgoing look exactly; see Clear below; snapshot `status` reads `warming` during
  the hold, `active` after), `moving` while active,
  `settled` after. The cold-cut hold runs first and is unchanged; `elapsedMs` starts at
  0 on the first moving frame, plus the leftover of the tick that ended Clear when that tick was a stall over 100 ms (`step -
  spent`; an ordinary frame's remainder is dropped, so the first moving frame is at 0; a stall tick longer than the Clear time left starts the move that far in; the
  gate watchdog counts the whole tick). The move's last frame is drawn AT `T` (`s(T) = 1`), and
  Settle is the next tick, so the first settled frame repeats the last moving frame's
  geometry: nothing pops. Fade To Black stays appended after the transition.
- **Match once per Take.** On the first moving frame the render tick (non-const,
  `observeSmartMoveStart`) builds both sides once, runs `smart_move::matchTake`, caches
  the list in `TakeTransitionState::smartMoveMatches`, and records the summary. Every
  plan build after that (render tick, snapshot, multiview) passes the cached list to
  `compose`, which re-validates it by identity and re-matches if the plan changed
  mid-move (someone joined). Plan builders stay const.
- **Snapshot** `takeTransition.smartMove {matched, slidIn, slidOut, faded, stayed,
  clearMs}` for the latest Smart move (per person: a tile's glow and name line count
  with their tile; zeros until the first moving frame). **Log line**, once per Take on
  that frame: `[take-smart-move] op=<id> matched=N in=N out=N faded=N stayed=N
  clearMs=N T=N`.
- **The Program wall is not advanced while a Smart move composes** (hold, Clear or move):
  the plan carries the take's namespaced layers, so `TilesWallSource::advance` is not
  called at all and the wall's generation does not move; the multiview Program cell skips
  its `applyLatest` too. The outgoing wall is kept alive (not registered, not advanced)
  until Settle so its drawn geometry stays readable. Details:
  `docs/reference/tiles-composed-source.md`, "The wall during a Smart move".

- **Clear (graphics leave first).** `MediaCore::armSmartMoveClear()` runs right after
  the cut: after `syncGraphicsProgramScene()` in `loadSceneGraph` when the Take's scene
  load holds nothing cold, else at the cold release. It sets `clearRemainingMs =
  min(kSmartMoveMaxClearMs = 1200, GraphicsInstances::exitRemainingMs())`, the longest
  remaining exit motion among graphics exiting on Program at that moment (tied rows the
  cut took away, a PlayOutOthers layout's exits, a replaced occupant). While it counts
  down, Program draws the outgoing look exactly, and those exits play over it in the
  Global pass. `advanceTakeTransition` consumes Clear before `elapsedMs`. The time spent
  is `smartMove.clearMs`. Clear waits for every graphic exiting on Program at the cut,
  including an unrelated Hide still playing, capped at 1.2 s: accepted behaviour. If the exits run past the cap, the move starts at 1200 ms anyway
  and the core logs `[take-smart-move] clear cap 1200 ms op=<id> exitMs=N`.
- **Entrance gate (graphics enter last).** `beginTakeTransition` calls
  `GraphicsInstances::holdEntrances()` for a Smart move with a running clock and
  `releaseEntrances()` for every other Take. A guarded Shot Layout raises the gate before
  `commitLayoutTake` when its transition is a Smart move, unless the layout keeps
  Program's scene. While the gate is up, tied rows the cut enters, the Take's riders and
  the layout's own rows are on Program but not drawn, and their entrance does not start.
  Settle, the tick where the move goes inactive, releases them, so they enter on the
  first settled frame. Manual Shows are never held. The gate is safe by construction. A
  later Cut, Fade, Dip or Wipe releases it at once. A Smart move re-Take keeps it up,
  and the new cut re-judges held rows: one that stays remains held, and one that exits
  is cleared with no exit. A watchdog in `advanceTakeTransition` counts render-tick time
  from the cut, not counting cold-hold ticks. At Clear cap + `T` + 250 ms it releases the
  gate and logs `[take-smart-move] watchdog released held entrances op=<id> heldMs=N`.
  That line means a defect. The spec's "core reset" maps to two things: a respawned core
  starts with the gate down and no transition, and Clear all (`graphics-program-clear`)
  clears held rows so they never appear (the gate stays up until Settle; only Settle,
  another Take or the watchdog lowers it). A graphic Program is already drawing is never
  held (on air in both looks). The snapshot carries
  `graphics.sceneTies.entrancesHeld` and a per-row `entranceHeld` (visibility
  `awaiting-composition`). Test seams: `MediaCore::smartMoveGateLinesForTest()` and
  `holdGraphicsEntrancesForTest()`.
- **Re-Take (spec 5.5).** `beginTakeTransition` decides where the new Take starts from
  what Program last drew. *Mid-move* (the old Smart move has drawn a moving frame,
  `smartMoveLogged`): a new Smart move fills `TakeTransitionState::smartMoveFrom` with
  `smart_move::drawnBoxes(lastRenderPlan_.layers)` (via `MediaCore::smartMoveDrawnBoxes`):
  the box of every `take-in:` lead by rule identity, read once per Take. `compose` uses
  those boxes as the start of every Move, a Stay that Program drew elsewhere, and every
  leaver's slide or fade, and the new Take's cold hold and Clear draw the outgoing look
  through `smart_move::placeAt(smartMoveFrom, ...)` (leads to their drawn box, followers
  riding them), so the hold, Clear and the first moving frame all show the picture Program
  last drew. Boxes only: opacities (a half-faded layer, a wall colour mid-crossfade) are the
  outgoing look's own. The old Take's leavers (`take-out:`) are dropped: a person only in
  the newest look slides in again from off frame. The boxes are read only when the cached
  plan's id is this Take's (`take:<op>:<rev>:`) and Program has a wall; an identity drawn
  at two different boxes is left out. Known limit: `lastRenderPlan_` is cached only while
  Program has a wall, so a re-Take from a move whose incoming look has no wall starts from
  settled boxes. *During the hold or Clear* (no moving frame drawn yet), Program still
  shows the old look, so the new Take, of any mode, copies the `outgoing*` state and sets
  `outgoingWasHeld`, as a re-Take during a cold hold does; a new Smart move also keeps the
  old Take's `smartMoveFrom` (those are the boxes the hold or Clear is drawing). A Cut,
  Fade, Dip or Wipe re-Take starts from the current scene's (or held look's) own boxes as
  before; mid-move that means the settled boxes (a snap), accepted for now. Fade To Black stays appended after the transition and covers a move; the move
  completes under it.

Tests: `TilesRenderPlan.SmartMove*`,
`TilesRenderPlan.ASecondSmartMoveMidMoveContinuesFromWhereTilesAreDrawn`,
`TilesRenderPlan.ASecondTakeDuringClearStartsFromTheLookStillOnAir`,
`TilesRenderPlan.AReTakeMidMoveInto*HoldsTheDrawnPicture`,
`MediaCoreCommand.ASmartMoveToAColdClipHoldsThenClearsThenMoves`,
`ProgramBlackout.FadeToBlackCoversASmartMove`,
`TilesRenderPlan.TheFrameAfterSettleIsTheMoveSLastFrameAndTheWallDoesNotFadeIn`, the
pure `SmartMove*` suites, `MediaCoreCommand.*SmartMove*`,
`MediaCoreCommand.AHeldEntranceIsNeverStranded` and `GraphicsSceneTies.*Held*`.

Tests: `native/tests/RenderedSceneAttributionTest.cpp` (the attribution defect
red/green, the policies, and the take record end to end),
`native/tests/SourceContinuityLedgerTest.cpp`, and
`ZoomEngineRuntime.SubscriptionChurnNamesResolutionChangesAndTeardowns`.
