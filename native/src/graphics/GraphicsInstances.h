#pragma once

#include "modules/Interfaces.h"
#include "rpc/Json.h"
#include "graphics/GraphicsMotion.h"
#include "graphics/GraphicsMotionStyle.h"
#include "graphics/GraphicsSourceCatalog.h"
#include "graphics/GraphicsTemplateRegistry.h"
#include "graphics/GraphicsPlacement.h"
#include "graphics/GraphicsClock.h"
#include "graphics/GraphicsAutomation.h"
#include "graphics/GraphicsSlots.h"
#include "graphics/GraphicsSceneTies.h"
#include "graphics/GraphicsTileNames.h"
#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <deque>
#include <memory>
#include <optional>
#include <set>
#include <string>

namespace corevideo::graphics {
class GraphicsTemplate;

// Core graphics capacities (graphics operate P4): a Tile names group of up to
// 16 plates beside 16 ordinary graphics. Revision keys are 3 per instance
// (draft, cue, Program); nodes are 32 per instance on average.
inline constexpr std::size_t kMaxGraphicsInstances = 32, kMaxRevisionKeys = 96, kMaxTemplateNodes = 1024;

// Serialized by the core control owner. Render plans contain values/immutable
// revisions only; raster workers never mutate this state. Compatibility looks
// are the first consumer; unsupported template families are refused explicitly.
class GraphicsInstances {
 public:
  enum class ScopePass { All, Scene, Global, Rehearsal };
  explicit GraphicsInstances(std::string epoch = {}, std::function<double()> monotonicMs = {});
  // Fixed at construction: the core process epoch the snapshot publishes as graphics.coreEpoch.
  const std::string& epoch() const { return epoch_; }
  bool apply(const rpc::Json& command);
  void append(modules::CompositorRenderPlan& plan, bool preview,
              const std::vector<modules::VideoFrame>& frames = {}, ScopePass scope = ScopePass::All) const;
  void observe(const modules::ProgramFrame& frame);
  // #1705: the latency trace of a Hide, on the core's steady clock (ms). The command
  // loop stamps the request it is about to apply (setRequestStamp, before each batch);
  // a Hide that starts a new exit keeps it with its apply time; observe() adds the
  // first exiting frame's render time and noteDelivered() its Program-buffer delivery.
  // Published per instance as programExitTiming. #1716: a Show keeps the same trace of its
  // entrance (request -> first Program frame drawn -> delivered) as programEntryTiming.
  struct RequestStamp {
    double receivedMs = 0, receivedUtcMs = 0, dequeuedMs = 0, coreAcquiredMs = 0;
  };
  void setRequestStamp(const RequestStamp& stamp) { requestStamp_ = stamp; }
  void noteDelivered(int64_t frameNumber, double deliveredMs);
  // The render tick that is about to be observed: when it started and when its plan was
  // built (a Hide applied after the plan misses this frame). Call before observe().
  void noteTick(int64_t frameNumber, double tickStartMs, double planBuiltMs) {
    tickFrame_ = frameNumber; tickStartMs_ = tickStartMs; tickPlanBuiltMs_ = planBuiltMs;
  }
  // The reply to the request that started an exit: assembled (snapshot projected and
  // serialized off coreMutex), queued for stdout, written to the pipe.
  struct ReplyStamp {
    double assembleStartMs = 0, projectedMs = 0, serializedMs = 0, enqueuedMs = 0, writtenMs = 0;
    uint64_t responseSequence = 0;  // its position in the stdout response queue (matches the write exactly)
  };
  // Program frames an exit started on, or an entrance was first drawn on, whose delivery
  // is not stamped yet (the render tick looks each up in the output worker's lock-free
  // delivery ring).
  std::vector<int64_t> framesAwaitingDelivery() const;
  void noteReply(double requestReceivedMs, const ReplyStamp& reply);
  void advanceCrawls();
  void observeSources(const std::vector<modules::ZoomEngineParticipant>& roster, uint64_t sessionEpoch,
                          const std::vector<modules::VideoFrame>& frames = {},
                          const std::function<std::string_view(const std::string&)>& captureLabel = {});
  const rpc::Json& snapshot() const { return snapshot_; }
  // Built-in style packs into the catalog (graphics styles slice 11), queued
  // on the template worker. The production core calls this once at startup;
  // tests opt in, so their catalogs stay exactly the curated set.
  bool loadBuiltInPacks(const std::string& dir) { return templates_.loadBuiltInPacks(dir); }
  // Row thumbnail pixels (Task 12): the ready pictures among `keys`. Thread-safe
  // without coreMutex: it reads only the thumbnail cache, under its own lock.
  std::vector<GraphicsInstanceThumbnails::Fetched> fetchThumbnails(const std::vector<std::string>& keys) const {
    return templates_.fetchInstanceThumbnails(keys);
  }
  // Finish task F.0: once a shell opts in (handshake "graphicsCatalog":"fetch"),
  // the snapshot carries templatesByFetch and a summary row per template
  // instead of the full catalog; the full rows come from fetchTemplateCatalog.
  // Without the opt-in (the Mac shell, QA tools, tests) the snapshot carries the
  // full catalog exactly as before. Both name templatesRevision. Sticky; called
  // under the control owner like every other state change.
  // defaultVersion: the templateVersion an opted-in client reads when a summary row leaves it out (0: none; 1 or 2, see
  // kGraphicsCatalogDefaultVersions).
  void setTemplateCatalogByFetch(bool byFetch, int defaultVersion = 0);
  // Full catalog rows by key (at most 8). Thread-safe without coreMutex: it
  // reads only the registry's published lease (an atomic load).
  GraphicsTemplateRegistry::CatalogFetch fetchTemplateCatalog(const std::vector<std::pair<std::string, int>>& keys) const {
    return templates_.fetchCatalog(keys);
  }
  bool hasCue() const;
  // Take: every cued instance whose cue is ready and opted in (rideTake) goes
  // to Program from its cue and leaves Preview. Rehearsal cues stay put.
  // Slots (P2): the most recently cued eligible instance wins against every
  // cue it interacts with (same slot, Lower third / Tile names, Full screen
  // over either); a Tile names winner brings its whole group. The losers stay
  // cued on Preview, untouched.
  // The presented winners are the next cut's riders (P3 Task 3).
  void promoteCuedForTake();
  // The ordinary Take's winners, newest cue first (the P2 walk), without
  // touching anything. promoteCuedForTake shows them oldest first.
  std::vector<std::string> takeWinnerIds() const;
  struct LayoutCue { std::string instanceId; uint64_t revision; };
  std::string unavailableLayoutCue(const std::string& owner, const std::vector<LayoutCue>& cues) const;
  // The second instance id of the first pair of cues that interact (share a
  // capacity-1 effective slot, for tile-names with different groups; Lower
  // third + Tile names under lowerThirdSuspendsTileNames; Full screen + Lower
  // third or Tile names), else "".
  // A guarded layout Take with a conflict is refused whole.
  std::string layoutSlotConflict(const std::vector<LayoutCue>& cues) const;
  // On success the cues are the next cut's riders, and playOutOthers
  // suppresses that cut's tie entries (P3 Task 3).
  bool commitLayoutTake(const std::string& owner, const std::vector<LayoutCue>& cues, bool playOutOthers);
  // Smart move entrance gate (#1421). While held, an instance presented by a
  // cut's tie entry, by promoteCuedForTake or by commitLayoutTake (or a slot
  // wait or pending Show those started) goes on Program but is not drawn and
  // its entrance does not start; a manual Show is never held. A cut while held
  // re-judges held instances by the ordinary rules: one that stays remains
  // held, one that exits (or is hidden, replaced or cleared) leaves Program at
  // once with no exit motion, since it was never seen.
  void holdEntrances();
  // Held instances start their entrance now (startEntrance); a suspended one
  // replays it when restored. Idempotent.
  void releaseEntrances();
  bool entrancesHeld() const { return entrancesHeld_; }
  // Pack motion style (#1420, Task 9): how many styled definitions the resolver worker built (cache misses).
  uint64_t motionStyleResolutions() const { return styleResolver_->resolutions(); }
  // Test seam (review T9-I2): hold the resolver worker so a miss stays pending.
  void pauseMotionStyleResolverForTest(bool paused) { styleResolver_->setPausedForTest(paused); }
  // The longest remaining exit motion among graphics exiting on Program (a
  // cut away, a Hide, a replace, a suspension); 0 when none. Smart move's Clear.
  double exitRemainingMs() const;
  // Scene ties (P3): the one Program scene funnel. MediaCore calls this on every
  // scene load and when a cold-media hold ends. A cut is a change of the settled
  // on-air id; the first id after "unloaded", a repeated id and an unsettled
  // observation are not cuts (GraphicsInstancesSceneTies.cpp).
  void observeProgramScene(const std::string& onAirSceneId, bool settled);
  // Preview projection (P3 Task 4): MediaCore reports the Preview scene. A
  // move to a scene other than the armed graphics-cut-ties scene drops that
  // suppression. publish() then projects which tied rows the cut would enter.
  void observePreviewScene(const std::string& previewSceneId);
  // Tile plates (P4 Task 4, GraphicsInstancesTileNames.cpp): MediaCore calls
  // this once per Program render tick with the Program plan after the Tiles
  // wall advance. It records each plate's tile presence (state, variant, the
  // last placed rect) and stamps presence changes, which fade the plate in or
  // out over kTileNameFadeMs without touching its Program revision. Publishes
  // only when a plate's state, variant or drawn changes. Allocation-free.
  // `frames` (the tick's video frames, as given to append): a plate whose tile
  // is in the plan but whose bound generation has no content frame is hidden
  // (append draws nothing), so it is published undrawn and a later leave has
  // nothing to fade. Null: frames are not checked (tests of placement only).
  void observeTiles(const modules::CompositorRenderPlan& programPlan,
                    const std::vector<modules::VideoFrame>* frames = nullptr);
  // The tile presence fade: 0 -> 1 over kTileNameFadeMs after the tile
  // appeared (present), 1 -> 0 after it went away.
  static double tileFadeAlpha(bool present, double changedMs, double now);
  // Private monitor input, not an instance mutation, cue or Program revision.
  std::optional<modules::CompositorOverlayContent> authoringPreview(const rpc::Json& draft, bool* busy = nullptr);
  // Compile time of the last adopted private authoring revision (Designer timing).
  double authoringCompileMs() const { return authoringCompileMs_; }

 private:
  struct Revision {
    uint64_t number = 1;
    std::string name, title, sourceId;
    compositor::LowerThirdAppearance appearance;
    GraphicsTransition entrance, exit;
    std::string layerMotion = "own";
    // animations.speed (graphics styles slice 11): plays in, out and layer
    // motion this many times as fast. 1 = as authored; never in contentHash.
    double speed = 1;
    std::optional<contracts::SourceInstanceIdentity> binding;
    std::array<uint8_t, 32> contentHash{};
    std::shared_ptr<const GraphicsTemplate> definition;
    std::shared_ptr<const GraphicsTemplateInput> templateInput;
    rpc::Json templateFields,imageReference;
    rpc::Json palette; // resolved show palette (token -> #RRGGBBAA); null = none
    std::shared_ptr<const GraphicsAsset> image;
    std::optional<GraphicsPlacement> placement;
    bool fieldsReady = false;
    // Tile plates (P4): the compact copy of this revision, built from the
    // instance's tile binding (buildCompactRevision) with the same number and
    // its own content hash. Its hash is part of this revision's hash, so a
    // compact change is a content change. Null for every other graphic.
    std::shared_ptr<const Revision> compact;
    // Round 2 (owner defect 2026-12-02): on a compact copy, its name text layer's font size at the 1080 reference (0 when the
    // design has no text layer bound to the `name` field). placeTileName's floor for a scaled plate.
    double nameTextPx = 0;
    // Pack motion style (#1420, Task 9). motionStyle: the pack id the shell sent ("" = none).
    // styled: the definition styled with that pack's style, set only when the style applies
    // (layers "own", the pack has a `motion` block, and the resolver moved something); the
    // revision then draws `styled` (drawnDefinition()), its template-level in/out are none and its hash
    // carries styledKey ("<pack>@<version>"). authoredEntrance/authoredExit keep the in/out the
    // revision had before styling, so a later edit (or a switch to "whole") gets them back
    // (unstyle()). `definition` stays the base template: identity, fields, version, assets.
    std::string motionStyle, styledKey;
    std::shared_ptr<const GraphicsTemplate> styled;
    GraphicsTransition authoredEntrance, authoredExit;
    // Review T9-I2: the styled definition is not resolved yet (a cache miss queued on the
    // resolver worker). The revision is admitted but never offered for preparation; when the
    // result arrives (absorbMotionStyles) it is replaced by its styled (or unstyled, ruling 2)
    // form with the same number. Its hash carries "motionStylePending" so it matches nothing.
    bool stylePending = false;
    double stylePendingSinceMs = 0;  // monotonic ms when it started waiting
  };
  // Round 2: a compact copy shrunk to fit a narrow tile, with its own content identity (so its raster is prepared once at the
  // scaled size and never confused with the designed compact's) and the resource the compositor reported for it.
  struct ScaledCompact {
    std::array<uint8_t, 32> base{};
    double scale = 0;
    std::shared_ptr<const Revision> revision;
    std::shared_ptr<const GraphicsPreparedResource> resource;
  };
  struct Instance {
    std::string id, templateId, scope, label;
    // Scene ties (P3): "only in" sceneIds (+ followScene) for scope "scene",
    // "all except" exceptSceneIds for scope "global".
    GraphicsSceneTies ties;
    // Operator Hide while in its scenes: held down until Program next enters
    // the set (Task 2). tieRefusal: why the last cut did not enter it.
    bool tieHiddenUntilEntry = false;
    std::string tieRefusal;
    bool showByScene = false;
    int rackOrder=0;
    std::shared_ptr<const Revision> draft, cue, pendingCue, program, clockProgramPending;
    std::shared_ptr<GraphicsClockController> clock;
    uint64_t clockConfigurationRevision=1;
    rpc::Json clockRequestedConfiguration;
    std::shared_ptr<const rpc::Json> clockSample;
    std::shared_ptr<const GraphicsPreparedResource> draftResource, cueResource, programResource;
    // Tile plates (P4): the `tile` binding (null for every other graphic) and
    // the prepared compact copy of each revision. A plate revision is ready only
    // when both its full and compact resources are prepared. pendingCueResource
    // holds a pending cue's full resource while its compact is still preparing.
    std::optional<GraphicsTileBinding> tile;
    // Tile presence (P4 Task 4), written by observeTiles. present = the plate's
    // tile is shown in Program's plan; changedMs = when presence last changed
    // (stamped so the fade alpha is continuous; far in the past when a scene
    // change or another tile ends the fade at once); lastRect/lastVariant =
    // where and which copy the plate was placed while present; lastOpacity =
    // its tile's effective opacity then (a leave fades from it); lastTileRect /
    // lastClip = its tile's rect and clip (a fading plate stays inside them).
    // observed: observeTiles has seen it at least once (the first observation
    // is not a change). observedCut: cutSequence_ at the last observation, so a
    // scene change in between is told apart from a leave within a scene.
    // drawn: the last value observeTiles compared for publication.
    struct TileState {
      std::string state = "not-bound";
      TileVariant variant = TileVariant::None;
      bool present = false;
      double changedMs = -1e18;
      modules::CompositorLayerRect lastRect{};
      TileVariant lastVariant = TileVariant::None;
      double lastOpacity = 1.0;
      modules::CompositorLayerRect lastTileRect{}, lastClip{};
      bool lastHasClip = false;
      // lastSolo: placed as a solo shot (frame lower third). Its fade-out is never ended by a layer covering it (the next
      // speaker's picture always does) and it is not clipped to the old layer (the plate sits in the frame, not the layer).
      bool lastSolo = false;
      // S14: a solo <-> tile change while present, stamped by observeTiles at moveMs. append() fades the
      // plate out at moveFrom* over the first half of kTileNameFadeMs and in at its new place over the second.
      // Round 2: the scale of a compact-scaled placement (1 otherwise), now, last placed, and at a move's start.
      double scale = 1.0, lastScale = 1.0, moveFromScale = 1.0;
      double moveMs = -1e18;
      modules::CompositorLayerRect moveFromRect{}, moveFromTileRect{}, moveFromClip{};
      TileVariant moveFromVariant = TileVariant::None;
      bool moveFromSolo = false, moveFromHasClip = false;
      // S10: the instance a "lower-third" plate steps aside for (published as tile.asideFor).
      std::string asideFor;
      // stalled: present, but its bound generation has no content frame this
      // tick, so append() hides it (published undrawn; a leave fades nothing).
      bool stalled = false;
      uint64_t observedCut = 0;
      bool observed = false, drawn = false;
    } tileState;
    // A whileUndrawn Program update waiting for preparation: adopted only if
    // the plate is still undrawn when it is ready (acceptPreparedUpdate).
    bool updateWhileUndrawn = false;
    std::shared_ptr<const GraphicsPreparedResource> draftCompactResource, cueCompactResource, programCompactResource;
    // Round 2: the scaled compact copies this plate draws, one slot per pass (0 = Program, 1 = Preview; round 3: a Preview
    // change never evicts Program's copy), built only when that pass's base copy or scale changes. append() is const, so they
    // are a cache; every append() and observe() caller holds the core's exclusive lock (round 3 audit), so it is never shared.
    mutable std::array<ScaledCompact, 2> scaledCompacts;
    // Round 3 (review M5): the identities of the last copies replaced, so a raster that finishes after its copy left the cache is
    // ignored instead of reaching the draft's readiness.
    mutable std::array<std::array<uint8_t, 32>, 4> retiredScaled{};
    mutable size_t retiredCount = 0, retiredNext = 0;
    std::shared_ptr<const GraphicsPreparedResource> pendingCueResource, pendingCueCompactResource;
    std::string cuePreparation = "unprepared", cueWarning;
    bool cued = false, showPending = false, updatePending = false;
    bool rideTake = true;
    std::string cueOwner;
    bool awaitingEntrance = false, currentlyComposed = false;
    // Smart move gate: on Program, not drawn, entrance not started until
    // releaseEntrances (meaningful only with a Program revision). showByTake:
    // the last Show request came from a Take (promoteCuedForTake or a layout).
    bool entranceHeld = false, showByTake = false;
    // "motion-style-slow" while a revision has waited on its style past kMotionStyleWaitWarnMs.
    std::string motionStyleWarning;
    uint64_t readyRevision = 0;
    uint64_t cueRequestedRevision = 0;
    // Cue order (P2 Task 4): stamped on every accepted Cue. Revisions are
    // stamped at edit time, so re-cueing an older graphic would not make it
    // newer; the Take picks the highest cueSequence per slot.
    uint64_t cueSequence = 0;
    int64_t firstDrawSubmittedFrame = 0;
    // The Program frame its current exit started on: the first draw-submitted fact
    // drawn exiting after a Hide (0 until then; a new entrance clears it).
    int64_t exitStartFrame = 0;
    // #1705: the latency trace of the current exit; #1716: of the Show that put the
    // current Program revision up (0 = not reached yet). firstDrawFrame is the entry's
    // first drawn Program frame (an exit's is exitStartFrame).
    struct LatencyTiming {
      RequestStamp request;
      double appliedMs = 0, firstDrawRenderedMs = 0, firstDrawDeliveredMs = 0;
      double firstDrawTickStartMs = 0, firstDrawPlanBuiltMs = 0;
      int64_t firstDrawFrame = 0;
      ReplyStamp reply;
    };
    LatencyTiming exitTiming, entryTiming;
    // Entrances started on Program (W6): +1 each time the graphic's entrance motion starts. Monotonic, so a replayed entrance
    // shows up in any later snapshot however short it was; an Update without a trigger never moves it.
    uint64_t entrances = 0;
    std::string preparation = "unprepared", warning;
    GraphicsTimeline timeline;
    GraphicsLayerClock layered;
    GraphicsCrawlClock crawlClock, cueCrawlClock;
    std::optional<double> crawlBoundaryMs, socialExpiresAtMs;
    bool crawlComplete = false;
    std::string visibility = "hidden";
    // Slots (P2, spec 6.2). Absent slot = Free; stack = behaves as Free.
    GraphicsSlot slot = GraphicsSlot::Free;
    bool stack = false;
    std::string slotGroup;
    // The slot this instance holds on Program: set by present(), cleared when
    // Program presence ends or the instance is replaced.
    std::optional<GraphicsSlot> occupied;
    // Suspended (Task 2): the ids of the on-air graphics hiding this one (a
    // Full screen over Lower third / Tile names, a Lower third over Tile
    // names). A suspended instance keeps its Program revision, resource and
    // slot, plays its exit, and replays its entrance when the set empties.
    std::set<std::string> suspendedBy;
    // Who replaced this instance and how ("operator", "automation" or
    // "pending-show"); slotRefusal is why this instance's last Show did not
    // reach Program. All cleared when it is next presented.
    std::string replacedBy, replacedVia, slotRefusal;
    // Show intent ordering (newest intent wins) and origin. Stamped when a
    // Show is requested (also when it is left pending); presentedSequence is
    // the stamp of the Show that put the current Program revision up.
    uint64_t showRequestSequence = 0, presentedSequence = 0;
    bool showByAutomation = false;
    // Wait-for-exit replace timing (Task 3). A waiting instance holds its slot
    // (occupied) but is not on Program; slotWaitFor names the graphic whose
    // exit ends last, and the stashed revision/resource are presented when
    // that exit reaches hidden (advanceAnimations -> completeSlotWaits).
    std::string slotWaitFor;
    std::shared_ptr<const Revision> slotWaitRevision;
    std::shared_ptr<const GraphicsPreparedResource> slotWaitResource, slotWaitCompactResource;
    // The slot the wait claimed. The wait presents into it even if the slot
    // metadata changes meanwhile (a slot change applies from the next Show).
    GraphicsSlot slotWaitSlot = GraphicsSlot::Free;
    // The slot this instance left when its exit started (an exiting graphic
    // no longer occupies its slot). Wait timing waits on it; cleared when
    // Program presence ends or the instance is presented again.
    std::optional<GraphicsSlot> exitingFrom;
  };
  static bool validId(const std::string& value);
  std::vector<const Instance*> orderedInstances() const;
  bool revisionCapacity(const std::string& instanceId,const Revision&) const;
  bool nodeCapacity(const std::string& instanceId,const Revision&) const;
  static bool readAnimations(const rpc::Json&, Revision&);
  static bool layered(const Revision&);
  // The definition a revision draws and animates with: `styled` when set, else `definition`.
  static const std::shared_ptr<const GraphicsTemplate>& drawnDefinition(const Revision& revision) {
    return revision.styled ? revision.styled : revision.definition;
  }
  // Pack motion style (#1420, Task 9). unstyle() undoes a previous application (the authored
  // in/out come back); call it on a revision copied from a styled one before reading edits into
  // it. applyMotionStyle() runs after readAnimations/readRevision and before hashRevision: under
  // layers "own" with a pack style that moves something it sets styled/styledKey and makes the
  // template-level in/out none; otherwise (whole, no style, a pack without `motion`, a legacy
  // template the resolver leaves alone) the revision is exactly today's. It only looks the styled
  // definition up (styledLookup); a miss is queued on the resolver worker and the revision waits
  // (stylePending) until absorbMotionStyles() finishes it (review T9-I2: no parse under coreMutex).
  static void unstyle(Revision&);
  void applyMotionStyle(Revision&) const;
  static bool stylePendingOf(const Revision& revision) {
    return revision.stylePending || (revision.compact && revision.compact->stylePending);
  }
  // Cache lookup only (never resolves); null on a miss.
  std::shared_ptr<const GraphicsTemplate> styledLookup(const std::shared_ptr<const GraphicsTemplate>& base,
                                                       const std::shared_ptr<const GraphicsMotionStyle>& style) const;
  void requestStyle(const std::shared_ptr<const GraphicsTemplate>& base,
                    const std::shared_ptr<const GraphicsMotionStyle>& style) const;
  // Takes the resolver's finished results into the cache and replaces every waiting revision
  // whose styles are now known. True when an instance changed. Command owner only.
  bool absorbMotionStyles();
  // A waiting revision older than this is logged once and flagged motion-style-slow.
  static constexpr double kMotionStyleWaitWarnMs = 2000;
  bool checkMotionStyleWaits();
  // "" when `value` (a create/update/thumbnail/draft motionStyle) is null or names an installed
  // pack; else invalid-motion-style (not a string) or graphics-motion-style-unknown.
  std::string motionStyleRefusal(const rpc::Json& value) const;
  void setProgramRevision(Instance&, const std::shared_ptr<const Revision>&);
  static void startEntrance(Instance&, double now);
  void acceptPreparedUpdate(Instance&);
  bool readRevision(const rpc::Json& request, Revision& revision);
  // Template resolution + default Revision shared by instance-create and
  // template-thumbnail. Returns the refusal reason, or "" on success.
  std::string seedRevision(const std::string& templateId, double version, Revision& revision) const;
  static void hashRevision(const std::string& templateId, Revision& revision);
  // Tile plates (P4): seeds `out` from the compact template (seedRevision), then
  // copies the full revision's templateFields (only the field ids the compact
  // template declares), palette, binding, sourceId, speed and animations, and
  // hashes it. Returns "" or the refusal: template-not-found, template-family
  // (not a lower third), or invalid-fields-or-style.
  std::string buildCompactRevision(const Revision& full, const GraphicsTileBinding&, Revision& out) const;
  // The cue's full resource is prepared, and its compact too when it has one.
  static bool cueReady(const Instance&);
  // A pending cue whose full and compact resources are both prepared becomes the cue.
  void promotePendingCue(Instance&);
  modules::CompositorRenderPlanLayer layer(const Instance&, const Revision&, int width, int height) const;
  // Tile plates (P4 Task 4). The placement of a plate revision in `tile`
  // (full, compact or none) and the prepared size of the chosen copy.
  struct PlatePlacement { TilePlacement placement; modules::CompositorLayerRect size{}; const GraphicsPlacement* anchor = nullptr; };
  static PlatePlacement placePlate(const Revision&, const modules::CompositorRenderPlanLayer& tile, int width, int height);
  // Solo names (2026-11-30): the plate at the frame's lower-third spot (placeSoloName), at the full revision's anchor and size.
  static PlatePlacement placeSoloPlate(const Revision&, int width, int height);
  // Round 2: the cached scaled copy of `compact` at `scale` for this plate (built once per base and scale).
  static const ScaledCompact& scaledCompact(const Instance& instance, const Revision& compact, double scale, bool preview);
  // Solo names rulings S7/S10 (no double names): the id of a Lower third-slot graphic on Program (shown, not suspended) that this plate
  // steps aside for: one bound to the plate's person (any placement), or, for a solo plate in the frame's lower third, any one whose
  // rect overlaps it (a Headline, a Q&A, a topic strap). Empty when none. Only asked while lowerThirdSuspendsTileNames is off (the
  // back-compat global rule; the shell defaults it off since S10, the core keeps on for a shell that never configures). O(instances).
  std::string_view stepsAsideFor(const Revision& plate, bool solo, const modules::CompositorLayerRect& plateRect, int width, int height,
                                 double now) const;
  // drawn (Global Constraints): a Program revision, not suspended off screen,
  // and its tile present or still fading out. Unobserved counts as drawn.
  bool tileDrawn(const Instance&, double now) const;
  // Shown while its tile is absent: on Program but nothing on screen (armed),
  // so its entrance runs at once instead of waiting for a first composition.
  static bool tileArmed(const Instance&);
  // graphics-group-trigger: show or hide every member of a Tile names group.
  bool applyGroupTrigger(const std::string& requestId, const rpc::Json& body);
  // Owner defect 2026-12-02: graphics-group-trigger {action:"follow"}, the group's scene ties applied to the scene on Program now
  // (a Name people on screen change for that scene), by the cut's own rules. GraphicsInstancesTileNames.cpp.
  bool applyGroupFollow(const std::string& requestId, const std::string& group);
  // The canvas rect layer() gives a revision (its prepared size). Allocation-free.
  static modules::CompositorLayerRect revisionRect(const Revision&, int width, int height);
  bool finish(const std::string& requestId, bool accepted, const std::string& reason);
  void publish();
  // Returns false when the slot refuses this Show (reason in slotRefusal).
  // adoptPending: a pending Show whose draft just became ready; it keeps the
  // stamp and origin of the moment it was requested.
  bool show(Instance& instance, bool fromCue = false, bool adoptPending = false);
  void stampShowRequest(Instance&);
  GraphicsSlot effectiveSlot(const Instance&) const;
  // Showing both would hide one (same slot, Lower third / Tile names under
  // lowerThirdSuspendsTileNames, Full screen over either). Take arbitration.
  bool slotsInteract(const Instance&, const Instance&) const;
  enum class SlotClaim { Refused, Present, Wait };
  SlotClaim claimSlot(Instance& incoming, bool adoptPending);
  // Wait timing: whether `exiting`'s running exit holds back an entrance in `slot`.
  bool holdsEntrance(const Instance& exiting, GraphicsSlot slot, const Instance& incoming, double now) const;
  static double exitEndsAtMs(const Instance&, double now);
  static void cancelSlotWait(Instance&);
  bool completeSlotWaits();
  // claimed: the slot a completed wait claimed; otherwise the instance's own slot.
  void present(Instance&, std::shared_ptr<const Revision>, std::shared_ptr<const GraphicsPreparedResource>,
               std::shared_ptr<const GraphicsPreparedResource> compactResource,
               std::optional<GraphicsSlot> claimed = std::nullopt);
  void evict(Instance& occupant, const std::string& by, const std::string& via);
  void suspend(Instance& target, const std::string& by);
  void releaseSuspensionsBy(const std::string& id, const std::string& transferTo = {});
  void restore(Instance&);
  static std::string motionPhase(const Instance&, double now);
  static double entranceDurationMs(const Revision&);
  // #1719: an entrance waits for the compositor's composition-eligible fact only when the core cannot
  // vouch that the next composition draws it: a bound subject (drawn only after its picture), a tile
  // plate, or a Program revision without its complete prepared raster. Otherwise it starts at once,
  // like a Hide's exit, and is first drawn on the next render tick.
  static bool entranceAwaitsComposition(const Instance&);
  // The exit the revision plays, wall-clock ms at its speed (layered motion: the end
  // of its staggered layer exits; otherwise the exit transition; 0 for none).
  static double exitDurationMs(const Revision&);
  // Ends Program presence at once, without an exit (trigger clear, a
  // suspended target's hide, a hidden suspended occupant replaced).
  void clearProgram(Instance&);
  void endProgramPresence(Instance&);
  static void clearCue(Instance& instance);
  void startHide(Instance& instance);
  bool updateTemplates();
  bool templateInUse(const std::string& templateId, int templateVersion) const;
  bool advanceAnimations();
  bool updateClocks();
  bool updateAuthoring();
  bool applyAutomation(const modules::ProgramFrame&);
  // Scene ties (P3, GraphicsInstancesSceneTies.cpp). planCut decides, applyCut
  // applies. `refused` maps an entry candidate that did not enter to its reason.
  struct CutPlan {
    std::vector<std::string> enter, exit, hold, release, clear;
    // Tied rows on Program that remain on air through the cut: not played out by a suppressing (PlayOutOthers) layout and not displaced by a
    // rider or an entering tie in an interacting slot.
    std::vector<std::string> stay;
    std::map<std::string, std::string> refused;
    // Follow-scene graphics an operator Hide holds down through this cut (theirs, or their slot group's).
    std::vector<std::string> heldDown;
  };
  // W6 Task 6.2 fix rounds 1-2: the manual "hidden until entry" hold of a slot group (a Tile names row) is group
  // state, never derived from which members survive. Set by an operator group Hide or Clear all while Program is in
  // the group's scenes, or by the shell's re-assert after a core respawn (group trigger "hold"); cleared only by the
  // group Show or by a cut out of the group's scenes. It survives every member being removed and re-created.
  // Bounded (kMaxGroupHolds); read and written on the command and publish paths only, never in append().
  // Fix round 3: each hold keeps the group's ties as last seen on a member, so a cut out of the scenes clears it even
  // while the group has no plates (the re-pin window), and a full table refuses loudly, never evicts.
  static constexpr std::size_t kMaxGroupHolds = 64;
  // Every group with a member can always be held: members are bounded by the instance cap.
  static_assert(kMaxGroupHolds > kMaxGraphicsInstances, "every slot group with a member must fit in the group hold table");
  struct GroupHold { std::optional<GraphicsSceneTies> ties; };
  std::map<std::string, GroupHold> groupHolds_;
  // The ties of a follow-scene member of `group`, or nullopt when it has none.
  std::optional<GraphicsSceneTies> memberTies(const std::string& group) const;
  // False (nothing recorded) when the table is full and `group` is not in it.
  bool holdGroup(const std::string& group);
  // Does a known tie set put Program (or `sceneId`) in the group's scenes? True when nothing is known or no scene is loaded.
  bool groupFollows(const std::string& group, const std::string& sceneId) const;
  bool heldDown(const Instance& instance) const {
    return instance.tieHiddenUntilEntry || (!instance.slotGroup.empty() && groupHolds_.count(instance.slotGroup) != 0);
  }
  CutPlan planCut(const std::string& from, const std::string& to, const std::set<std::string>& riders, bool suppress) const;
  void applyCut(const std::string& from, const std::string& to);
  // The riders a Take from the current state would present: the ordinary
  // Take's winners plus every ready layout cue (a non-empty cueOwner).
  std::set<std::string> projectedRiders() const;
  // publish(): tiePreview_ = planCut(Program, Preview, projectedRiders, nextCut).enter, tieStays_ = its stay.
  void projectPreview();
  // The trigger-hide branch: a suspended graphic already off screen is cleared,
  // anything else plays its own exit. Cancels a pending Show.
  void hideForScene(Instance&);
  // Drops the "@scene" hold and restores the graphic when nothing else hides it.
  void releaseSceneHold(Instance&);
  static bool sceneHeld(const Instance& instance) { return instance.suspendedBy.count(std::string(kSceneHold)) != 0; }
  std::string programSceneId_ = "unloaded";
  // Preview projection (Task 4): the Preview scene, and planCut's enter set for a
  // cut from Program to it, recomputed by publish() and drawn by the Preview pass.
  std::string previewSceneId_;
  std::set<std::string> tiePreview_;
  // planCut's stay set for the same projected cut, published per instance as tieStays.
  std::set<std::string> tieStays_;
  // Preview Q&A blink (owner show 2026-12-25): every change of a tied row's Preview projection while Program and
  // Preview stay the same scenes is a countable signal, never silent. tracePreviewTies keeps each row's last
  // outcome ("entered" or a refusal reason) for the current Program > Preview pair; a new pair re-baselines
  // without a line. The log is rate-limited (kPreviewTieLogBurst lines per kPreviewTieLogWindowMs, the lines
  // it drops counted on the next one); previewTieChanges_ is published on sceneTies.previewTieChanges.
  void tracePreviewTies(bool active, const CutPlan& plan);
  static constexpr double kPreviewTieLogWindowMs = 10000;
  static constexpr int kPreviewTieLogBurst = 6;
  std::string previewTiePair_;
  std::map<std::string, std::string> previewTieOutcomes_;
  uint64_t previewTieChanges_ = 0, previewTieLogDropped_ = 0;
  double previewTieLogWindowStartMs_ = -1;
  int previewTieLogLines_ = 0;
  int64_t lastFrameNumber_ = 0;
  uint64_t cutSequence_ = 0;
  // Take precedence (Task 3). cutRiders_/cutSuppress_: what the last Take
  // presented and whether its layout plays out others; consumed by the next
  // cut, dropped by a settled observation of the same scene (a Take that kept
  // the scene). nextCut*: graphics-cut-ties, for the next cut into that scene.
  std::set<std::string> cutRiders_;
  bool cutSuppress_ = false;
  std::string nextCutSceneId_;
  bool nextCutSuppress_ = false;
  rpc::Json lastCut_;
  bool sceneEntryApplying_ = false;
  // Smart move gate (holdEntrances) and "a Take is presenting" (stampShowRequest -> showByTake).
  bool entrancesHeld_ = false, takeEntryApplying_ = false;
  GraphicsAutomation automation_;
  bool automationApplying_=false;
  uint64_t automationSequence_=0;
  std::function<double()> monotonicMs_;
  RequestStamp requestStamp_;  // #1705: the request being applied
  int64_t tickFrame_ = 0;
  double tickStartMs_ = 0, tickPlanBuiltMs_ = 0;
  std::map<std::string, Instance> instances_;
  struct Operation { std::string clientId, requestId, fingerprint; rpc::Json result; double admittedMs=0; };
  std::deque<Operation> operations_;
  std::string epoch_, pendingClient_, pendingFingerprint_, pendingInstance_;
  std::string pendingThumbnailKey_;  // graphics-template-thumbnail result (P2)
  std::set<std::string> managedFamilies_;
  std::optional<GraphicsSourceCatalog> sources_;
  uint64_t revisionClock_ = 0;
  rpc::Json lastResult_;
  // Instances replaced / suspended by the command being applied; reported on
  // its result and operation record, cleared at the start of apply().
  std::vector<std::string> lastReplaced_, lastSuspended_;
  // graphics-group-trigger's {shown, hidden, refused}; merged into the result.
  rpc::Json lastGroupResult_;
  GraphicsSlotSettings slotSettings_;
  uint64_t showSequence_ = 0;
  uint64_t cueSequence_ = 0;
  GraphicsTemplateRegistry templates_;
  // T3-cv2: styled definitions by (base definition hash, "<pack>@<version>"), least recently used
  // first out, at most kStyledCacheEntries. An entry is reused only for the same base and style
  // objects (a reinstalled template or reloaded pack restyles). Command owner only.
  static constexpr size_t kStyledCacheEntries = 64;
  struct StyledEntry {
    std::string key;
    std::shared_ptr<const GraphicsTemplate> base, styled;
    std::shared_ptr<const GraphicsMotionStyle> style;
  };
  mutable std::list<StyledEntry> styledCache_;
  mutable std::unique_ptr<GraphicsMotionStyleResolver> styleResolver_;
  std::shared_ptr<GraphicsTemplateDraft> authoringCompiler_;
  std::shared_ptr<const void> authoringPublication_;
  double authoringCompileMs_ = 0;
  std::string authoringKey_;
  rpc::Json authoringInput_,authoringState_;
  std::shared_ptr<const GraphicsTemplateRegistry::Publication> templatesPublication_;
  bool templateCatalogByFetch_ = false;
  int catalogDefaultVersion_ = 0;
  rpc::Json snapshot_ = rpc::Json::Object{{"schemaVersion", 1}, {"instances", rpc::Json::Array{}}};
};
}  // namespace corevideo::graphics
