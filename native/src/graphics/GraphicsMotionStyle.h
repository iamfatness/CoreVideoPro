#pragma once

#include "graphics/GraphicsMotion.h"
#include "graphics/GraphicsTemplate.h"
#include "rpc/Json.h"
#include <array>
#include <map>
#include <optional>
#include <string>
#include <string_view>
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

}  // namespace corevideo::graphics
