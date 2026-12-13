#pragma once
// Smart move (#1421), step 1: pure matching of a Take's outgoing and incoming
// render-plan layers. People present in both looks glide to their new boxes,
// people in only one look slide through the nearest edge, everything else
// crossfades exactly as Fade does, and identical layers stay untouched.
//
// Spec: docs/superpowers/specs/2026-12-12-smart-move-transitions-design.md
// section 5.2. Portable by design (std + modules/Interfaces.h only) so it
// builds in the stub suite (plus the pure TilesNameLine geometry). Nothing
// here holds state.
#include "modules/Interfaces.h"
#include "compositor/CompositorLayout.h"
#include "compositor/TilesNameLine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace corevideo::compositor::smart_move {

enum class Treatment { Stay, Move, SlideOut, SlideIn, FadeOut, FadeIn };

// One matching rule. `identity` returns the identity this layer leads under
// the rule, or empty when the rule does not apply. `follows` returns the
// identity a follower layer rides (it takes its lead's motion), or empty.
// Identities starting with '#' are reserved (non-person) identities: they can
// Move but never slide; a reserved identity ending in ':' is completed with
// the layer's sourceId (and does not apply to a layer without one).
// `followerName` is the Match::rule recorded for a follower, so a record can
// tell a lead from a rider (the lead records `name`).
struct Rule {
  const char* name;
  std::string_view (*identity)(const modules::CompositorRenderPlanLayer&);
  std::string_view (*follows)(const modules::CompositorRenderPlanLayer&);
  const char* followerName = nullptr;
};

namespace detail {
inline bool startsWith(std::string_view text, std::string_view prefix) {
  return text.size() > prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}
// The wall background is reserved: one per side, whatever the wall's id.
inline constexpr std::string_view kWallBg = "#wall-bg";
// A reserved identity ending in ':' is a per-source prefix: the matcher
// completes it with the layer's sourceId ("#wall-source-bg:<source>").
inline constexpr std::string_view kWallSourceBg = "#wall-source-bg:";

// Tiles rule (rule 1). Tile ids come from MediaCore's wall builder:
// "tile:<member>", "tiles-glow:<member>", "tile-name:<member>",
// "tiles-bg:<wall>", "tiles-source-bg:<wall>".
inline std::string_view tilesIdentity(const modules::CompositorRenderPlanLayer& layer) {
  const std::string_view id = layer.layerId;
  if (layer.kind == "participant-video" && startsWith(id, "tile:")) return id.substr(5);
  if (startsWith(id, "tiles-bg:")) return kWallBg;
  // A live wall background moves when both sides name the same source.
  if (startsWith(id, "tiles-source-bg:")) return kWallSourceBg;
  return {};
}
inline std::string_view tilesFollows(const modules::CompositorRenderPlanLayer& layer) {
  const std::string_view id = layer.layerId;
  if (startsWith(id, "tiles-glow:")) return id.substr(11);
  if (startsWith(id, "tile-name:")) return id.substr(10);
  return {};
}

inline bool validBox(const modules::CompositorLayerRect& r) {
  return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.width) && std::isfinite(r.height) &&
         r.width > 0.f && r.height > 0.f;
}
inline bool sameRect(const modules::CompositorLayerRect& a, const modules::CompositorLayerRect& b) {
  return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}
}  // namespace detail

inline constexpr std::array<Rule, 1> kRules{
    Rule{"tiles", &detail::tilesIdentity, &detail::tilesFollows, "tiles-follower"}};

struct Match {
  int outIndex = -1;
  int inIndex = -1;
  Treatment treatment{};
  std::string identity;
  const char* rule = nullptr;
};

namespace detail {
// participantId normalised to "zoom:<pid>"; one that already carries a source
// prefix such as "capture:<id>" is kept as is.
inline std::string participantKey(const modules::CompositorRenderPlanLayer& layer) {
  if (layer.participantId.empty()) return {};
  if (layer.participantId.find(':') != std::string::npos) return layer.participantId;
  return "zoom:" + layer.participantId;
}
}  // namespace detail

// The person a layer references first: its sourceId, else its normalised
// participantId, else empty. Presence (slide vs fade) counts BOTH fields, since
// spec 5.2 says either one names the person.
inline std::string personKey(const modules::CompositorRenderPlanLayer& layer) {
  if (!layer.sourceId.empty()) return layer.sourceId;
  return detail::participantKey(layer);
}

// True when drawing `b` in place of `a` changes no pixel the plan describes.
// Overlay content is never compared, so a layer carrying it never stays.
inline bool sameVisual(const modules::CompositorRenderPlanLayer& a, const modules::CompositorRenderPlanLayer& b) {
  if (a.hasOverlayContent || b.hasOverlayContent) return false;
  if (a.kind != b.kind || a.sourceId != b.sourceId || a.participantId != b.participantId ||
      a.mediaAssetId != b.mediaAssetId || a.fitMode != b.fitMode)
    return false;
  if (!detail::sameRect(a.rect, b.rect)) return false;
  if (a.sourceCropLeftPercent != b.sourceCropLeftPercent || a.sourceCropRightPercent != b.sourceCropRightPercent ||
      a.sourceScale != b.sourceScale || a.sourceOffsetX != b.sourceOffsetX || a.sourceOffsetY != b.sourceOffsetY)
    return false;
  if (a.opacity != b.opacity) return false;
  if (a.borderStyle != b.borderStyle || a.borderColor != b.borderColor || a.borderThickness != b.borderThickness)
    return false;
  if (a.hasFillColor != b.hasFillColor || (a.hasFillColor && a.fillColor != b.fillColor)) return false;
  if (a.hasColorGrade != b.hasColorGrade) return false;
  if (a.hasColorGrade) {
    const auto& g = a.colorGrade;
    const auto& h = b.colorGrade;
    if (g.exposure != h.exposure || g.contrast != h.contrast || g.saturation != h.saturation ||
        g.temperature != h.temperature || g.lut != h.lut || g.advanced != h.advanced)
      return false;
  }
  if (a.hasChromaKey != b.hasChromaKey) return false;
  if (a.hasChromaKey) {
    const auto& k = a.chromaKey;
    const auto& l = b.chromaKey;
    if (k.keyR != l.keyR || k.keyG != l.keyG || k.keyB != l.keyB || k.similarity != l.similarity ||
        k.smoothness != l.smoothness || k.spill != l.spill)
      return false;
  }
  if (a.hasClipRect != b.hasClipRect || (a.hasClipRect && !detail::sameRect(a.clipRect, b.clipRect))) return false;
  const auto& d = a.tilesDecoration;
  const auto& e = b.tilesDecoration;
  if (d.enabled != e.enabled || d.glowPass != e.glowPass || d.borderWidth != e.borderWidth || d.radius != e.radius ||
      d.borderColor != e.borderColor || d.glowSize != e.glowSize || d.glowIntensity != e.glowIntensity ||
      d.glowSoftness != e.glowSoftness || d.glowColor != e.glowColor)
    return false;
  return a.programBlackout == b.programBlackout;
}

// Every layer of both sides appears in exactly one Match. Order of decision:
//   1. Stay: same layerId (unique on each side), valid boxes, sameVisual.
//   2. Move: a lead identity unique on each side for its rule, valid boxes.
//   3. Unmatched leads with a person identity, unique on their own side, slide
//      when the other side references that person nowhere; else they fade.
//   4. Followers ride their lead: one whose lead Moved or Stayed, unique on each
//      side by (rule, identity, kind), Moves (a stayed lead's followers keep
//      their box, so nothing dips); one whose lead slid slides the same way;
//      any other follower fades. A follower never matches on its own.
//   5. Everything else fades.
// A rule never matches across rules. A zero-size or non-finite box is never
// matched or slid (it fades).
inline std::vector<Match> match(const std::vector<modules::CompositorRenderPlanLayer>& out,
                                const std::vector<modules::CompositorRenderPlanLayer>& in,
                                std::span<const Rule> rules = kRules) {
  using Layers = std::vector<modules::CompositorRenderPlanLayer>;
  using Key = std::pair<size_t, std::string>;  // (rule, identity)
  std::vector<Match> result;
  result.reserve(out.size() + in.size());
  std::vector<bool> outDone(out.size(), false), inDone(in.size(), false);
  const auto valid = [](const modules::CompositorRenderPlanLayer& l) { return detail::validBox(l.rect); };

  // A layer's role under the first applicable rule: a lead (with identity), a
  // follower (with the identity it rides), or neither.
  struct Tag { bool lead = false; bool follower = false; size_t rule = 0; std::string identity; };
  const auto tag = [&](const modules::CompositorRenderPlanLayer& layer) {
    Tag t;
    for (size_t r = 0; r < rules.size(); ++r) {
      const auto lead = rules[r].identity ? rules[r].identity(layer) : std::string_view{};
      if (!lead.empty()) {
        std::string identity(lead);
        if (identity.front() == '#' && identity.back() == ':') {
          if (layer.sourceId.empty()) continue;
          identity += layer.sourceId;
        }
        t.lead = true;
        t.rule = r;
        t.identity = std::move(identity);
        return t;
      }
      const auto rides = rules[r].follows ? rules[r].follows(layer) : std::string_view{};
      if (!rides.empty()) {
        t.follower = true;
        t.rule = r;
        t.identity = std::string(rides);
        return t;
      }
    }
    return t;
  };
  // Leads present on both sides (Stayed or Moved): their followers ride along.
  std::set<Key> ridingLeads, slidOutLeads, slidInLeads;

  // 1. Stay.
  {
    std::map<std::string_view, std::vector<int>> outById, inById;
    for (size_t i = 0; i < out.size(); ++i) outById[out[i].layerId].push_back(int(i));
    for (size_t j = 0; j < in.size(); ++j) inById[in[j].layerId].push_back(int(j));
    for (const auto& [id, outIs] : outById) {
      const auto found = inById.find(id);
      if (outIs.size() != 1 || found == inById.end() || found->second.size() != 1) continue;
      const size_t i = size_t(outIs.front()), j = size_t(found->second.front());
      if (!valid(out[i]) || !valid(in[j]) || !sameVisual(out[i], in[j])) continue;
      outDone[i] = inDone[j] = true;
      result.push_back({int(i), int(j), Treatment::Stay, {}, nullptr});
      if (auto t = tag(out[i]); t.lead) ridingLeads.insert({t.rule, std::move(t.identity)});
    }
  }

  // Leads and followers of the remaining layers.
  struct Tagged { int index; size_t rule; std::string identity; };
  const auto classify = [&](const Layers& side, const std::vector<bool>& done, std::vector<Tagged>& leads,
                            std::vector<Tagged>& followers) {
    for (size_t i = 0; i < side.size(); ++i) {
      if (done[i]) continue;
      auto t = tag(side[i]);
      if (t.lead) leads.push_back({int(i), t.rule, std::move(t.identity)});
      else if (t.follower) followers.push_back({int(i), t.rule, std::move(t.identity)});
    }
  };
  std::vector<Tagged> outLeads, inLeads, outFollowers, inFollowers;
  classify(out, outDone, outLeads, outFollowers);
  classify(in, inDone, inLeads, inFollowers);

  // 2. Move.
  std::map<Key, std::vector<size_t>> outByKey, inByKey;
  for (size_t k = 0; k < outLeads.size(); ++k) outByKey[{outLeads[k].rule, outLeads[k].identity}].push_back(k);
  for (size_t k = 0; k < inLeads.size(); ++k) inByKey[{inLeads[k].rule, inLeads[k].identity}].push_back(k);
  for (const auto& [key, outKs] : outByKey) {
    const auto found = inByKey.find(key);
    if (outKs.size() != 1 || found == inByKey.end() || found->second.size() != 1) continue;
    const auto& o = outLeads[outKs.front()];
    const auto& n = inLeads[found->second.front()];
    if (!valid(out[size_t(o.index)]) || !valid(in[size_t(n.index)])) continue;
    outDone[size_t(o.index)] = inDone[size_t(n.index)] = true;
    result.push_back({o.index, n.index, Treatment::Move, key.second, rules[key.first].name});
    ridingLeads.insert(key);
  }

  // 3. Unmatched leads. Person presence counts every layer of the other side
  // except graphics plates (composed later, in the Global pass).
  const auto presence = [](const Layers& side) {
    std::unordered_set<std::string> people;
    for (const auto& l : side) {
      if (!l.graphicsInstanceId.empty()) continue;
      if (!l.sourceId.empty()) people.insert(l.sourceId);
      if (auto key = detail::participantKey(l); !key.empty()) people.insert(std::move(key));
    }
    return people;
  };
  const auto settleLeads = [&](const std::vector<Tagged>& leads, const std::map<Key, std::vector<size_t>>& byKey,
                               const Layers& side, std::vector<bool>& done, const Layers& other,
                               std::set<Key>& slid, bool outgoing) {
    const auto otherPeople = presence(other);
    for (const auto& lead : leads) {
      if (done[size_t(lead.index)]) continue;
      done[size_t(lead.index)] = true;
      Key key{lead.rule, lead.identity};
      const bool slide = byKey.at(key).size() == 1 && lead.identity.front() != '#' &&
                         valid(side[size_t(lead.index)]) && otherPeople.count(lead.identity) == 0;
      Match m;
      m.outIndex = outgoing ? lead.index : -1;
      m.inIndex = outgoing ? -1 : lead.index;
      m.treatment = slide ? (outgoing ? Treatment::SlideOut : Treatment::SlideIn)
                          : (outgoing ? Treatment::FadeOut : Treatment::FadeIn);
      m.identity = lead.identity;
      m.rule = rules[lead.rule].name;
      result.push_back(std::move(m));
      if (slide) slid.insert(std::move(key));
    }
  };
  settleLeads(outLeads, outByKey, out, outDone, in, slidOutLeads, true);
  settleLeads(inLeads, inByKey, in, inDone, out, slidInLeads, false);

  // 4. Followers, paired by (rule, identity, kind) so a glow pairs a glow and
  // a name pairs a name.
  const auto followerName = [&](size_t r) { return rules[r].followerName ? rules[r].followerName : rules[r].name; };
  using FollowerKey = std::tuple<size_t, std::string, std::string>;
  std::map<FollowerKey, std::vector<size_t>> outFollowerKeys, inFollowerKeys;
  for (size_t k = 0; k < outFollowers.size(); ++k) {
    const auto& f = outFollowers[k];
    outFollowerKeys[{f.rule, f.identity, out[size_t(f.index)].kind}].push_back(k);
  }
  for (size_t k = 0; k < inFollowers.size(); ++k) {
    const auto& f = inFollowers[k];
    inFollowerKeys[{f.rule, f.identity, in[size_t(f.index)].kind}].push_back(k);
  }
  for (const auto& [key, outKs] : outFollowerKeys) {
    const auto& [rule, identity, kind] = key;
    if (ridingLeads.count({rule, identity}) == 0) continue;
    const auto found = inFollowerKeys.find(key);
    if (outKs.size() != 1 || found == inFollowerKeys.end() || found->second.size() != 1) continue;
    const auto& o = outFollowers[outKs.front()];
    const auto& n = inFollowers[found->second.front()];
    if (!valid(out[size_t(o.index)]) || !valid(in[size_t(n.index)])) continue;
    outDone[size_t(o.index)] = inDone[size_t(n.index)] = true;
    result.push_back({o.index, n.index, Treatment::Move, identity, followerName(rule)});
  }
  const auto settleFollowers = [&](const std::vector<Tagged>& followers, const Layers& side,
                                   std::vector<bool>& done, const std::set<Key>& slid, bool outgoing) {
    for (const auto& f : followers) {
      if (done[size_t(f.index)]) continue;
      done[size_t(f.index)] = true;
      const bool slide = slid.count({f.rule, f.identity}) != 0 && valid(side[size_t(f.index)]);
      Match m;
      m.outIndex = outgoing ? f.index : -1;
      m.inIndex = outgoing ? -1 : f.index;
      m.treatment = slide ? (outgoing ? Treatment::SlideOut : Treatment::SlideIn)
                          : (outgoing ? Treatment::FadeOut : Treatment::FadeIn);
      m.identity = f.identity;
      m.rule = followerName(f.rule);
      result.push_back(std::move(m));
    }
  };
  settleFollowers(outFollowers, out, outDone, slidOutLeads, true);
  settleFollowers(inFollowers, in, inDone, slidInLeads, false);

  // 5. Everything else crossfades.
  for (size_t i = 0; i < out.size(); ++i)
    if (!outDone[i]) result.push_back({int(i), -1, Treatment::FadeOut, {}, nullptr});
  for (size_t j = 0; j < in.size(); ++j)
    if (!inDone[j]) result.push_back({-1, int(j), Treatment::FadeIn, {}, nullptr});
  return result;
}

// ---- Step 2: composition at a time (spec 5.3) ------------------------------

// The move curve: a critically damped spring normalised so that s(0) = 0 and
// s(T) = 1 exactly, w = 6.6384 / T, clamped to [0, 1]. durationMs <= 0 is 1.
inline double curve(double elapsedMs, double durationMs) {
  if (!(durationMs > 0.0) || !std::isfinite(durationMs)) return 1.0;
  if (!(elapsedMs > 0.0)) return 0.0;  // also NaN
  if (elapsedMs >= durationMs) return 1.0;
  const double w = 6.6384 / durationMs;
  const double end = 1.0 - (1.0 + w * durationMs) * std::exp(-w * durationMs);
  const double value = (1.0 - (1.0 + w * elapsedMs) * std::exp(-w * elapsedMs)) / end;
  return value < 0.0 ? 0.0 : value > 1.0 ? 1.0 : value;
}

enum class Edge { Left, Right, Top, Bottom };

// The frame edge nearest the box centre; ties go left, right, top, bottom.
inline Edge nearestEdge(const modules::CompositorLayerRect& r) {
  const float cx = r.x + r.width * .5f, cy = r.y + r.height * .5f;
  Edge edge = Edge::Left;
  float best = cx;
  if (1.f - cx < best) { best = 1.f - cx; edge = Edge::Right; }
  if (cy < best) { best = cy; edge = Edge::Top; }
  if (1.f - cy < best) { edge = Edge::Bottom; }
  return edge;
}

// The same box placed just past `edge` (the frame is 0..1 on both axes).
inline modules::CompositorLayerRect offFrame(const modules::CompositorLayerRect& r, Edge edge) {
  auto out = r;
  switch (edge) {
    case Edge::Left: out.x = -r.width; break;
    case Edge::Right: out.x = 1.f; break;
    case Edge::Top: out.y = -r.height; break;
    case Edge::Bottom: out.y = 1.f; break;
  }
  return out;
}

// What one composed frame did, for the take record and the log line. Each
// count is per lead layer (a person, a wall background, an untouched layer);
// followers (glow, name line) ride their tile and are not counted, so
// `matched` reads as "people and backgrounds that glided". A wall background
// that crossfades its colour while moving counts once, as matched.
struct Summary {
  int matched = 0, slidIn = 0, slidOut = 0, faded = 0, stayed = 0;
};

namespace detail {
inline float lerp(float a, float b, double s) {
  if (s >= 1.0) return b;  // exact landing: no pop at Settle
  return a + (b - a) * float(s);
}
inline modules::CompositorLayerRect lerp(const modules::CompositorLayerRect& a,
                                         const modules::CompositorLayerRect& b, double s) {
  return {lerp(a.x, b.x, s), lerp(a.y, b.y, s), lerp(a.width, b.width, s), lerp(a.height, b.height, s)};
}
inline float clamp01(float v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }
inline void stripPrefix(std::string& id, std::string_view prefix) {
  if (id.size() >= prefix.size() && id.compare(0, prefix.size(), prefix) == 0) id.erase(0, prefix.size());
}
// The rule a follower layer rides under, or -1.
inline int followerRule(const modules::CompositorRenderPlanLayer& layer, std::span<const Rule> rules) {
  for (size_t r = 0; r < rules.size(); ++r) {
    if (rules[r].identity && !rules[r].identity(layer).empty()) return -1;  // a lead first
    if (rules[r].follows && !rules[r].follows(layer).empty()) return int(r);
  }
  return -1;
}
// The identity a lead layer carries under its first rule (reserved per-source
// identities completed with the sourceId), or empty. Allocates only for leads.
inline std::string leadIdentity(const modules::CompositorRenderPlanLayer& layer, std::span<const Rule> rules) {
  for (const auto& rule : rules) {
    const auto id = rule.identity ? rule.identity(layer) : std::string_view{};
    if (!id.empty()) {
      if (id.front() == '#' && id.back() == ':') {
        if (layer.sourceId.empty()) continue;  // as match(): the rule does not apply
        return std::string(id) + layer.sourceId;
      }
      return std::string(id);
    }
    if (rule.follows && !rule.follows(layer).empty()) return {};
  }
  return {};
}
// True when `identity` is what match() records for this layer: its lead
// identity (a per-source reserved one completed with the sourceId), else the
// identity it rides as a follower, else empty. Allocation-free.
inline bool carriesIdentity(const modules::CompositorRenderPlanLayer& layer, std::string_view identity,
                            std::span<const Rule> rules) {
  for (const auto& rule : rules) {
    const auto id = rule.identity ? rule.identity(layer) : std::string_view{};
    if (!id.empty()) {
      if (id.front() == '#' && id.back() == ':') {
        if (layer.sourceId.empty()) continue;  // match() skips the rule for this layer
        const std::string_view source = layer.sourceId;
        return identity.size() == id.size() + source.size() && identity.substr(0, id.size()) == id &&
               identity.substr(id.size()) == source;
      }
      return identity == id;
    }
    const auto rides = rule.follows ? rule.follows(layer) : std::string_view{};
    if (!rides.empty()) return identity == rides;
  }
  return identity.empty();
}
// A person lead's identity (reserved '#' identities have no followers).
inline std::string_view personLead(const modules::CompositorRenderPlanLayer& layer, std::span<const Rule> rules,
                                   int& rule) {
  for (size_t r = 0; r < rules.size(); ++r) {
    const auto id = rules[r].identity ? rules[r].identity(layer) : std::string_view{};
    if (!id.empty()) {
      if (id.front() == '#') return {};
      rule = int(r);
      return id;
    }
    if (rules[r].follows && !rules[r].follows(layer).empty()) return {};
  }
  return {};
}
// Places a follower that sat at `own` beside its tile at `ref` (same side)
// on the tile's box `box` this frame. A glow covers its tile; a name line
// keeps its offset like TilesPlanAnimation does (followTilesNameLine).
inline modules::CompositorLayerRect follow(const modules::CompositorRenderPlanLayer& follower,
                                           const modules::CompositorLayerRect& ref,
                                           const modules::CompositorLayerRect& box) {
  if (sameRect(ref, box)) return follower.rect;  // the tile is where it was: exactly unchanged
  if (sameRect(follower.rect, ref)) return box;
  if (!validBox(ref) || !validBox(box)) return follower.rect;  // nothing sane to scale by
  if (follower.kind == "overlay") {
    const auto r = followTilesNameLine({follower.rect.x, follower.rect.y, follower.rect.width, follower.rect.height},
                                       {ref.x, ref.y, ref.width, ref.height}, {box.x, box.y, box.width, box.height},
                                       follower.overlay.appearance.anchor);
    return {r.x, r.y, r.width, r.height};
  }
  // Any other follower keeps its place relative to the tile, scaled with it.
  const float sx = box.width / ref.width, sy = box.height / ref.height;
  return {box.x + (follower.rect.x - ref.x) * sx, box.y + (follower.rect.y - ref.y) * sy, follower.rect.width * sx,
          follower.rect.height * sy};
}
}  // namespace detail

// Composes one Smart move frame at `elapsedMs` of `durationMs` into `result`
// (cleared first). `out` / `in` arrive namespaced by MediaCore ("take-out:"
// +0 / "take-in:" +100000); the prefixes are set aside for matching and every
// emitted layer carries its side's prefix and order again.
//   Stay      the incoming layer, untouched (once).
//   Move      the incoming layer; box from the outgoing box (or
//             fromOverride[identity], the box Program last drew) to the
//             incoming box on curve(); opacity likewise. A wall background
//             whose fill differs is emitted twice at the moving box, the new
//             colour over the old at opacity * p (p linear, as Fade). When
//             the new half is fully opaque (opacity 1 and fill alpha 255, as
//             parseHexColorRgba reads it for the compositor) the old half
//             stays at its full opacity underneath: an exact dissolve, so
//             nothing under the wall shows through mid-move. Otherwise (a
//             translucent or transparent new wall) the old half fades as
//             Fade does, opacity * (1 - p), so it is gone at T (no pop).
//   Slide     the layer itself, translated to / from offFrame(nearestEdge)
//             on curve(); opacity unchanged.
//   Fade      Fade's math exactly: opacity * (1 - p) / * p, p = elapsed / T
//             linear (MediaCore.cpp "fade" branch), box unchanged.
// Followers (glow, name line) ride their tile's box this frame on their own
// side, whatever their own treatment (a follower present on one side only
// fades while it rides). An override also moves a stayed lead (the box
// Program drew differs) and is where a leaving lead slides or fades from.
// Stacking: a persisting layer (Stay / Move, followers included) is drawn
// from the incoming side at its incoming order. Each leaving layer (SlideOut
// / FadeOut) is lifted into that band: it takes the emitted order of the
// highest persisting layer that was below it in the outgoing plan ("below" =
// the compositor's own tie-break, by (order, layerId)), plus its rank among
// the leavers lifted onto that same layer (0, 1, ... in outgoing order). On an
// equal order the compositor breaks the tie by layerId, and "take-in:" sorts
// before "take-out:", so rank 0 draws just above that persisting layer (and
// above any incoming layer sharing its order) and below every incoming layer
// with a higher order; a later rank keeps the leavers' own outgoing order and
// may tie or pass incoming layers at the next orders, including unrelated
// ones in the same depth class (accepted). A leaving layer with no persisting
// layer below it keeps its take-out order. Semantic depth classes (overlay,
// lower third, key) are not considered: they follow the kind, so a leaver
// stays in its own class. A colour-crossfading wall background draws its new
// half at the incoming background's order and its old half one below (a
// full-box fill under its replacement), so a leaver lifted onto that
// background (rank 0, same order) draws above both halves.
// Allocations: `matches` (unless given), a few per-call index vectors, and
// `result` (cleared, then reserved). A per-frame caller can keep `result` and
// compute matchTake() once per Take.
inline Summary compose(const std::vector<Match>& givenMatches, std::vector<modules::CompositorRenderPlanLayer> out,
                       std::vector<modules::CompositorRenderPlanLayer> in, double elapsedMs, double durationMs,
                       const std::map<std::string, modules::CompositorLayerRect>& fromOverride,
                       std::vector<modules::CompositorRenderPlanLayer>& result) {
  using Rect = modules::CompositorLayerRect;
  constexpr std::string_view kOut = "take-out:", kIn = "take-in:";
  const std::span<const Rule> rules = kRules;
  for (auto& l : out) detail::stripPrefix(l.layerId, kOut);
  for (auto& l : in) detail::stripPrefix(l.layerId, kIn);

  // A given list is trusted only when it fits these plans: every index in
  // range; every layer of both sides in exactly one match; Stay / Move have
  // both sides, SlideOut / FadeOut only the outgoing, SlideIn / FadeIn only
  // the incoming; a Stay pairs equal layerIds; every other match's identity
  // equals the one its layer(s) carry under the rules (lead identity, per-
  // source reserved identities completed, or the identity a follower rides;
  // empty for a layer no rule names). Otherwise it is recomputed here. Not
  // checked: that the treatment is the one match() would pick today (e.g.
  // sameVisual for a Stay, presence for slide vs fade).
  std::vector<int> outMatch(out.size(), -1), inMatch(in.size(), -1);
  const auto index = [&](const std::vector<Match>& list) {
    std::fill(outMatch.begin(), outMatch.end(), -1);
    std::fill(inMatch.begin(), inMatch.end(), -1);
    for (size_t k = 0; k < list.size(); ++k) {
      const auto& m = list[k];
      if (m.outIndex < -1 || m.inIndex < -1 || (m.outIndex < 0 && m.inIndex < 0)) return false;
      if (m.outIndex >= int(out.size()) || m.inIndex >= int(in.size())) return false;
      const bool both = m.treatment == Treatment::Stay || m.treatment == Treatment::Move;
      const bool outOnly = m.treatment == Treatment::SlideOut || m.treatment == Treatment::FadeOut;
      if (both ? (m.outIndex < 0 || m.inIndex < 0) : outOnly ? (m.inIndex >= 0) : (m.outIndex >= 0)) return false;
      if (m.treatment == Treatment::Stay) {
        if (out[size_t(m.outIndex)].layerId != in[size_t(m.inIndex)].layerId) return false;
      } else {
        if (m.outIndex >= 0 && !detail::carriesIdentity(out[size_t(m.outIndex)], m.identity, rules)) return false;
        if (m.inIndex >= 0 && !detail::carriesIdentity(in[size_t(m.inIndex)], m.identity, rules)) return false;
      }
      if (m.outIndex >= 0) {
        if (outMatch[size_t(m.outIndex)] >= 0) return false;
        outMatch[size_t(m.outIndex)] = int(k);
      }
      if (m.inIndex >= 0) {
        if (inMatch[size_t(m.inIndex)] >= 0) return false;
        inMatch[size_t(m.inIndex)] = int(k);
      }
    }
    for (const int k : outMatch)
      if (k < 0) return false;
    for (const int k : inMatch)
      if (k < 0) return false;
    return true;
  };
  std::vector<Match> own;
  const bool trusted = index(givenMatches);
  if (!trusted) {
    own = match(out, in, rules);
    index(own);
  }
  const std::vector<Match>& matches = trusted ? givenMatches : own;
  const double s = curve(elapsedMs, durationMs);
  double progress = durationMs > 0.0 ? elapsedMs / durationMs : 1.0;
  if (!(progress > 0.0)) progress = 0.0;
  if (progress > 1.0) progress = 1.0;
  const float p = float(progress);

  const auto overrideFor = [&](std::string_view identity, const Rect& fallback) -> Rect {
    if (identity.empty()) return fallback;
    const auto found = fromOverride.find(std::string(identity));
    return found != fromOverride.end() && detail::validBox(found->second) ? found->second : fallback;
  };

  // Each match's drawn box (leads first; followers then ride their lead).
  struct Lead { int rule = -1; std::string_view identity; Rect box{}; Rect outRect{}; Rect inRect{}; bool hasOut = false, hasIn = false; };
  std::vector<Lead> leads;
  leads.reserve(matches.size());
  std::vector<Rect> drawn(matches.size());
  std::vector<bool> isFollower(matches.size(), false), stayMoves(matches.size(), false);
  for (size_t k = 0; k < matches.size(); ++k) {
    const auto& m = matches[k];
    const auto* o = m.outIndex >= 0 ? &out[size_t(m.outIndex)] : nullptr;
    const auto* n = m.inIndex >= 0 ? &in[size_t(m.inIndex)] : nullptr;
    if (detail::followerRule(o ? *o : *n, rules) >= 0) {
      isFollower[k] = true;
      continue;
    }
    int rule = -1;
    const auto person = detail::personLead(o ? *o : *n, rules, rule);
    // A Stay match carries no identity; the override key is the lead's own.
    std::string stayIdentity;
    if (m.treatment == Treatment::Stay) stayIdentity = detail::leadIdentity(*n, rules);
    const std::string_view identity = !m.identity.empty() ? std::string_view(m.identity) : std::string_view(stayIdentity);
    Rect box{};
    switch (m.treatment) {
      case Treatment::Stay: {
        const Rect from = overrideFor(identity, n->rect);
        stayMoves[k] = !detail::sameRect(from, n->rect);
        box = stayMoves[k] ? detail::lerp(from, n->rect, s) : n->rect;
        break;
      }
      case Treatment::Move: box = detail::lerp(overrideFor(identity, o->rect), n->rect, s); break;
      case Treatment::SlideOut: {
        const Rect from = overrideFor(identity, o->rect);
        box = detail::lerp(from, offFrame(from, nearestEdge(from)), s);
        break;
      }
      case Treatment::SlideIn: box = detail::lerp(offFrame(n->rect, nearestEdge(n->rect)), n->rect, s); break;
      case Treatment::FadeOut: box = overrideFor(identity, o->rect); break;
      case Treatment::FadeIn: box = n->rect; break;
    }
    drawn[k] = box;
    if (!person.empty()) {
      Lead lead;
      lead.rule = rule;
      lead.identity = person;
      lead.box = box;
      if (o) { lead.outRect = o->rect; lead.hasOut = true; }
      if (n) { lead.inRect = n->rect; lead.hasIn = true; }
      leads.push_back(lead);
    }
  }
  const auto leadFor = [&](int rule, std::string_view identity) -> const Lead* {
    for (const auto& lead : leads)
      if (lead.rule == rule && lead.identity == identity) return &lead;
    return nullptr;
  };
  for (size_t k = 0; k < matches.size(); ++k) {
    if (!isFollower[k]) continue;
    const auto& m = matches[k];
    // A follower drawn from its incoming layer rides relative to the incoming
    // tile; one only on the outgoing side, relative to the outgoing tile.
    const bool fromIn = m.inIndex >= 0;
    const auto& self = fromIn ? in[size_t(m.inIndex)] : out[size_t(m.outIndex)];
    const int rule = detail::followerRule(self, rules);
    const auto* lead = leadFor(rule, rules[size_t(rule)].follows(self));
    if (lead && (fromIn ? lead->hasIn : lead->hasOut)) {
      drawn[k] = detail::follow(self, fromIn ? lead->inRect : lead->outRect, lead->box);
      continue;
    }
    // No lead on its own side: it keeps the treatment's own geometry.
    switch (m.treatment) {
      case Treatment::Move: drawn[k] = detail::lerp(out[size_t(m.outIndex)].rect, self.rect, s); break;
      case Treatment::SlideOut: drawn[k] = detail::lerp(self.rect, offFrame(self.rect, nearestEdge(self.rect)), s); break;
      case Treatment::SlideIn: drawn[k] = detail::lerp(offFrame(self.rect, nearestEdge(self.rect)), self.rect, s); break;
      default: drawn[k] = self.rect; break;
    }
  }

  result.clear();
  result.reserve(out.size() + in.size());
  Summary summary;
  // Leaving layers' orders (see the stacking note above compose).
  std::vector<int> outOrder(out.size());
  {
    std::vector<size_t> byDepth(out.size());
    for (size_t i = 0; i < out.size(); ++i) {
      byDepth[i] = i;
      outOrder[i] = out[i].order;
    }
    std::stable_sort(byDepth.begin(), byDepth.end(), [&](size_t a, size_t b) {
      if (out[a].order != out[b].order) return out[a].order < out[b].order;
      return out[a].layerId < out[b].layerId;
    });
    bool havePersisting = false;
    int persistingOrder = 0, rank = 0;
    for (const size_t i : byDepth) {
      const auto& m = matches[size_t(outMatch[i])];
      if (m.treatment == Treatment::Stay || m.treatment == Treatment::Move) {
        havePersisting = true;
        persistingOrder = in[size_t(m.inIndex)].order;
        rank = 0;
      } else if (havePersisting) {
        outOrder[i] = persistingOrder + rank++;
      }
    }
  }
  // A wall background whose colour changes crossfades while it moves
  // (decided before any layer is handed to `result`).
  std::vector<bool> crossfade(matches.size(), false), dissolve(matches.size(), false);
  for (size_t k = 0; k < matches.size(); ++k) {
    const auto& m = matches[k];
    if (m.treatment != Treatment::Move || m.identity != detail::kWallBg) continue;
    const auto& a = out[size_t(m.outIndex)];
    const auto& b = in[size_t(m.inIndex)];
    crossfade[k] = a.hasFillColor != b.hasFillColor || (a.hasFillColor && a.fillColor != b.fillColor);
    // Same fallback as the compositor's fill path (D3D11CompositorAdapter).
    dissolve[k] = crossfade[k] && b.hasFillColor && b.opacity >= 1.f &&
                  (compositor::parseHexColorRgba(b.fillColor, 0xff808080u) >> 24) == 0xffu;
  }
  const auto emit = [&](modules::CompositorRenderPlanLayer& layer, std::string_view prefix, const Rect& rect,
                        float opacity, int order) {
    layer.layerId.insert(0, prefix);
    layer.order = order;
    layer.rect = rect;
    layer.opacity = detail::clamp01(opacity);
    result.push_back(std::move(layer));
  };
  for (size_t i = 0; i < out.size(); ++i) {
    const size_t k = size_t(outMatch[i]);
    const auto& m = matches[k];
    auto& layer = out[i];
    switch (m.treatment) {
      case Treatment::SlideOut:
        if (!isFollower[k]) ++summary.slidOut;
        emit(layer, kOut, drawn[k], layer.opacity, outOrder[i]);
        break;
      case Treatment::FadeOut:
        if (!isFollower[k]) ++summary.faded;
        emit(layer, kOut, drawn[k], layer.opacity * (1.f - p), outOrder[i]);
        break;
      case Treatment::Move:
        if (crossfade[k])
          emit(layer, kOut, drawn[k], dissolve[k] ? layer.opacity : layer.opacity * (1.f - p),
               in[size_t(m.inIndex)].order - 1);
        break;
      default: break;  // Stay and Move draw the incoming layer
    }
  }
  for (size_t j = 0; j < in.size(); ++j) {
    const size_t k = size_t(inMatch[j]);
    const auto& m = matches[k];
    auto& layer = in[j];
    switch (m.treatment) {
      case Treatment::Stay:
        if (!isFollower[k]) ++(stayMoves[k] ? summary.matched : summary.stayed);
        emit(layer, kIn, drawn[k], layer.opacity, layer.order);
        break;
      case Treatment::Move: {
        if (!isFollower[k]) ++summary.matched;
        if (crossfade[k]) emit(layer, kIn, drawn[k], layer.opacity * p, layer.order);
        else emit(layer, kIn, drawn[k], detail::lerp(out[size_t(m.outIndex)].opacity, layer.opacity, s), layer.order);
        break;
      }
      case Treatment::SlideIn:
        if (!isFollower[k]) ++summary.slidIn;
        emit(layer, kIn, drawn[k], layer.opacity, layer.order);
        break;
      case Treatment::FadeIn:
        if (!isFollower[k]) ++summary.faded;
        emit(layer, kIn, drawn[k], layer.opacity * p, layer.order);
        break;
      default: break;
    }
  }
  return summary;
}

// match() for a Take's namespaced plans (prefixes set aside on copies). The
// result depends only on the two plans, so a caller can compute it once per
// Take (or per plan revision) and hand it to compose() every frame.
inline std::vector<Match> matchTake(std::vector<modules::CompositorRenderPlanLayer> out,
                                    std::vector<modules::CompositorRenderPlanLayer> in) {
  for (auto& l : out) detail::stripPrefix(l.layerId, "take-out:");
  for (auto& l : in) detail::stripPrefix(l.layerId, "take-in:");
  return match(out, in);
}

// Re-Take (spec 5.5): the box each rule identity was drawn at in a composed
// Smart move frame. Reads only the frame's "take-in:" layers (what persists
// into a re-Take's outgoing look); leaving "take-out:" layers are dropped.
// Lead identities only (followers ride their lead; layers no rule names are
// skipped), valid boxes only. An identity drawn at two different boxes is
// left out as ambiguous; the two halves of a colour-crossfading wall
// background share one box, so they agree. Meant for once per Take.
inline std::map<std::string, modules::CompositorLayerRect> drawnBoxes(
    const std::vector<modules::CompositorRenderPlanLayer>& planLayers) {
  constexpr std::string_view kIn = "take-in:";
  const std::span<const Rule> rules = kRules;
  std::map<std::string, modules::CompositorLayerRect> drawn;
  std::vector<std::string> ambiguous;
  for (const auto& layer : planLayers) {
    if (layer.layerId.size() <= kIn.size() || layer.layerId.compare(0, kIn.size(), kIn) != 0) continue;
    if (!detail::validBox(layer.rect)) continue;
    auto probe = layer;  // the rules read the incoming id, as compose() does
    probe.layerId.erase(0, kIn.size());
    auto identity = detail::leadIdentity(probe, rules);
    if (identity.empty()) continue;
    const auto [it, inserted] = drawn.try_emplace(std::move(identity), layer.rect);
    if (!inserted && !detail::sameRect(it->second, layer.rect)) ambiguous.push_back(it->first);
  }
  for (const auto& identity : ambiguous) drawn.erase(identity);
  return drawn;
}

// Re-Take (spec 5.5): places one plan side at the boxes Program last drew,
// so a frame drawn from it exactly (a cold hold, Clear) shows that picture
// instead of the side's settled boxes. Each lead whose identity is in `from`
// (valid box) takes that box; its followers (glow, name line) ride it as in
// compose(); a lead whose identity is duplicated on this side, and anything
// no rule names, keeps its own box. Boxes only: opacity is unchanged.
// `layers` may be namespaced "take-out:" (set aside while matching, then
// restored). Allocates a few small per-call vectors; a no-op for an empty
// `from`.
inline void placeAt(const std::map<std::string, modules::CompositorLayerRect>& from,
                    std::vector<modules::CompositorRenderPlanLayer>& layers) {
  using Rect = modules::CompositorLayerRect;
  if (from.empty() || layers.empty()) return;
  constexpr std::string_view kOut = "take-out:";
  const std::span<const Rule> rules = kRules;
  std::vector<bool> stripped(layers.size(), false);
  for (size_t i = 0; i < layers.size(); ++i) {
    auto& id = layers[i].layerId;
    if (id.size() > kOut.size() && id.compare(0, kOut.size(), kOut) == 0) {
      id.erase(0, kOut.size());
      stripped[i] = true;
    }
  }
  std::vector<std::string> identity(layers.size());
  for (size_t i = 0; i < layers.size(); ++i) identity[i] = detail::leadIdentity(layers[i], rules);
  struct Placed { int rule; std::string_view person; Rect ref; Rect box; };
  std::vector<Placed> placed;
  for (size_t i = 0; i < layers.size(); ++i) {
    if (identity[i].empty()) continue;
    bool duplicate = false;
    for (size_t j = 0; j < layers.size() && !duplicate; ++j) duplicate = j != i && identity[j] == identity[i];
    if (duplicate) continue;
    const auto found = from.find(identity[i]);
    if (found == from.end() || !detail::validBox(found->second)) continue;
    int rule = -1;
    const auto person = detail::personLead(layers[i], rules, rule);
    if (!person.empty()) placed.push_back({rule, person, layers[i].rect, found->second});
    layers[i].rect = found->second;
  }
  for (auto& layer : layers) {
    const int rule = detail::followerRule(layer, rules);
    if (rule < 0) continue;
    const auto rides = rules[size_t(rule)].follows(layer);
    for (const auto& lead : placed) {
      if (lead.rule == rule && lead.person == rides) {
        layer.rect = detail::follow(layer, lead.ref, lead.box);
        break;
      }
    }
  }
  for (size_t i = 0; i < layers.size(); ++i)
    if (stripped[i]) layers[i].layerId.insert(0, kOut);
}

// One-shot form: matches, then composes.
inline Summary compose(std::vector<modules::CompositorRenderPlanLayer> out,
                       std::vector<modules::CompositorRenderPlanLayer> in, double elapsedMs, double durationMs,
                       const std::map<std::string, modules::CompositorLayerRect>& fromOverride,
                       std::vector<modules::CompositorRenderPlanLayer>& result) {
  for (auto& l : out) detail::stripPrefix(l.layerId, "take-out:");
  for (auto& l : in) detail::stripPrefix(l.layerId, "take-in:");
  const auto matches = match(out, in);
  return compose(matches, std::move(out), std::move(in), elapsedMs, durationMs, fromOverride, result);
}

}  // namespace corevideo::compositor::smart_move
