# Smart move Take transition: written design (#1421)

Status: design for owner approval, 2026-12-12. Nothing built. The approach (a general "Smart move" Take
transition) was picked by the owner in the 2026-12-12 brainstorm; the details below are the controller's
and writer's design and have **not** been approved yet. Graphics motion (#1420) is a separate, later project
and is not part of this.

## 1. Intent and the why

Owner, 2026-12-12:

> "something that has some intelligence and could move items around for transitions, not just fades"

> "a tiles scene that is moved to the top 2/3 to show a question in the bottom 1/3 and then we take question
> out and then move the panel back to the center"

> "The look is determined by the operator it could be the same participants it could be a smaller set. We just
> would want to build some logic that could animate by just moving if the tiles is the same shape and just
> moving but also move and slide new people in or out"

> "tiles first, but design it for every take"

> "the look carries the graphic"

Picked approach (owner): **(b)** a general "Smart move" Take transition beside Cut, Fade, Dip and Wipe.
Not a tiles-only feature, and not keyframes authored per scene.

Why it matters: today every Take replaces the whole picture (cut, fade, dip or wipe), so a panel that only
shifts up to make room for a question still dissolves through itself. vMix, Ecamm and mimoLive operators
expect layout moves that read as one continuous shot. Matching by identity means the operator builds the
looks as normal scenes, and the move comes for free.

## 2. Goals, non-goals, anti-goals

**Goals**
- G1. A fifth Take transition, **Smart move**, in every place the transition is chosen (Studio picker,
  control API, Companion, Mac footer).
- G2. A tile showing the same person in both looks glides and resizes from its old box to its new one.
- G3. A person only in the old look slides out through the nearest frame edge; a person only in the new look
  slides in through the nearest frame edge.
- G4. Everything the rules do not recognise crossfades exactly like Fade. Anything drawn identically in both
  looks (same source, same box) stays put and does not dip.
- G5. The owner's example works end to end: Panel (wall full frame) to Panel + question (wall in the top 2/3,
  the Q&A row tied to that scene): the panel moves up, then the question enters. Take back: the question
  leaves first, then the panel moves back.
- G6. Adding a new matching rule later (cameras, clips, screen shares, picture-in-picture) is one rule entry
  and its tests, no change to the transition machinery.

**Non-goals (this phase)**
- Rules for camera routes, clips, screen shares and PiP (designed for, added later).
- Per-layer choreography of graphics themselves (#1420).
- Moving a person between different layer kinds (a tile in one look, a full-frame camera in the other). In
  this phase that person crossfades.
- Any change to Cut, Fade, Dip or Wipe.

**Anti-goals (a failure even if it technically works)**
- A pop or jump at the start or end of the move (a tile that lands, then snaps a few pixels; a wall that
  fades its tiles in from nothing after the move).
- A missed Program frame or underrun at 1080p60 because of the move (CLAUDE.md "Frame-delivery acceptance").
- Graphics drawing over the old shot before the move, or a tied graphic stranded hidden because a move was
  interrupted.
- An off-air Preview edit changing what Program does mid-move.
- Smart move silently behaving like Fade for the owner's looks (it must say what it matched).

## 3. Constraints

- Program composition stays on the GPU; no per-pixel CPU work (CLAUDE.md north star).
- Plan builders are `const` and are also called by snapshot/prefetch paths; state that advances must advance
  once per real render tick only (`TilesPlanAnimation.h:9-10`, `MediaCore.cpp:6254-6360`).
- The lossless cold-cut hold (#1418) comes first: every Take mode starts its transition on the release tick
  (`MediaCore.cpp:4829-4832`, `docs/reference/take-tracing.md:54-56`). Smart move must keep that.
- Fade to Black is appended after the transition and covers everything (`MediaCore.cpp:4698-4701`); keep it.
- Windows first. The core is shared C++ and runs under the Mac Metal compositor too.
- Owner-facing text plain, from the operator's side. Failures loud (one log line, a snapshot field).
- QA on this box via control API and headless tests only; real-app checks in an isolated profile
  (`COREVIDEO_APP_DATA_DIR`), never the owner's profile.

## 4. Approaches considered

1. **Tiles-only wall morph.** Teach the Tiles wall animator to fly between two walls. Cheapest, but it only
   helps Tiles and fights the rule that a wall never inherits another wall's geometry
   (`TilesPlanAnimation.h:42-45`, wall id is `tiles:<sceneId>`, `TilesWallSource.h:84-89`). Rejected by the
   owner ("design it for every take").
2. **Per-scene authored keyframes.** The operator draws the path per pair of scenes. Most control, most
   work for the operator, and does not scale to N scenes. Rejected by the owner.
3. **General Smart move Take transition (picked by the owner).** A fifth mode in
   `MediaCore::applyTakeTransition` that matches the outgoing and incoming render-plan layers by identity
   through a table of rules. Tiles are the first rule. Works for every Take path (Studio, control API, shot
   layouts, Auto) because they all go through `begin-take-transition`.

Within approach 3, two ways to animate (writer's call):
- (3a) A stateful spring per layer, advanced each tick (like `TilesAnimator`). Smooth retargeting, but it
  needs mutable state in a `const` plan builder, and the spring is still ~1 % short of its target at the
  nominal duration (residual `(1 + 6.6384) e^-6.6384` = 0.99 %), so it either overruns the duration or pops.
- (3b) **Picked:** a closed-form curve evaluated at the transition's own elapsed time: the same critically
  damped shape (`omega = 6.6384 / duration`, `TilesAnimator.h:81-87`), normalised so it lands exactly at the
  duration. Pure, deterministic per tick, testable at fixed times, no state except the re-Take start rects.

## 5. The design

### 5.1 What the operator sees and does

- The Take transition picker (Studio footer, `StudioWorkspace.xaml:1080-1101`) gains **Smart move** after
  Wipe. The button reads "Smart move · 300 ms". Status line: "Take transition set to Smart move".
- The same picker gains a **Time** section: 300 ms, 500 ms, 750 ms, 1000 ms (a check mark on the current one).
  It applies to Fade, Dip, Wipe and Smart move. Today the shell always sends 300 ms
  (`StudioViewModel.cs:9101`) and the button always reads "· 300 ms" (`StudioWorkspace.TransportHotkeys.cs:13`);
  300 stays the default, so existing fades do not change. Like the mode today (`StudioViewModel.cs:829`), the
  time is kept for the session, not saved.
- The operator builds looks as normal scenes. For the owner's example: scene "Panel" (Tiles wall full frame),
  scene "Panel + question" (same wall settings, wall layer dragged to the top 2/3 in the scene workspace,
  `StudioViewModel.SceneWorkspace.cs:254`; the Q&A question row tied **Only in** "Panel + question" with
  Tie to scene).
- Press Take with Smart move. What happens on Program:
  1. If the new look has cold clips, the old shot holds until they are ready (unchanged, #1418).
  2. **Clear:** graphics that the cut takes away (tied rows leaving) play their own exit while the old shot
     stays still.
  3. **Move:** people in both looks glide to their new boxes; people leaving slide out the nearest edge;
     people arriving slide in from the nearest edge; everything else crossfades; anything identical stays.
  4. **Settle:** graphics the new look brings (tied rows entering, and the cued graphics riding the Take)
     play their own entrance.
- The Take button and tally behave as for Fade. A manual graphic Show during a move is shown at once
  (owner: not held).

### 5.2 Matching (the rules table)

Every layer of the outgoing plan and the incoming plan gets one **treatment**:

| Treatment | When | Drawn as |
|---|---|---|
| Stay | Same visual in both: same kind, source/participant, media asset, box, fit, crop, grade, fill, opacity | Once, the incoming layer, untouched |
| Move | A rule gives both layers the same identity, and that identity is unique on each side for that rule | One layer: the incoming layer's look, box and opacity interpolated |
| Slide out | A rule gives the old layer an identity that the new plan does not show anywhere (no layer of any kind references that person or source) | The old layer, translated off the nearest edge |
| Slide in | Mirror of slide out | The new layer, translated in from the nearest edge |
| Fade out / Fade in | Anything else, including a person who is a tile in one look and something else in the other | Exactly Fade's math (`MediaCore.cpp:4781-4785`) |

**Rule 1 (this phase): Tiles.**
- Tile video: `kind == "participant-video"` and id `tile:<member>`; identity = the member id
  (`zoom:<pid>` / `capture:<id>`, `MediaCore.cpp:5325-5327`).
- Followers ride their tile: `tiles-glow:<member>` and `tile-name:<member>` take the moved tile's box the way
  `TilesPlanAnimation::applyLatest` does today (`TilesPlanAnimation.h:89-103`).
- Wall background: exactly one `tiles-bg:` layer on each side moves as one layer when the fill colours match,
  else both move together and crossfade colour. A `tiles-source-bg:` live background moves when both sides
  name the same source.
- Two different walls with different members or shapes are normal: matching is by member, not by wall or
  slot. The solver's new boxes are the targets.

**Adding a rule later** is one entry: a name, an identity function (layer → identity or none), and an
optional follower function (layer → identity it rides). Matching, the curve, slides, the crossfade and the
stay test are shared. A rule never matches across rules in this phase.

**Person presence** (for slide vs fade): a layer "references" a person when its `sourceId` or its
`participantId` (normalised to `zoom:<pid>`) names them. Graphics plates are not counted (they are composed
later, in the Global pass).

### 5.3 Geometry and timing

- `T` = the transition time (300 default). The curve: `s(t) = (1 - (1 + wt) e^-wt) / (1 - (1 + wT) e^-wT)`,
  `w = 6.6384 / T`, clamped to [0, 1]; `s(T) = 1` exactly, so nothing pops at the end.
- Move: `rect = from + (to - from) * s(t)` per component. `from` is the old layer's box **as drawn**: the
  outgoing plan with its wall's latest animation applied (read only, `TilesWallSource::applyLatest`), or, on
  a re-Take mid-move, the box Program last drew (5.6). `to` is the incoming plan's box this frame. If the new
  wall re-solves mid-move (someone joins), the target moves and the tile jumps by the remaining fraction; that
  is the same jump a non-animated wall makes today (writer's call, listed in 7).
- Slide: nearest edge by the box centre (ties: left, right, top, bottom in that order). The off-frame box is
  the same size, placed just past that edge. Slide out: from its box to off-frame with `s(t)`; slide in: from
  off-frame to its box. Opacity unchanged.
- Fit during the move: the moved layer keeps the incoming layer's fit mode (tiles are always `fill`,
  `MediaCore.cpp:5334-5336`), so the picture crops continuously as the box changes shape; no letterbox flash.
- Order: moved and slid-in layers take incoming order (namespaced `take-in:`, +100000 as today,
  `MediaCore.cpp:4772-4773`). Moved layer ids are `take-in:<incoming id>` so tile-plate tests that know
  `take-in:` keep working. Slid-out and faded-out layers keep their `take-out:` ids. Each one is lifted to
  sit just above the highest moved or stayed layer that was below it in the old look, so a leaving tile is
  never hidden under the moved wall background. In detail, it takes that persisting layer's emitted order
  plus its rank among the layers lifted onto the same one, in old-look order. On an equal order the
  compositor's layerId tie-break draws `take-out:` above `take-in:`. A leaving layer with nothing persisting
  below it keeps its `take-out:` order. A wall background crossfading its colour draws both halves at the
  incoming background's order.
- Clear phase length = the longest remaining exit motion of graphics leaving Program at the cut, capped at
  1200 ms (Slow 600 ms at 2x pack speed). During Clear, Program draws the outgoing plan exactly (as the cold
  hold does, `MediaCore.cpp:4708-4719`).
- Settle = the moment `t` reaches `T`. Held graphics entrances start on that tick.

### 5.4 Graphics: "the look carries the graphic"

- Scene ties decide what enters and leaves exactly as today (`planCut`, `GraphicsInstancesSceneTies.cpp:97`).
  Only timing changes for Smart move:
  - Exits happen at the cut (as today); the move waits for them (Clear).
  - **Entrances are held until Settle**: tied rows the cut enters, Take riders (`promoteCuedForTake`,
    `GraphicsInstances.cpp:2343`) and a shot layout's own rows (`commitGuardedLayout`,
    `GuardedLayoutTake.cpp:173`).
  - Rows on air in both looks (stays, logos, Tile names plates) are never touched; plates ride their moving
    tile because the Global pass places them on the composed plan every frame
    (`GraphicsInstances.cpp:1260-1265`).
  - A manual Show during a move is not held.
- Gate safety: the gate is released at Settle, at any Take that is not Smart move, on core reset, and by a
  watchdog at Clear cap + `T` + 250 ms (logs `[take-smart-move] watchdog released held entrances`). A held
  entrance whose cut is superseded by another cut before Settle is re-judged by the new cut: if it stays, it
  stays held until the new Settle; if it exits, it is dropped without playing an exit (it was never seen).
- Preview "with" chips and the tie projection are unchanged: Preview still shows exactly what the cut brings.

**The owner's example needs the Q&A row to be tieable "Only in" one scene.** It already is: only Web page,
Caption (no instance) and Guest/names-list rows (Only in) are refused (`GraphicsSceneTieRules.cs:11-17`); the
Mukana question lands on that same Q&A row (`graphics-playout.md:2419-2423`). The known gap is that a tied
Q&A row with no question loaded enters with an empty plate (`graphics-playout.md:2482-2484`): the core's
entry check (`planCut`'s `entryRefusal`, `GraphicsInstancesSceneTies.cpp:99-105`) only refuses a field the
template marks required (`GraphicsInstances.cpp:365`), and the question text is not one. This design closes it
on the shell side, where the arm happens: a tied Q&A row whose question text is empty is not armed for the next
cut (its hidden instance is withdrawn), so the cut has nothing to enter. The look still moves, and the row's
lasting note in the operator's rail (never drawn on Program or Preview) reads "No question loaded; the question stays off on the next cut." Loading or approving a
question re-arms it (the existing arm-key refresh, `graphics-playout.md` "Armed rows stay current"). This
applies to every Take mode, not only Smart move.

### 5.5 Every case

| Case | Behaviour |
|---|---|
| Same members, same shape | Pure glide |
| Smaller set in the new look | Shared people glide, the rest slide out |
| Larger set | Shared people glide, new people slide in |
| Different wall shapes / gutters / pinned tiles | Glide to whatever the solver produced |
| Person: tile in old look, full-frame camera in new | Crossfade (no camera rule yet) |
| Same person twice on one side under a rule | Not matched; crossfade |
| No rule matches anything (e.g. two camera scenes) | Equivalent to Fade, plus Stay for identical layers; take record says `matched=0` |
| Cold clips in the new look | Hold (unchanged), then Clear, Move, Settle |
| Audio | Unchanged: Program audio follows the cut exactly as for Fade with the same scenes |
| Re-Take mid-move | New move starts from the boxes Program last drew (5.6); old slide-outs are dropped |
| Re-Take during Clear | Program still shows the old shot, so the new Take keeps that outgoing look, as a re-Take during a cold hold does (`MediaCore.cpp:1642-1653`) |
| Re-Take with Cut/Fade/Dip/Wipe mid-move | That mode from the current scene, as today; the gate opens at its cut |
| Fade to Black during a move | FTB covers it (appended after, unchanged); the move completes underneath |
| Multiview Program cell | Shows the move; layers sliding off frame are clipped to the cell (`appendMultiviewScene` clamps to [0,1], `MediaCore.cpp:4198-4206`) |
| Preview bus | Unaffected (after the swap Preview shows the old Program scene, still) |
| Program wall's own animator | Not advanced while the move composes; adopted settled on the first frame after Settle, so nothing fades in after the move |
| Core respawn mid-move | The new core has no transition; gate state is gone with it |
| Unknown mode from an older shell or a typo | Core normalises to `cut` as today (`MediaCore.cpp:1636-1638`) |
| Older core with a new shell | The core treats `smart-move` as `cut`; the shell shows Smart move but Program cuts. Acceptable in a dev pair; release pairs ship together |

### 5.6 Data and contract changes

- `begin-take-transition` accepts `mode: "smart-move"` (`MediaCore.cpp:1636`). Duration bound unchanged
  (0-5000 ms).
- `TakeTransitionState` gains: `clearRemainingMs` (double), `smartMoveFrom` (`std::map<std::string,
  CompositorLayerRect>` keyed by rule identity, filled only on a re-Take mid-move from `lastRenderPlan_`).
- Snapshot `takeTransition` gains `phase`: `"clearing" | "moving" | "settled"` for Smart move, absent for other
  modes, and `smartMove: {matched, slidIn, slidOut, faded, stayed, clearMs}` for the latest Smart move.
  Additive; `contracts/observation.schema.json` keeps `takeTransition` `typed: include`.
- One `[take-smart-move]` log line per Take: `op=<id> matched=N in=N out=N faded=N stayed=N clearMs=N T=N`.
- Control: `transport.transition.set` description lists `smart-move`; new optional second param
  `durationMs` (int: 300, 500, 750 or 1000; other values refused with "Transition time must be 300, 500, 750
  or 1000 ms."). `contracts/control.manifest.json` changes; `control.fixtures.json` and
  `control.action-vectors.json` have no rows for this action today, and Mac `control.platforms.json` stays
  `supported`.
- Companion: builds actions from the served manifest (`companion-module-corevideopro/src/manifest.ts`), so it
  picks up the new mode and param with no code change; its Mac fixture copy is refreshed only if the Mac
  manifest changes.

### 5.7 Mac

The core is shared, so the Metal compositor gets the same plan. Mac shell: add `("smart-move", "Smart move")`
to `StudioFooter.swift:35`, accept it in `AppModel.normalizeTakeTransitionMode` (`AppModel.swift:5331`) and its
label, and send the chosen time instead of the fixed 300 (`AppModel.swift:5655`). Verified by Mac CI only;
owner Mac check is a follow-up.

### 5.8 Performance budget

- Layers on Program during a move are at most what Fade draws for the same pair (matched and stayed layers
  are drawn once instead of twice).
- CPU: matching is linear in layers per frame (bounded by the 64-tile and 32-graphics caps); build cost per
  frame must stay within 10 % of Fade for the same pair, measured in the native test's timing and in
  `perf.log` during the A/B.
- Acceptance: no underrun and no missed output deadline at 1080p60 with a 16-member wall while Taking Smart
  move every 2 s for 5 minutes; a short 4K check. Report exact hardware and duration; a finite run is not a
  guarantee.

### 5.9 Failure behaviour

- A layer with a non-finite or zero-size box is never matched (crossfades).
- Gate: never strands a graphic (watchdog, 5.4). Watchdog firing is a defect and logs loudly.
- Clear cap reached: the move starts anyway and logs `[take-smart-move] clear cap 1200 ms`.

### 5.10 Testing

- Pure planner tests at fixed times (`t = 0, T/2, T`) on synthetic plans: each treatment, the curve endpoints,
  nearest edge, followers, stay, duplicates, wall background colour change.
- MediaCore render-plan tests with the existing Tiles fixtures (`TilesRenderPlanTest.cpp`,
  `RecordingCompositor`, ticks via `applyCommands({})`): first and last moving frames, no pop at Settle, wall not
  faded in after, cold hold first, re-Take, FTB, multiview clip.
- Graphics gate tests in `GraphicsSceneTiesTest.cpp`.
- Pixel: an off-frame participant layer draws only its visible part on D3D11, Metal and the CPU preview.
- Recorded A/B in an isolated profile with the fake Zoom engine: same two looks, Fade then Smart move, both
  directions, Program recorded; the owner watches the A/B. Delivery counters show no underrun.

### 5.11 Docs to update (same change)

- `docs/reference/take-tracing.md`: a "Smart move" section (phases, treatments, snapshot `phase`, log line).
- `docs/reference/graphics-playout.md` "Scene ties (P3)": entrances held to Settle under Smart move; the Q&A
  empty-question refusal replaces "Scene ties are the gap".
- `docs/reference/volt-native-instances.md` "Scene ties": the entrance gate.
- `docs/reference/tiles-composed-source.md`: the wall is not advanced while a Smart move composes.
- `CLAUDE.md` reference table: the take-tracing row trigger mentions Take transitions including Smart move.

## 6. Left to the builder

- Exact internal names inside `GraphicsInstances` for the held state (the plan fixes the public API).
- How the D3D11/Metal/CPU paths clip an off-frame layer, if a pixel test shows they do not already.
- Whether the "same visual" comparison needs a helper beyond field equality (e.g. grade structs).

## 7. Calls I made (owner to check)

1. Closed-form normalised curve on the Take clock instead of the stateful TilesAnimator spring: same feel,
   lands exactly on time, deterministic.
2. A re-solving target mid-move jumps by the remaining fraction (same as a non-animated wall today).
3. Slide only when the person is not on screen at all in the other look; otherwise crossfade.
4. Nearest edge by box centre; ties broken left, right, top, bottom.
5. Slides keep full opacity (no fade on top of the slide).
6. Identical layers in both looks stay put (no crossfade dip), which also benefits the owner's shared
   background.
7. Wall backgrounds move with the wall (colour crossfades if the two looks differ).
8. Take riders (cued graphics) and shot-layout rows wait for Settle like tied entries ("the look carries the
   graphic").
9. Clear phase cap 1200 ms; watchdog Clear cap + T + 250 ms.
10. *(Superseded by §9: Smart move has its own time, default 500.)* Add a Transition time choice (300/500/750/1000 ms) shared by all modes, default 300, kept for the
    session like the mode; the control API gets an optional `durationMs`.
11. A tied Q&A row with no question is not armed (shell side), with a lasting note; the look still moves.
    This also changes Cut/Fade/Dip/Wipe (today they enter an empty plate).
12. Smart move is not the default transition (Fade stays the default).
13. OHG transition lists are not touched (phase A removes OHG).
14. A moved tile name line rides the moving tile from the start using the new look's name offset
    (`followTilesNameLine`, as the wall animation does today). If the two looks lay the name out
    differently, it jumps by that difference at t = 0 (accepted).

## 8. Questions only the owner can answer

1. **Is 300 ms right for Smart move, or should the default time be longer?** A 300 ms glide across a third of
   the frame is quick. Recommended: keep one shared Transition time with 300 ms default, and try 500 ms in the
   recorded A/B before deciding.
2. **Taking the question look with no question approved: should the panel still move up (leaving the bottom
   third empty), or should the Take be refused?** Recommended: move anyway and say "No question loaded; the
   question stayed off" (the look is the operator's choice).

## 9. Owner answers and approval (2026-12-12)

The owner approved this design and its plan on 2026-12-12 through the phase review page. Answers to §8:

1. Time: **Smart move gets its own time setting**, separate from the other transitions. This replaces call 10 and the shared Transition time:
   - Choices 300, 500, 750, 1000 ms. **Default 500 ms** (controller's call, from the §8 recommendation to try 500; the recorded A/B confirms or adjusts it). Kept for the session like the mode.
   - Cut, Fade, Dip and Wipe keep today's fixed 300 ms; the picker shows the time choice only when Smart move is selected.
   - Control: `transport.transition.set` keeps its optional `durationMs`, which sets the Smart move time and is accepted only with mode `smart-move` (with any other mode it is refused: "Transition time applies to Smart move only.").
2. Question look with no question: **move the tiles anyway.** Owner: "don't show no questions loaded on program." The "No question loaded" text is the row's note in the operator's rail and the status line only; **nothing is drawn on Program or Preview** for it, and no placeholder plate enters.
