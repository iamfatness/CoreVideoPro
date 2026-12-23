# Show Input capacity: 16 sources, 10 Zoom feeds

**Owner ruling, 2026-12-22** (issue [#1534](https://github.com/iamfatness/CoreVideoPro/issues/1534)):
Pro's own Zoom video goes from 8 feeds back up to **10**. In the owner's words: "10 is ok
even if they get dropped to a lower quality, having that flexibility could really help one
machine shows." Zoom may deliver some of the 10 below 1080p, and that is accepted. ISO
stays at 8 and Show Inputs stay at 16. This replaces the 2026-11-13 Zoom number below.

- The core's 1080P grant stays at 8 (`kMaxConcurrentFullResolutionCameras`). The first 8
  camera feeds in budget order (Program, then Preview, then the wall, then ISO) ask for
  1080P; the 9th and 10th ask for 720P. This is how the code worked before 2026-11-13.
- If Zoom refuses a subscription at the tier asked for, the engine retries it one tier
  lower, down to 360P, and logs `video_resolution_downgraded`. A feed is never dropped
  because of its tier. Only a refusal at every tier ends in `video_subscribe_failed_all`.
- With more than 8 camera-on feeds, a cue that re-ranks the budget moves one guest from
  1080P to 720P and another the other way (two re-subscribes, published as
  `zoomSubscriptionChurn.fullResolutionDemoted`). The last frame holds across it.

**Owner ruling, 2026-11-13** (issue #1041; asked when CoreVideo Edge made more
sources practical):

- Show Inputs and the multiviewer hold **16 sources** (they held 10).
- ~~Pro itself pulls at most 8 Zoom video feeds, all inside the 1080P grant.~~
  Replaced by the 2026-12-22 ruling above (10 feeds, 8 at 1080P). Before 2026-11-13
  it pulled 10 (8 at 1080P).
- The other slots take any source the operator routes, for example:
  - CoreVideo Edge feeds over NDI or SRT
  - a screen share
  - a webcam or capture card
  - a clip or a browser source

  Two Edge nodes can fill all 16 slots with no Pro Zoom feed at all.
- **ISO recording stays at 8** (`kIsoReaderCount`, consumer NVENC session limits).
  Edge records its own guests locally.

## Where each number lives

| Number | Owner | Value |
|---|---|---|
| Show Input slots | `ShowInputRosterService.MaxShowInputs` | 16 |
| Multiview source tiles | `ShowInputRosterService.MaxMultiviewBoxes`, `GpuTierPolicy.ProductTileCapacity`, `StudioViewModel.MaxMultiviewTileCount`, core `MediaCore::multiviewTileCount_` default, `configureMultiviewer` clamp | 16 |
| Zoom video subscriptions | `ZoomMediaSpinePayloadBuilder.DefaultMaxVideoSubscriptions` | 10 (2026-12-22; was 8) |
| 1080P camera grant | `ZoomSubscriptionResolutionPolicy` `kMaxConcurrentFullResolutionCameras` | 8 (unchanged; feeds 9-10 ask for 720P) |
| Zoom slots filled by roster auto-assign | `ShowInputRosterService.MaxAutoAssignedZoomSlots` | 10 (follows the video budget) |
| SRT / RTMP ingest listeners | `StudioViewModel.MaxSrtIngestSources` (ports 10000-10015), `RtmpIngestSourcesCoordinator.MaxSources` | 16 each |
| CPU-prepared sources active at once (NDI, SRT, RTMP, UVC, browser) | `CpuSourcePreparation::kMaxActive` | 24 |
| Shell-SHM captures (webcam, screen) | `ShmCapturePreparation::kMaxSources` (memory still bounded by `kBudgetBytes`, 512 MiB) | 24 |
| Sources-inspector thumbnail exports | `MediaCoreMonitors.cpp` `kMaxInspectorRows` | 16 |
| Multiview tile ceiling per GPU tier | `GpuTierPolicy.ForTier` (#439): under 8 GB or unknown 9, 8-16 GB 16, 16 GB+ 25 capped to 16 | unchanged |
| Per-guest ISO | `kIsoReaderCount`, `IsoSourceSelectionResolver.DefaultMaxIsoSources` | 8 (unchanged) |

**Mac shell (ported 2026-12):** 16 slots (`ShowInputAssignmentLaw.slotCount`, which
`AppModel.slots`, `SourceRowFactsProjection` and `SourceFactsStore` follow); auto-assign stops at
`ShowInputAssignmentLaw.maxAutoAssignedZoomSlots` = `ZoomSourceBudget.maxVideoSubscriptions` (10),
hand-placed Zoom slots count; multiview tile default 16; `ShellPrefs` v2 moves a saved tile count
of exactly 10 to 16 once (the Windows v18 rule). The Sources row thumbnails come from the core's
source sheet (`SourceSheetPlan.h`), now a 4x4 grid of 640x360 cells (2560x1440; it was 5x2,
3200x720); the shell reads the grid from the `sourceSheet` node, so an older 5x2 core simply has
no thumbnail past slot 10. The shared core numbers above apply to both.

## Behavior rules

- **Auto-assign stops at 10 Zoom slots.** A slot the operator filled with a
  Zoom guest by hand counts toward the 10, and the operator may always place a
  Zoom guest in any slot. A camera-on Zoom source past the video budget is
  never a silent frozen tile. Its tile reads "<name> · no video: subscription
  limit (10)", and a cued bus source is named on the PGM/PVW cell (see
  `gotchas.md`, the #478 entry).
- **Saved profiles.** Preferences v18 moves a saved multiview tile count of
  exactly 10 (the old maximum, "every input on the wall") to 16. Any other
  saved count is kept. Saved rosters load by slot number, so slots 11-16 start
  empty.
- **Wall geometry** (`CompositorLayout.h`). The pgmPvwTop/Large strip picks
  the 1-4 row count that gives the largest 16:9 tile, taking fewer rows on a
  tie. That gives the same wall as before through 12 sources, and three rows of
  1/6-width tiles at 13-16. The pgmPvwSide strip splits into two columns past
  8 sources.
- **Not changed:**
  - The director's panel threshold (2..10) is a separate setting.
  - The media decoder pool (`MediaTransports` `kMaxDecoders` 16) counts clips, not slots.

## Not yet qualified

#517 recorded that Program render hits the one-frame budget at 16 Zoom
participants with the 1080p wall. A 16-source workload (10 Zoom + 6 NDI or SRT
from Edge) needs its own render-budget and outputs-drill measurement before
anyone claims 16 sources on air. The website and release notes must not
advertise 16 until it passes.

10 Pro Zoom feeds (the 2026-12-22 ruling) are unit-tested only. The live check with 10
real camera-on guests (feeds delivered, which tiers Zoom granted, cue churn, engine CPU,
outputs drill) is [#1534](https://github.com/iamfatness/CoreVideoPro/issues/1534).
