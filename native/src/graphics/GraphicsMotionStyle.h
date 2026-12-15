#pragma once

#include "graphics/GraphicsTemplate.h"
#include "rpc/Json.h"
#include <array>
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

}  // namespace corevideo::graphics
