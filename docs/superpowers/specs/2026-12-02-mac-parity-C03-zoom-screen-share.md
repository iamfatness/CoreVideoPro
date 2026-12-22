# C3 — Zoom screen share and route targets (design spec)

Cluster C3, inventory rows STU-25 and STU-24. Verified read-only on 2026-12-02 against `origin/main`
8c80791d (Mac, Windows 1.2) and `origin/feat/graphics-operate` 8a460dff (Windows 1.3). Nothing was built
or run. `W/` = `native-shell/CoreVideoPro.WinUI/`, `MC/` = `native-shell/CoreVideoPro.MediaCore/`,
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `N/` = `native/src/`, `E/` = `native/zoom-engine/`.

## 0. Two findings that change the inventory

**A. The inventory calls STU-25 a "shell-only gap". It is not.** By static reading, the shared core
cannot put a Zoom share on air on either platform:

- No shell requests a share. `MC/Services/ZoomMediaSpinePayloadBuilder.cs:328-377` emits only
  `meeting-audio`, `participant-video` and `participant-audio`. `ZoomSourceSetPolicy.cs` has no share
  tier. Identical on the 1.3 branch (no diff in these files).
- A screen-share route goes to the core with no participant. `W/Services/SceneRoutingService.cs:401-412`
  nulls `ParticipantId`; `W/ViewModels/StudioViewModel.cs:9430-9441` sends it as is.
- The core binds nothing for it. `N/core/RouteSourcePolicy.h:27-47` sets kind `screen-share` but only
  fills a source id when a participant id arrives. An unbound route renders blank (#480).
- `set-screen-share-source` only stores a string that is echoed in the snapshot
  (`N/core/MediaCore.cpp:838-840`, `:820`). No render code reads it.
- If a share were subscribed, its frames would land in the sharer's camera slot:
  `latestDecodedFrames_[frame.participantId]` (`N/modules/ZoomEngineRuntime.cpp:1980`), one slot per
  participant, so share and camera would interleave.

What Windows can do today is show a **local** screen-capture input in a screen-share layer before a
meeting is joined (`W/Services/ShowInputRosterService.cs:561-599`). Whether a Zoom share reaches Program
on Windows needs a live check (decision 1). Either way the fix is in shared code and serves both platforms.

**B. "Zoom spotlight" does not exist on Windows.** Neither engine consumes Zoom's spotlight list (no-op
callbacks at `E/engine/main.cpp:584` and `E/engine/main-macos.mm:758`). The core rejects mode `spotlight`
with a warning and treats it as `fixed` (`N/core/MediaCore.cpp:2366-2368`). Windows "Spotlight" pins a
layer to the Nth roster member (`SceneRoutingService.cs:385-398`) and is absent from the Add source
picker (`:29-60`). See decision 2.

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today |
|---|---|---|---|
| STU-25 | Put a guest's Zoom screen share on air | Route mode `screen-share` (`SceneRoutingService.cs:16`, `:47`); core path incomplete (finding A) | Engine can subscribe a share (`main-macos.mm:2715` `share_subscribe`, frames keyed by the sharer `:1562-1564`). Shell sends no share route, no subscription, no `set-screen-share-source` |
| STU-24a | Point a layer at the screen share | Add source "Screen Share"; layer picker "Automatic - Screen Share" (`W/ViewModels/SceneCanvasLayerViewModel.cs:662`) | Layer menu offers Active speaker and inputs only (`M/SceneCanvas.swift:274-289`; `M/StudioSceneEditing.swift:95-96`, `:281-283`) |
| STU-24b | Point a layer at a production role | `role:<id>` options (`W/Services/ProductionRoleService.cs:17-28`); the shell resolves the holder at sync time (`StudioViewModel.cs:14043-14057`); saved as `ProductionRoleId` (`W/Services/ScenePersistenceService.cs:66`) | Roles exist and are assignable (`M/SourcePolicies.swift:44-75`, `M/SourceInspector.swift:205-208`) and ride the participant wire (`M/AppModel.swift:3340`). No layer can target one |
| STU-24c | Point a layer at Zoom spotlight | Roster-index pin, not Zoom spotlight (finding B) | Absent |
| (in STU-24) | See that a targeted source is missing | `GetRouteWarnings` (`SceneRoutingService.cs:260-345`) | No equivalent for share or role |

## 2. Operator jobs

1. A guest starts sharing slides mid-show; the operator gets guest plus slides on air in one cue and one Take.
2. The operator builds "Host + Slides" before the show and it works with whoever shares.
3. A weekly show reuses a "Host + Reader" scene; the operator assigns today's roles and the scene follows.
4. The share ends or the role holder drops; the operator sees it before or as it airs and is never shown a wrong guest.

## 3. macOS constraints and opportunities

- **No new permission.** A Zoom share is raw data from the Meeting SDK, not a capture of this Mac's
  screen. Screen Recording (TCC) is not involved.
- **One share renderer.** The Mac SDK exposes one renderer for the currently viewable share
  (`main-macos.mm:1482-1499`). One share at a time; the first sharer wins, as Windows does
  (`MC/Services/MediaCoreCommandBuilder.cs:413-415`).
- **Odd sizes and 4K.** Shared windows are routinely odd-sized on macOS (1728x1117 observed); the engine
  crops to even (`main-macos.mm:1094-1097`). Share memory is allocated once at 4K capacity (CLAUDE.md,
  "SHM regions cannot grow"). Share content is not 16:9, so a share layer must default to **fit**.
- **Resolution budget.** Share is always requested at 1080p and bypasses the 8-camera cap
  (`N/modules/ZoomSubscriptionResolutionPolicy.h:115-128`). A full wall plus a share is one stream more
  than was soaked on Windows.
- **Metal.** The Metal compositor already treats `screen-share` as a subject kind
  (`N/compositor/MetalCompositorAdapter.mm:1945-1950`). No new shader is expected (not verified by running).
- **HIG.** The Mac layer model has no "mode"; a layer shows a thing. One sectioned source menu fits a
  Mac better than Windows' mode-plus-picker pair.

## 4. Proposed Mac workflow

**Where it lives.** Three existing places, no new screen.

*Scenes tab, layer source menu* (`SceneCanvas.swift`) and *Add overlay > Live sources*
(`StudioSceneEditing.swift`):

```
 Layer 2  [ Screen share · Jordan        v ]
          --------------------------------
          Follow
            Active speaker
            Screen share
          Roles
            Host          · Dana
            Reader        · not assigned
            ... (8 roles)
          Show inputs
            Input 1 · Dana
            Input 2 · Jordan
```

The menu label always shows what the layer resolves to now: `Screen share · Jordan`,
`Screen share · nobody sharing`, `Host · Dana`, `Host · not assigned`. Choosing Screen share sets the
layer's fit to **fit**. A missing target also puts a warning triangle on the layer row.

*Studio, readiness strip.* When a roster member starts sharing, the strip shows:

```
 [^] Jordan is sharing      [ Cue Speaker + Slides ]
```

The button cues the first scene that has a screen-share layer into **Preview**. It never Takes. With no
such scene it reads `Add a screen share layer in Scenes`. The Mac `speaker-slides` starter becomes a
real two-layer scene (speaker inset, share full-frame); today it is an alias of `pip`
(`AppModel.swift:4508`).

*Sources inspector.* Role assignment stays where it is. The role row gains a "Used by: Host + Reader"
line listing the scenes that target it.

**Live steps.** Guest shares, the strip lights, the operator clicks Cue (or picks the scene as usual),
checks the share in Preview, then Takes. The share is subscribed as soon as a Preview or Program scene
needs it, so Preview shows real pixels before the Take.

**Keyboard and pointer.** Menus are standard pop-up menus with full keyboard access. The strip button
is reachable by Tab and is offered as a Scene menu-bar item, "Cue Screen Share Scene". No default
shortcut is assigned here; C18 owns the key map.

**Errors.**

- Nobody sharing: the layer renders empty (transparent), the scene's background shows through.
- Share stops on air: see decision 3.
- Raw share disabled in the SDK: the core's existing text is surfaced, "screen-share callbacks are not
  enabled in the Zoom SDK helper." (`MediaCore.cpp:453-454`).
- Role not held, or holder left: the layer renders empty, like a fixed route to an absent guest.

**Different from Windows, and why.** No Mode dropdown and no "None" mode (the Mac deletes a layer
instead). No "Spotlight" entry (decision 2). The sharing prompt in the strip is new: Windows shows only
an "Active/Off" label (`StudioViewModel.cs:1274`), and a Mac operator on one display benefits from a
one-click cue that still leaves the Take to them.

## 5. Behaviour that must be identical to Windows

- Route wire: `mode: "screen-share"`, `audioRole: "audience"`, no `participantId` from the shell
  (`SceneRoutingService.cs:401-412`). Role routes go out as `mode: "fixed"` with the holder's id, or no id.
- Role ids and labels verbatim (`ProductionRoleService.cs:17-28`); one holder per role; roles are
  per session and not saved (already matched, `SourcePolicies.swift:44-75`).
- First sharer wins. Share subscription identity `screen-share-<pid>-share`
  (`ZoomEngineRuntime.cpp:522-523`).
- Take, cue, hide and show semantics are unchanged. A share layer is an ordinary route layer: no border
  on Program, blank when unbound.
- Warning text: "Slot N screen share is unavailable." (`SceneRoutingService.cs:314-318`).
- Lower thirds and graphics automation already key on kind `screen-share`
  (`N/graphics/GraphicsAutomation.cpp:116`, `M/ProgramLowerThird.swift:42`); their behaviour follows
  from the layer kind and must not be special-cased on the Mac.
- Remote control: Windows has no action or feedback for share or role targeting. `scene.route.set` maps
  a route to a slot or null only (`M/ControlSurface+Scenes.swift:1-5`). Nothing to add; nothing may differ.
- Show files: a saved role layer stores the role id, a share layer stores the follow kind. Cross-platform
  import is C12's job; this spec only fixes the field meanings so C12 can map them to Windows'
  `Mode` and `ProductionRoleId`.

## 6. What must be built, by layer

**Shared core (affects Windows; needs the Windows test suite and a Windows live check).**

- `ZoomEngineRuntime`: keep share frames apart from camera frames. Publish them under a distinct frame
  key (proposed `share:<pid>`) instead of the sharer's camera slot (`ZoomEngineRuntime.cpp:1980`, `:1590`).
- `RouteSourcePolicy.h`: a `screen-share` route with no participant binds to the engine's current
  sharer (`ZoomEngineState.cpp:128`, `screenShareParticipantId_`), frame-validated, the same shape as
  the directed-speaker binding. No sharer or no frame binds nothing.
- `MediaCore`: pass the current sharer into the plan build; keep `set-screen-share-source` as the
  shell's hint for the no-engine case. Add the share to the take record's source list.
- Windows shell (`ZoomMediaSpinePayloadBuilder`, `ZoomSourceSetPolicy`) needs the same subscription
  tier to benefit. That is Windows work and is out of this Mac plan, but the core change must not
  alter Windows behaviour until Windows opts in.

**Metal.** None expected. Confirm a `screen-share` layer with a 4K or odd-aspect frame fits correctly.

**Mac Zoom engine.** None expected; `share_subscribe` and the share frame path exist. Live test only.

**Mac shell.**

- `SceneLayer` (`AppModel.swift:117-128`): replace "nil slot means active speaker" with an explicit
  target: slot, active speaker, screen share, role. Persistence (`AppModel.swift:4047-4049`) gains
  optional fields; an absent field still means active speaker, so old files load unchanged.
- Route build (`AppModel.swift:3678-3705`): emit the share route; resolve a role to its holder.
- `ZoomSourceBudget.swift` and `spineSubscriptionPayloads` (`AppModel.swift:3497-3528`): add one
  `screen-share` subscription for the current sharer when a Program or Preview route needs it,
  Program purpose first. A role-resolved guest enters the budget as a fixed route.
- Send `set-screen-share-source` on the sync, as Windows does (`MediaCoreCommandBuilder.cs:50`).
- UI: the source menu, layer warnings, the readiness-strip prompt, the real `speaker-slides` starter.

**Packaging, remote control, contracts.** None. The fake engine ignores `screenshare` subscribes
(`E/fake/fake-engine.cpp:18`); teaching it to emit a synthetic share is test infrastructure and is needed.

## 7. How it is verified

- **Core, pixels.** New native tests: a share and a camera from the same participant stay in separate
  slots; a `screen-share` route draws the share's pixels and not the camera's (distinct fills, read back
  from the composed frame); with no sharer the layer is empty and the plan is still non-empty; a role
  route to an absent holder is empty. Run on Metal and on the Windows D3D11 suite.
- **Shell.** Tests for the route wire, the subscription payload (present only when routed and someone
  shares; Program before Preview), role resolution, and persistence round-trip including an old file.
- **Headless.** Fake engine with a synthetic share: cue, Take, record Program, judge mean luma and a
  colour probe of the share region in the file.
- **Live, required.** A real meeting with a second account sharing: a window with odd dimensions, a full
  screen, a 4K display; start and stop while on Program; change sharer; run with 8 cameras at 1080p plus
  the share and check per-frame delivery (no underruns), subscription churn flat across the cue and
  Take, and the take record's verdict.
- **Not provable without hardware:** 4K share cost on the smallest supported Apple Silicon chip.

## 8. Size, dependencies, order

**M-L** (the inventory said M). The Mac shell work is M. The shared-core share path adds a core change
with Windows regression risk and a live session, which the inventory did not count.

Order: (1) core share keying and binding with tests, (2) fake-engine share, (3) Mac shell model, wire
and budget, (4) UI, (5) live session. Role-targeted layers are independent of the core change and can
ship first.

Waits for: nothing hard. C2 (16 slots) touches the same slot menus; land after it or rebase.
Unblocks: C6 presets (a real Speaker + Slides starter), C12 scene mapping, and the screen-share
suppression rule in graphics automation (C8), which only fires once share layers render.

## 9. Decisions for the owner

1. **Is Zoom share on air working on Windows today?** Options: (a) test it live on Windows before
   planning; (b) plan the shared-core fix regardless. Recommend (b) and run (a) in parallel: the Mac
   needs the core path either way, and the test tells us whether Windows also needs its shell tier.
2. **Spotlight.** Options: (a) port Windows' roster-index pin; (b) build real "follow Zoom spotlight"
   in both engines and the core; (c) record it as not applicable. Recommend (c) now, with (b) as a
   backlog item: the Windows feature is not Zoom spotlight, the core rejects the mode, and a fixed input
   already covers pinning a guest.
3. **Share stops while on Program.** Options: (a) layer goes empty at once; (b) hold the last frame
   until the operator cuts; (c) hold across a stall, go empty when Zoom reports the share ended.
   Recommend (c): a stalled share should not flash, and stale slides after the presenter stopped are a
   false picture.
4. **Sharing prompt in the Studio strip.** Options: (a) cue-to-Preview button; (b) status text only, as
   Windows; (c) auto-cue. Recommend (a).
5. **Share audio.** Windows marks the share route's audio role "audience" and the Mac has a "Screen
   Share" routing row (`AppModel.swift:4604`), but no computer-audio path for a share was found.
   Options: (a) out of scope here, tracked under audio; (b) include. Recommend (a).
   **Update 2026-12-16 (#1460, PR #1462):** both engines' share-audio callbacks were empty stubs. Share
   audio is now subscribed as `screen-share-audio` whenever anyone shares and plays through an
   always-present "Zoom screen share" A1 strip (`zoom-share-audio`), on Windows and Mac; a "Zoom screen
   share" Show Input was added too. See `docs/reference/source-bus.md`.

## 10. Not verified

- Whether a Zoom share reaches Program on Windows 1.2 or 1.3 in practice. Finding A is from reading
  code; nothing was run, and an indirect path may have been missed.
- That the Mac engine's share frames reach the core end to end in a live meeting.
- Metal rendering of a `screen-share` layer with 4K or odd-aspect frames.
- Whether shared computer audio is delivered by either engine.
- Cost of a 4K share alongside 8 cameras at 1080p60 on any Apple Silicon chip.
- `docs/design-handoff-macos.md` was not read; of the design references only `p1-scenes-canvas.png`
  was viewed.
- How Windows 1.3's Studio rail presents share or role targets beyond the shared service files, which
  are unchanged from 1.2.
