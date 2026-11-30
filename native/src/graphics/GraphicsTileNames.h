#pragma once

// Smart tile names (graphics operate P4). Header-only and portable: standard
// library and rpc::Json only, no platform types, no std::format.
//
// A tile plate is an ordinary graphics instance in the Tile names slot, bound
// to one person (a source binding), that also names a compact template. The
// core prepares the compact copy beside the full plate and picks one per frame
// from the size of the person's tile (Task 3).

#include "graphics/GraphicsSlots.h"
#include "rpc/Json.h"

#include <cmath>
#include <optional>
#include <string>

namespace corevideo::graphics {

// The wire `tile` object: {"compactTemplateId": string, "compactTemplateVersion": number}.
struct GraphicsTileBinding {
  std::string compactTemplateId;
  int compactTemplateVersion = 0;
  bool operator==(const GraphicsTileBinding&) const = default;
};

inline constexpr const char* kInvalidTileBinding = "invalid-tile-binding";

// Reads `tile` from a graphics-instance-create / -update body.
// - absent: "" and `out` is untouched (an update keeps the instance's tile);
// - null: "" and `out` is cleared;
// - an object with exactly the two keys, a non-empty id (at most 256 bytes, no
//   NUL) and an integer version 1..INT_MAX, on an instance whose effective slot
//   is Tile names and that has a source binding: "" and `out` is set.
// Anything else is "invalid-tile-binding". Whether the compact template
// resolves as a lower third is checked by the caller against the catalog.
inline std::string readGraphicsTileBinding(const rpc::Json& body, GraphicsSlot effectiveSlot, bool hasBinding,
                                           std::optional<GraphicsTileBinding>& out) {
  const auto* tile = body.get("tile");
  if (!tile) return {};
  if (tile->isNull()) { out.reset(); return {}; }
  if (!tile->isObject() || tile->asObject().size() != 2) return kInvalidTileBinding;
  const auto* id = tile->get("compactTemplateId");
  const auto* version = tile->get("compactTemplateVersion");
  if (!id || !version || !id->isString() || !version->isNumber()) return kInvalidTileBinding;
  const auto& text = id->asString();
  if (text.empty() || text.size() > 256 || text.find('\0') != std::string::npos) return kInvalidTileBinding;
  const double number = version->asNumber();
  if (!std::isfinite(number) || std::floor(number) != number || number < 1 || number > 2147483647.) return kInvalidTileBinding;
  if (effectiveSlot != GraphicsSlot::TileNames || !hasBinding) return kInvalidTileBinding;
  out = GraphicsTileBinding{text, int(number)};
  return {};
}

}  // namespace corevideo::graphics
