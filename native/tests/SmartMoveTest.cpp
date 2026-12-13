#include "compositor/SmartMove.h"
#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <map>
#include <string>
#include <vector>

using corevideo::modules::CompositorLayerRect;
using corevideo::modules::CompositorRenderPlanLayer;
namespace sm = corevideo::compositor::smart_move;

namespace {
CompositorRenderPlanLayer layer(const std::string& id, const std::string& kind, CompositorLayerRect rect) {
  CompositorRenderPlanLayer l;
  l.layerId = id;
  l.kind = kind;
  l.rect = rect;
  return l;
}
// A Tiles member layer as MediaCore emits it (MediaCore.cpp "tile:" + slot).
CompositorRenderPlanLayer tile(const std::string& member, CompositorLayerRect rect) {
  auto l = layer("tile:" + member, "participant-video", rect);
  l.sourceId = member;
  l.participantId = member.rfind("zoom:", 0) == 0 ? member.substr(5) : member;
  return l;
}
const sm::Match* find(const std::vector<sm::Match>& matches, int outIndex, int inIndex) {
  for (const auto& m : matches)
    if (m.outIndex == outIndex && m.inIndex == inIndex) return &m;
  return nullptr;
}
const CompositorLayerRect kLeft{0.f, 0.f, .5f, 1.f};
const CompositorLayerRect kRight{.5f, 0.f, .5f, 1.f};
const CompositorLayerRect kFull{0.f, 0.f, 1.f, 1.f};
const CompositorLayerRect kTop{0.f, 0.f, 1.f, .5f};
const CompositorLayerRect kBottom{0.f, .5f, 1.f, .5f};

TEST(SmartMove, SameMembersAreMoved) {
  std::vector<CompositorRenderPlanLayer> out{tile("zoom:1", kLeft), tile("zoom:2", kRight)};
  std::vector<CompositorRenderPlanLayer> in{tile("zoom:1", kTop), tile("zoom:2", kBottom)};
  const auto matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 2u);
  const auto* a = find(matches, 0, 0);
  const auto* b = find(matches, 1, 1);
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  if (!a || !b) return;
  EXPECT_EQ(a->treatment, sm::Treatment::Move);
  EXPECT_EQ(a->identity, "zoom:1");
  EXPECT_STREQ(a->rule, "tiles");
  EXPECT_EQ(b->treatment, sm::Treatment::Move);
  EXPECT_EQ(b->identity, "zoom:2");
}

TEST(SmartMove, APersonOnlyInTheOldLookSlidesOut) {
  std::vector<CompositorRenderPlanLayer> out{tile("zoom:1", kLeft), tile("zoom:2", kRight)};
  std::vector<CompositorRenderPlanLayer> in{tile("zoom:1", kFull)};
  const auto matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 2u);
  const auto* gone = find(matches, 1, -1);
  ASSERT_NE(gone, nullptr);
  if (!gone) return;
  EXPECT_EQ(gone->treatment, sm::Treatment::SlideOut);
  EXPECT_EQ(gone->identity, "zoom:2");
  const auto* kept = find(matches, 0, 0);
  ASSERT_NE(kept, nullptr);
  if (kept) EXPECT_EQ(kept->treatment, sm::Treatment::Move);
}

TEST(SmartMove, APersonOnlyInTheNewLookSlidesIn) {
  std::vector<CompositorRenderPlanLayer> out{tile("zoom:1", kFull)};
  std::vector<CompositorRenderPlanLayer> in{tile("zoom:1", kLeft), tile("capture:cam", kRight)};
  const auto matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 2u);
  const auto* arrived = find(matches, -1, 1);
  ASSERT_NE(arrived, nullptr);
  if (!arrived) return;
  EXPECT_EQ(arrived->treatment, sm::Treatment::SlideIn);
  EXPECT_EQ(arrived->identity, "capture:cam");
}

TEST(SmartMove, APersonStillOnScreenAsAnotherKindIsFadedNotSlid) {
  std::vector<CompositorRenderPlanLayer> out{tile("zoom:3", kLeft)};
  auto route = layer("route:cam", "participant-video", kFull);
  route.participantId = "3";
  std::vector<CompositorRenderPlanLayer> in{route};
  const auto matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 2u);
  const auto* tileMatch = find(matches, 0, -1);
  const auto* routeMatch = find(matches, -1, 0);
  ASSERT_NE(tileMatch, nullptr);
  ASSERT_NE(routeMatch, nullptr);
  if (!tileMatch || !routeMatch) return;
  EXPECT_EQ(tileMatch->treatment, sm::Treatment::FadeOut);
  EXPECT_EQ(routeMatch->treatment, sm::Treatment::FadeIn);
}

TEST(SmartMove, ADuplicateIdentityIsNeverMatched) {
  std::vector<CompositorRenderPlanLayer> out{tile("zoom:1", kFull)};
  std::vector<CompositorRenderPlanLayer> in{tile("zoom:1", kLeft), tile("zoom:1", kRight)};
  const auto matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 3u);
  const auto* a = find(matches, 0, -1);
  const auto* b = find(matches, -1, 0);
  const auto* c = find(matches, -1, 1);
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  ASSERT_NE(c, nullptr);
  if (!a || !b || !c) return;
  EXPECT_EQ(a->treatment, sm::Treatment::FadeOut);
  EXPECT_EQ(b->treatment, sm::Treatment::FadeIn);
  EXPECT_EQ(c->treatment, sm::Treatment::FadeIn);
}

TEST(SmartMove, IdenticalLayersStay) {
  auto bg = layer("background:a", "media", kFull);
  bg.mediaAssetId = "asset-a";
  std::vector<CompositorRenderPlanLayer> out{bg};
  std::vector<CompositorRenderPlanLayer> in{bg};
  auto matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 1u);
  EXPECT_EQ(matches[0].treatment, sm::Treatment::Stay);
  EXPECT_EQ(matches[0].outIndex, 0);
  EXPECT_EQ(matches[0].inIndex, 0);
  EXPECT_TRUE(sm::sameVisual(out[0], in[0]));

  in[0].rect = kLeft;
  EXPECT_FALSE(sm::sameVisual(out[0], in[0]));
  matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 2u);
  const auto* gone = find(matches, 0, -1);
  const auto* arrived = find(matches, -1, 0);
  ASSERT_NE(gone, nullptr);
  ASSERT_NE(arrived, nullptr);
  if (!gone || !arrived) return;
  EXPECT_EQ(gone->treatment, sm::Treatment::FadeOut);
  EXPECT_EQ(arrived->treatment, sm::Treatment::FadeIn);
}

TEST(SmartMove, FollowersRideTheirTileAndAreNotMatchedOnTheirOwn) {
  auto glowOut = layer("tiles-glow:zoom:1", "tiles-glow", kLeft);
  glowOut.participantId = "1";
  auto glowIn = layer("tiles-glow:zoom:1", "tiles-glow", kFull);
  glowIn.participantId = "1";
  std::vector<CompositorRenderPlanLayer> out{tile("zoom:1", kLeft), glowOut};
  std::vector<CompositorRenderPlanLayer> in{glowIn, tile("zoom:1", kFull)};
  auto matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 2u);
  const auto* glow = find(matches, 1, 0);
  ASSERT_NE(glow, nullptr);
  if (glow) {
    EXPECT_EQ(glow->treatment, sm::Treatment::Move);
    EXPECT_EQ(glow->identity, "zoom:1");
    EXPECT_STREQ(glow->rule, "tiles-follower");
  }
  const auto* lead = find(matches, 0, 1);
  ASSERT_NE(lead, nullptr);
  if (lead) EXPECT_STREQ(lead->rule, "tiles");

  // Without its tile moving, a follower is never matched on its own.
  std::vector<CompositorRenderPlanLayer> glowsOnlyOut{glowOut};
  std::vector<CompositorRenderPlanLayer> glowsOnlyIn{glowIn};
  matches = sm::match(glowsOnlyOut, glowsOnlyIn);
  ASSERT_EQ(matches.size(), 2u);
  for (const auto& m : matches) EXPECT_NE(m.treatment, sm::Treatment::Move);
}

// Review fix round 1: "Panel" -> "Panel + logo" with an identical wall. The
// tile Stays; its name line (an overlay, never sameVisual) must ride it, not
// dip through FadeOut + FadeIn in the same box.
TEST(SmartMove, FollowersOfAStayedTileAreNotFaded) {
  auto nameOut = layer("tile-name:zoom:1", "overlay", {0.f, .9f, .5f, .1f});
  nameOut.sourceId = "zoom:1";
  nameOut.hasOverlayContent = true;
  auto nameIn = nameOut;
  auto logo = layer("logo:a", "media", {.8f, 0.f, .2f, .2f});
  logo.mediaAssetId = "logo";
  std::vector<CompositorRenderPlanLayer> out{tile("zoom:1", kLeft), nameOut};
  std::vector<CompositorRenderPlanLayer> in{tile("zoom:1", kLeft), nameIn, logo};
  const auto matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 3u);
  const auto* stayed = find(matches, 0, 0);
  const auto* name = find(matches, 1, 1);
  ASSERT_NE(stayed, nullptr);
  ASSERT_NE(name, nullptr);
  if (!stayed || !name) return;
  EXPECT_EQ(stayed->treatment, sm::Treatment::Stay);
  EXPECT_EQ(name->treatment, sm::Treatment::Move);
  EXPECT_EQ(name->identity, "zoom:1");
  EXPECT_STREQ(name->rule, "tiles-follower");
  for (const auto& m : matches) {
    EXPECT_NE(m.treatment, sm::Treatment::FadeOut);
  }
}

// Presence counts sourceId AND participantId: a layer keyed by another source
// but carrying the person's participantId still keeps that person on screen.
TEST(SmartMove, PresenceCountsSourceAndParticipant) {
  std::vector<CompositorRenderPlanLayer> out{tile("zoom:7", kLeft)};
  auto framed = layer("route:framed", "participant-video", kFull);
  framed.sourceId = "framer:7";
  framed.participantId = "7";
  std::vector<CompositorRenderPlanLayer> in{framed};
  const auto matches = sm::match(out, in);
  const auto* gone = find(matches, 0, -1);
  ASSERT_NE(gone, nullptr);
  if (gone) EXPECT_EQ(gone->treatment, sm::Treatment::FadeOut);
  EXPECT_EQ(sm::personKey(framed), "framer:7");
}

TEST(SmartMove, WallBackgroundsMatchOneToOne) {
  auto bgOut = layer("tiles-bg:tiles:a", "tiles-background", kFull);
  bgOut.sourceId = bgOut.layerId;
  bgOut.hasFillColor = true;
  auto bgIn = layer("tiles-bg:tiles:b", "tiles-background", kTop);
  bgIn.sourceId = bgIn.layerId;
  bgIn.hasFillColor = true;
  std::vector<CompositorRenderPlanLayer> out{bgOut};
  std::vector<CompositorRenderPlanLayer> in{bgIn};
  const auto matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 1u);
  EXPECT_EQ(matches[0].treatment, sm::Treatment::Move);
  EXPECT_EQ(matches[0].outIndex, 0);
  EXPECT_EQ(matches[0].inIndex, 0);
  EXPECT_EQ(matches[0].identity, "#wall-bg");

  // A live wall background moves when both sides name the same source.
  auto liveOut = layer("tiles-source-bg:tiles:a", "participant-video", kFull);
  liveOut.sourceId = "capture:bg";
  auto liveIn = layer("tiles-source-bg:tiles:b", "participant-video", kTop);
  liveIn.sourceId = "capture:bg";
  std::vector<CompositorRenderPlanLayer> liveOuts{liveOut};
  std::vector<CompositorRenderPlanLayer> liveIns{liveIn};
  const auto live = sm::match(liveOuts, liveIns);
  ASSERT_EQ(live.size(), 1u);
  EXPECT_EQ(live[0].treatment, sm::Treatment::Move);
  EXPECT_EQ(live[0].identity, "#wall-source-bg:capture:bg");
}

TEST(SmartMove, ZeroSizeOrNonFiniteBoxesAreNeverMatched) {
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  std::vector<CompositorRenderPlanLayer> out{tile("zoom:1", {0.f, 0.f, 0.f, 1.f}), tile("zoom:2", {nan, 0.f, .5f, 1.f})};
  std::vector<CompositorRenderPlanLayer> in{tile("zoom:1", kFull), tile("zoom:2", {0.f, 0.f, inf, 1.f})};
  const auto matches = sm::match(out, in);
  ASSERT_EQ(matches.size(), 4u);
  for (const auto& m : matches) {
    if (m.outIndex >= 0) EXPECT_EQ(m.treatment, sm::Treatment::FadeOut);
    else EXPECT_EQ(m.treatment, sm::Treatment::FadeIn);
  }
}

TEST(SmartMove, EveryLayerAppearsExactlyOnce) {
  std::vector<CompositorRenderPlanLayer> out;
  std::vector<CompositorRenderPlanLayer> in;
  auto bgOut = layer("tiles-bg:tiles:a", "tiles-background", kFull);
  bgOut.sourceId = bgOut.layerId;
  out.push_back(bgOut);
  for (int i = 0; i < 16; ++i) {
    const float x = float(i % 4) / 4.f, y = float(i / 4) / 4.f;
    out.push_back(tile("zoom:" + std::to_string(i), {x, y, .25f, .25f}));
    auto glow = layer("tiles-glow:zoom:" + std::to_string(i), "tiles-glow", {x, y, .25f, .25f});
    glow.participantId = std::to_string(i);
    out.push_back(glow);
  }
  auto bgIn = layer("tiles-bg:tiles:b", "tiles-background", kFull);
  bgIn.sourceId = bgIn.layerId;
  in.push_back(bgIn);
  for (int i = 4; i < 13; ++i) {  // 9 members, 4..12: overlaps 4..12, drops 0..3 and 13..15
    const int k = i - 4;
    const float x = float(k % 3) / 3.f, y = float(k / 3) / 3.f;
    in.push_back(tile("zoom:" + std::to_string(i), {x, y, 1.f / 3.f, 1.f / 3.f}));
    auto name = layer("tile-name:zoom:" + std::to_string(i), "overlay", {x, y + .25f, 1.f / 3.f, .05f});
    name.sourceId = "zoom:" + std::to_string(i);
    in.push_back(name);
  }
  auto stay = layer("background:a", "media", kFull);
  stay.mediaAssetId = "asset";
  out.push_back(stay);
  in.push_back(stay);

  const auto matches = sm::match(out, in);
  std::vector<int> outSeen(out.size(), 0), inSeen(in.size(), 0);
  int moved = 0, slidOut = 0, stayed = 0;
  for (const auto& m : matches) {
    EXPECT_TRUE(m.outIndex >= 0 || m.inIndex >= 0);
    if (m.outIndex >= 0) ++outSeen[size_t(m.outIndex)];
    if (m.inIndex >= 0) ++inSeen[size_t(m.inIndex)];
    if (m.treatment == sm::Treatment::Move && m.rule && std::string(m.rule) == "tiles") ++moved;
    if (m.treatment == sm::Treatment::SlideOut) ++slidOut;
    if (m.treatment == sm::Treatment::Stay) ++stayed;
  }
  for (size_t i = 0; i < out.size(); ++i) EXPECT_EQ(outSeen[i], 1) << "out " << out[i].layerId;
  for (size_t i = 0; i < in.size(); ++i) EXPECT_EQ(inSeen[i], 1) << "in " << in[i].layerId;
  EXPECT_EQ(moved, 9 + 1);       // nine shared members plus the wall background
  EXPECT_EQ(slidOut, 7 + 7);     // seven departing tiles, each with its glow
  EXPECT_EQ(stayed, 1);
}

// ---- Task 2: composition at a time -------------------------------------

using Layers = std::vector<CompositorRenderPlanLayer>;
using Overrides = std::map<std::string, CompositorLayerRect>;

// MediaCore namespaces both plans before composing (take-out: +0,
// take-in: +100000).
Layers takeOut(Layers layers) {
  for (auto& l : layers) l.layerId = "take-out:" + l.layerId;
  return layers;
}
Layers takeIn(Layers layers) {
  for (auto& l : layers) {
    l.layerId = "take-in:" + l.layerId;
    l.order += 100000;
  }
  return layers;
}
const CompositorRenderPlanLayer* findLayer(const Layers& layers, const std::string& id) {
  for (const auto& l : layers)
    if (l.layerId == id) return &l;
  return nullptr;
}
int countLayer(const Layers& layers, const std::string& id) {
  int n = 0;
  for (const auto& l : layers) n += l.layerId == id ? 1 : 0;
  return n;
}
bool sameRect(const CompositorLayerRect& a, const CompositorLayerRect& b) {
  return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}
Layers composeAt(const Layers& out, const Layers& in, double elapsed, double duration,
                 const Overrides& from = {}, sm::Summary* summary = nullptr) {
  Layers result;
  const auto s = sm::compose(takeOut(out), takeIn(in), elapsed, duration, from, result);
  if (summary) *summary = s;
  return result;
}

TEST(SmartMove, CurveStartsAtZeroAndLandsExactlyAtTheDuration) {
  EXPECT_EQ(sm::curve(0, 300), 0.0);
  EXPECT_EQ(sm::curve(300, 300), 1.0);
  EXPECT_NEAR(sm::curve(150, 300), 0.852, 0.005);
  double previous = -1;
  for (int t = 0; t <= 300; ++t) {
    const double v = sm::curve(t, 300);
    EXPECT_GE(v, previous) << t;
    EXPECT_GE(v, 0.0);
    EXPECT_LE(v, 1.0);
    previous = v;
  }
  EXPECT_EQ(sm::curve(400, 300), 1.0);
  EXPECT_EQ(sm::curve(-5, 300), 0.0);
  EXPECT_EQ(sm::curve(0, 0), 1.0);
  EXPECT_EQ(sm::curve(10, -1), 1.0);
}

TEST(SmartMove, AMovedTileIsAtItsOldBoxAtZeroAndItsNewBoxAtTheEnd) {
  const CompositorLayerRect oldBox{.1f, .2f, .3f, .4f};
  const CompositorLayerRect newBox{.55f, .05f, .35f, .45f};
  auto incoming = tile("zoom:1", newBox);
  incoming.opacity = .8f;
  const Layers out{tile("zoom:1", oldBox)}, in{incoming};

  const auto start = composeAt(out, in, 0, 500);
  ASSERT_EQ(start.size(), 1u);
  if (start.size() != 1u) return;
  EXPECT_EQ(start[0].layerId, "take-in:tile:zoom:1");
  EXPECT_TRUE(sameRect(start[0].rect, oldBox));
  EXPECT_EQ(start[0].order, 100000);

  const auto middle = composeAt(out, in, 250, 500);
  ASSERT_EQ(middle.size(), 1u);
  if (middle.size() != 1u) return;
  const float s = float(sm::curve(250, 500));
  EXPECT_NEAR(middle[0].rect.x, oldBox.x + (newBox.x - oldBox.x) * s, 1e-6);
  EXPECT_NEAR(middle[0].rect.width, oldBox.width + (newBox.width - oldBox.width) * s, 1e-6);

  const auto end = composeAt(out, in, 500, 500);
  ASSERT_EQ(end.size(), 1u);
  if (end.size() != 1u) return;
  EXPECT_EQ(end[0].layerId, "take-in:tile:zoom:1");
  EXPECT_TRUE(sameRect(end[0].rect, newBox));
  EXPECT_NEAR(end[0].opacity, .8f, 1e-6);
}

TEST(SmartMove, AMovedTileUsesTheFromOverride) {
  const CompositorLayerRect drawn{.3f, .3f, .2f, .2f};
  const Layers out{tile("zoom:1", kLeft)}, in{tile("zoom:1", kRight)};
  const Overrides from{{"zoom:1", drawn}};
  const auto start = composeAt(out, in, 0, 300, from);
  ASSERT_EQ(start.size(), 1u);
  if (start.size() != 1u) return;
  EXPECT_TRUE(sameRect(start[0].rect, drawn));
  const auto end = composeAt(out, in, 300, 300, from);
  ASSERT_EQ(end.size(), 1u);
  if (end.size() != 1u) return;
  EXPECT_TRUE(sameRect(end[0].rect, kRight));
  // An override for another identity changes nothing.
  const auto other = composeAt(out, in, 0, 300, {{"zoom:9", drawn}});
  ASSERT_EQ(other.size(), 1u);
  if (other.size() != 1u) return;
  EXPECT_TRUE(sameRect(other[0].rect, kLeft));
}

TEST(SmartMove, SlidesUseTheNearestEdge) {
  const CompositorLayerRect leftBox{.1f, .3f, .2f, .3f};  // centre x .2
  EXPECT_EQ(sm::nearestEdge(leftBox), sm::Edge::Left);
  EXPECT_EQ(sm::nearestEdge({.7f, .3f, .2f, .3f}), sm::Edge::Right);
  EXPECT_EQ(sm::nearestEdge({.4f, .05f, .2f, .2f}), sm::Edge::Top);
  EXPECT_EQ(sm::nearestEdge({.4f, .75f, .2f, .2f}), sm::Edge::Bottom);
  EXPECT_EQ(sm::nearestEdge(kFull), sm::Edge::Left);  // all tie: left first
  EXPECT_EQ(sm::nearestEdge({.5f, 0.f, .5f, .5f}), sm::Edge::Right);  // right ties top: right first
  EXPECT_TRUE(sameRect(sm::offFrame(leftBox, sm::Edge::Left), {-.2f, .3f, .2f, .3f}));
  EXPECT_TRUE(sameRect(sm::offFrame(leftBox, sm::Edge::Right), {1.f, .3f, .2f, .3f}));
  EXPECT_TRUE(sameRect(sm::offFrame(leftBox, sm::Edge::Top), {.1f, -.3f, .2f, .3f}));
  EXPECT_TRUE(sameRect(sm::offFrame(leftBox, sm::Edge::Bottom), {.1f, 1.f, .2f, .3f}));

  auto leaving = tile("zoom:2", leftBox);
  leaving.opacity = .9f;
  const CompositorLayerRect rightBox{.7f, .3f, .2f, .3f};
  const Layers out{leaving}, in{tile("zoom:3", rightBox)};

  const auto start = composeAt(out, in, 0, 300);
  ASSERT_EQ(start.size(), 2u);
  if (start.size() != 2u) return;
  const auto* goneAt0 = findLayer(start, "take-out:tile:zoom:2");
  const auto* newAt0 = findLayer(start, "take-in:tile:zoom:3");
  ASSERT_NE(goneAt0, nullptr);
  ASSERT_NE(newAt0, nullptr);
  if (!goneAt0 || !newAt0) return;
  EXPECT_TRUE(sameRect(goneAt0->rect, leftBox));
  EXPECT_TRUE(sameRect(newAt0->rect, sm::offFrame(rightBox, sm::Edge::Right)));
  EXPECT_NEAR(goneAt0->opacity, .9f, 1e-6);
  EXPECT_NEAR(newAt0->opacity, 1.f, 1e-6);

  const auto end = composeAt(out, in, 300, 300);
  const auto* gone = findLayer(end, "take-out:tile:zoom:2");
  const auto* arrived = findLayer(end, "take-in:tile:zoom:3");
  ASSERT_NE(gone, nullptr);
  ASSERT_NE(arrived, nullptr);
  if (!gone || !arrived) return;
  EXPECT_TRUE(sameRect(gone->rect, sm::offFrame(leftBox, sm::Edge::Left)));
  EXPECT_TRUE(sameRect(arrived->rect, rightBox));
  EXPECT_NEAR(gone->opacity, .9f, 1e-6);
  EXPECT_NEAR(arrived->opacity, 1.f, 1e-6);
  EXPECT_EQ(gone->order, 0);
  EXPECT_EQ(arrived->order, 100000);
}

TEST(SmartMove, FadedLayersUseFadeMath) {
  auto oldMedia = layer("media:a", "media", kFull);
  oldMedia.mediaAssetId = "a";
  oldMedia.opacity = .8f;
  auto newMedia = layer("media:b", "media", kFull);
  newMedia.mediaAssetId = "b";
  newMedia.opacity = .6f;
  const auto result = composeAt({oldMedia}, {newMedia}, 75, 300);  // T/4, linear like Fade
  const auto* o = findLayer(result, "take-out:media:a");
  const auto* n = findLayer(result, "take-in:media:b");
  ASSERT_NE(o, nullptr);
  ASSERT_NE(n, nullptr);
  if (!o || !n) return;
  EXPECT_NEAR(o->opacity, .75f * .8f, 1e-6);
  EXPECT_NEAR(n->opacity, .25f * .6f, 1e-6);
  EXPECT_TRUE(sameRect(o->rect, kFull));
  EXPECT_TRUE(sameRect(n->rect, kFull));
}

TEST(SmartMove, AWallBackgroundWithADifferentColourCrossfadesWhileMoving) {
  auto bg = [](const std::string& wall, CompositorLayerRect rect, const std::string& colour) {
    auto l = layer("tiles-bg:" + wall, "tiles-background", rect);
    l.hasFillColor = true;
    l.fillColor = colour;
    return l;
  };
  const Layers out{bg("tiles:a", kFull, "#000000")}, in{bg("tiles:b", kTop, "#202020")};
  const auto result = composeAt(out, in, 75, 300);
  ASSERT_EQ(result.size(), 2u);
  if (result.size() != 2u) return;
  const auto* o = findLayer(result, "take-out:tiles-bg:tiles:a");
  const auto* n = findLayer(result, "take-in:tiles-bg:tiles:b");
  ASSERT_NE(o, nullptr);
  ASSERT_NE(n, nullptr);
  if (!o || !n) return;
  EXPECT_TRUE(sameRect(o->rect, n->rect));  // both at the moving rect
  const float s = float(sm::curve(75, 300));
  EXPECT_NEAR(n->rect.height, 1.f + (.5f - 1.f) * s, 1e-6);
  EXPECT_NEAR(o->opacity, 1.f, 1e-6);  // exact dissolve: old colour stays fully up underneath
  EXPECT_NEAR(n->opacity, .25f, 1e-6);
  EXPECT_EQ(o->fillColor, "#000000");
  EXPECT_EQ(n->fillColor, "#202020");
  EXPECT_EQ(o->order, n->order - 1);  // old half just under the new, at the incoming background's depth

  // Mid-move (p = 0.5) the two halves together still cover the wall fully.
  const auto half = composeAt(out, in, 150, 300);
  const auto* ho = findLayer(half, "take-out:tiles-bg:tiles:a");
  const auto* hn = findLayer(half, "take-in:tiles-bg:tiles:b");
  ASSERT_NE(ho, nullptr);
  ASSERT_NE(hn, nullptr);
  if (!ho || !hn) return;
  EXPECT_NEAR(1.f - (1.f - hn->opacity) * (1.f - ho->opacity), 1.f, 1e-6);
  EXPECT_NEAR(hn->opacity, .5f, 1e-6);

  // Opaque to transparent (#00000000, a "transparent background" wall): the
  // old colour fades as Fade does and is gone at T, so nothing pops after.
  const Layers clear{bg("tiles:b", kTop, "#00000000")};
  const auto quarter = composeAt(out, clear, 75, 300);
  const auto* qo = findLayer(quarter, "take-out:tiles-bg:tiles:a");
  ASSERT_NE(qo, nullptr);
  if (qo) EXPECT_NEAR(qo->opacity, .75f, 1e-6);
  const auto landed = composeAt(out, clear, 300, 300);
  const auto* lo = findLayer(landed, "take-out:tiles-bg:tiles:a");
  const auto* ln = findLayer(landed, "take-in:tiles-bg:tiles:b");
  ASSERT_NE(lo, nullptr);
  ASSERT_NE(ln, nullptr);
  if (lo) EXPECT_NEAR(lo->opacity, 0.f, 1e-6);
  if (ln) EXPECT_NEAR(ln->opacity, 1.f, 1e-6);

  // A half-opacity new wall: the complement (old a(1-p), new a p).
  auto dim = bg("tiles:b", kTop, "#202020");
  dim.opacity = .5f;
  const auto dimmed = composeAt(out, {dim}, 75, 300);
  const auto* dmo = findLayer(dimmed, "take-out:tiles-bg:tiles:a");
  const auto* dmn = findLayer(dimmed, "take-in:tiles-bg:tiles:b");
  ASSERT_NE(dmo, nullptr);
  ASSERT_NE(dmn, nullptr);
  if (!dmo || !dmn) return;
  EXPECT_NEAR(dmo->opacity, .75f, 1e-6);
  EXPECT_NEAR(dmn->opacity, .5f * .25f, 1e-6);
  // A #RRGGBBAA fill with alpha below ff is translucent too.
  const auto tinted = composeAt(out, {bg("tiles:b", kTop, "#202020cc")}, 75, 300);
  const auto* to = findLayer(tinted, "take-out:tiles-bg:tiles:a");
  ASSERT_NE(to, nullptr);
  if (to) EXPECT_NEAR(to->opacity, .75f, 1e-6);

  // Same colour: one layer, no crossfade.
  const auto same = composeAt(out, {bg("tiles:b", kTop, "#000000")}, 75, 300);
  ASSERT_EQ(same.size(), 1u);
  if (same.size() != 1u) return;
  EXPECT_EQ(same[0].layerId, "take-in:tiles-bg:tiles:b");
  EXPECT_NEAR(same[0].opacity, 1.f, 1e-6);
}

TEST(SmartMove, SummaryCountsEachTreatment) {
  auto glow = [](const std::string& member, CompositorLayerRect rect) {
    return layer("tiles-glow:" + member, "tiles-glow", rect);
  };
  auto stay = layer("background:a", "media", kFull);
  stay.mediaAssetId = "asset";
  auto oldMedia = layer("media:a", "media", kFull);
  oldMedia.mediaAssetId = "a";
  auto newMedia = layer("media:b", "media", kFull);
  newMedia.mediaAssetId = "b";
  const Layers out{stay, tile("zoom:1", kLeft), glow("zoom:1", kLeft), tile("zoom:2", kRight), oldMedia};
  const Layers in{stay, tile("zoom:1", kTop), glow("zoom:1", kTop), tile("zoom:3", kBottom), newMedia};
  sm::Summary summary;
  const auto result = composeAt(out, in, 100, 300, {}, &summary);
  EXPECT_EQ(summary.matched, 1);  // zoom:1 (its glow rides it and is not counted)
  EXPECT_EQ(summary.slidOut, 1);  // zoom:2
  EXPECT_EQ(summary.slidIn, 1);   // zoom:3
  EXPECT_EQ(summary.faded, 2);    // media:a out, media:b in
  EXPECT_EQ(summary.stayed, 1);   // background:a
  EXPECT_EQ(result.size(), 7u);
  EXPECT_EQ(countLayer(result, "take-in:background:a"), 1);
  EXPECT_EQ(countLayer(result, "take-out:background:a"), 0);

  sm::Summary none;
  composeAt({oldMedia}, {newMedia}, 0, 300, {}, &none);
  EXPECT_EQ(none.matched, 0);
  EXPECT_EQ(none.faded, 2);
}

TEST(SmartMove, FollowersTakeTheirTilesInterpolatedBox) {
  auto glow = [](const std::string& member, CompositorLayerRect rect) {
    return layer("tiles-glow:" + member, "tiles-glow", rect);
  };
  // The name band sits in the tile's lower-left corner, inset .02 / .03.
  auto name = [](const std::string& member, CompositorLayerRect tileRect) {
    auto l = layer("tile-name:" + member, "overlay",
                   {tileRect.x + .02f, tileRect.y + tileRect.height - .03f - .05f, .2f, .05f});
    l.hasOverlayContent = true;
    l.overlay.appearance.anchor = "lower-left";
    return l;
  };
  const CompositorLayerRect oldBox{0.f, 0.f, .5f, 1.f};
  const CompositorLayerRect newBox{.5f, 0.f, .5f, .5f};
  const CompositorLayerRect drawn{.1f, .1f, .4f, .8f};
  const Layers out{tile("zoom:1", oldBox), glow("zoom:1", oldBox), name("zoom:1", oldBox)};
  const Layers in{tile("zoom:1", newBox), glow("zoom:1", newBox), name("zoom:1", newBox)};

  for (const double t : {0.0, 120.0, 300.0}) {
    const auto result = composeAt(out, in, t, 300, {{"zoom:1", drawn}});
    ASSERT_EQ(result.size(), 3u) << t;
    if (result.size() != 3u) return;
    const auto* v = findLayer(result, "take-in:tile:zoom:1");
    const auto* g = findLayer(result, "take-in:tiles-glow:zoom:1");
    const auto* n = findLayer(result, "take-in:tile-name:zoom:1");
    ASSERT_NE(v, nullptr);
    ASSERT_NE(g, nullptr);
    ASSERT_NE(n, nullptr);
    if (!v || !g || !n) return;
    EXPECT_TRUE(sameRect(g->rect, v->rect)) << t;
    const auto expected = corevideo::compositor::followTilesNameLine(
        {in[2].rect.x, in[2].rect.y, in[2].rect.width, in[2].rect.height},
        {newBox.x, newBox.y, newBox.width, newBox.height},
        {v->rect.x, v->rect.y, v->rect.width, v->rect.height}, "lower-left");
    EXPECT_NEAR(n->rect.x, expected.x, 1e-6) << t;
    EXPECT_NEAR(n->rect.y, expected.y, 1e-6) << t;
    EXPECT_NEAR(n->rect.width, expected.width, 1e-6) << t;
    if (t == 0.0) EXPECT_TRUE(sameRect(v->rect, drawn));
    if (t == 300.0) EXPECT_TRUE(sameRect(n->rect, in[2].rect));
  }

  // A follower on only one side rides its tile while it fades: the outgoing
  // glow (no incoming glow) takes the moving tile box, the incoming name
  // keeps its offset from the moving tile.
  const Layers outGlowOnly{tile("zoom:1", oldBox), glow("zoom:1", oldBox)};
  const Layers inNameOnly{tile("zoom:1", newBox), name("zoom:1", newBox)};
  const auto mid = composeAt(outGlowOnly, inNameOnly, 150, 300);
  ASSERT_EQ(mid.size(), 3u);
  if (mid.size() != 3u) return;
  const auto* v = findLayer(mid, "take-in:tile:zoom:1");
  const auto* g = findLayer(mid, "take-out:tiles-glow:zoom:1");
  const auto* n = findLayer(mid, "take-in:tile-name:zoom:1");
  ASSERT_NE(v, nullptr);
  ASSERT_NE(g, nullptr);
  ASSERT_NE(n, nullptr);
  if (!v || !g || !n) return;
  EXPECT_TRUE(sameRect(g->rect, v->rect));
  EXPECT_NEAR(g->opacity, .5f, 1e-6);
  EXPECT_NEAR(n->opacity, .5f, 1e-6);
  const auto expected = corevideo::compositor::followTilesNameLine(
      {inNameOnly[1].rect.x, inNameOnly[1].rect.y, inNameOnly[1].rect.width, inNameOnly[1].rect.height},
      {newBox.x, newBox.y, newBox.width, newBox.height},
      {v->rect.x, v->rect.y, v->rect.width, v->rect.height}, "lower-left");
  EXPECT_NEAR(n->rect.x, expected.x, 1e-6);
  EXPECT_NEAR(n->rect.y, expected.y, 1e-6);

  // Followers of a stayed tile do not move at all.
  const Layers same{tile("zoom:1", oldBox), glow("zoom:1", oldBox), name("zoom:1", oldBox)};
  const auto still = composeAt(same, same, 150, 300);
  ASSERT_EQ(still.size(), 3u);
  if (still.size() != 3u) return;
  for (const auto& l : still) {
    const auto* original = findLayer(same, l.layerId.substr(8));
    ASSERT_NE(original, nullptr) << l.layerId;
    if (original) EXPECT_TRUE(sameRect(l.rect, original->rect)) << l.layerId;
    EXPECT_EQ(l.opacity, 1.f) << l.layerId;
  }
}

// ---- Task 2 fix round 1: stacking of leaving layers ----------------------

// The compositor's draw order within a depth class: (order, layerId).
bool drawsAbove(const CompositorRenderPlanLayer& a, const CompositorRenderPlanLayer& b) {
  if (a.order != b.order) return a.order > b.order;
  return a.layerId > b.layerId;
}
CompositorRenderPlanLayer wallBg(const std::string& wall, CompositorLayerRect rect, int order) {
  auto l = layer("tiles-bg:" + wall, "tiles-background", rect);
  l.hasFillColor = true;
  l.fillColor = "#101010";
  l.order = order;
  return l;
}
CompositorRenderPlanLayer orderedTile(const std::string& member, CompositorLayerRect rect, int order) {
  auto l = tile(member, rect);
  l.order = order;
  return l;
}

TEST(SmartMove, ASlidOutTileDrawsAboveTheMovedWallBackground) {
  // Wall of 4 (full frame) to wall of 2 (top half): zoom:3 and zoom:4 leave.
  const Layers out{wallBg("tiles:a", kFull, 10), orderedTile("zoom:1", {0.f, 0.f, .5f, .5f}, 11),
                   orderedTile("zoom:2", {.5f, 0.f, .5f, .5f}, 12), orderedTile("zoom:3", {0.f, .5f, .5f, .5f}, 13),
                   orderedTile("zoom:4", {.5f, .5f, .5f, .5f}, 14)};
  const Layers in{wallBg("tiles:b", kTop, 10), orderedTile("zoom:1", {0.f, 0.f, .5f, .5f}, 11),
                  orderedTile("zoom:2", {.5f, 0.f, .5f, .5f}, 12)};
  sm::Summary summary;
  const auto result = composeAt(out, in, 0, 300, {}, &summary);
  EXPECT_EQ(summary.slidOut, 2);
  const auto* bg = findLayer(result, "take-in:tiles-bg:tiles:b");
  const auto* two = findLayer(result, "take-in:tile:zoom:2");
  const auto* three = findLayer(result, "take-out:tile:zoom:3");
  const auto* four = findLayer(result, "take-out:tile:zoom:4");
  ASSERT_NE(bg, nullptr);
  ASSERT_NE(two, nullptr);
  ASSERT_NE(three, nullptr);
  ASSERT_NE(four, nullptr);
  if (!bg || !two || !three || !four) return;
  EXPECT_GT(three->order, bg->order);
  EXPECT_GT(four->order, bg->order);
  EXPECT_TRUE(drawsAbove(*three, *bg));
  EXPECT_TRUE(drawsAbove(*four, *bg));
  // Lifted onto the highest persisting layer below them (zoom:2), keeping
  // their own outgoing order.
  EXPECT_EQ(three->order, two->order);
  EXPECT_TRUE(drawsAbove(*three, *two));
  EXPECT_TRUE(drawsAbove(*four, *three));
  // At t = 0 they are still where they were, fully opaque.
  EXPECT_TRUE(sameRect(three->rect, out[3].rect));
  EXPECT_EQ(three->opacity, 1.f);
}

TEST(SmartMove, AFadedOutLayerInsideTheWallDrawsAboveTheWallBackground) {
  auto clip = layer("media:clip", "media", {.25f, .25f, .5f, .5f});
  clip.mediaAssetId = "clip";
  clip.order = 20;
  // A layer under the wall with nothing persisting below it keeps its order.
  auto under = layer("media:under", "media", kFull);
  under.mediaAssetId = "under";
  under.order = 5;
  const Layers out{under, wallBg("tiles:a", kFull, 10), clip};
  const Layers in{wallBg("tiles:b", kTop, 10)};
  const auto result = composeAt(out, in, 75, 300);
  const auto* bg = findLayer(result, "take-in:tiles-bg:tiles:b");
  const auto* faded = findLayer(result, "take-out:media:clip");
  const auto* low = findLayer(result, "take-out:media:under");
  ASSERT_NE(bg, nullptr);
  ASSERT_NE(faded, nullptr);
  ASSERT_NE(low, nullptr);
  if (!bg || !faded || !low) return;
  EXPECT_TRUE(drawsAbove(*faded, *bg));
  EXPECT_GE(faded->order, bg->order);
  EXPECT_NEAR(faded->opacity, .75f, 1e-6);
  EXPECT_EQ(low->order, 5);
}

TEST(SmartMove, ACachedMatchListComposesTheSameFrame) {
  const Layers out{wallBg("tiles:a", kFull, 10), orderedTile("zoom:1", kLeft, 11), orderedTile("zoom:2", kRight, 12)};
  const Layers in{wallBg("tiles:b", kTop, 10), orderedTile("zoom:1", kTop, 11)};
  const auto matches = sm::matchTake(takeOut(out), takeIn(in));
  const auto once = composeAt(out, in, 120, 300);
  Layers cached;
  sm::compose(matches, takeOut(out), takeIn(in), 120, 300, {}, cached);
  // A stale list (from other plans) is never trusted: recomputed, same frame.
  Layers stale;
  sm::compose(std::vector<sm::Match>{{0, 0, sm::Treatment::Stay, {}, nullptr}}, takeOut(out), takeIn(in), 120, 300, {},
              stale);
  for (const auto* frame : {&cached, &stale}) {
    ASSERT_EQ(frame->size(), once.size());
    if (frame->size() != once.size()) return;
    for (size_t i = 0; i < once.size(); ++i) {
      EXPECT_EQ((*frame)[i].layerId, once[i].layerId);
      EXPECT_EQ((*frame)[i].order, once[i].order);
      EXPECT_TRUE(sameRect((*frame)[i].rect, once[i].rect));
      EXPECT_EQ((*frame)[i].opacity, once[i].opacity);
    }
  }
}

TEST(SmartMove, ASlidOutTileDrawsAboveBothHalvesOfAColourChangingWallBackground) {
  // An all-new wall: zoom:1 leaves, zoom:2 arrives, the background changes colour.
  auto oldBg = wallBg("tiles:a", kFull, 10);
  oldBg.fillColor = "#000000";
  auto newBg = wallBg("tiles:b", kTop, 10);
  newBg.fillColor = "#202020";
  const Layers out{oldBg, orderedTile("zoom:1", kLeft, 11)};
  const Layers in{newBg, orderedTile("zoom:2", {0.f, 0.f, .5f, .5f}, 11)};
  const auto result = composeAt(out, in, 0, 300);
  const auto* oldHalf = findLayer(result, "take-out:tiles-bg:tiles:a");
  const auto* newHalf = findLayer(result, "take-in:tiles-bg:tiles:b");
  const auto* leaving = findLayer(result, "take-out:tile:zoom:1");
  ASSERT_NE(oldHalf, nullptr);
  ASSERT_NE(newHalf, nullptr);
  ASSERT_NE(leaving, nullptr);
  if (!oldHalf || !newHalf || !leaving) return;
  EXPECT_NEAR(oldHalf->opacity, 1.f, 1e-6);  // t = 0: the old colour is fully up
  EXPECT_TRUE(drawsAbove(*leaving, *oldHalf));
  EXPECT_TRUE(drawsAbove(*leaving, *newHalf));
  EXPECT_TRUE(drawsAbove(*newHalf, *oldHalf));
}

TEST(SmartMove, ASameShapeForeignMatchListIsNotTrusted) {
  // Mid-move, zoom:1's box is now held by zoom:2 (same size wall).
  const Layers out{orderedTile("zoom:1", kLeft, 11)};
  const Layers in{orderedTile("zoom:2", kRight, 11)};
  // A list cached from plans where zoom:1 was on both sides: same shape.
  const auto foreign = sm::matchTake(takeOut(out), takeIn({orderedTile("zoom:1", kRight, 11)}));
  ASSERT_EQ(foreign.size(), 1u);
  if (foreign.size() != 1u) return;
  EXPECT_EQ(foreign[0].treatment, sm::Treatment::Move);
  Layers result;
  const auto summary = sm::compose(foreign, takeOut(out), takeIn(in), 0, 300, {}, result);
  EXPECT_EQ(summary.matched, 0);
  EXPECT_EQ(summary.slidOut, 1);
  EXPECT_EQ(summary.slidIn, 1);
  const auto* gone = findLayer(result, "take-out:tile:zoom:1");
  const auto* arriving = findLayer(result, "take-in:tile:zoom:2");
  ASSERT_NE(gone, nullptr);
  ASSERT_NE(arriving, nullptr);
  if (!gone || !arriving) return;
  EXPECT_TRUE(sameRect(gone->rect, kLeft));  // not moved into the new person
  EXPECT_TRUE(sameRect(arriving->rect, sm::offFrame(kRight, sm::Edge::Right)));

  // A Stay pairing different layerIds is not trusted either.
  auto media = layer("media:a", "media", kFull);
  media.mediaAssetId = "a";
  auto other = layer("media:b", "media", kFull);
  other.mediaAssetId = "a";
  Layers stayed;
  const auto s2 = sm::compose(std::vector<sm::Match>{{0, 0, sm::Treatment::Stay, {}, nullptr}}, takeOut({media}),
                              takeIn({other}), 75, 300, {}, stayed);
  EXPECT_EQ(s2.stayed, 0);
  EXPECT_EQ(s2.faded, 2);
}

// Re-Take (spec 5.5): the boxes a composed frame drew, read from its
// "take-in:" layers by lead identity.
TEST(SmartMove, DrawnBoxesReadTheIncomingLeadsOfAFrame) {
  const CompositorLayerRect mid{.25f, 0.f, .5f, .75f};
  auto in1 = tile("zoom:1", mid);
  in1.layerId = "take-in:" + in1.layerId;
  auto glow = layer("take-in:tiles-glow:zoom:1", "tiles-glow", {0.f, 0.f, .9f, .9f});
  auto leaving = tile("zoom:2", kRight);
  leaving.layerId = "take-out:" + leaving.layerId;
  auto bgNew = layer("take-in:tiles-bg:wall", "tiles-background", kTop);
  auto bgOld = layer("take-in:tiles-bg:wall-old", "tiles-background", kTop);  // crossfade halves, one box
  auto dupA = tile("zoom:3", kLeft);
  dupA.layerId = "take-in:" + dupA.layerId;
  auto dupB = dupA;
  dupB.rect = kRight;  // the same person drawn twice at different boxes: ambiguous
  auto bad = tile("zoom:4", {0.f, 0.f, 0.f, 0.f});
  bad.layerId = "take-in:" + bad.layerId;
  const auto drawn = sm::drawnBoxes({in1, glow, leaving, bgNew, bgOld, dupA, dupB, bad});
  ASSERT_EQ(drawn.size(), 2u);
  ASSERT_EQ(drawn.count("zoom:1"), 1u);
  EXPECT_EQ(drawn.at("zoom:1").x, mid.x);
  EXPECT_EQ(drawn.at("zoom:1").height, mid.height);
  ASSERT_EQ(drawn.count("#wall-bg"), 1u);
  EXPECT_EQ(drawn.at("#wall-bg").height, kTop.height);
  EXPECT_EQ(drawn.count("zoom:2"), 0u) << "a take-out: leaver is dropped";
  EXPECT_EQ(drawn.count("zoom:3"), 0u) << "an identity drawn at two boxes is ambiguous";
  EXPECT_EQ(drawn.count("zoom:4"), 0u) << "an invalid box is never a start";
}

// placeAt moves a side's leads to the drawn boxes, its followers with them,
// keeps prefixes and opacity, and leaves everything else alone.
TEST(SmartMove, PlaceAtPutsASideAtTheDrawnBoxes) {
  const CompositorLayerRect drawnBox{.1f, .2f, .4f, .4f};
  std::map<std::string, CompositorLayerRect> from{{"zoom:1", drawnBox}, {"#wall-bg", kTop}};
  auto lead = tile("zoom:1", kLeft);
  lead.layerId = "take-out:" + lead.layerId;
  lead.opacity = .5f;
  auto glow = layer("take-out:tiles-glow:zoom:1", "tiles-glow", kLeft);  // covers its tile
  auto other = tile("zoom:2", kRight);  // not in `from`
  auto bg = layer("tiles-bg:wall", "tiles-background", kFull);  // unprefixed side
  auto logo = layer("take-out:logo:a", "media", {.8f, 0.f, .2f, .2f});
  std::vector<CompositorRenderPlanLayer> side{lead, glow, other, bg, logo};
  sm::placeAt(from, side);
  EXPECT_EQ(side[0].layerId, "take-out:tile:zoom:1");
  EXPECT_EQ(side[0].rect.x, drawnBox.x);
  EXPECT_EQ(side[0].rect.width, drawnBox.width);
  EXPECT_EQ(side[0].opacity, .5f) << "boxes only";
  EXPECT_EQ(side[1].layerId, "take-out:tiles-glow:zoom:1");
  EXPECT_EQ(side[1].rect.x, drawnBox.x) << "the glow rides its tile";
  EXPECT_EQ(side[1].rect.height, drawnBox.height);
  EXPECT_EQ(side[2].rect.x, kRight.x) << "a lead not in from keeps its box";
  EXPECT_EQ(side[3].layerId, "tiles-bg:wall");
  EXPECT_EQ(side[3].rect.height, kTop.height);
  EXPECT_EQ(side[4].layerId, "take-out:logo:a");
  EXPECT_EQ(side[4].rect.x, .8f) << "a layer no rule names is untouched";

  // A duplicated lead on the side is not placed (as match() never moves it).
  std::vector<CompositorRenderPlanLayer> twice{tile("zoom:1", kLeft), tile("zoom:1", kRight)};
  sm::placeAt(from, twice);
  EXPECT_EQ(twice[0].rect.x, kLeft.x);
  EXPECT_EQ(twice[1].rect.x, kRight.x);

  // An empty `from` changes nothing.
  std::vector<CompositorRenderPlanLayer> same{tile("zoom:1", kLeft)};
  sm::placeAt({}, same);
  EXPECT_EQ(same[0].rect.x, kLeft.x);
}

// Placed then composed at 0, the frame is the drawn picture: a Clear frame and
// the first moving frame agree.
TEST(SmartMove, APlacedSideComposesFromTheSameBoxes) {
  const CompositorLayerRect drawnBox{.1f, .2f, .4f, .4f};
  const std::map<std::string, CompositorLayerRect> from{{"zoom:1", drawnBox}};
  std::vector<CompositorRenderPlanLayer> out{tile("zoom:1", kLeft)};
  out[0].layerId = "take-out:" + out[0].layerId;
  std::vector<CompositorRenderPlanLayer> in{tile("zoom:1", kTop)};
  in[0].layerId = "take-in:" + in[0].layerId;
  auto clear = out;
  sm::placeAt(from, clear);
  std::vector<CompositorRenderPlanLayer> first;
  (void)sm::compose(out, in, 0, 300, from, first);
  ASSERT_EQ(first.size(), 1u);
  EXPECT_EQ(first[0].rect.x, clear[0].rect.x);
  EXPECT_EQ(first[0].rect.y, clear[0].rect.y);
  EXPECT_EQ(first[0].rect.width, clear[0].rect.width);
  EXPECT_EQ(first[0].rect.height, clear[0].rect.height);
}

TEST(SmartMove, CurveIsTotal) {
  EXPECT_EQ(sm::curve(10, std::numeric_limits<double>::infinity()), 1.0);
  EXPECT_EQ(sm::curve(10, std::numeric_limits<double>::quiet_NaN()), 1.0);
  EXPECT_EQ(sm::curve(std::numeric_limits<double>::quiet_NaN(), 300), 0.0);
  EXPECT_EQ(sm::curve(std::numeric_limits<double>::infinity(), 300), 1.0);
}
}  // namespace
