# Native graphics templates and instances

Implementation reference for the first native consumer in #926. This is a
technical slice of the approved [Volt specification](volt-graphics-spec.md),
not acceptance of the complete product milestone. Work order remains in
`../BACKLOG.md`.

## Authority and command path

`graphics/GraphicsInstances` owns accepted revisions under the core control
owner. `MediaCore` delegates commands, appends immutable render-plan values and
feeds back native preparation/draw facts. It copies the published immutable JSON
lease into `CoreStateCapture`; it does not assemble a graphics tree for every
snapshot under the core mutex.

The base native commands are: `graphics-instance-create`, `graphics-instance-update`,
`graphics-instance-cue`, `graphics-instance-trigger`, `graphics-instance-remove`
`graphics-program-clear`, `graphics-template-install`, `graphics-template-list` and
`graphics-template-remove`. They work as JSON-line requests or entries in the
existing `media-core-sync` batch. The shell registers the corresponding dotted
HTTP/OSC actions with one required string argument, `request`, containing the
JSON request object. `GraphicsCommandGateway` validates bounded shape, epoch,
styles and fields, limits concurrent sends and checks the native result's
request ID. It refuses an older/unavailable backend without launching it.
The development workspace uses this same boundary; it does not maintain a second
on-air state machine.

Each command carries a `graphics` object with `schemaVersion:1`, `requestId`,
`clientId` and the exact `coreEpoch` observed at `snapshot.graphics.coreEpoch`.
IDs use lowercase letters/digits/hyphens with a leading letter, at most 64 bytes.
A request ID cannot be reused with different content. The last 256 operation
results are replay-protected per client for five minutes (expired entries retire on the next admission). Read the matching `clientId/requestId` in `operations`, with `lastResult` retained for older consumers;
the existing envelope/batch acknowledgement does not establish resource readiness
or display delivery.

Create requires `instanceId`, `templateId`, an installed integer `templateVersion`, `scope` and,
for scene scope, `sceneId`. The three compatibility lower thirds are compact-solid,
minimal-accent and broadcast, all pinned at version 1. They retain `name`
and `title`; empty secondary text remains explicitly empty. Style is a validated
partial patch of the existing `LowerThirdAppearance` contract. Unsupported
request/style/field keys fail rather than becoming ignored controls.

The additional Corporate lower third uses the declarative loader, ordered native
rect/text/group layout, typed fields, declared brand tokens, flow collapse,
clipping, gradients and DirectWrite shaping. `graphics-template-install` takes a
UTF-8 JSON manifest string of at most 256 KiB. A bounded persistent worker parses,
validates, hashes and publishes definitions. Admission reports queued; inspect
`templateInstalls` for installed/failed completion. It never changes an instance.
Instead of a manifest it can take `packRoot`, a graphics style pack folder: one job that lints the
pack and installs every template it lists, all or none (`docs/reference/graphics-packs.md`).
Same ID/version with different content is refused. At most two imports are pending,
16 immutable declarative versions and 256 KiB canonical document bytes are retained;
the 16-entry result history is bounded. Catalog publication is an immutable lease.
`graphics-template-remove {templateId, templateVersion}` frees an imported version's
slot and document bytes (`template-removed`). It refuses built-ins (`template-built-in`),
a version any instance's draft, cue or Program revision uses as its definition or image
reference (`template-in-use`, decided by the instance owner first) and unknown versions
(`template-not-found`); `template-library-busy` is retryable. Verified encoded assets stay
in the content-addressed pool.
The catalog includes the exact definition and canonical SHA-256 for lossless
save/export; shell reconstruction of omitted defaults is not authoritative. Each
declarative catalog row IS the exact document plus only the core's own keys
(`runtime`, `thumbnail`, `packageRoot`, `pack`, `builtIn`, `tileName`,
`manifestHash`), sent once; there is no separate `definition` copy (P4 final review
I3 halved every graphics reply). The shells rebuild the exact document by dropping
exactly those keys (`NativeGraphicsTemplateCatalogConverter.CoreKeys`, Mac
`GraphicsState.coreCatalogKeys`); a template document may not carry them, and
`GraphicsTemplateRegistry.CatalogRowIsTheDocumentPlusOnlyTheCoresKeys` pins the
set. A `definition` field, when an older core sends one, still wins.

**The catalog by revision (finish task F.0).** Every snapshot names
`graphics.templatesRevision`, which moves whenever a catalog row is added,
changed (document, library thumbnail, pack, package root) or removed, and only
then (a row-thumbnail or install-progress publish leaves it alone;
`GraphicsTemplateRegistry::publishLocked` compares each rebuilt row with the last
published one and keeps unchanged leases). A client that sends
`{"type":"handshake","graphicsCatalog":"fetch"}` (the WinUI shell's explicit
handshake, which in the app today is not sent: the supervisor adopts the core's
bootstrap line, see `graphics-playout.md` F.0; the reply
echoes `graphicsCatalog: "fetch"`) gets `graphics.templatesByFetch: true` and,
in `templates`, one summary row per template instead of the full row:
`{templateId, templateVersion, revision, tileName?, plateAdmissionBytes?}` (plus `builtIn: false` only on another version of a pack template's id; a row `templatePacks` lists is built in), where `revision`
is the catalog revision at which that row last changed. WinUI also sends
`graphicsCatalogDefaultVersion: N`, the version it reads when a summary row
leaves `templateVersion` out. The core honours N = 1 (the original convention)
or N = 2 (`kGraphicsCatalogDefaultVersions`); it echoes the N it honours and
omits `templateVersion` on summary rows at version N, and an unknown N gets no
echo and every version spelled out. WinUI sends 2 since the built-in packs moved
to version 2 (#1420 Task 12: 111 pack rows at version 2 would otherwise add
about 2 KB to every reply; `NativeGraphicsTemplateCatalogConverter.CatalogDefaultVersion`).
Other versions, full rows and fetch keys always carry their explicit versions. The opt-in is per core
process and sticky. A client that does not opt in (the Mac shell, QA tools, the
native tests) keeps the full rows exactly as before. The full rows come from the
top-level request `graphics-template-catalog-fetch {templates: [1..8
{templateId, templateVersion}]}`, answered by the RPC loop without coreMutex and
without a response-assembly slot (`MediaCore::graphicsTemplateCatalogUnlocked`
reads the registry's published lease, an atomic load; the reply is serialized
with no lock held): `{type, templatesRevision, templates: [{templateId,
templateVersion, revision, row}], missing: [{templateId, templateVersion}]}`;
`row` is byte-for-byte the full catalog row. Anything else (malformed, more than
8, an empty or over-long id, a version that is not a whole number of 1 or more)
is `invalid-template-catalog-fetch`. The engine host treats it as an
observation. Measured with the shipped 73-row catalog (native benches
`CatalogSnapshotBench` and `GraphicsTemplateCatalogFetch.SummarySnapshotBench`):
the catalog's share of every opted-in reply fell from 184,110 bytes and ~2.4 ms
of stringify to 6,673 bytes and ~0.07 ms; one full page of 8 pack rows
serializes to 18,689 bytes in ~0.22 ms, once per changed row.

`graphics.template.install` also accepts a local `packagePath` ZIP/`.cvgraphics`
archive through the shell/API gateway. A separate bounded input worker validates
32 MiB compressed, 128 MiB expanded and 128 files, unique paths, declared inert
PNG/JPEG members, hashes and metadata. It refuses traversal, case aliases, links,
special files, nested archives and executable/undeclared members. Archive validation
cannot hold the short native command gate: manual Hide/Clear remain available.
The native worker independently validates the manifest, package root, local file
paths, hashes and bounded image headers before installing a version. Raw native
clients can supply `manifest` plus `packageRoot` instead of an archive.

Images use `asset` IDs or typed image-field references, contain/cover alignment,
clipping and premultiplied transparency. Actual package files have the exact path
`assets/<lowercase-sha256>.png|jpg|jpeg`. No ID is interpreted as a file/URL.
The native owner retains verified immutable encoded bytes; later file changes
cannot change an accepted graphic. Identical asset hashes share bytes across
versions. The encoded pool is bounded at 128 MiB, with at most one 128 MiB package
read in progress per registry; it is separate from the decoded pixel budget.
Published `encodedTemplateAssetBytes/Limit` describe that pool. The inert disk
cache admits at most 512 MiB / 2,048 files and refuses when full rather than
deleting pinned assets. Explicit re-import can repair future instances without
mutating accepted Program/Cue revisions.

Native WIC header/decode/raster work runs on the preparation owner. New image
decoding reserves a decoder/conversion/destination allowance of 12 bytes per
source pixel in the shared CPU budget before full pixel conversion; source
headers are limited to 4,096 per edge / 16 megapixels. CPU owners release before
their admission charge. Driver/library overhead is not measured by this model.
An independent source fixture proves opaque red and half-alpha green over blue
Program pixels, including unchanged accepted output after the package file is
replaced. JPEG header and WIC paths are implemented; that pixel trial qualifies
PNG, not every JPEG/ICC/profile combination or output backend.

Missing required images block readiness. Optional omissions require both an
optional asset declaration and an image node's explicit `missing:"hide"` policy;
the resulting warning remains visible. Numeric field references drive geometry,
opacity and typography in reference units. Boolean `visible` references remove
the hidden node from layout while still validating its schema. Required fields
with no native layer consumer are refused. The editor uses image choices,
color/alpha pickers and declared choices; it does not enable an unused field or
unconsumed brand/style control. Incomplete private fields do not repeatedly submit
invalid preview requests.

Declarative fields follow advertised types/ranges/choices. The style boundary
accepts only consumed placement/color/font values; compatibility-only width,
typography-size, padding and legacy logo-scale/visibility style values are not forwarded to these templates. Declared logo slots use the separate verified image reference described below.
The brand adapter supplies the declared color and font vocabulary. A field patch
has at most 32 values, 4,096 UTF-8 bytes per string and a 32 KiB aggregate bound;
the transport also bounds the complete non-import request. Required blank fields
can remain private but cannot be cued or shown.

## Private workspace and durable documents

`GraphicsWorkspaceSession` owns private editing, Original/Edited comparison,
bounded gesture undo and explicit Cue/Show/Hide/Update/Clear intents. Metadata
refresh cannot replace a local edit. Show explicitly targets the accepted Cue;
an on-air update uses the current optimistic draft revision. A core epoch change
clears selection rather than replaying an old reveal. The WinUI workspace adds
searchable template/cue lists and adaptive typed fields, shared slider/exact entry,
color pickers and placement controls. Existing lower-third, caption, brand and
browser controls remain available in a named section. The private layer editor supports selection, move/resize/nudge, grouping/order,
visibility/locks, text/font/fill/gradient and verified package image references.
Native resolved layout boxes drive hit-testing; the shell never reflows text or
renders the actual graphic. Whole-graphic placement is separate from node edits.
Scratch changes compile on one latest-only worker without installing a template
or changing Cue/Program. Saving creates a new immutable version, adopted only by
explicit Cue/Update. Short/long/blank-secondary/Unicode probes replace private
text consumers only and cannot be committed as sample copy. The complete
milestone still requires remaining library, authority/migration and automation
integration plus output and operator acceptance.

`GraphicsWorkspaceLibrary` saves selected drafts/styles and exact template pins
through `GraphicsDocumentStore`, separately from production preferences. Saves are
atomic with backup, invalid-primary recovery, newer-schema read-only protection,
external-write conflicts and unknown metadata preservation. Neither load nor save
creates native instances or arms automation. Explicit Restore creates a new hidden
instance, refuses a mismatched template hash and requires explicit rebinding of a
saved source-bound cue. Loading a different native core never replays Show.
The development profile can set `COREVIDEO_GRAPHICS_DOCUMENT_PATH` and
`COREVIDEO_GRAPHICS_ASSET_ROOT`; the normal
location is `CoreVideoPro/graphics/default.json` under local application data.
Document schema 2 persists unfinished private scratch edits with the exact parent
pin, not runtime source generations or arming. Schema 1 loads in memory and is
upgraded only on explicit save, retaining its backup. Template style presets
persist non-content typed fields; applying a style validates the installed
contract and retains copy, intentional blanks, clock values and image choices.
New cues choose global or scene scope. Subject selection edits only the draft,
checks the live native source generation, and is undoable. Explicit source text
copy uses existing operator-name and secondary-line overrides. Legacy
authority/source-override migration remains incomplete.

The private canvas reuses the leased isolated native authoring monitor. Its
`set-grade-preview` demand carries `lowerThirdPreview.graphics` with installed
template identity, private fields, consumed style and animations; it uses no Cue
or Program slot. Validation resolves the installed immutable definition. Native
preparation failure remains explicit; a generated still is not marked as stalled
live video because its draft revision stays unchanged. Hidden Graphics pages
release monitor demand, and the legacy designer shares the one authoring slot.
Independent GPU samples verify native plate changes with unchanged Program pixels
and untouched instance/Cue state. This is not physical-display or output-continuity
evidence.

Create/Update accept optional `animations.layers` with values `own` (default) or
`whole`. `own` uses node `animations.in` and `animations.out` when the definition
has them. Each node can specify cut, fade, slide, rise, wipe, grow or pop with
a start delay and duration that finish within 3000 ms. `whole` uses the
instance's whole-graphic transition. The row's own Motion uses `whole`.

Create/Update also accept an optional `animations` object with `in` and/or `out`
definitions. Each definition accepts `type:none|fade|slide`,
`direction:left|right|up|down`, `durationMs:0..3000`, and
`easing:linear|ease-in|ease-out|ease-in-out`. An omitted phase retains its
previous definition; an omitted property within a supplied phase uses the V1
default (none/left/0/linear). The three compatibility templates default to cuts.
Definitions remain part of the private revision until explicitly adopted.

`animations.speed` (graphics styles slice 11, the Builder's motion speed) is an
optional number in 0.25..4, default 1. It plays the whole-graphic in/out
(`GraphicsTransition::scaled`) and layered motion (`GraphicsLayerClock`, which
reports elapsed in authored time) that many times as fast; loops keep wall-clock
time. The private preview's Play in / Play out scales its play clock the same
way (`GradePreviewDemand::playSpeed`). Speed is not part of the content hash (no
re-raster); a speed-only update is still a new revision. Snapshots report
`speed` in `animations`, `programAnimations` and `cueAnimations` only when it is
not 1, so every pre-speed observation is unchanged.

Update requires `expectedRevision` and an explicit `target:cue|program`. A cue
target edits the private revision; the separate Cue action accepts that exact
revision for Preview when preparation completes. Later private edits cannot
retarget a pending Cue or replace the accepted Cue. A failed replacement leaves
the prior Cue visible and exposes its warning independently of draft/Program.

Cue, direct Trigger and Remove require the private optimistic revision. Trigger
uses `action:show|hide|clear`. Show also accepts explicit `target:cue`; its
`expectedRevision` must name the accepted Cue, even if the private draft is newer.
That form refuses an absent/unprepared Cue and never airs private edits. A Show
without a target preserves the existing explicit private-revision API behavior.
Hide/Clear cannot carry a Cue target. Program Clear requires `channel:all` and
cancels pending reveals in this instance authority. The legacy overlay authority
has not yet migrated to these instances; complete-feature integration must
establish one authority before general operator use.

## Preparation and adoption

The instance limit is eight, with one private draft, one accepted Cue, one
pending Cue intent and one accepted Program revision each. Cue never changes
Program. Superseding a pending Cue requires another explicit Cue action. Show
waits for the complete prepared
revision. An explicit Program update keeps the previous valid revision until
replacement readiness; a failed replacement retains it. A newer cue edit
cancels an older pending Show instead of silently changing what that Show would
air. Hide/Clear cancel pending reveals. Same-value updates do not increment the
revision or replay the reveal. Revision numbers are not reused after removal.

Ready facts must carry the actual immutable prepared resource. Draft, accepted
Cue and Program revisions retain independent resource leases, so cache pressure or
an unsuccessful edit cannot evict the raster currently needed by Program.
Readiness without a resource fails and cancels pending reveals. Content keys
include a SHA-256 of the accepted content/style/binding (excluding animation),
the existing scale signature and the device identity. Internal resource handles
never cross the control API; snapshots expose backend, dimensions and content
key only. Frame metadata drops preparation leases after the state owner adopts
them, rather than retaining textures in downstream encoder queues.

The native timeline samples `steady_clock`, not render-call count or shell
timers. An interrupted transition starts from its sampled opacity/position;
For layered motion, Show during Out reverses Out and Hide during In reverses
In from the current elapsed position. The last layer determines when the
instance leaves Program.

Show during an exit reverses continuously and repeated Show cannot restart an
entrance. Updating on-air content preserves the running transition. Hide
retires the Program revision when its out transition finishes; Clear cuts on
the next composition boundary. Snapshot visibility distinguishes entering,
on-air, exiting and hidden; the independent draw observation is still required
before reporting a composed on-air graphic. These control/timeline tests do
not establish scheduled-output timing qualification.

The Program render plan carries private preparation candidates independently
from visible layers. D3D11 prepares DirectWrite/WIC/D2D software rasters on one
persistent worker, creates immutable textures through the free-threaded device,
and publishes immutable leases. The worker never borrows the compositor's
immediate context. The render caller only performs lookup or attempts bounded
queue admission; a busy owner does not make it wait.

The preparation cache reserves an estimated scratch/result allocation before
running work. Its 256 MiB accounting includes published and retired texture
leases plus queued/in-flight preparation reservations. It has 32 pending slots
and a 128-entry live/retiring limit (64 before P4); referenced results cannot disappear from
accounting through eviction. Lookup hits update eviction recency. Failed results
are sticky until content/device keys change. These are enforced allocation
model bounds, not measurements of driver overhead or fleet performance.
The count accommodates the 96 resident revisions of 32 instances (Program,
accepted Cue and a private draft or pending Cue each; `GraphicsResourceBudget`
holds 96 residents) plus bounded GPU retirement. At 64, 32 Program plus 32 Cue
resources pinned every entry and a private edit stayed "preparing" forever
(P4 Task 1). Entries are keyed by pixel size as well as content, so one
resident revision can hold more than one entry.

One D3D11 pass leases every image it reads (video sources, graphics and name
line rasters) until its GPU reads complete (`D3DVideoReadLeases`). That list
has no count limit since P4: the old 32-image limit silently dropped the top
graphics once a 16-up GPU wall plus 17 graphics passed it. Metal retains pass
textures through the command buffer and never had such a limit.

All D3D11 raster owners additionally share `GraphicsResourceBudget` in the
native process: 128 MiB modeled CPU pixel allocations, 256 MiB GPU textures,
and at most two concurrent pixel preparation producers. The worker reserves
capacity before allocating pixel storage. Image headers are probed once and
the same WIC frame is retained through conversion; its conversion/destination
pixel allowance is included. CPU scratch and the producer slot release at
preparation completion. The GPU charge stays with the texture until its final
cache/instance/read-completion lease releases. Device replacement therefore
does not erase charges for the old device. Temporary pressure refuses the job
without caching a permanent failure; permanently oversized assets fail with
an explicit reason. This model excludes decoder/library/driver overhead and
is not a claim about process working-set or VRAM telemetry.

`resourceBudgetAtStatePublication` reports that allocation model, limits,
high-water counters and refusals when graphics state publishes. It is explicitly
a publication-time sample, not live driver memory or deadline evidence. Queued
jobs have bounded metadata and each cache's conservative future-work reservation;
the shared pixel budget is acquired when a producer starts allocating pixels.

Each private cue uses one preparation slot. A newer admitted edit replaces
older queued edits for that slot; an already executing producer keeps its
reservation until completion but its superseded result is not published.
Other slots and the accepted Program revision are independent. An oversized
or otherwise refused request cannot cancel valid admitted work. Slot metadata
is bounded by queued/in-flight jobs rather than a growing revision history.
Shared content jobs remain valid while another slot needs them. Canceled
request metadata/device leases move to a bounded disposal queue (at most the
pending capacity) and are destroyed on the preparation owner; when that queue
is full, further replacements are refused until the owner drains it. Refusal
is observable backpressure, not successful admission. Tests retry transient
try-lock refusal before asserting an admitted job's completion.

Accepted Cue intents and private authoring edits use distinct bounded preparation
slots; editing privately cannot cancel the revision previously requested by Cue.
Program resource requests are admitted before private/Cue preparation requests
in each D3D composition pass. A changed source incarnation invalidates obsolete
accepted/pending Cue bindings as well as Program, without replaying a reveal.

The compositor retains raster results through its existing preallocated GPU
read-completion query leases. Empty passes poll retirement too, preventing Hide
from stranding a lease. Query exhaustion refuses a new graphics draw and reports
degradation. Waiting and shutdown joins are outside the render-call path.
Factory cleanup occurs on the preparation owner before its COM apartment exits.

## Evidence vocabulary and limits

Preparation states are unprepared/preparing/ready/failed. Program visibility is
logical native state and independent of preparation. Snapshots expose draft and
Program revisions, separate field/style values, warnings and the first native
`draw-submitted` frame. That observation proves a native draw submission only;
it is not a GPU-completion, camera-reader, decoded-stream or physical-display
continuity claim.

Cue observations include accepted/requested revision, pending status, preparation
and warning, accepted fields/style/animations/binding and its immutable resource
description. A late completion after a failed Cue is preparation only; another
Cue is required before replacing Preview. These facts remain independent of the
private authoring tap.

## Subject identity integration boundary

The existing Zoom ingest exposes two different lifetimes: `VideoFrame.sourceEpoch`
changes when width/height or stream incarnation changes, while
`ZoomEngineParticipant.sourceGeneration` identifies the roster incarnation and
survives a resolution-only change. `ZoomEngineRuntime::registerVideoStream`
and `ZoomEngineState`'s roster adoption are the authoritative producers.
A graphics binding must not treat a resolution upgrade as a different guest,
nor treat a reused numeric SDK participant ID as the same guest.

`GraphicsSourceCatalog` projects the authoritative Zoom roster and configured
video frames into a bounded catalog. Bindings carry `sourceId`, `instanceId`,
string `processEpoch` (core plus Zoom meeting/process epoch) and exact safe
integer `generation`. The catalog does not invent source availability or
subscription state, and does not create a second lifecycle registry. Create
and Update accept this complete `binding`, or explicit null to unbind; a naked
numeric/source ID is insufficient. Native validation remains authoritative
when the shell snapshot is stale.

Roster reincarnation/session replacement cancels obsolete preparation and
retires the prior subject's Program label before composition. Resolution-only
pixel epochs do not revise the binding or overwrite manual text/blank titles.
Composition requires the exact source generation, an explicit matching camera
layer selector and actual textured source draw submission in the current pass;
metadata alone, a slate, or a different routed participant does not qualify.
This observes draw submission, not receiver continuity. Current source binding
supports direct Zoom cameras and source-bus capture cameras/screens. Capture bindings carry the source-bus video incarnation, independent of pixel-format epochs and Zoom meeting state. Tiles and nested scene membership remain to be qualified. Automatic introductions consume these native source-draw facts, rather than roster names or director recommendations.

Scene filtering, direct-camera bindings and independent accepted Cue are present.
The workspace, verified image migration, title/bug/clock consumers and qualified introduction controller use this authority. Functional implementation does not establish complete output/installed acceptance. Metal does not announce this instance
capability yet. No installed app/profile/camera ownership changes are part of
this isolated development path.


The native catalog includes the original compatibility looks, the pinned corporate
reference, logo-accent and transparent-name lower thirds, centered title, corner
logo bug and clock-panel design. The clock panel uses a native timing controller; static text is not used as a
substitute for clock progress.

`placement` is optional and independent of legacy appearance: nine anchors,
reference-pixel offsets at 1920x1080, scale 0.1–4. Null restores legacy placement.
The private native monitor and accepted Cue/Program use the same resolved rect.
All graphics compose downstream with their own exit and entrance (P3): every
instance, scene-scoped or global, is composed once downstream of the scene
transition (the Global pass), with captions last, instead of riding the scene's fade (ruling 7). Program presence of
scene-tied rows changes only on a cut (`GraphicsInstances::observeProgramScene`,
`sceneTies.lastCut` in the graphics snapshot), never from the render plan's scene id. An animated entrance starts at
once when its Program revision's complete raster is prepared and nothing else gates the draw (an unbound
graphic, not a tile plate), like a Hide's exit, so its first frame is drawn from the next plan (#1719);
a bound subject's entrance (drawn only after its picture), a tile plate's, and a revision without its
prepared raster wait for a native `composition-eligible` observation
(`GraphicsInstances::entranceAwaitsComposition`). `currentlyComposed` means a draw was submitted
for that revision on the latest observed Program frame, not receiver delivery.
`programExitMs` is the exit the Program revision plays, in wall-clock ms at its speed
(`GraphicsInstances::exitDurationMs`): for layered motion the end of its staggered layer
exits (`motionTotal` of the motion summary, the clock the exit actually runs on), otherwise
the exit transition's duration, 0 for `none` or with no Program revision.
`programExitStartFrame` is the Program frame its current exit started on: the first frame the
compositor drew it in its exit motion after a Hide or a suspension (the plan layer's
`graphicsExiting`, carried on that frame's `draw-submitted` fact), 0 until then and after a new
entrance. The outputs drill anchors the Hide key transition there and sizes it from
`programExitMs`. Likewise the snapshot's `programBlackoutChangeFrame` is the first Program frame
rendered after the last Fade to black change (`ProgramBlackout::noteRendered`; an idempotent
repeat is no change); the drill anchors the FTB on and off edges there.
`programExitTiming` (#1705, null until a Hide starts an exit) is that exit's latency trace on the core's
steady clock, in ms: `requestReceivedMs` (the RPC line read into the command mailbox),
`requestReceivedUtcMs` (the same instant in UTC, to line it up with the shell and the drill),
`requestDequeuedMs` (the command loop took it), `coreAcquiredMs` (coreMutex acquired), `appliedMs` (the
Hide started the exit), `firstDrawFrame` with `firstDrawTickStartMs` / `firstDrawPlanBuiltMs` /
`firstDrawRenderedMs` (the render tick of the first Program frame drawn exiting: when it started, when
its plan was built, when its render returned), `firstDrawDeliveredMs` (that frame left the Program
buffer for the outputs), and the reply to the request: `replyAssembleStartMs`, `replyProjectedMs`,
`replySerializedMs` (the snapshot projected and serialized off coreMutex), `replyEnqueuedMs` (queued for
stdout) and `replyWrittenMs` (written to the pipe; the shell logs when it read it). A Hide the core starts itself (automation, a scene cut) carries no request
stamp (0).

Operation results include the correlated instance/current revision. Private edits
retain their captured base revision; an external edit conflicts rather than being
silently overwritten or accidentally cued. Browsing a library look is private and
creation preserves its edited values. Switching instances retains private edits;
Cancel explicitly reloads the current accepted draft.


`graphics.clock.control` / `graphics-clock-control` configures the clock attached
to an instance. It shares epoch, request-id and expected-revision admission with
other graphics commands. Configuration writes additionally require the observed
`expectedClockRevision`; this revision advances on changed configuration, never
on a tick. Identical configuration is a no-op; use Reset explicitly. Actions are configure/start/pause/resume/reset; none
reveals the instance. Configuration names mode (wall/countdown), zone
(local/utc/fixed), format (hms/hm), fixed offset minutes, duration seconds and
finish (hold-zero/hide/suggest-next). Suggest-next publishes status only.

Formatting runs on a bounded native clock controller, not the compositor.
Countdowns use monotonic anchors; wall clocks use system wall time. Clock digits
have a separate content identity while the logical edit revision stays stable.
The accepted Program texture remains pinned while replacement digits prepare;
requested-content hashes fence old completions. Generated time is read-only.
Saved and duplicated countdowns restore paused from their sampled remaining time;
reset restores the original configured duration. Restore never sends Start/Show.

The private canvas adds reference-pixel drag/nudge and proportional corner scaling.
Its selection/safe-region guides are editor chrome over the native shared texture,
not a second graphic renderer. Escape cancels one gesture and one gesture is one
Undo. The same 10 Hz preview coordinator coalesces canvas edits and inspector edits.


## Catalog, compatibility and operator arbitration

`graphics.template.list` accepts `includeThumbnails:true`. This is explicit worker demand, not work performed by reading a snapshot. With an optional `palette` (token → `#RRGGBBAA`, validated like the instance palette) declarative thumbnails render in that palette (graphics styles slice 11); a different palette re-renders them and bumps `templateThumbnailPalette.revision`, and each declarative thumbnail carries the `paletteRevision` it was drawn under (compatibility presets ignore the palette and carry none). The catalog publishes bounded 320×180 PNGs made by the same native DirectWrite/D2D/WIC renderer; thumbnails are labeled reference appearances rather than current Program. Card and compact views share the same catalog and selection. Invalid PNG dimensions/encoding are refused before shell decoding.

Compatibility appearances can refer to a verified `image:{templateId,templateVersion,assetId}`. Neither the renderer nor a cue interprets this as a path. Explicit image import stages content-addressed inert assets and submits the ordinary native package validator. Package export copies the exact installed declaration and verified asset bytes into an atomic ZIP/`.cvgraphics` result. Scratch declarations remain private until explicit import/version installation.

Showing a lower third or bug selects its managed family authority and strips that family's legacy key layers before drawing. Hide and Clear do not silently reveal an older retained key. `graphics.authority.set` explicitly selects `legacy` or `instances`; returning lower thirds to legacy clears managed lower thirds and inhibits their automation. Captions remain independent. Existing lower-third Show/Hide/rebuild actions route to the native managed instances while that authority is selected. Rebuild uses the current qualified subject and preserves an intentionally blank secondary line.

Rack labels and order are metadata on `graphics.instance.update` (`label`, `rackOrder`, `target:"cue"`). This update is separate from content changes, conflict-fenced and does not allocate a raster revision. Rack order is native composition order within the existing scene/global scope boundary. Saved cue names, template/image pins, source overrides and unknown brand metadata survive explicit saves; loading a document does not activate an authority or replay visibility.

**Slots (graphics operate P2, `GraphicsSlots.h`).** `graphics-instance-create` takes an optional `slot` (closed enum: `lower-third`, `tile-names`, `corner-tl`, `corner-tr`, `corner-bl`, `corner-br`, `scoreboard`, `ticker`, `clock`, `full-screen`, `free`; unknown = `invalid-slot`), `stack` (bool, else `invalid-slot`) and `slotGroup` (valid id, only with `tile-names`, else `invalid-slot-group`). Absent `slot` is `free` and absent `stack` is false, so existing clients keep stacking. Every slot but `free` holds one instance; `tile-names` holds one group. `stack:true` behaves as `free` (neither replaces nor is replaced; `slot` is kept for display). Program presentation (Show, cue Show, Take, layout Take, pending Show adopted on ready) claims the slot: each other occupant is replaced with its own exit and, for a graphics command, reported in the result and operation record as `replacedInstanceIds` (present only when non-empty; `suspendedInstanceIds` likewise, used by suspension). The ordinary Take and the layout Take are not graphics commands and write no result: their evictions are reported on the evicted rows (`replacedBy`, `replacedVia`). A replace never marks the occupant's automation rule manual. Two refusals keep Program unchanged and set the refused instance's `slotRefusal`: an automation Show replaces only automation-owned occupants (`graphics-slot-held-by-operator-graphic`), and a pending Show adopted on ready never replaces a graphic shown after that pending Show was requested (newest intent wins, `graphics-show-superseded-by-newer-graphic`); a refused Show is dropped, not retried. A direct refusal answers with that reason. An exiting graphic (Hide, replace, layout play-out) releases its slot when its exit starts, so a Show during the exit does not replace it again. Replace timing is per show (see **Slot settings** below): `overlap` (the default) starts the new entrance as the occupant's exit starts. Cues never claim slots. Changing `slot`/`stack`/`slotGroup` on update must come alone with `target:"cue"` (else `graphics-slot-metadata-must-be-separate`), answers `graphics-slot-metadata-updated`, does not bump the revision and never touches Program: an on-air instance occupies its new slot from its next Show. Each snapshot row carries `slot`, `stack`, `slotGroup`, `occupiedSlot` (`""` when none), `suspendedBy`, `replacedBy`, `replacedVia` (`operator`, `automation` or `pending-show`), `slotRefusal`, `slotWaitFor` (the replace and refusal reports clear when the instance is next presented); the top-level `slots` object carries `replaceTiming`, `lowerThirdSuspendsTileNames`, `configured`, `revision` and `occupancy` (all ten non-free slots, each an array in rack order). Occupancy ends when an exit starts or Program presence ends (Hide, exit finished, Clear, clear-all, source retire, clock finish-hide, `hide-automatic`, authority `legacy`) or the occupant is replaced.

**Row thumbnails (P2 Task 5, `graphics-template-thumbnail`).** Renders a small picture of a template with fields, style, palette and image, with no instance. `subjectId` is the caller's key (`invalid-thumbnail-subject` when blank or malformed); every other refusal matches `graphics-instance-create`. The answer carries `thumbnailKey`, the lowercase hex of Program's content hash (the same `Revision` seed create uses), or `thumbnail-cached` when that key is already held. Output is at most 160x90 PNG and 16 KiB: an oversized render is redrawn at 120x68, then 80x45, and one still over the cap is `thumbnail-too-large`; the budget is charged the base64 bytes. `{retainSubjects: [ids]}` alone (at most 16, no `subjectId`/`templateId`, else `invalid-thumbnail-retain`) prunes every other subject from the snapshot and releases its cached picture (`thumbnail-subjects-retained`). Snapshot `graphics.thumbnails` lists at most 16 subjects (`pending`, `ready`, `unavailable`, `unsupported`, `budget-refused`) as metadata only (P2 Task 12): `{subjectId, key, state, reason, width, height, pngBytes, revision}`, with `graphics.thumbnailsRevision` moving on every change; there is no `pngBase64` or `backend` on these rows any more. The pixels come from the top-level request `graphics-template-thumbnail-fetch {keys: [1..16]}`, answered by the RPC loop without coreMutex or a response-assembly slot: `{type, thumbnails: [{key, revision, width, height, backend, pngBase64}], missing: [keys]}` for ready keys only, `invalid-thumbnail-fetch` otherwise. The cache holds 32 entries and the queue 8 (`thumbnail-queue-full`). Each PNG is charged to the graphics budget and a refusal caches nothing. Rendering runs on the template registry's package worker, never the render thread or under coreMutex. The shell sends it through its own gateway lane (see `graphics-playout.md`, "Row thumbnails").

**Suspended (P2 Task 2, spec 6.2).** A `full-screen` Show suspends every `lower-third` and `tile-names` occupant; a `lower-third` Show suspends `tile-names` occupants while `lowerThirdSuspendsTileNames` is true (the default); a `tile-names` Show replaces a `lower-third` occupant under the same setting (the newest explicit Show is the one seen); a `lower-third` or `tile-names` Show under an on-air `full-screen` presents suspended and never becomes visible. A suspended instance keeps its Program revision, prepared resource and slot (it stays in `occupancy`), plays its exit, publishes `visibility:"suspended"` with the suspender ids in `suspendedBy`, contributes no Program layer, is not on Program for tally, and still holds its own suspensions (a suspended Lower third keeps Tile names hidden). Suspended instances are reported in `suspendedInstanceIds`. When `suspendedBy` empties the instance replays its own entrance (an instance whose Program revision was never drawn waits for composition first); a suspender releases as its exit starts (overlap timing) and whenever its Program presence ends (Clear, clear-all, source retire, clock finish-hide, `hide-automatic`, authority `legacy`, social expiry). Replacing a suspender transfers its suspensions to the incoming one, so nothing flickers. Clear, or Hide on a suspended instance whose exit has finished, clears it without a second exit; Hide during its suspension exit lets that exit finish. Either way it is not restored, and replacing a suspended occupant behaves the same. Tally: a row with non-empty `suspendedBy` is held, not on air, even though `programRevision` is set (its `visibility` is `exiting` during the suspension exit, then `suspended`). `graphics-program-clear` empties every `suspendedBy` first, and a layout Take that plays graphics out ends their suspensions before the play-out. `graphics-instance-remove` stays refused (`instance-visible`) while suspended.

**Slot settings and wait timing (P2 Task 3).** `graphics-slots-configure` (no `instanceId`) takes both `replaceTiming` (`"overlap"` or `"wait"`) and `lowerThirdSuspendsTileNames` (bool); a missing or mistyped key answers `invalid-slot-settings`. Success answers `graphics-slots-configured`, bumps `slots.revision`, sets `slots.configured` and changes nothing on Program: the settings apply from the next slot claim. Under `wait` every rule above still runs at claim time (replace, suspend, refusals), then the incoming entrance is held while any exit that blocks it is running: an evicted occupant's exit, or an exit that started earlier and so no longer occupies the slot. A `full-screen` exit holds a `lower-third` or `tile-names` entrance (a Lower third shown while the Full screen exits waits for that exit, and suspended graphics restore only after it), and a `lower-third` exit holds `tile-names` while `lowerThirdSuspendsTileNames` is true. An exit of type `none` or an already-suspended occupant blocks nothing. A held instance publishes `visibility:"waiting-for-slot"`, names the graphic whose exit ends last in `slotWaitFor`, contributes no Program layer and is not on air for tally; it already holds its claimed slot (it is in `occupancy`, and a later Show in that slot replaces the waiting one). When that exit reaches hidden it presents into the slot it claimed, even if its `slot` metadata changed meanwhile (the change applies from its next Show). Editing a waiting graphic does not retarget it: it still presents the revision and prepared resource that were shown, and the edit reaches Program only by a later Show, Take or Update. Hide or Clear on a waiting instance cancels the wait. The two Program visibility strings the slot rules add are `"suspended"` and `"waiting-for-slot"`.

**Take, guarded layout Take, automation and Rehearsal (P2 Task 4).** Two graphics *interact* when showing both would hide one of them: the same capacity-1 effective slot (for `tile-names`, different groups), `lower-third` with `tile-names` while `lowerThirdSuspendsTileNames` is true (either way round), and `full-screen` with `lower-third` or `tile-names`. Free and stacked graphics interact with nothing. The ordinary Take (`promoteCuedForTake`) considers only eligible cues (cued, ready, `rideTake`, binding still present; a cue still preparing does not compete) and walks them newest first, by the order Cue was accepted (re-cueing an older graphic makes it the newest): a cue rides the Take unless it interacts with a cue already riding. So the most recently cued wins against everything it interacts with, a `tile-names` winner brings its whole `slotGroup`, and a `full-screen` cue rides only when it is newer than the Lower third and Tile names cues (a newer Lower third rides and the Full screen stays cued). The losers stay cued on Preview, untouched, and ride a later Take: one Take never shows a graphic and evicts it again, and never draws an exit for a graphic that never entered. Riding cues are shown oldest first through the same Show path, so a cue replaces or suspends a Program occupant as a Show would (reported on the evicted row as `replacedBy` / `replacedVia`; the Take writes no `replacedInstanceIds`). A Rehearsal cue (`rideTake:false`, what a Rehearsal rule sends) is never eligible, so it never displaces Program and never blocks an ordinary cue. A guarded layout Take (`begin-take-transition` with `graphicsLayout`) checks the cues first (`layout-cue-unavailable:<id>`), then refuses the whole Take with `layout-slot-conflict:<id>` when any two of its cues interact; `<id>` is the second cue of the first interacting pair (`GraphicsInstances::layoutSlotConflict`). A layout may still show a whole Tile names group, or a Lower third with Tile names while the setting is off. `commitLayoutTake` applies the same refusal. A rule's Show (sent with `clientId:"native-graphics-rules"`) is slotted like any other Show; only Shows made by the automation tick itself are automation Shows that may not evict an operator graphic.

**Scene ties (graphics operate P3, `GraphicsSceneTies.h`, `GraphicsInstancesSceneTies.cpp`).**

- *Wire.* `graphics-instance-create` takes `sceneIds` (string array), `exceptSceneIds` (string array), `followScene` (bool) and `tieOrder` (integer 0..65535, absent = 0; the shell's rail position of the row, final review I1) beside `scope`/`sceneId`. `graphics-instance-update` has a tie-metadata form: `scope`, `sceneId`, `sceneIds`, `exceptSceneIds`, `followScene`, `tieOrder`, sent alone with `target:"cue"`; it answers `graphics-scene-tie-updated`, and mixing it with any other update key answers `graphics-scene-tie-must-be-separate`. The form fully replaces the tie fields (anything omitted resets to empty, false or 0; `tieOrder` alone is an incomplete form and answers `invalid-scope`) and never changes Program: ties apply from the next cut.
- *Scope rules* (`invalid-scope` otherwise). `scope:"scene"` needs a non-empty `sceneId` or a non-empty `sceneIds`, not both; a `sceneId` is stored as a one-element `sceneIds`. `scope:"global"` refuses `sceneId`/`sceneIds` and allows `exceptSceneIds`. `followScene:true` is valid only with `scope:"scene"`. Each list holds at most 16 unique ids of 1–256 chars with no NUL. A `tieOrder` that is not an integer in 0..65535 is refused.
- *Three tie kinds.* A `followScene` row ("only in") enters on a cut into one of its scenes and exits with its own exit on a cut to a scene it does not tie. A legacy `scope:"scene"` row without `followScene` (Design workspace cues) never auto-shows: it keeps its Program presence, is held while Program is elsewhere and returns with an entrance in its scenes. A global row with `exceptSceneIds` ("all except") is held in those scenes and returns when Program leaves them.
- *The funnel.* Every Program scene change reaches the core as `load-scene-graph` with a new `sceneId` (Take, Auto, Fade-through, OHG `cut`, Magic Scene, multiview solo, `scene.*`, guarded layout Takes). `MediaCore::loadSceneGraph` reports the on-air id to `GraphicsInstances::observeProgramScene(id, settled)`. During a cold-media hold the outgoing scene stays on air, so the observation is unsettled and repeated when the hold ends. A cut is a change of the settled on-air id. Not a cut: the first id after `"unloaded"` (startup or core respawn: nothing auto-shows), a repeated sync of the same id, an unsettled observation.
- *Cut rules* (`planCut(from, to, riders, suppress)`, the one decision function; the cut applies it). A follow row on air in both scenes stays on air without replaying. A row still playing its exit counts as absent, so a quick cut back re-enters it. Entering rows show by the P2 slot rules as operator intent (`replacedVia:"scene-tie"` on the replaced occupant), so automation cannot evict an entered tie. Among entering ties, the lowest `tieOrder` (the top of the shell's rail; instance rack order only breaks equal values) wins an interacting slot; the others get `tieRefusal: graphics-tie-slot-taken`. An entering tie beats a global returning from its except hold in the same cut: the global is cleared, never restored then evicted. A row not prepared yet enters when its draft is ready; a cue-target content update that arrives meanwhile keeps that entry (the row re-prepares and enters with the new draft and its original show stamp; if the update leaves a required field empty the entry is dropped with `tieRefusal: required-field-empty`). An operator's pending Show is still dropped by an edit, as before. Follow rows are prepared ahead of their entry (a `graphicsPreparations` candidate without a cue).
- *Hold token.* Holds reuse P2 suspension with the reserved token `"@scene"` in `suspendedBy` (`validId` allows only `[a-z0-9-]`, so it can never be an instance id). An automation Show in an except scene presents held; an operator Show there shows (the except rule fires on entry only).
- *Hidden until next entry.* An operator Hide, or Clear all, on a follow row inside its scenes sets `tieHold:"hidden-until-entry"`. The row stays down on cuts between scenes it ties and is released when Program leaves its set; the next entry shows it.
- *Take precedence.* The graphics a Take presents are that cut's riders: the ordinary Take's winners (`promoteCuedForTake`) or a guarded layout's cues (`commitLayoutTake`). Riders beat entering ties in interacting slots (`tieRefusal: graphics-tie-yielded-to-take`, no show-then-evict) and are exempt from that cut's exit and except rules. The exemption is for follow and except rules only: a legacy scene-scoped rider keeps its meaning, so the cut releases its `"@scene"` hold when the target is one of its scenes and holds it otherwise, whether the Take presented it before the scene change or after (final review C1; since lossless cold cut Task 6 an ordinary Take presents its riders in its scene load just before the cut, or at a cold-media hold's release). Preview draws a legacy scene-scoped cue only on its scenes and any other cue (a follow row's included) everywhere, so a rider draws on Preview exactly when the Take will show it. A layout with `PlayOutOthers` suppresses every tie entry for its Take (`graphics-tie-suppressed-by-layout`). A Take that keeps the scene drops its riders (the repeated settled observation); a cold-media hold defers their promotion to the release, so they never draw over the held shot and ride the deferred cut (a second Take during the hold keeps them pending: promoted once, at the cut that happens). Other row refusals reuse the show text (`slotRefusal`, `required-field-empty`, `graphics-preparation-failed`, `source-identity-changed`).
- *`graphics-cut-ties {sceneId, suppressEntries}`* (no `instanceId`; `invalid-cut-ties` for a missing or mistyped key, a `sceneId` over 256 chars or with NUL, or a blank scene with `suppressEntries:true`; success `graphics-cut-ties-set`). The shell sends it when it cues a layout on the ordinary path. It applies to the next cut into that scene and is spent by any cut. It is also dropped when Preview moves to a different scene (`observePreviewScene`), so suppression armed for one Preview scene never reaches another scene's cut. `{"sceneId":"","suppressEntries":false}` clears it.
- *Preview projection.* `MediaCore::applyPreviewScene` reports the Preview scene to `GraphicsInstances::observePreviewScene`. On every publish the core runs `planCut(programSceneId, previewSceneId, projectedRiders, nextCut suppression)` and keeps its `enter` set; `projectedRiders` is the ordinary Take's winners plus every ready layout cue (a non-empty `cueOwner`). The set is empty when Preview is empty, `"unloaded"`, equal to Program, or Program is still `"unloaded"`. Each row in the set publishes `tiePreview:true`, so `tiePreview` before a cut equals `lastCut.entered` after it, by construction. Preview draws a projected row's prepared draft as if it were a cue (only when its draft is ready); a real cue of the row wins, and rows that stay on air are not drawn (Preview never draws on-air graphics). Program pixels are untouched. The same `planCut` also emits `stay`: tied rows on Program that remain on air through the cut, EXCLUDING rows a suppressing (PlayOutOthers) cut plays out, rows displaced by a rider in an interacting slot, and rows an entering tie in an interacting slot replaces or suspends (final review I2). It is published per row as `tieStays:true` (the shell draws the rail's "with <scene>" chip for staying rows from it and decides nothing itself); every row with `tieStays` before a cut is still on air after it.
- *Snapshot.* Per instance: `sceneIds` and `exceptSceneIds` (sorted), `followScene`, `tieOrder`, `sceneId` (the single id when `sceneIds` has one, else `""`), `tieHold` (`""` or `"hidden-until-entry"`), `tieRefusal`, `tiePreview`, `tieStays`. Top level: `sceneTies: {programSceneId, previewSceneId, nextCut: {sceneId, suppressEntries}, lastCut: {sequence, fromSceneId, toSceneId, entered, exited, held, restored, cleared, yielded, heldDown}, groupHolds}`; `lastCut` is `null` until the first cut. `heldDown` (W6 Task 6.2 fix round 1) lists the follow-scene graphics an operator Hide kept down through the cut, its own `tieHold` or its slot group's (a member created after the Hide is held with the group). `groupHolds` (fix round 2) lists the slot groups an operator group Hide or Clear all holds down: group state, not derived from members, cleared only by the group Show or a cut out of the row's scenes, at most 64. A member's `tieHold` reads `hidden-until-entry` while its group is held. `graphics-group-trigger {action:"hold"}` sets a group's hold without touching members and needs none (the shell re-asserts holds on a respawned core); it refuses `excludeIds`, refuses outside the group's scenes (`graphics-hold-outside-scenes`; accepted while no scene is loaded or the group's ties are unknown), and a full table (64, `static_assert` above the 32-instance cap) refuses with `graphics-group-holds-full`, never evicting. Each hold keeps the group's ties as last seen on a member, so a cut out of the scenes clears it with no member present. A group Hide with no members still sets the hold and answers `graphics-group-held`.
- *Smart move entrance gate (#1421).* `holdEntrances()` / `releaseEntrances()` (idempotent) / `entrancesHeld()`. While held, an instance presented by a cut's tie entry (`showByScene`), by `promoteCuedForTake` or by `commitLayoutTake` (`showByTake`, stamped on the Show request, so a pending Show or a slot wait those started is held too) goes on Program with its slot but `append()` skips it and its entrance does not start (`entranceHeld`, visibility `awaiting-composition`; `advanceAnimations` never retires it). A manual or automation Show is never held, and neither is a graphic Program is already drawing (`present()`'s `wasDrawn`: a Program revision, not held, composed at least once and its motion not hidden): it is on air in both looks, so a Take or layout that shows it again leaves it drawn on every frame. A row a held cut returns from an `"@scene"` hold is held only if it is already off screen. `releaseEntrances` starts each held entrance with `startEntrance` at once; a suspended one replays it when restored. A cut while held re-judges held rows by the ordinary rules: a stay remains held; an exit, a Hide, a replace (`startHide`) or Clear all clears it with no exit motion (it was never seen; Clear all does not lower the gate), and a suspension keeps it held without an exit. `exitRemainingMs()` is the longest remaining exit motion among instances exiting on Program (held rows excluded), 0 when none: MediaCore's Clear phase. MediaCore raises the gate for a Smart move Take, lowers it at Settle, at any other Take and by its watchdog (`docs/reference/take-tracing.md` "Smart move"). Snapshot: per instance `entranceHeld`; `sceneTies.entrancesHeld`. Tests: `GraphicsSceneTies.*Held*`, `GraphicsSceneTies.ExitRemainingMsIsTheLongestExit`.

**Tile plates (graphics operate P4, `GraphicsTileNames.h`, `GraphicsInstancesTileNames.cpp`).** One designed name plate per named person in Program's multi-up scene. Each plate is an ordinary instance (`slot:"tile-names"`, `slotGroup` = the Tile names row id, a source `binding`) with a `tile` object; the P2 group rules (a group replaces another group; Lower third and Full screen suspend it) and the P3 tie rules serve the group unchanged.

- *`tile`.* `graphics-instance-create` / `-update` take `tile`: `{"compactTemplateId": string, "compactTemplateVersion": number}` or `null`. Valid only with an effective `slot:"tile-names"` (not stacked) and a non-null `binding`; the compact template must resolve in the catalog as a declarative `lower-third`. Anything else is `invalid-tile-binding`; stacking a plate, moving it out of Tile names or unbinding it is refused the same way (drop the tile first). On update `tile` is content: it travels with the fields and bumps the revision.
- *The compact revision.* Every create and content update also builds `revision.compact` (`buildCompactRevision`): seeded from the compact template, it copies only the field ids the compact declares, plus palette, binding, sourceId, speed and animations, and has its own content hash, which is part of the plate's hash. It is prepared beside the full plate through the same preparation path (`compact:graphics:`, `compact:accepted-cue:`, `compact:pending-cue:` candidates), charged to the same `GraphicsResourceBudget`; a plate revision is ready only when both are prepared, and a compact that fails fails the plate (never "preparing forever"). Catalog rows carry `tileName: "full" | "compact"` from the template's `metadata.tileName`.
- *Placement* (every frame, in `append()`, Program and Preview alike, allocation-free). A plate draws only in a multi-up plan (`isMultiUp`: at least 2 tiles; a tile is a visible video layer with a participant or media id, no overlay, fill or glow pass, opacity above 0, at least `kTileNameHardMinimumPx` = 90 px tall and under `kTileNameBackgroundShare` = 0.95 of the canvas) and only on its person's `participant-video` layer (`participantId == frameId(binding.sourceId)`; never a screen share, clip or fill; among copies the most opaque wins, then the larger, then the topmost). Variant: full when the tile is at least `kTileNameCompactBelowPx` = 180 px tall and the full plate plus 2 x inset fits its width; else compact when at least 90 px and the compact fits; else none (`too-small`). Inset per axis: `max(kTileNameMinInsetPx = 16, |placement.x| or |placement.y|, tilesNameInsetPx(0, border, radius))`. The plate keeps its prepared size, anchors at its placement anchor inside the tile, carries the tile's clip and rides a Tiles wall animation (`TilesPlanAnimation::applyLatest`, moved, never resized). During a Take it fades with the copy it rides and changes copy at zero opacity. All px values are at the 1080-line reference.
- *Presence and fades* (`observeTiles`). `MediaCore::renderDisplayTick` calls `GraphicsInstances::observeTiles(renderPlan)` once per Program tick, right after the compositor render and before `observe(producedFrame)`, with the Program plan after the Tiles wall advance. For every plate it decides the state: `not-bound` (the binding of the revision Program draws, else the draft, is not in the source catalog: a source that left or rejoined with a new generation), else `one-up` (not multi-up), else `not-in-scene` (no person tile), else `placeTileName`'s `shown` or `too-small`. Present = `shown`. While present it records the placed rect and variant, its tile's effective opacity (`resolvePersonTile`: a fading copy or one under a dip fill counts at what the viewer sees), and its tile's rect and clip. The first observation of a plate is not a change, so a plate seen present before its Show draws at full presence and plays only the template entrance.
  - **Across a Program scene change, names go and come with their picture** (review round 1 owner ruling). `observeTiles` notes `cutSequence_` (bumped by every settled `observeProgramScene` cut) at each observation. A cut since the last observation means no fade: on a hard cut the plate is gone on the cut frame and arrives at full opacity on the cut frame. A Take's mix or dip carries the plate at its tile's opacity (P4 Task 3 rule), and because a leave fades from the last recorded opacity (about 0 at the end of a mix, 0 under a dip's full colour) the plate never comes back at the end of the Take.
  - **Within one scene, joins and leaves fade over `kTileNameFadeMs` = 200 ms** (a tile appearing on or leaving the wall, or one-up/multi-up without a scene change). The stamp `changedMs` is chosen so the alpha continues from its current value. `append()` multiplies the plate's opacity by `tileFadeAlpha(present, changedMs, now)` (0 to 1 after a join, 1 to 0 after a leave). A leaving plate is drawn only while its tile is gone from the plan, at its last rect and variant, at `fade x lastOpacity`, clipped to its old tile rect (and that tile's clip). `present` is still true there only on the leave frame itself, before that tick's `observeTiles` flips it, so the fade starts without a blank frame. If another tile now covers more than 1 % of the old tile rect (a wall reflow), or a cut happens, the fade ends at once and does not resume. The fading layer is drawn unbound (no `graphicsBoundParticipantId` / generation), because the compositor's bound-subject gate (D3D11 `drawOverlayLayer`, Metal `drawOverlayLayer`: both skip the gate when the generation is 0) would otherwise drop it the moment its person's picture leaves the pass. The core's checks still run first (the binding is in the catalog and no frame of another generation exists), so a rejoined person's tile never gets the old plate.
  - **A tile in the plan without a frame** (a stalled or switched-off camera) hides the plate, which follows its tile: never an unbound draw. `observeTiles(plan, &videoFrames)` applies the same frame rule as `append()` (a content frame at the bound generation, none of another), so such a plate is published `drawn:false` (honest tally; renames reach it) and records a last opacity of 0, so a leave right after a stall fades nothing.
  - Only Show and Hide play the pack's entrance and exit. Presence never changes the Program revision, the slot or the visibility (presence is not content). A plate shown while its tile is absent (armed) starts its entrance at once instead of waiting for a first composition, and publishes `visibility:"on-air"` (not `entering`) while undrawn; its tile's arrival within the scene fades it in. Preview applies no fade. The cost is one plan scan plus a person walk per plate, with no allocation.
- *drawn.* A plate is drawn when it has a Program revision, is not suspended off screen (a suspended plate counts as drawn only while its suspension exit runs) and its tile is present or still visibly fading out (a fade ended by a cut or another tile, or from a last opacity of 0, is not drawn). A plate `observeTiles` has not seen yet counts as drawn. Armed (group up, nothing drawn) is a separate state from on Program for tally (plan ruling 5).
- *`graphics-group-trigger {slotGroup, action}`* (no `instanceId` or `expectedRevision`; `action` is `"show"` or `"hide"`). It applies to every instance whose `slotGroup` matches, in rack order, within one `apply`. `show` runs the `graphics-instance-trigger {action:"show"}` draft path per member: a ready member presents through the slot rules (another group is replaced, a Full screen suspends it); a member not ready yet becomes a pending Show (listed in `shown`, presented on readiness); a member refused (`source-identity-changed`, `required-field-empty`, `graphics-preparation-failed`, a slot refusal) goes into `refused`. `hide` runs the trigger-hide branch per member, including P3's `tieHiddenUntilEntry` for a follow row in its scenes. The answer is accepted with reason `graphics-group-triggered` and carries `{"shown": [], "hidden": [], "refused": {id: reason}}` on the result and the operation record, beside `replacedInstanceIds` / `suspendedInstanceIds`. An empty group is `graphics-group-empty`; a missing key, an empty or invalid `slotGroup`, another `action`, an `instanceId` or an `expectedRevision` is `invalid-group-trigger`. Routed by `JsonRpcServer` like every graphics command and listed in `kNativeMediaCoreCommandTypes` and `kCoreRequestTypes`.
- *`whileUndrawn`* (bool on `graphics-instance-update`, plan ruling 6). Only with `target:"program"` on a tile plate; otherwise `invalid-tile-binding`. While the plate is drawn it is refused with `graphics-plate-drawn` and Program is untouched; renames of drawn plates wait for Update. With a Program revision and not drawn it is an ordinary Program update (re-prepared, then adopted), guarded once more at adoption: if the plate became drawn while the rename was preparing, Program keeps its revision and the draft waits for Update. With no Program revision it is the P3 C2 undrawn refresh (the same code path as a cue-target refresh, not a second mechanism): it replaces the draft only and keeps a pending Show or cut entry, so the waiting Show airs the new name; a slot wait becomes a pending Show of the renamed draft that keeps its request stamp and claims its slot again on readiness (waiting again while the exit it waited on still runs). An empty required field is refused (`required-field-empty`).
- *Snapshot.* Per instance `tile` is `null` or `{compactTemplateId, compactTemplateVersion, state, variant, drawn}`: `state` is `shown`, `not-in-scene`, `one-up`, `too-small` or `not-bound` (before any observation, `not-bound`); `variant` is `full`, `compact` or `""`; `drawn` as above. `observeTiles` publishes only when a plate's state, variant or drawn changes, never every frame.
- *Capacities.* 32 instances (`kMaxGraphicsInstances`), 96 distinct revision content keys (`kMaxRevisionKeys`, compact keys included), 1024 template nodes (`kMaxTemplateNodes`, compact nodes included), 96 `GraphicsResourceBudget` residents; the GPU limit stays 256 MiB. A Tile names group holds at most 16 plates beside 16 ordinary graphics.

## Native introduction controller

`graphics.automation.configure` takes `expectedAutomationRevision` and a bounded `configuration:{rules,sourceTexts}`. At most eight unique rules target existing lower-third instances. The rule contains `id`, `instanceId`, `enabled`, optional scene/source filters, `dwellMs`, `durationMs`, `cooldownMs` and `suppressScreenShare`. Default dwell is 1,500 ms and auto-hide is 8,000 ms; duration zero explicitly holds. Unqualified/ambiguous subjects, screen sharing, wrong scope or disabled rules do not reveal a label. Source text overrides include the exact `SourceInstanceIdentity`; recycled IDs cannot inherit another generation's copy.

`graphics.automation.control` provides `set-mode`, `arm`, `disarm`, `hold`, `resume` and `hide-automatic`. Modes are Manual, Suggest, Rehearsal and Automatic. Setting a mode/configuration does not arm. Suggest publishes a current qualified suggestion; the explicit shell Cue action applies it through the ordinary revision-fenced update/Cue commands and never Shows it. Rehearsal prepares native Cue only. Automatic requires explicit arming and actual qualifying native source draw. Multiple visible guests require an explicit source filter.

One reveal is admitted per subject incarnation. Metadata updates of an owned, on-air introduction use Update without replaying entrance. Auto-hide begins at the matching native first draw, rather than at request admission. Manual content/Cue/Show/Hide/Remove intent holds that rule for the session. Resume is explicit; Clear inhibits and cancels pending automatic reveals. Reconnect disarms; saved documents retain rules only, never source generations, modes or arming. Restored rule targets must resolve to explicitly restored hidden cue IDs in the current core epoch.

The bounded trace retains 256 decisions and a dropped-history count. Requested/accepted/refused and native draw-submitted facts remain separate; they do not prove physical display or receiver delivery. #761 retains its own director acceptance; this controller does not execute its recommendations or enable scene auto-take.

## Resource capacity and isolated qualification

The process budget separately accounts CPU scratch (128 MiB), GPU reservations including retiring leases (256 MiB), two active preparers, and sixteen distinct managed content revisions including authoring. The same immutable content on another device/scale shares a revision slot but its GPU bytes remain fully charged. Existing caption/legacy resources remain byte bounded and do not consume managed revision slots. A seventeenth pinned native revision is refused atomically with `graphics-resident-revision-capacity`; accepted Program/Cue remain intact. Nodes are conservatively bounded at 256 across retained native instance content, preserving the per-bus maximum.

Independent preparation owners receive lifetime-safe pressure notifications. Their own workers trim disposable entries, never accepted leases, so an idle old renderer's obsolete cache cannot permanently starve a new private owner. Reclamation does not wait on the render caller. A full revision limit is named in pending preparation diagnostics.

`scripts/qa/volt-graphics-isolated.mjs` launches only a supplied native executable and an explicitly named synthetic helper. It uses native JSON-line commands, never the installed API, OS camera or desktop. Evidence separates exact binary hash, synthetic roster, native rule admission/draw, measured Program-buffer interval, recording finalization and decoded file format. Neither zero counter deltas nor a decoded 60 fps file establishes webcam/display continuity or a real-meeting bake. The output directory contains full bounded evidence and private native logs.


Explicit arming is fenced by the configuration revision, current mode and an independent `activationRevision`. Clear, disarm, hold, source-session change and mode transitions revoke earlier activation intents without changing saved rule configuration. An old request cannot rearm after Clear just because its rules stayed unchanged. `graphics.automation.control` requests for `arm` carry `expectedAutomationRevision`, `expectedActivationRevision` and the expected mode. The `enable-automatic` control action is the atomic mode/arm adapter for the existing `automation.lowerThirds.set` UI/API intent; it requires both revision fences and `mode:"automatic"`. It validates rules, current source qualification and manual holds before changing either mode or arming. No shell set-mode/await/arm sequence can adopt a later Clear token. Restored configuration never emits this intent. Old Show/Hide controls select only global/current-scene lower thirds and preserve custom declarative fields without injecting an undeclared secondary field.

For sustained Windows qualification, an explicit `COREVIDEO_DELIVERY_TRACE_PATH`
may be paired with `COREVIDEO_DELIVERY_TRACE_STAGES=program-only`. This retains
every Program submission, GPU-ready, delivery and miss event within the existing
16 MiB ring / 256 MiB export bounds; source events are intentionally excluded,
counted separately from loss and remain unverified by that capture. The default
`all` selection is unchanged. Snapshots expose selection and intentional exclusions.
The capture also exposes an epoch-specific local `stopEvent`; signaling it drains
and finalizes the trace while media stays running, avoiding reliance on the shell's
exit grace. `captureComplete` and the finalized header must both be observed before
decoding. Neither mode measures camera or physical display completion.


### Local sources and transparent art (#1007)

The Graphics catalog projects the existing Zoom roster and capture source-bus
lifetimes; it does not own a second ingest lifecycle. `CaptureDeviceSource`
stamps a video incarnation once, preserves it across pixel-format changes, and
allocates a new incarnation after clear/removal. A disappeared source retires its
bound Cue/Program copies; reconnect never silently rebinds or reveals old text.
The frame selector strips `zoom:` only for Zoom; capture selectors retain their
full canonical ID. Preparation, plan membership and the actual textured draw
must all agree on source identity. Native introductions read the same draw facts
for cameras/screens. Screen suppression remains the default; disabling it is
explicit. Meeting epoch changes continue to disarm automation as a conservative
operator policy; they do not retire valid local manually shown graphics.

Graphics Library offers **Import PNG / JPEG graphic** for standalone artwork.
The immutable import uses a full 1920x1080 canvas, contain fit and upper-left
origin; it creates no cue or on-air layer. The existing image inspector import
continues to provide a square logo asset. Both retain the exact encoded bytes,
including PNG alpha, and use the existing verified package/export mechanism.
Native WIC converts to premultiplied BGRA for Direct2D; the compositor blends
premultiplied alpha. Transparent pixels must reveal the actual video/background,
and half-alpha pixels must blend without black mattes. Import completion cannot
discard a newer private selection or edit.

Remote actions `graphics.template.select [id, version]`,
`graphics.cue.create [id, version, scope, sceneId]`,
`graphics.studio.assign [followProgramSource]` and `graphics.image.import [path]`
call these same private selection/assignment/import services. Studio assignment requires an actual hidden cue, matching the UI; browsing alone cannot assign. They do not Show;
Studio's existing `graphics.lowerThird.set` performs the explicit reveal.


Capture catalog display names project already-accepted native `set-source-policy`
metadata. They survive video reincarnation without polling/enumerating devices
or waiting for a shell refresh. Source identity remains exact; old generation
`sourceTexts` is ignored after reconnect. Automatic fallback uses the current
native label and a blank secondary line, never an obsolete person override.
`input.unassign [slot]` uses the existing operator Unassign method so control
clients can exercise the real clear/reuse lifecycle rather than erase row fields.

`source.capture.online.set [capture:<deviceId>, online]` calls the existing
Connect/Take Offline commands. Offline also unassigns that device's inputs,
matching the operator action. A connected device is not proof of video; verify
actual source generations, admissions and pixels independently.


### Uploading a logo into a graphic

Select a logo-capable graphic, such as Corner logo bug or Logo accent lower third,
and use **Content -> Upload logo PNG / JPEG**. The existing compatibility-logo
inspector uses the same import service. Declarative templates need a declared
`logo` asset slot; unrelated image fields are not silently replaced. Upload installs
a verified immutable image package and selects it in the private draft. It preserves
PNG alpha and contain aspect ratio, enables the existing logo visibility field,
and never implicitly creates, Cues, Shows or Updates a live instance. Choosing
Use template logo restores the template's own asset. Newer edits/navigation during
an upload remain authoritative. A saved cue/Studio look pins both template and
uploaded image package; explicit restore remains hidden until Cue and Show.

`graphics.logo.import [path]` calls that same guarded uploader service.
`graphics.cue.select [instanceId]`, `graphics.cue.action [cue|show|hide|update]`,
`graphics.cue.save [name]` and `graphics.saved.restore [savedId]` exercise the real
workspace/library actions. Commands observe the current bridge snapshot before
checking native preparation, so a completed Cue does not depend on the next UI
observation. Readiness and revision guards still apply. The advanced image-source
selector edits the existing immutable scratch asset binding and honors layer locks;
its template still requires native validation and explicit immutable-version save.
