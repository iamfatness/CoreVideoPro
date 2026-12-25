# macOS parity — audit of 2026-10-09

> Historical planning or validation context. Scope and status reflect the original build. Use [release history](../CHANGELOG.md) for shipped changes and [the backlog](BACKLOG.md) for work order.

Supersedes both the 2026-08-07 version (~940 commits stale) and the unmerged
2026-09-27 re-audit on branch `docs/mac-parity-2026-09-27` (commit
`888c45ca`). The 2026-09-27 text was a real improvement over 2026-08-07, but
two of its own claims are now wrong and are corrected below with evidence:
**§5.1** (the ceiling it found missing on Mac already reaches Mac, core-side,
and the actual gap runs the other direction — under-parity, not
over-budget) and **§5.2** (the recording-folder question it left open is
now checked and closes as a non-gap).

**Scope of this audit:** the 2026-09-27 audit's scope (every non-OHG `fix` on
the Windows shell, 2026-09-05 → 2026-09-27) plus the window since: every
commit on `main` from 2026-09-27 to 2026-10-09 (§8).

---

## 1. The headline

**The Mac is not rotting, and it is not a subsystem behind.** The commit
counts say otherwise and they are misleading.

786 commits in the 2026-09-05 → 2026-09-27 window. Of the 161 on
`native-shell/`: **38 are OHG**, **3 are non-OHG features**, ~20 are non-OHG
fixes, and the remainder are refactors, tests and docs.

So the entire Windows-only *feature* lead is three items (§4), and the real
divergence risk is not features at all — it is **behaviour rulings made once,
on Windows, that nobody checked against the Mac** (§5). Of those two real
divergences, one is now understood to run in the Mac's favor (§5.1) and the
other has closed outright (§5.2) — see §8 for what moved in the following
13 days, and the Task list in §7 for what is left to actually ship.

## 2. What is already healthy — do not re-litigate this

- **The shared core is gated on macOS.** `mac-show-drill` (`ci.yml`, `macos-14`)
  builds Metal + AVF + CoreAudio and runs a headless show rehearsal against the
  real core. The 237 `native/` commits in the 2026-09-05 → 2026-09-27 window
  were proven on Mac continuously, not assumed, and the 90 more in the
  2026-09-27 → 10-09 window (§8) keep that proof current.
- **`mac-shell` builds and is tested.** `mac-shell-tests` does a release build
  plus `COREVIDEO_SHELL_TESTS` and `COREVIDEO_SHELL_SELFCHECK`;
  `mac-shell-design-lint` guards the brand tokens. Verified building clean in
  7.8 s on 2026-09-27.
- **`mac-shell` is moving again.** 16 commits in the week to 2026-09-27, after a
  quiet spell. The Sept 5–9 batch was recording-lifecycle correctness — Stop
  intent surviving delayed snapshots, bridge-generation guards, destinations no
  longer claiming completion before they finished.

## 3. OHG is a deliberate non-port, not a gap

Owner ruling, 2026-09-20: *"a lot of logic but very little value so far."*

The Windows side gained a whole OHG vertical in this window (Plans 7a/7b, 38
commits): a show-engine host project, an OHG Show tab, settings with adapter
hot-swap, and a legacy Isadora importer. `mac-shell` had zero references to any
of it.

**That absence was a position, not a backlog item, and it is now moot:** the OHG
show engine, its host and its tab were deleted from the repo (#1424), so there
is nothing left to port. Kept here so the history still reads correctly.

## 4. Windows-only features the Mac lacks

Three, all small, at the 2026-10-09 audit (item 4 was added 2026-12-07 with #1383, item 5 on 2026-12-14 with #1429, items 7 and 8 on 2026-12-23 with #1538):

1. **Per-source "On dropout" policy** — hold last frame vs black, persisted,
   shipped as `set-source-policy` (#535 slice 4a). **CLOSED on this branch
   (commit bad303c2).** Until that commit this was **verified absent** from
   `mac-shell` (no `dropout` reference anywhere in `mac-shell/Sources/`). The
   core half of this landed in `native/` and so already reached Mac
   (`native/src/core/MediaCore.cpp:2252-2296` — command `set-source-policy`,
   `sourceId` must be `"zoom:<pid>"`, values exactly `"hold"`/`"black"`,
   PRESENT-OR-KEEP semantics, must follow `load-scene-graph` in a batch); what
   was missing was the operator surface and the persistence. **Task 4**
   (commit bad303c2) closed this.
2. **ISOs armed with Zoom capture off are loud** (T3.7 / #470). **CLOSED on
   this branch (commit e28063dc).** The core-side contract
   (`IsoCapturePreflight.Describe`, Windows) warns because ISO writers open
   LAZILY at their first frame — a never-fed source leaves no file and no
   downstream warning is possible; an unobserved capture state is not itself a
   warning (round-2 ruling). Mac has the same lazy-open AVF writers and, until
   that commit, said nothing. **Task 5** (commit e28063dc) mirrored it.
3. **Tiles colour pickers** — background, border, glow (T3.5 / #476). See §5.3
   for the reclassification: Mac has no Tiles wall surface to put pickers on,
   so this is N/A-until-Tiles, not a gap to close.

4. **Fit + blur picker in the Studio monitor menu, and the media default rule** (#1383, 2026-12-07). **Open.**
   The shared core draws `fit-blur` on Metal (`MetalCompositorAdapter::drawLayer`, `MetalBackdropBlur` with the
   layer-box clamp), the Mac stores and sends any `fitMode` string unchanged (`AppModel.swift` `SceneLayer.fitMode`,
   `ShellPrefs.swift` decode), and the Mac layer inspector's segmented picker gains Fit+blur. Not yet on the Mac:
   (a) Fill / Fit / Fit + blur / Stretch in the Preview monitor's layer menu (`MonitorMenu.swift`, Windows
   `MonitorMenuBuilder` Fit ▸), (b) the default rule that switches a media layer whose aspect differs from its box to
   `fit-blur` (Windows `SourceFitDefaults` plus `FitModeExplicit`), and (c) MP4 / MOV display-size probing for that
   rule (Windows `IsoBmffDimensions`). Metal and the Mac shell changes are compiled only in Mac CI.

5. **Bars & tone source** (#1429, 2026-12-14). **Open.** The core half is shared: `core::BarsToneSource`
   (`native/src/core/BarsToneSource.h`) and `MediaCore::syncBarsToneDesired` put SMPTE RP 219 bars and a
   1 kHz tone on the bus whenever a `capture-input` route names `captureDeviceId: "builtin.bars"`, and the
   Metal compositor draws it like any BGRA capture frame (a static picture, uploaded once per size). Not yet on
   the Mac: (a) a "Bars & tone" entry in the source menus (`SourceMenu.swift`, `ControlSourceId.swift`
   `windowsKind`, `ShowInputPersistence.swift` `sourceKey`) that routes as `capture:builtin.bars`, (b) a mixer
   strip for `capture:builtin.bars` with default Program sends while it is used, and (c) the −20 / −18 dBFS level
   sent as `set-bars-tone`. Windows reference: `BuiltInSources`, `StudioViewModel.BarsTone.cs`.

6. **Zoom screen share audio and the Zoom screen share Show Input** (#1460, 2026-12-16). **Done on the Mac in
   PR #1462, compiled and tested only in Mac CI; the live check is open on both platforms.**
   - Engine (`main-macos.mm`): `subscribe_audio` with `"share_audio":true` makes a share target. Both
     `onShareAudioRawDataReceived` selectors (with and without `userID`) write every share target, whoever shares;
     the beacon keeps `participant_id` 0 and adds `sharer_id`. Mixed and one-way callbacks skip share targets.
     Which selector the Mac SDK calls is not verified (the Mac engine needs the Zoom SDK, so CI does not compile it).
   - Spine (`AppModel.spineSubscriptionPayloads`, `ZoomSourceBudget`): `screen-share-audio` (`"0"`, program,
     priority 1) whenever anyone shares; share video at `preview` while a share input is in the show. The shared
     fixture cases `sharer-share-audio` and `share-input-in-show-warms-preview` pass on the Mac.
   - A1 (`AudioConsolePolicy`): an always-present "Zoom screen share" strip (`zoom-share-audio`), not a guest
     channel. Its default Program sends are seeded in perGuestIso only (`seedsShareAudioProgramSends`) until the
     operator edits the row; the operator's routing is saved as `zoomShareAudioRouting` and restored at launch.
   - Show Input (`ZoomScreenShareInput.swift`): slot kind `zoom-share`, one per show, no ids, in the Zoom group;
     a layer on it is the screen-share route; share checks resolve the input first; its audio is the share strip.
   - Not on either platform: a multiview wall tile for the share, and control API `inputs.assign` for it.

7. **Audio return buses `ret-1..ret-4`** (#1538, 2026-12-23). **Open.** The core half is shared
   (`native/src/modules/AudioReturnBus.h`, `MediaCore::applyAudioReturns`, the return block in
   `runAudioOutputWork`; `docs/reference/audio-returns.md`): any shell that sends `returns` on
   `sync-audio-routing-matrix` gets the buses, their master-chain copy and their meters. Not yet on the Mac:
   (a) the A1 Returns group (mode, exclude list, level, mute, meter with LUFS and dBTP), (b) persisting the
   returns, (c) a Core Audio device output of a return (Windows: `AudioReturnDeviceOutput` is portable and takes an
   `IAudioRenderEndpoint`; only the WASAPI endpoint is Windows-only, so the Mac needs a Core Audio endpoint and the
   Output page row).
8. **The Zoom feed** (#1538 phase 2, 2026-12-23). **Open.** The core half is portable (`ZoomFeedController`, the
   feed role of `ZoomEngineRuntime`, `docs/reference/zoom-feed.md`), but the feed needs the macOS engine
   (`main-macos.mm`) to learn `--feed`: guest join with `isMyVoiceInMix` off, an external video source and a virtual
   mic fed from the feed SHM regions through `engine/feed/`, and the `feed_state` line. Then the Mac shell needs the
   Output page "Zoom feed" row, the "Zoom feed" Show Input and its A1 strip. Two SDK instances: Windows gives the
   feed engine its own SDK data path with `InitParam.obConfigOpts.sdkPathPostfix` (2026-12-24 defect, both
   engines failed to coexist without it); macOS SDK 7.1.5's `ZoomSDKInitParams` has no such option, so before the
   Mac feed ships, confirm with Zoom how two engine processes coexist on macOS (or prove they already do), and
   apply the original sound settings at the moments `feed::AudioSettingsPlan` uses.
9. **The Studio REMOTE chip** (2026-12-24, `docs/reference/studio-status-strip.md`). **Open.** The control-layer half is
   portable C# (`ControlLease.ReleaseHolder`, `ControlRemoteActionLog`, `GatewayInviteRevoke`, presence `pages` / `via`)
   but the Mac shell has its own gateway client and control session. Not yet on the Mac: the top-bar chip (`REMOTE · n`,
   solid `REMOTE TD · name` while a remote client holds the lease), the flyout rows with Release and Revoke (invite
   rows only, two-press confirm), LAST REMOTE ACTIONS recorded where the Mac control surface runs a named remote
   client's action, and Take back control / Release control.
10. **The Studio performance strip** (2026-12-24, `docs/reference/studio-status-strip.md`). **Open.** The core half is shared:
   `renderTiming` (`RenderTimingWindow`, recorded by the render loop in `rpc/JsonRpcServer.cpp`) and `operatorAlerts.commitLimitMb`
   reach any shell. Not yet on the Mac: the RENDER / CPU / GPU / MEMORY footer cells with bars and the thresholds of
   `PerformanceStripPresenter`, a CPU sampler over the shell's process tree and the whole Mac (`host_processor_info`,
   `proc_pid_rusage`), a GPU sampler (Metal has no per-engine load counter like Windows PDH; IOKit `PerformanceStatistics`
   "Device Utilization %" and `MTLDevice.currentAllocatedSize` / `recommendedMaxWorkingSetSize` are the candidates, unverified),
   DROPPED's amber on a rising count, and `state.performance`.

## 5. The real risk: behaviour rulings that live only in WinUI

Of the non-OHG fixes, **8 touched `native/` as well as the shell** — for those,
the core half reaches Mac free and is exercised by the show drill. Named, so
nobody re-does them: the two #535 dropout fixes, both `stream` fixes (warming is
not failing; a failing stream names its own reason), the Zoom join-prompt fix,
#481 (stop muting guests), lower-thirds binding, and live scene routing
startup/shutdown.

The rest are `native-shell`-only. Most of those are WinUI plumbing with no Mac
analogue — discarded scene-canvas element handlers, late-bound page commands as
OneWay, plate tones, D3D device-loss recovery. **Two are not — and the first of
those two is corrected below.**

### 5.1 The Zoom-source video ceiling and the 1080P cap — CORRECTED: Mac is fenced BELOW parity, not over budget

**CLOSED on this branch (commits d34c2180, deb2689e).** The under-parity gap
this section documents — no 1080P on Mac at all — was real as of this audit
(2026-10-09) and is closed by Task 2 (budget-ordered spine subscriptions,
d34c2180) and Task 3 (the 1080P kind flip, deb2689e); see §7. The analysis
below is kept as it stood at audit time, in past tense where it describes
what WAS true before those commits.

The 2026-09-27 audit read this as "`mac-shell` has no such ceiling... A Mac
operator can currently exceed it with no guard" and filed it as a VERIFIED GAP
in the over-budget direction. **That direction is wrong.** Re-verified
2026-10-09:

- The video-subscription ceiling on Windows evolved **6 → 8 → 10**
  (`native-shell/CoreVideoPro.MediaCore/Services/ZoomMediaSpinePayloadBuilder.cs:19`
  — `DefaultMaxVideoSubscriptions = 10`). The header comment records why: at 6
  and 8, the 7th/8th camera-on participants silently got NO raw video
  subscription at all — frozen/placeholder tiles with no error anywhere (live
  meeting, 2026-08-09: seven cameras on, Susan Cho never subscribed). 10 is the
  number that stopped that failure mode.
- Separately, there is a **core-side 1080P concurrency cap of 8 cameras**
  (`native/src/modules/ZoomSubscriptionResolutionPolicy.h:94` —
  `kMaxConcurrentFullResolutionCameras = 8`, soak-proven 2026-09-13; granted in
  payload order, i.e. budget order, per spine payload). This lives in `native/`
  and already reaches Mac mechanically — the core doesn't care which shell sent
  the payload.
- But the core **deliberately fenced the Mac shell out of that 1080P tier, as
  of 2026-10-09.** `wantsFullResolution` returns true only for `kind ==
  "participant-video"` (`ZoomSubscriptionResolutionPolicy.h:71-72`), and the
  header said verbatim, **as of 2026-10-09, since rewritten by deb2689e**:
  *"the macOS shell sends kind 'video' with purpose 'program' for every
  assigned guest and must not be moved to N x 1080P."* Mac sent kind
  `"video"`, not `"participant-video"` — so it never qualified, and every Mac
  camera subscription sat at 720P regardless of the 8-camera cap.

**So the correct framing flipped the 2026-09-27 audit's direction entirely:
the gap was under-parity (no 1080P on Mac at all), not over-budget (a Mac
operator exceeding a bandwidth rule).** There was no missing guard to add —
there was a missing capability to grant, deliberately withheld pending the
budget machinery described below (and since granted — see the CLOSED banner
above).

Two more things the old audit missed because it only looked for a ceiling,
not for how the ceiling is spent:

- **The real engine path has no camera-on check.** In
  `native/src/modules/ZoomEngineRuntime.cpp:435-470`, `Budget::resolve` (here,
  `fullResolution.resolve(kind, purpose)` at line 469) is called for every
  non-audio subscription with no `videoOn`/`hasVideo` check anywhere in that
  loop — a camera-off `participant-video` subscription burns a 1080P grant
  exactly like a camera-on one would. The camera-on filter is therefore the
  **shell's** job; Windows already does it in `ZoomSourceSetPolicy.Resolve`
  (Program routes → Program Tiles → Preview routes → Preview Tiles →
  multiview slots in slot order → ISO-armed → sticky Tiles audio; camera-off
  sources keep audio but never spend video budget — only video is capped).
  Mac's `pushSpine` (`mac-shell/AppModel.swift:1294-1360`), until commit
  d34c2180, subscribed `assignedIds`, a **Set** — nondeterministic order, no
  cap, no camera-on filter, all purpose `"program"`. The 10-slot patch bay
  bounded the count at 10 only by coincidence, not by policy.
- **A `hasVideo` flip did not re-push the spine, until commit d34c2180.** The
  roster-apply path (`AppModel.swift:846-874`) called `recomputeFromSlots()`
  only when auto-assign placed someone. Harmless at the time, because nothing
  filtered on camera-on yet — but it would have become the mirror of the
  Windows 2026-08-09 frozen-tile defect the moment a camera-on filter shipped
  without also wiring this re-sync trigger. (`ZoomSourceBudget` plus its
  `pushSpine` wiring closed both at once.)

This is why Task 2 (budget-ordered, camera-on-filtered, capped spine
subscriptions, SHIPPED d34c2180) and Task 3 (the 1080P kind flip, SHIPPED
deb2689e, held separately for live acceptance — see §7) were split — the
machinery and the capability grant were deliberately decoupled so a reviewer
could approve the former without committing to the latter sight-unseen.

### 5.2 Recording folder resolution — CLOSED, non-gap

The 2026-09-27 audit left this open: *"Whether `mac-shell` resolves its
recording path the same way [as the Windows T2.8 bug class] was not checked."*
Checked 2026-10-09:

Mac's recording folder is computed **absolutely, at send time**, from
`moviesDirectory` — not persisted, not relative:

```swift
// mac-shell/Sources/CoreVideoProShell/AppModel.swift:2334
let folder = (NSSearchPathForDirectoriesInDomains(
    .moviesDirectory, .userDomainMask, true).first ?? NSTemporaryDirectory())
    + "/CoreVideoPro"
```

and the same computation is what `SettingsPane` displays to the operator
(`mac-shell/Sources/CoreVideoProShell/SettingsPane.swift:12-14`,
`var recordingFolder: String`). Nothing is stored in prefs and resolved later
against a possibly-different working directory, so the Windows T2.8 bug class
(a persisted *relative* preference resolved against the core's current
working directory, which could have changed) **cannot occur on Mac** — there
is no persisted value and no relative path anywhere in this path.

**§5.2 closes as non-gap.** No task in this plan touches it.

### 5.3 T3.5 (Tiles colour pickers) — reclassified N/A-until-Tiles

§4 lists Tiles colour pickers (background, border, glow; T3.5 / #476) as a
Windows-only feature. It is Windows UI sitting over a Windows-only surface:
Mac has no dedicated Tiles wall surface to put colour pickers on. The
`mac-shell` "tiles" references that do exist (`multiviewTiles`,
`applyMultiviewTiles`, the multiview grid rendering in `AppModel.swift` and
`ShellApp.swift`) are the multiview wall's grid cells — naming only, not a
Tiles bus with its own chrome controls the way Windows has one.

**Reclassified: N/A-until-Tiles, not a gap.** If and when Mac grows a Tiles
wall surface, the colour-picker parity question becomes live again; until
then there is nothing to port it onto.

## 6. How much of this is verified, and how much inferred

Honesty about method, because the last several plans in this repo were
written against assumed shapes that turned out wrong:

- **Verified directly:** the CI job scopes; that `mac-shell` builds; the
  OHG absence; the three-way ceiling history (§5.1 — file:line read directly,
  both in `native-shell` and `native/`); the recording-folder resolution
  (§5.2 — file:line read directly in both `AppModel.swift` and
  `SettingsPane.swift`); the absence of a Tiles wall surface on Mac (§5.3);
  the per-commit tree classification for the 2026-09-05 → 09-27 window (via
  `--name-only`, after `--stat`'s path truncation produced a wrong first
  cut); the §8 window commit counts and the named PR numbers (verified by the
  controller, 2026-10-09, against `origin/main @ 47feb000`).
- **Verified, then closed on this branch:** the dropout-policy absence (§4
  item 1 — closed by Task 4, commit bad303c2) and the 1080P kind fence (§5.1
  — closed by Task 3, commit deb2689e). Both were confirmed absent/fenced by
  direct file:line reads at audit time (2026-10-09), before this branch's
  tasks closed them; see the CLOSED banners at §4 item 1 and §5.1.
- **Inferred from commit subjects and touched paths:** which of the
  `native-shell`-only fixes in the 2026-09-05 → 09-27 window are WinUI
  plumbing versus operator-visible behaviour, and the same classification for
  the 15 Windows-shell-only fixes named in §8.
- **Not attempted:** any assessment of the 3 features' Mac cost beyond what
  Tasks 2-5 (§7) now scope directly; a Mac-side slate-name equivalent to
  Windows' `displayName` on source-policy commands — blocked on Metal slate
  text — the Metal compositor's failed slate is colour-only today
  (`TODO(4a-metal-text)` in `native/src/compositor/MetalCompositorAdapter.mm:1209`),
  so Mac has nowhere to draw a name; revisit when slate text lands.

## 7. This plan's task list

Supersedes the 2026-09-27 audit's "suggested order" (§7 there). The full plan
lives at `docs/superpowers/plans/2026-10-09-mac-parity-batch.md`; summary:

1. **Task 1 — this document.** Docs-only; corrects §5.1/§5.2 and unblocks the
   scoping below. (This commit.)
2. **Task 2 — `ZoomSourceBudget`: deterministic, capped, camera-on-filtered
   spine subscriptions. SHIPPED** commit d34c2180 (this branch; PR pending).
   Pure Swift policy type plus `AppModel.pushSpine`
   wiring. Deliberately wire-conservative: kind stays `"video"` and wire
   purpose stays `"program"` for every entry (purpose is part of the engine's
   subscription identity for kind `"video"`; emitting real purposes now would
   tear down warmed subscriptions on every bus move). What changes: subscription
   order becomes deterministic (budget order: Program → Preview → multiview
   slots → ISO-armed), camera-off participants stop holding video
   subscriptions, the count is capped at 10, and a `hasVideo` change re-pushes
   the spine. This lands the machinery the 1080P flip needs without granting
   1080P yet.
3. **Task 3 — the 1080P flip. SHIPPED** commit deb2689e (this branch; PR pending) — **LIVE ACCEPTANCE PENDING: owner meeting soak (Task 3 Step 6) has NOT run; the Metal path at 8×1080P is unproven on this rig; fallback is reverting the one-line kind flip.** Tracked in `docs/BACKLOG.md` under "Unranked — mac-parity-batch live acceptance (2026-10-09)" — no GitHub issue yet; one will be filed when this branch's PR goes up and the backlog row will carry its number.
   One wire change (`kind:
   "participant-video"`, real per-entry purpose) plus a comment-only update to
   `ZoomSubscriptionResolutionPolicy.h`. Deliberately separated from Task 2 so
   a reviewer can approve the budget machinery while holding the capability
   grant itself. **Gated behind a required live-acceptance step before it
   ships in a tagged beta** (owner meeting, ≥3 cameras: 1920-wide delivery
   confirmed, `fullResolutionDemoted` stays 0 at ≤8 cameras, a camera
   off→on toggle resumes under the real engine, and sustained render holds
   frame rate — the 8×1080P Metal decode path has not been soak-proven on
   this rig the way the Windows CPU/GPU path was on 2026-09-13). If the Metal
   path shows distress, the documented fallback is reverting this task's
   one-line kind flip, which restores the 720P fence; Task 2's budget
   machinery stays either way.
4. **Task 4 — per-source dropout policy: surface, persistence, wire. SHIPPED** commit bad303c2 (this branch; PR pending).
   Closes §4 item 1. The core half already reaches Mac (§4); this task adds the
   `SlotRow` menu (Hold last frame / Black), the `ShowInputSlot` field and
   `pushScenes` wire-up (ordered by sourceId ordinal, zoom-only, sent after
   `load-scene-graph` in the batch), and ShellPrefs persistence following the
   existing `chromaKeys` pattern.
5. **Task 5 — ISO-armed-with-capture-off is loud. SHIPPED** commit e28063dc (this branch; PR pending).
   Closes §4 item 2 (T3.7 mirror). A pure `IsoCapturePreflight.warning(...)` helper plus one call
   site in `toggleRecording()`: warns when ISOs are armed and capture is
   either explicitly off or the observed Zoom snapshot says inactive, but
   never warns on an *unobserved* state (no snapshot has ever reported) —
   warning there would fire on every pre-join recording start. Recording
   still starts; this only makes the failure mode loud instead of silent.
6. **Task 6 — close-out.** Marks §5.1/§4.1/T3.7 SHIPPED with PR numbers in this
   document, records Task 3's live-acceptance result (or its pending status),
   and confirms a full green gate run.

(T3.5 — Tiles colour pickers — stays N/A-until-Tiles per §5.3 and has no task
in this plan.)

## 8. The 2026-09-27 → 2026-10-09 window

Verified by the controller, 2026-10-09, against `origin/main`. 150 commits on
`main` in this window.

- **`mac-shell`: 2 commits**, both #823 (delivery diagnostics instrumentation),
  landing 2026-10-07. Nothing operator-visible changed in the Mac shell in
  these 13 days.
- **`native/`: 90 commits.** These reach Mac via the show-drill gate the same
  way the 2026-09-05 → 09-27 window's 237 did (§2) — proven continuously, not
  assumed.
- **`native-shell`: 39 commits, of which 15 touch only the Windows shell**
  (no `native/` or `mac-shell` paths). Most of those 15 are WinUI plumbing
  with no Mac analogue (same pattern as §5's classification of the prior
  window); the operator-visible ones, named so nobody has to re-derive them:
  - **#610** — stream-degradation surfacing to operators.
  - **#507** — transport-control stability as status changes.
  - **#733 / #746** — core-restart recovery and the Zoom rejoin it required
    after a core crash. Mac received its half of this already: the
    **#659 / #661 / #663** slices (versioned roster facts, audio-route
    revision intent, recovery barriers and bounded control pressure) touched
    `mac-shell` directly, landing the recovery-path work on both shells
    together rather than leaving Mac to catch up later.
  - **#538** — RTMP-ingest Sources UI (`6443c81f`, `8d137762`,
    `b4b6844a` — "RTMP ingest Sources editor and saved listener settings").

All **7 open feature PRs** at audit time (#837, #840, #842–#846) **touch zero
`mac-shell` files** — none of the in-flight Windows feature work (advanced
source grading, lower-third editor/casing, OHG-navigation opt-in, sources
guest-role/dropout UI relocation) creates new Mac-parity debt by landing.

*(Update 2026-10-10: that queue — #837–#849, ~60 commits — merged to main the
night after this audit. This branch was rebased over it with zero conflicts;
the merged work touched no `mac-shell` file and none of the core contracts
this branch's wire depends on (`set-source-policy`, `participant-video`
tiering, `subscribedVideoFeeds`), verified by diff at rebase time. The
Windows-only ledger above grew accordingly; the per-commit classification of
the new window is the next audit's job, not this one's.)*

**Net effect on this document:** nothing in this window changes §4's item
count, §5.1's correction, §5.2's closure, or §5.3's reclassification. The
window is further evidence that the divergence risk remains concentrated in
the behaviour-ruling class (§5), not in net-new Windows-only surface area.

OHG stays unported until it earns it (§3).
