#pragma once

// Graphics slots (graphics operate P2, spec 6.2). Every instance has a slot;
// showing an instance in an occupied slot replaces the occupant with the
// occupant's own exit. `free` (the default when a command names no slot) has
// unlimited capacity; every other slot holds one instance, except `tile-names`
// which holds one group (members share `slotGroup`). Standard library only:
// shared with the Mac core.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace corevideo::graphics {

enum class GraphicsSlot {
  LowerThird,
  TileNames,
  CornerTopLeft,
  CornerTopRight,
  CornerBottomLeft,
  CornerBottomRight,
  Scoreboard,
  Ticker,
  Clock,
  FullScreen,
  Free
};

// Wire strings, a closed enum. Order matches GraphicsSlot.
inline constexpr std::array<std::string_view, 11> kGraphicsSlotNames{
    "lower-third", "tile-names", "corner-tl", "corner-tr", "corner-bl", "corner-br",
    "scoreboard",  "ticker",     "clock",     "full-screen", "free"};

inline std::string_view graphicsSlotName(GraphicsSlot slot) {
  const auto index = static_cast<std::size_t>(slot);
  return index < kGraphicsSlotNames.size() ? kGraphicsSlotNames[index] : std::string_view{"free"};
}

inline std::optional<GraphicsSlot> parseGraphicsSlot(std::string_view value) {
  for (std::size_t index = 0; index < kGraphicsSlotNames.size(); ++index)
    if (kGraphicsSlotNames[index] == value) return static_cast<GraphicsSlot>(index);
  return std::nullopt;
}

// Whether two graphics in these slots can both be on Program at once (false)
// or showing one hides the other (true). The one table, shared by Take
// arbitration, the guarded layout refusal and (mirrored in the shell's
// GraphicsSlots.Interact) the layout pre-check; both sides are judged against
// contracts/graphics-slot-interactions.fixtures.json.
inline bool graphicsSlotsInteract(GraphicsSlot a, GraphicsSlot b, bool sameTileGroup, bool lowerThirdSuspendsTileNames) {
  if (a == GraphicsSlot::Free || b == GraphicsSlot::Free) return false;
  if (a == b) return !(a == GraphicsSlot::TileNames && sameTileGroup);
  const auto pair = [&](GraphicsSlot x, GraphicsSlot y) { return (a == x && b == y) || (a == y && b == x); };
  if (pair(GraphicsSlot::LowerThird, GraphicsSlot::TileNames)) return lowerThirdSuspendsTileNames;
  return pair(GraphicsSlot::FullScreen, GraphicsSlot::LowerThird) || pair(GraphicsSlot::FullScreen, GraphicsSlot::TileNames);
}

// Per-show slot behaviour. waitForExit=false is replaceTiming "overlap": the
// new entrance starts when the occupant's exit starts.
struct GraphicsSlotSettings {
  bool waitForExit = false;
  bool lowerThirdSuspendsTileNames = true;
  bool configured = false;
  uint64_t revision = 0;
};

}  // namespace corevideo::graphics
