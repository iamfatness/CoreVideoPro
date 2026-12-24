# Everyone else: a Zoom source for every unrouted participant

Status: design, owner request and rulings 2026-12-24. Recon on origin/main `113cb3d31`. Windows only (Mac lane on hold, owner 2026-12-23).

## 1. Intent

Big panels (30+ people) have a few main panelists who each get their own Zoom source, with isolated video and isolated audio on their own A1 strip. Anyone else can speak at any time. Today an unrouted person who speaks is not heard and never seen, and the only way to hear them is the Zoom meeting mix, which also carries the routed panelists. That puts their voices in Program twice, causing comb filtering and echo (`docs/zoom-audio-spec.md` O1, invariant 7).

The owner wants:

1. **Active Speaker follows anyone who talks.** The Active Speaker route follows the whole meeting, not only people who already have a source. The existing exclude options still apply.
2. **A new source, "Everyone else".** It covers every participant who is not routed elsewhere. It subscribes on demand to whoever of them is talking, and it occupies one of the 10 Pro Zoom feeds in a slot the operator chooses.

The guarantee that matters: **every voice enters Program exactly once.** A routed panelist is heard only on their own strip, and everyone else only on the Everyone else strip.

## 2. Owner rulings (2026-12-24)

- **R1 Active Speaker candidates.** These are everyone in the meeting except the exclusions that already exist: the host, CVP's own account, anyone marked *Exclude from speaker director*, and anyone muted or with the camera off when a new speaker is chosen.
  - A routed person who talks: the route shows their own source.
  - An unrouted person who talks: the route shows the Everyone else source.
- **R2 Everyone else is a Show Input.** The operator adds it like any other input. It takes one of the 10 Zoom feeds, in the slot the operator picks. Only one may exist per show.
- **R3 It subscribes on demand.** Video is requested for the current unrouted talker only. When a routed panelist talks, the last unrouted speaker stays on it.
- **R4 Everyone else audio is every unrouted person, mixed.** It is not just the person on screen. No one's first words are lost while the video catches up. If two unrouted people talk at once, both are heard.
- **R5 The previous shot holds until the new person's first frame arrives**, then it cuts. It never shows black or a frozen-on-the-wrong-person frame. This matches the cold-cut ruling (#1404, hold previous shot until clip ready).
- **R6 Exclude means "never on camera", not "muted".** An excluded person with no source of their own (for example the host) is still heard on the Everyone else strip. If they should be silent, the operator mutes them in Zoom or gives them a source and mutes that strip.

- **R7 Some people are never on the Everyone else audio.**
  - **Automatic:** any CoreVideo account in the meeting is kept off. That covers this or any other CVP instance, talkback, CoreVideo Connect and ZComms. Identify them the same way the existing "CVP's own account" exclusion does, extended to the other product accounts.
  - **Per person:** a **Keep off Everyone else** toggle on any participant, separate from *Exclude from speaker director*, for someone like a producer.
  - A person kept off is also never a floor video candidate.
  - **The builder chooses the mechanism:** an exclusion list on the engine's audience target, or a claiming isolate target that is never mixed. Either way the engine must drop their frames before the audience ring.

## 3. What exists today

All citations are on `113cb3d31`.

- **Active Speaker** is a scene-layer route mode `active-speaker` (`SceneRoutingService.cs:14,46`). The core binds it to the directed speaker (`RouteSourcePolicy.h:52-58`).
  - The director is `ZoomActiveSpeakerDirector` (`native/src/modules/ZoomActiveSpeakerDirector.h`). It takes Zoom's `onUserActiveAudioChange` and `onActiveSpeakerVideoUserChanged` (`native/zoom-engine/engine/main.cpp:546-581`).
- **Sources only (#478 R1).** The director follows the talker only among sources (`ZoomActiveSpeakerDirector.h:17-27`, `isSource` 180-183). The source set is built by `ZoomSourceSetPolicy.cs:46-54,218-219`.
  - A freshness gate promotes only a participant with a fresh frame (`ZoomActiveSpeakerDirector.h:123-126`). That gate is why non-sources were cut out: they never have a frame.
- **Exclusions and hold.** Exclusions are applied in `ZoomEngineState.cpp:240-244` and `ZoomActiveSpeakerDirector.h:229-236`. The #1387 hold keeps the current speaker through host talk, mute and camera-off (`ZoomActiveSpeakerDirector.h:254-266`). `FollowSpeakerHold` keeps the last 8 pictures (`FollowSpeakerHold.h:14-30`). Timing defaults are 500 ms sensitivity and 2000 ms hold (`ZoomActiveSpeakerDirector.h:341-342`).
- **Audio.** In `perGuestIso` mode (the default, `ZoomAudioModePreference.cs:23-26`) each Show Input has its own isolated A1 strip (`StudioViewModel.cs:4715-4733`).
  - Isolated audio is subscribed for sources only (`ZoomMediaSpinePayloadBuilder.cs:412-428`).
  - The `zoom-mix` strip is always subscribed but unrouted in this mode (`StudioViewModel.cs:4621-4625,9850-9855`).
  - The follow-speaker route carries no audio.
- **Feeds.** Pro allows 10 Zoom video feeds (`ZoomMediaSpinePayloadBuilder.cs:23`). The first 8 get 1080p (`ZoomSubscriptionResolutionPolicy.h:102`). The spine re-syncs every 500 ms (`ZoomSourceSetPolicy.cs:36-38`).
- **Show Input kinds** are listed in `ShowInputModels.cs:3-22` and stored by name; new kinds are appended last. `ZoomScreenShare` (#1460) is the nearest precedent: a Zoom input with no fixed participant that follows meeting state.

## 4. Approaches considered

**Everyone else audio:**
- **A. Reuse the engine's existing `audience_audio` target.** *Chosen (builder check, 2026-12-24).*
  - `EngineAudio::onOneWayAudioRawDataReceived` (`native/zoom-engine/engine/engine-audio.cpp:255-284`) already gives each frame to an isolate target that claims the user, and **otherwise** to every audience target. So the audience target is "everyone not routed", enforced at the source: a claimed voice can never reach it.
  - Zoom calls back only for active talkers, so no per-person subscription is needed.
  - **Gap to fix:** two talkers' frames are written into the same ring one after another instead of being summed (R4 needs both heard). The audience path must sum frames that overlap in time before they reach the ring.
- A2. Per-person isolated subscriptions for every unrouted person, summed in the core. *Rejected.* That is 25+ subscriptions on a big panel, and it duplicates what the engine already does.
- B. Zoom's meeting mix with the routed voices subtracted. *Rejected.* The subtraction is never exact, and the residue is the comb filtering we are removing.
- C. Only the on-screen person's audio. *Rejected by the owner (R4).* It clips each new speaker's first words.

**Video switching:**
- **A. Subscribe on demand and hold the previous shot until the first frame.** *Chosen (R3, R5).*
- B. Pre-warm recent unrouted speakers on spare feeds. *Rejected.* It spends the operator's 10-feed budget invisibly.

**Where the "unrouted talker" decision lives:**
- **A. A second director instance, the floor director**, inside the core. It has the same timing and exclusion code as `ZoomActiveSpeakerDirector`, with its candidates inverted to eligible participants who are not sources. *Chosen (builder's call to confirm).* It reuses tested hysteresis, hold and exclusion logic.
- B. The shell picks the talker. *Rejected.* Zoom speaker events arrive in the core, and a 500 ms shell round-trip adds latency to every switch.

## 5. Design

### 5.1 The Everyone else input
- Add a new `ShowInputKind.ZoomFloor`, appended last. Its label is **"Everyone else"**.
  - It has no participant or device binding, like `ZoomScreenShare`.
  - The source id is stable (`zoom:floor`). The roster stores it by name.
- At most one per show. The add-input picker hides the kind once one exists.
- It counts as **one** of the 10 Zoom video feeds while it exists, even when it is idle. This makes the budget predictable: the operator sees 9 + 1.
- It can sit in any scene, route, Tiles member or wall slot that accepts a Zoom source. Its picture is whatever the floor director has promoted.
  - **Before any unrouted person has spoken**, it shows nothing: the same empty-source treatment as a Zoom participant with no frame.
- **ISO.** If the operator ISOs it, the ISO records whoever was on it, in sequence. It does **not** count as a per-participant ISO.

### 5.2 Floor director (core)
- It is a second `ZoomActiveSpeakerDirector`-shaped instance.
  - **Candidates:** roster participants who are **not** in `sourceParticipantIds` and **not excluded** (same exclusion rules as R1).
  - **Timing:** the same timing values as the Active Speaker director, set by the same operator controls.
- **The freshness gate changes to "promote when fresh".** When an unrouted talker passes sensitivity, the floor director marks them **pending** and asks for their video. The pending person is promoted only once their first fresh frame lands. Until then the incumbent stays on air (R5).
  - Only one pending person at a time. If a different unrouted talker takes over before the frame arrives, the pending person is replaced.
  - **Pending timeout: 3 s with no frame.** The pending person is dropped and the incumbent stays. The 3 s is the builder's call to tune against the measured subscribe time.
- **Hold.** The #1387 rules apply: the incumbent stays through routed-panelist talk, host talk, mute and camera-off. The incumbent is replaced at once if they leave the meeting **or become a source**. Becoming a source moves them to their own input, so they must leave the floor.

### 5.3 Subscriptions (shell spine)
- **Video.** `ZoomSourceSetPolicy` adds one `participant-video` subscription for the floor director's current person **and** its pending person, with purpose `floor`. The pending one is dropped once it is promoted or times out.
  - This needs the core to report the floor director's state (current and pending participant ids) in the state the spine reads. The re-sync must happen on a floor change, not on the 500 ms tick, so the subscription request goes out immediately.
- **Audio.** Add one `audience` audio subscription (the engine's `audience_audio` target) that feeds the `zoom-floor` strip. Its frames from overlapping talkers are summed (section 4 A).
  - **Who counts as routed for the floor** is exactly the participants whose one-way audio is claimed by an isolate target: the audio source set (`ZoomMediaSpinePayloadBuilder.cs:412-428`). The engine enforces it, so the strip can never hold a claimed voice.
  - **Invariant the plan must make true and test:** every participant in the audio source set has a strip whose Program send is the one the operator set. No one in the source set may be left without a strip, which would be "neither".
  - **Moving between the two strips is never a crossfade.** The 5 ms Z2 fade-out on the old strip finishes before the Z2 fade-in on the new one starts. A ≤10 ms dip is accepted. Overlap is not, because overlap is the double voice.
- **Budget.** The floor's video counts against the 10-feed cap (R2). Adding Everyone else when all 10 are already used is refused, exactly like adding an 11th Zoom participant input. In the feed ranking, the floor is treated as a Zoom participant input in its slot position, so it never takes video from a cued or on-air input.

### 5.4 Active Speaker route (R1)
- The Active Speaker director's candidate set becomes **sources plus the floor**.
  - When the talker is routed, it binds to their source exactly as today.
  - When the talker is an eligible unrouted person, it binds to the **Everyone else** source. It is fresh when the floor director has promoted that person.
- **While the floor is pending**, the route stays on its current bind (a routed panelist, or the floor's previous person). It moves to Everyone else only once the new person is promoted. That way it never shows the wrong face (R5).
- Without an Everyone else input, behaviour stays exactly as today: unrouted talkers are ignored. There is nothing to show them with.
- The route still carries no audio. Program hears the talker on their own strip or on the Everyone else strip.

### 5.5 Audio strip
- There is one A1 strip, **"Everyone else"** (`zoom-floor`), with the full strip chain like any isolated Zoom strip.
  - **Default sends:** Program on, matching the isolated-strip seeding in `StudioViewModel.cs:9837-9875`.
- **Membership changes** (someone joins the floor or leaves it because they were routed or unrouted) use the sequential Z2 fades from 5.3. There must be no click and no overlap.
- In `programMix` mode, adding Everyone else is refused with a status message (label only, no prose). The meeting mix already carries every voice, so Everyone else would double them.

### 5.6 Control API
- Show Input create and list gain the `zoom-floor` kind.
- State exposes `floor: { participantId, pendingParticipantId, since }` so automation, Remote TD and tests can see who is on it.

## 6. Goals, non-goals, anti-goals
- **Goals:** a voice is never summed twice; no unrouted speaker's first words are lost; Program never shows black or a frozen wrong face on a floor switch; the operator controls the feed budget.
- **Non-goals:** more than one Everyone else input; pre-warming likely speakers; Mac; per-person gain inside the floor mix (it is one strip).
- **Anti-goals (a failure even if it "works"):**
  - a routed panelist audible on the floor strip, even briefly during a routing change;
  - the floor switching faster than the hold timing;
  - the floor using a feed the operator did not give it;
  - any explanatory text in the UI.

## 7. Risks to verify first (plan Task 1 spike)
- **Zoom one-way audio coverage.** Confirm that `onOneWayAudioRawDataReceived` delivers audio for an unrouted talker once CVP subscribes, and check how many simultaneous talkers it delivers.
- **Subscribe-to-first-frame time.** Measure it for a cold participant at the floor's resolution. It sets the pending timeout and tells the owner how late the face lands after the voice.
- **Event lag.** Measure Zoom's active-audio event lag on a 10+ participant meeting.

## 8. Left to the builder
- Whether the floor director is a second instance of `ZoomActiveSpeakerDirector` or a small wrapper class around shared logic.
- The floor's video resolution tier. The default is the normal tier for its slot position, with no special-casing.
- Test fixtures: owner-shaped panel rosters (5 routed, 25 unrouted, host excluded).
