#pragma once

// Smart tile names (graphics operate P4). Header-only and portable: standard
// library and rpc::Json only, no platform types, no std::format.
//
// A tile plate is an ordinary graphics instance in the Tile names slot, bound
// to one person (a source binding), that also names a compact template. The
// core prepares the compact copy beside the full plate and picks one per frame
// from the size of the person's tile (Task 3).

#include "compositor/TilesNameLine.h"
#include "graphics/GraphicsPlacement.h"
#include "graphics/GraphicsSlots.h"
#include "modules/Interfaces.h"
#include "rpc/Json.h"

#include <algorithm>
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

// ---------------------------------------------------------------------------
// Per-frame placement (Task 3). Every px value is in the 1080-line reference
// space the templates are authored in; a canvas fraction converts with
// height * 1080 and width * 1080 * aspect.

inline constexpr double kTileNameReferenceLines = 1080.0;
// Below this tile height the compact plate is used.
inline constexpr double kTileNameCompactBelowPx = 180.0;
// Below this tile height no plate is drawn (and the layer is not a tile).
inline constexpr double kTileNameHardMinimumPx = 90.0;
// The smallest inset of a plate from its tile's edge.
inline constexpr double kTileNameMinInsetPx = 16.0;
// A video layer covering at least this share of the canvas is a background,
// never a tile.
inline constexpr double kTileNameBackgroundShare = 0.95;
// Tile presence fades (Task 4).
inline constexpr double kTileNameFadeMs = 200.0;
// Float rects carry ~1e-7 of rounding; a 90 px tile must still be a 90 px tile.
inline constexpr double kTileNamePxEpsilon = 1e-3;

// A plate's prepared size at the 1080-line reference.
struct TilePlateSize { double widthPx = 0, heightPx = 0; };
enum class TileVariant { None, Full, Compact };
struct TilePlacement {
  TileVariant variant = TileVariant::None;
  modules::CompositorLayerRect rect{0.f, 0.f, 0.f, 0.f};
  std::string state;  // "shown" or "too-small"
};

// The share of the canvas a rect covers, clipped to the canvas.
inline double tileNameCanvasShare(const modules::CompositorLayerRect& r) {
  if (!std::isfinite(r.x) || !std::isfinite(r.y) || !std::isfinite(r.width) || !std::isfinite(r.height)) return 0.0;
  const double w = std::clamp(double(r.x) + r.width, 0.0, 1.0) - std::clamp(double(r.x), 0.0, 1.0);
  const double h = std::clamp(double(r.y) + r.height, 0.0, 1.0) - std::clamp(double(r.y), 0.0, 1.0);
  return w > 0.0 && h > 0.0 ? w * h : 0.0;
}

// A visible video layer: not overlay content, not a fill, not a glow pass,
// opacity above 0.
inline bool tileNameVisibleVideo(const modules::CompositorRenderPlanLayer& layer) {
  return !layer.hasOverlayContent && !layer.hasFillColor && !layer.tilesDecoration.glowPass && layer.opacity > 0.f;
}

// A tile (Global Constraints): a visible video layer with a participantId or
// a mediaAssetId, at least 90 px tall, covering less than 0.95 of the canvas.
// `canvasAspect` is accepted for symmetry with placeTileName; the thresholds
// are heights and canvas shares, which do not depend on it.
inline bool isTileLayer(const modules::CompositorRenderPlanLayer& layer, double canvasAspect) {
  (void)canvasAspect;
  if (!tileNameVisibleVideo(layer)) return false;
  if (layer.participantId.empty() && layer.mediaAssetId.empty()) return false;
  if (!(double(layer.rect.height) * kTileNameReferenceLines + kTileNamePxEpsilon >= kTileNameHardMinimumPx)) return false;
  const double share = tileNameCanvasShare(layer.rect);
  return share > 0.0 && share < kTileNameBackgroundShare;
}

// Multi-up (ruling 4): at least two tiles.
inline bool isMultiUp(const modules::CompositorRenderPlan& plan) {
  const double aspect = plan.height > 0 ? double(plan.width) / double(plan.height) : 16.0 / 9.0;
  int tiles = 0;
  for (const auto& layer : plan.layers)
    if (isTileLayer(layer, aspect) && ++tiles >= 2) return true;
  return false;
}

// A layer a plate may ride: participant-video only (never a screen share, a
// clip or a fill), visible, of that person, and not a background.
inline bool tileNamePersonCandidate(const modules::CompositorRenderPlanLayer& layer, const std::string& frameId) {
  if (frameId.empty() || layer.kind != "participant-video" || layer.participantId != frameId) return false;
  if (!tileNameVisibleVideo(layer)) return false;
  const double share = tileNameCanvasShare(layer.rect);
  return share > 0.0 && share < kTileNameBackgroundShare;
}

// Of two candidates of one person, true when `next` should replace `best`:
// the larger area wins; within 1 % of each other the more opaque one wins (a
// mid-transition frame carries both scenes' layers of the person).
inline bool tileNamePrefer(const modules::CompositorRenderPlanLayer& next, const modules::CompositorRenderPlanLayer& best) {
  const double a = tileNameCanvasShare(next.rect), b = tileNameCanvasShare(best.rect);
  if (std::abs(a - b) <= 0.01 * std::max(a, b) && next.opacity != best.opacity) return next.opacity > best.opacity;
  return a > b;
}

// The person's tile: the largest participant-video layer of that person,
// preferring the highest opacity when areas tie within 1 %. Null when none.
// Height is not required here: a too-small tile is found, then placed as
// too-small by placeTileName.
inline const modules::CompositorRenderPlanLayer* personTile(const modules::CompositorRenderPlan& plan,
                                                            const std::string& frameId) {
  const modules::CompositorRenderPlanLayer* best = nullptr;
  for (const auto& layer : plan.layers)
    if (tileNamePersonCandidate(layer, frameId) && (!best || tileNamePrefer(layer, *best))) best = &layer;
  return best;
}

inline bool tileNameAnchorLeft(const std::string& anchor) { return anchor.find("left") != std::string::npos; }
inline bool tileNameAnchorRight(const std::string& anchor) { return anchor.find("right") != std::string::npos; }
inline bool tileNameAnchorUpper(const std::string& anchor) { return anchor.find("upper") != std::string::npos; }
inline bool tileNameAnchorLower(const std::string& anchor) { return anchor.find("lower") != std::string::npos; }

// Places a plate inside its tile.
// - Variant: full when the tile is at least 180 px tall and the full width
//   plus 2 x inset fits the tile width; else compact when the tile is at
//   least 90 px tall and the compact width plus 2 x inset fits (ruling 1);
//   else none ("too-small").
// - Inset per axis: max(16, |anchor.x| or |anchor.y|, decorationInsetPx).
// - The rect is widthPx/(1080*aspect) by heightPx/1080, at anchor.anchor
//   inside the tile. Allocation-free (both state words fit the SSO buffer).
// The tile's clipRect, when it has one, is carried onto the plate layer by
// the caller (GraphicsInstances::append) as the plate's own hard clip, so the
// prepared raster is never resized.
inline TilePlacement placeTileName(const modules::CompositorLayerRect& tile, double canvasAspect, TilePlateSize full,
                                   TilePlateSize compact, const GraphicsPlacement& anchor, double decorationInsetPx) {
  TilePlacement out;
  out.state = "too-small";
  if (!std::isfinite(canvasAspect) || !(canvasAspect > 0.0) || !std::isfinite(tile.x) || !std::isfinite(tile.y) ||
      !std::isfinite(tile.width) || !std::isfinite(tile.height) || !(tile.width > 0.f) || !(tile.height > 0.f))
    return out;
  const double unitX = kTileNameReferenceLines * canvasAspect;  // reference px per canvas width
  const double tileW = double(tile.width) * unitX, tileH = double(tile.height) * kTileNameReferenceLines;
  const double deco = std::isfinite(decorationInsetPx) ? std::max(0.0, decorationInsetPx) : 0.0;
  const double insetX = std::max({kTileNameMinInsetPx, std::isfinite(anchor.x) ? std::abs(anchor.x) : 0.0, deco});
  const double insetY = std::max({kTileNameMinInsetPx, std::isfinite(anchor.y) ? std::abs(anchor.y) : 0.0, deco});
  const auto fits = [&](const TilePlateSize& size) {
    return std::isfinite(size.widthPx) && std::isfinite(size.heightPx) && size.widthPx > 0.0 && size.heightPx > 0.0 &&
           size.widthPx + 2.0 * insetX <= tileW + kTileNamePxEpsilon;
  };
  TilePlateSize size;
  if (tileH + kTileNamePxEpsilon >= kTileNameCompactBelowPx && fits(full)) {
    out.variant = TileVariant::Full;
    size = full;
  } else if (tileH + kTileNamePxEpsilon >= kTileNameHardMinimumPx && fits(compact)) {
    out.variant = TileVariant::Compact;
    size = compact;
  } else {
    return out;
  }
  const double w = size.widthPx / unitX, h = size.heightPx / kTileNameReferenceLines;
  const double ix = insetX / unitX, iy = insetY / kTileNameReferenceLines;
  const double x = tileNameAnchorLeft(anchor.anchor)    ? double(tile.x) + ix
                   : tileNameAnchorRight(anchor.anchor) ? double(tile.x) + tile.width - ix - w
                                                        : double(tile.x) + (double(tile.width) - w) / 2.0;
  const double y = tileNameAnchorUpper(anchor.anchor)   ? double(tile.y) + iy
                   : tileNameAnchorLower(anchor.anchor) ? double(tile.y) + tile.height - iy - h
                                                        : double(tile.y) + (double(tile.height) - h) / 2.0;
  out.rect = {float(x), float(y), float(w), float(h)};
  out.state = "shown";
  return out;
}

// A tile layer's decoration inset in reference px: the Tiles border stroke
// plus the bite of a rounded corner (TilesDecoration is canvas px).
inline double tileNameDecorationInsetPx(const modules::CompositorRenderPlanLayer& tile, int canvasHeight) {
  if (!tile.tilesDecoration.enabled || canvasHeight <= 0) return 0.0;
  const double scale = kTileNameReferenceLines / double(canvasHeight);
  return compositor::tilesNameInsetPx(0.0, double(tile.tilesDecoration.borderWidth) * scale,
                                      double(tile.tilesDecoration.radius) * scale);
}

}  // namespace corevideo::graphics
