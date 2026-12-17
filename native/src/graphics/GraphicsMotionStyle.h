#pragma once

#include "graphics/GraphicsMotion.h"
#include "graphics/GraphicsTemplate.h"
#include "rpc/Json.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Pack motion style (#1420), layer roles. A layer's optional `role` key names
// what it is for (plate, primary text, ...) so a pack's motion style can move
// layers by role instead of by id. The vocabulary is closed; the template
// loader refuses anything else with `template-layer-role`.
namespace corevideo::graphics {

inline constexpr std::array<std::string_view, 8> kGraphicsLayerRoles{
    "plate", "accent", "primary", "secondary", "label", "media", "decoration", "crawl"};

bool isGraphicsLayerRole(std::string_view role);

struct GraphicsLayerRoleAssignment {
  std::string nodeId, role;
  bool inferred = false;  // true when `role` came from inference, not the document
};

// One assignment per node of `nodes`, in `nodes` order. `role` is empty when
// the node has none. Precedence: explicit `role` > field binding (name,
// question, asker -> primary; title, location, topic -> secondary; label ->
// label) > kind (image -> media, crawl -> crawl) > a shape whose box contains a
// text node's box (0.5 px tolerance) -> plate > any other shape -> accent. A
// group without a `role` takes the role of its largest descendant shape when
// that shape contains a descendant text node, otherwise none. `nodes` is the
// default-field layout (GraphicsTemplate::defaultLayout()), so a role never
// depends on the text a cue happens to carry.
std::vector<GraphicsLayerRoleAssignment> resolveLayerRoles(const rpc::Json& document,
                                                           const std::vector<GraphicsNodeGeometry>& nodes);

// Pack motion style (#1420), the pack.json `motion` block. A style names one
// move per layer role plus the order and gap the roles build in; the resolver
// (Task 3) turns it into ordinary per-layer motion. A pack with no `motion`
// block has no style (the reader is never asked for one).
struct GraphicsRoleMove {
  GraphicsLayerMotion motion;
  std::string staggerBy;  // "" | "line" | "word"
  double staggerMs = 0;
  bool operator==(const GraphicsRoleMove&) const = default;
};

struct GraphicsMotionPhaseStyle {
  std::vector<std::string> order;  // roles, first to last; never empty in a style the reader returns
  double gapMs = 0;
  std::map<std::string, GraphicsRoleMove> roles;
  // Family merge needs to know whether the block gave a gap (order is given
  // when non-empty). Reader-set; code building a style by hand sets gapMs and
  // may leave this false, which only matters inside a family block.
  bool hasGap = false;
  bool operator==(const GraphicsMotionPhaseStyle&) const = default;
};

struct GraphicsMotionStyleBody {
  std::optional<GraphicsMotionPhaseStyle> in;
  bool mirrorOut = true;  // false when `out` carries its own roles
  double outSpeed = 1;    // 0.25..4, mirror only
  std::optional<GraphicsMotionPhaseStyle> out;
  // Reader bookkeeping for the family merge: which `out` keys the block gave.
  bool hasMirror = false, hasSpeed = false;
  bool operator==(const GraphicsMotionStyleBody&) const = default;
};

struct GraphicsMotionStyle {
  std::string packId, packVersion;
  GraphicsMotionStyleBody base;
  std::map<std::string, GraphicsMotionStyleBody> families;  // keyed by motion family
};

inline constexpr double kGraphicsMotionOutSpeedMin = 0.25, kGraphicsMotionOutSpeedMax = 4;

// Reads and validates a pack's `motion` object. On refusal returns false and
// `error` is "<name>: <detail>" with name one of pack-motion-shape,
// pack-motion-role-unknown, pack-motion-order, pack-motion-move,
// pack-motion-out-speed, pack-motion-too-long, pack-motion-tile-name-stagger.
bool readGraphicsMotionStyle(const rpc::Json& value, const std::string& packId, const std::string& packVersion,
                             GraphicsMotionStyle& out, std::string& error);

// The style a template of `family` plays: the family entry merged over the base
// (the `tile-name` body always has its stagger dropped; a family that mirrors its out drops the base's own out roles)
// (its in/out replace order and gapMs only when they give them; its roles
// override the base's per role). An unknown family is the base.
GraphicsMotionStyleBody motionStyleBodyFor(const GraphicsMotionStyle& style, const std::string& family);

// metadata.motionFamily, else "tile-name" when metadata.tileName is set, else the document's `family`.
std::string motionFamilyOf(const rpc::Json& templateDocument);

// Pack motion style resolution (#1420, Task 3): a role style turned into
// ordinary per-layer `animations` on a copy of the template document. The
// rules (docs/reference/graphics-playout.md "Pack motion style resolution"):
//  1. legacy skip: a template with layer animations and no explicit `role` is
//     left untouched (applied = false);
//  2. role motion goes on the highest node carrying a role; same-role and
//     role-less descendants ride it; a role-less group (no motion of its own)
//     whose two or more role-bearing children share one role carries it;
//     `decoration` rides, and so does `crawl` unless the `crawl` family names a
//     crawl move;
//  3. a role starts gapMs after the previous present role in `order` (a role is
//     present when a unit owner carries it and the phase has a move for it);
//  4. a layer's own `in` / `out` is kept, only the missing phase is filled;
//  5. a mirrored out reverses the present order with the same gaps, divides
//     start and duration by `speed`, swaps ease-in/ease-out and back-out ->
//     ease-in;
//  6. a role stagger goes only on a text unit owner without animations of its
//     own; word on a wrap-then-ellipsis text becomes line;
//  7. more than the cap (16, tile-name 5) authored units folds the lowest
//     priority roles (last in `order`) until it fits; explicit units stay;
//  8. the template-level in/out become `none`;
//  9. metadata.motionStyle = "<packId>@<packVersion>".
// Ruling T3-cv1: a top-level layer the style leaves without an in (or out),
// i.e. no role, decoration, or a moveless or folded role, gets a synthesized
// fade for that phase instead of cutting: in from 0 ms for the duration of the
// first role in `order` with a move; out ending when the last out unit ends,
// same duration. These fades fold first under the cap (last layer first).
inline constexpr size_t kGraphicsMotionStyleUnitCap = 16, kGraphicsMotionStyleTileNameUnitCap = 5;
struct GraphicsStyledDocument {
  rpc::Json document;
  bool applied = false;
  std::vector<std::string> foldedRoles;  // in fold order
  std::vector<std::string> notes;        // e.g. a stagger skipped because its text does not own its unit
};
// Pure document -> document. `out.document` is an unchanged copy of the base
// document when nothing applied. False (with `error`) only when the base cannot be read.
bool applyGraphicsMotionStyle(const GraphicsTemplate& base, const GraphicsMotionStyle& style,
                              GraphicsStyledDocument& out, std::string& error);
// Loads the styled document with base->assets(). Returns `base` itself when
// nothing applied or the styled document fails to load; that failure is logged
// "[graphics-motion-style] <id>@<v> <pack>: not applied: <reason>". Folding is
// logged "[graphics-motion-style] <id>@<v> <pack>: folded <roles> (cap N)".
// Call per instance (spec 8.1.1), never at template load.
std::shared_ptr<const GraphicsTemplate> styleTemplate(const std::shared_ptr<const GraphicsTemplate>& base,
                                                      const GraphicsMotionStyle& style);

// Review T9-I2: styleTemplate costs ~1.4 ms on the largest shipped template (a full
// GraphicsTemplate::load), so it never runs on the control owner. This worker resolves
// (base, style) pairs on its own thread; GraphicsInstances queues a pair on a cache miss
// and takes the results when it next runs. Its mutex guards only the queues (no work
// and no logging under it). Duplicate requests for a queued pair are dropped.
class GraphicsMotionStyleResolver {
 public:
  struct Result {
    std::shared_ptr<const GraphicsTemplate> base, styled;  // styled == base: nothing applied
    std::shared_ptr<const GraphicsMotionStyle> style;
  };
  // The worker starts here, so the first miss (possibly under the caller's lock) never creates a thread.
  GraphicsMotionStyleResolver();
  ~GraphicsMotionStyleResolver();
  GraphicsMotionStyleResolver(const GraphicsMotionStyleResolver&) = delete;
  GraphicsMotionStyleResolver& operator=(const GraphicsMotionStyleResolver&) = delete;
  void request(std::shared_ptr<const GraphicsTemplate> base, std::shared_ptr<const GraphicsMotionStyle> style);
  // Finished results since the last call; empty (and no lock taken) when there are none.
  std::vector<Result> take();
  uint64_t resolutions() const { return resolutions_.load(std::memory_order_acquire); }
  // Test seam: while paused the worker resolves nothing.
  void setPausedForTest(bool paused);
 private:
  void run();
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Result> queue_;
  std::vector<Result> done_;
  std::atomic<bool> hasDone_{false};
  std::atomic<uint64_t> resolutions_{0};
  bool stopping_ = false, paused_ = false;
  std::thread worker_;
};

}  // namespace corevideo::graphics
