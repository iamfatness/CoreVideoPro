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
// CompactScaled (round 2, owner defect 2026-12-02): the compact plate shrunk uniformly to fit a narrow tile (TilePlacement::scale).
enum class TileVariant { None, Full, Compact, CompactScaled };
inline const char* tileVariantName(TileVariant variant) {
  return variant == TileVariant::Full ? "full" : variant == TileVariant::Compact ? "compact"
       : variant == TileVariant::CompactScaled ? "compact-scaled" : "";
}
// Round 2 floors for a scaled compact plate, at the 1080-line reference: the scaled name text (the compact design's name font
// size x scale) at least kTileNameScaledMinTextPx, or, for a design with no identifiable name text layer, the scaled plate height
// at least kTileNameScaledMinPlatePx.
inline constexpr double kTileNameScaledMinTextPx = 16.0;
inline constexpr double kTileNameScaledMinPlatePx = 24.0;
// A scale is quantized down to this step, so one wall geometry is one raster (never one per float wobble).
inline constexpr double kTileNameScaleStep = 256.0;
struct TilePlacement {
  TileVariant variant = TileVariant::None;
  double scale = 1.0;  // < 1 only for CompactScaled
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

// Two effective opacities closer than this are a tie.
inline constexpr double kTileNameOpacityTie = 1e-3;

// A fill layer above `layer` that covers it hides it by its own opacity: a
// dip transition's colour layer sits over the outgoing scene, whose layers
// keep opacity 1 underneath (MediaCore applyTakeTransition).
inline bool tileNameOccludes(const modules::CompositorRenderPlanLayer& fill, const modules::CompositorRenderPlanLayer& layer) {
  if (!fill.hasFillColor || fill.hasOverlayContent || fill.hasClipRect || !(fill.opacity > 0.f) || fill.order <= layer.order) return false;
  constexpr float e = 1e-5f;
  return fill.rect.x <= layer.rect.x + e && fill.rect.y <= layer.rect.y + e &&
         fill.rect.x + fill.rect.width >= layer.rect.x + layer.rect.width - e &&
         fill.rect.y + fill.rect.height >= layer.rect.y + layer.rect.height - e;
}

// The tile a plate rides and the opacity it is drawn at.
struct PersonTile {
  const modules::CompositorRenderPlanLayer* layer = nullptr;
  double opacity = 0;  // multiply the plate's own opacity by this
};

// ---------------------------------------------------------------------------
// Solo shots (owner ruling 2026-11-30, "Tile names covers solo shots"). In a
// plan that is not multi-up, the person whose camera is the main picture gets
// the FULL plate at the frame's lower-third position (inside the action-safe
// margin), not inset in a tile.

// The action-safe margin per axis: 96 x 54 px at 1920x1080, the default
// placement of an ordinary lower third.
inline constexpr double kTileNameSafeShare = 0.05;
// A person is the main picture while no other picture is larger by more than this share of it.
inline constexpr double kTileNameDominanceSlack = 0.01;

// A layer that competes for the main picture: visible picture content (a
// camera, a share, a clip), never a scene background, a fill, a glow pass or
// an overlay.
inline bool tileNameMainPictureCandidate(const modules::CompositorRenderPlanLayer& layer) {
  if (!tileNameVisibleVideo(layer)) return false;
  if (layer.kind == "media-background" || layer.kind == "tiles-background") return false;
  if (layer.participantId.empty() && layer.mediaAssetId.empty()) return false;
  return tileNameCanvasShare(layer.rect) > 0.0;
}

// The largest canvas share any main-picture layer of the plan covers.
inline double tileNameLargestPictureShare(const modules::CompositorRenderPlan& plan) {
  double largest = 0;
  for (const auto& layer : plan.layers)
    if (tileNameMainPictureCandidate(layer)) largest = std::max(largest, tileNameCanvasShare(layer.rect));
  return largest;
}

// A layer a solo plate may ride: that person's participant-video, visible, at
// least 90 px tall, and the main picture (as large as the largest picture,
// within kTileNameDominanceSlack). A full-frame camera qualifies. In a
// multi-up plan only a full-canvas person (a background, never a tile) is a
// solo shot: a host behind picture-in-picture guests (ruling S13).
inline bool tileNameSoloCandidate(const modules::CompositorRenderPlanLayer& layer, const std::string& frameId, double largestShare,
                                  bool multiUp = false) {
  if (frameId.empty() || layer.kind != "participant-video" || layer.participantId != frameId) return false;
  if (!tileNameVisibleVideo(layer)) return false;
  if (!(double(layer.rect.height) * kTileNameReferenceLines + kTileNamePxEpsilon >= kTileNameHardMinimumPx)) return false;
  const double share = tileNameCanvasShare(layer.rect);
  if (multiUp && share < kTileNameBackgroundShare) return false;
  return share > 0.0 && share >= largestShare * (1.0 - kTileNameDominanceSlack);
}

// Resolves the person's tile among the layers `eachCandidate` visits, with the
// fill layers `eachFill` visits as occluders. Allocation-free.
// - Effective opacity of a layer: its opacity times (1 - opacity) of every
//   fill above it that covers it.
// - The most opaque layer wins; on a tie the larger area (beyond 1 %); on a
//   tie again the topmost (higher order, then later in the plan). So during a
//   fade or dip the plate rides the copy the viewer mostly sees, and in a wipe
//   (equal areas, both opaque) the incoming copy, whose reveal clip the plate
//   then carries, so it is wiped in with its tile.
// - Drawn opacity: the winner's effective opacity, less the runner-up's when
//   the runner-up is itself fading (below 1). The plate therefore fades out
//   on the old copy and in on the new one and changes copy at zero opacity:
//   no snap. In steady state (one copy, or duplicates at opacity 1) it is 1.
// `accept` decides which layers may be ridden (tileNamePersonCandidate for a
// tile, tileNameSoloCandidate for a solo shot).
template <class Accept, class Candidates, class Fills>
PersonTile resolvePersonLayer(Accept&& accept, Candidates&& eachCandidate, Fills&& eachFill) {
  PersonTile best;
  double bestArea = 0, runnerUp = 0;
  eachCandidate([&](const modules::CompositorRenderPlanLayer& layer) {
    if (!accept(layer)) return;
    double opacity = std::clamp(double(layer.opacity), 0.0, 1.0);
    eachFill([&](const modules::CompositorRenderPlanLayer& fill) {
      if (tileNameOccludes(fill, layer)) opacity *= 1.0 - std::clamp(double(fill.opacity), 0.0, 1.0);
    });
    const double area = tileNameCanvasShare(layer.rect);
    bool take = false;
    if (!best.layer) take = true;
    else if (std::abs(opacity - best.opacity) > kTileNameOpacityTie) take = opacity > best.opacity;
    else if (std::abs(area - bestArea) > 0.01 * std::max(area, bestArea)) take = area > bestArea;
    else take = layer.order >= best.layer->order;
    if (take) {
      if (best.layer) runnerUp = std::max(runnerUp, best.opacity);
      best.layer = &layer; best.opacity = opacity; bestArea = area;
    } else {
      runnerUp = std::max(runnerUp, opacity);
    }
  });
  if (best.layer && runnerUp < 1.0 - kTileNameOpacityTie) best.opacity = std::max(0.0, best.opacity - runnerUp);
  return best;
}

template <class Candidates, class Fills>
PersonTile resolvePersonTile(const std::string& frameId, Candidates&& eachCandidate, Fills&& eachFill) {
  return resolvePersonLayer([&](const modules::CompositorRenderPlanLayer& layer) { return tileNamePersonCandidate(layer, frameId); },
                            eachCandidate, eachFill);
}

inline PersonTile resolvePersonTile(const modules::CompositorRenderPlan& plan, const std::string& frameId) {
  const auto each = [&](const auto& visit) { for (const auto& layer : plan.layers) visit(layer); };
  return resolvePersonTile(frameId, each, each);
}

// The solo layer of a person in a plan that is not multi-up (null when the
// person is not the main picture). Same opacity rules as resolvePersonTile.
inline PersonTile resolveSoloPerson(const modules::CompositorRenderPlan& plan, const std::string& frameId) {
  const double largest = tileNameLargestPictureShare(plan);
  const bool multiUp = isMultiUp(plan);
  const auto each = [&](const auto& visit) { for (const auto& layer : plan.layers) visit(layer); };
  return resolvePersonLayer([&](const modules::CompositorRenderPlanLayer& layer) { return tileNameSoloCandidate(layer, frameId, largest, multiUp); },
                            each, each);
}

// The person's tile (see resolvePersonTile). Null when none. Height is not
// required here: a too-small tile is found, then placed as too-small.
inline const modules::CompositorRenderPlanLayer* personTile(const modules::CompositorRenderPlan& plan,
                                                            const std::string& frameId) {
  return resolvePersonTile(plan, frameId).layer;
}

inline bool tileNameAnchorLeft(const std::string& anchor) { return anchor.find("left") != std::string::npos; }
inline bool tileNameAnchorRight(const std::string& anchor) { return anchor.find("right") != std::string::npos; }
inline bool tileNameAnchorUpper(const std::string& anchor) { return anchor.find("upper") != std::string::npos; }
inline bool tileNameAnchorLower(const std::string& anchor) { return anchor.find("lower") != std::string::npos; }

// Places a plate inside its tile.
// - Variant: full when the tile is at least 180 px tall and the full width
//   plus 2 x inset fits the tile width; else compact when the tile is at
//   least 90 px tall and the compact width plus 2 x inset fits (ruling 1);
//   else (round 2, owner defect 2026-12-02) compact-scaled: the compact plate
//   shrunk uniformly (scale quantized down to 1/kTileNameScaleStep) so its
//   width plus 2 x inset fits, only while the tile is at least 90 px tall and
//   the scaled name text (compactNameTextPx x scale) stays at least
//   kTileNameScaledMinTextPx, or, with no known name text (0), the scaled
//   plate height stays at least kTileNameScaledMinPlatePx; never upscaled;
//   else none ("too-small").
// - Inset per axis: max(16, |anchor.x| or |anchor.y|, decorationInsetPx).
// - The rect is widthPx/(1080*aspect) by heightPx/1080, at anchor.anchor
//   inside the tile. Allocation-free (both state words fit the SSO buffer).
// The tile's clipRect, when it has one, is carried onto the plate layer by
// the caller (GraphicsInstances::append) as the plate's own hard clip, so the
// prepared raster is never resized.
inline TilePlacement placeTileName(const modules::CompositorLayerRect& tile, double canvasAspect, TilePlateSize full,
                                   TilePlateSize compact, const GraphicsPlacement& anchor, double decorationInsetPx,
                                   double compactNameTextPx = 0.0) {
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
  } else if (tileH + kTileNamePxEpsilon >= kTileNameHardMinimumPx && std::isfinite(compact.widthPx) && std::isfinite(compact.heightPx) &&
             compact.widthPx > 0.0 && compact.heightPx > 0.0) {
    const double scale = std::floor((tileW - 2.0 * insetX) / compact.widthPx * kTileNameScaleStep) / kTileNameScaleStep;
    const bool named = std::isfinite(compactNameTextPx) && compactNameTextPx > 0.0;
    const double text = named ? compactNameTextPx * scale : compact.heightPx * scale;
    const double floorPx = named ? kTileNameScaledMinTextPx : kTileNameScaledMinPlatePx;
    if (!(scale > 0.0 && scale < 1.0) || text + kTileNamePxEpsilon < floorPx) return out;
    out.variant = TileVariant::CompactScaled;
    out.scale = scale;
    size = {compact.widthPx * scale, compact.heightPx * scale};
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

// Places a solo plate in the frame: the row's anchor (Top/Bottom x
// Left/Centre/Right) and Size, inset per axis by max(the action-safe margin,
// |anchor.x| or |anchor.y|). Full when it fits the frame width inside those
// insets, else compact, else none (never at a shipped size).
inline TilePlacement placeSoloName(double canvasAspect, TilePlateSize full, TilePlateSize compact, const GraphicsPlacement& anchor) {
  TilePlacement out;
  out.state = "too-small";
  if (!std::isfinite(canvasAspect) || !(canvasAspect > 0.0)) return out;
  const double unitX = kTileNameReferenceLines * canvasAspect;  // reference px per canvas width
  const double insetX = std::max(kTileNameSafeShare * unitX, std::isfinite(anchor.x) ? std::abs(anchor.x) : 0.0);
  const double insetY = std::max(kTileNameSafeShare * kTileNameReferenceLines, std::isfinite(anchor.y) ? std::abs(anchor.y) : 0.0);
  const auto fits = [&](const TilePlateSize& size) {
    return std::isfinite(size.widthPx) && std::isfinite(size.heightPx) && size.widthPx > 0.0 && size.heightPx > 0.0 &&
           size.widthPx + 2.0 * insetX <= unitX + kTileNamePxEpsilon &&
           size.heightPx + 2.0 * insetY <= kTileNameReferenceLines + kTileNamePxEpsilon;
  };
  TilePlateSize size;
  if (fits(full)) { out.variant = TileVariant::Full; size = full; }
  else if (fits(compact)) { out.variant = TileVariant::Compact; size = compact; }
  else return out;
  const double w = size.widthPx / unitX, h = size.heightPx / kTileNameReferenceLines;
  const double ix = insetX / unitX, iy = insetY / kTileNameReferenceLines;
  const double x = tileNameAnchorLeft(anchor.anchor) ? ix : tileNameAnchorRight(anchor.anchor) ? 1.0 - ix - w : (1.0 - w) / 2.0;
  // A solo plate is a lower third: an anchor that is neither upper nor lower sits in the lower third too.
  const double y = tileNameAnchorUpper(anchor.anchor) ? iy : 1.0 - iy - h;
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

// Whether another tile now covers part of `rect` (more than 1 % of it): a
// plate fading out where its person was must never draw over someone else.
inline bool tileNameRectOccupied(const modules::CompositorRenderPlan& plan, const modules::CompositorLayerRect& rect) {
  const double aspect = plan.height > 0 ? double(plan.width) / double(plan.height) : 16.0 / 9.0;
  const double area = double(rect.width) * double(rect.height);
  if (!(area > 0.0)) return false;
  for (const auto& layer : plan.layers) {
    if (!isTileLayer(layer, aspect)) continue;
    const double w = std::min(double(rect.x) + rect.width, double(layer.rect.x) + layer.rect.width) - std::max(double(rect.x), double(layer.rect.x));
    const double h = std::min(double(rect.y) + rect.height, double(layer.rect.y) + layer.rect.height) - std::max(double(rect.y), double(layer.rect.y));
    if (w > 0.0 && h > 0.0 && w * h > 0.01 * area) return true;
  }
  return false;
}

// The intersection of two rects (empty when they do not meet).
inline modules::CompositorLayerRect tileNameIntersect(const modules::CompositorLayerRect& a, const modules::CompositorLayerRect& b) {
  const float x = std::max(a.x, b.x), y = std::max(a.y, b.y);
  const float right = std::min(a.x + a.width, b.x + b.width), bottom = std::min(a.y + a.height, b.y + b.height);
  return {x, y, std::max(0.f, right - x), std::max(0.f, bottom - y)};
}

inline bool lowerThirdCoversSoloName(const modules::CompositorLayerRect& plate, const modules::CompositorLayerRect& lower) {
  const double area = double(plate.width) * plate.height;
  const double width = std::min(double(plate.x) + plate.width, double(lower.x) + lower.width) - std::max(double(plate.x), double(lower.x));
  const double height = std::min(double(plate.y) + plate.height, double(lower.y) + lower.height) - std::max(double(plate.y), double(lower.y));
  return area > 0.0 && width > 0.0 && height > 0.0 && width * height > 0.01 * area;
}

}  // namespace corevideo::graphics
