#pragma once
// Smart move (#1421), step 1: pure matching of a Take's outgoing and incoming
// render-plan layers. People present in both looks glide to their new boxes,
// people in only one look slide through the nearest edge, everything else
// crossfades exactly as Fade does, and identical layers stay untouched.
//
// Spec: docs/superpowers/specs/2026-12-12-smart-move-transitions-design.md
// section 5.2. Portable by design (std + modules/Interfaces.h only) so it
// builds in the stub suite. Nothing here holds state.
#include "modules/Interfaces.h"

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

}  // namespace corevideo::compositor::smart_move
