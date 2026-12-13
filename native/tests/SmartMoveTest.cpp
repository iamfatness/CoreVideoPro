#include "compositor/SmartMove.h"
#include <gtest/gtest.h>

#include <cmath>
#include <limits>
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
}  // namespace
