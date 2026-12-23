// Audio return buses (#1538): the pure model. docs/reference/audio-returns.md.

#include "modules/AudioReturnBus.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using corevideo::modules::AudioReturnConfig;
using corevideo::modules::AudioReturnMode;
using corevideo::modules::RoutedAudioCrosspoint;

std::string stripOf(const std::string& sourceId) {
  return sourceId.rfind("media:", 0) == 0 ? std::string("media") : sourceId;
}

AudioReturnConfig ret1(std::vector<std::string> exclude = {}) {
  AudioReturnConfig config;
  config.busId = "ret-1";
  config.excludeStripIds = std::move(exclude);
  return config;
}

}  // namespace

TEST(AudioReturnBus, ProgramMinusMirrorsEveryMasterSendExceptExcluded) {
  const std::vector<RoutedAudioCrosspoint> crosspoints = {
      {"a", "master", 1.0}, {"b", "master", 0.5}, {"c", "master", 0.7}};
  const auto out = corevideo::modules::programMinusCrosspoints(crosspoints, ret1({"b"}), stripOf);
  ASSERT_EQ(out.size(), 2u);
  EXPECT_EQ(out[0].sourceId, "a");
  EXPECT_EQ(out[0].busId, "ret-1");
  EXPECT_NEAR(out[0].gainLinear, 1.0, 1e-9);
  EXPECT_EQ(out[1].sourceId, "c");
  EXPECT_NEAR(out[1].gainLinear, 0.7, 1e-9);
}

TEST(AudioReturnBus, NonMasterCrosspointsAreNotMirrored) {
  const std::vector<RoutedAudioCrosspoint> crosspoints = {
      {"a", "mon", 1.0}, {"a", "aux-1", 1.0}, {"a", "stream", 1.0}, {"a", "pgm-l", 1.0}};
  EXPECT_TRUE(corevideo::modules::programMinusCrosspoints(crosspoints, ret1(), stripOf).empty());
}

TEST(AudioReturnBus, AliasedMediaExcludedByMediaStrip) {
  const std::vector<RoutedAudioCrosspoint> crosspoints = {
      {"media", "master", 1.0}, {"media:clip-1", "master", 1.0}, {"a", "master", 1.0}};
  const auto out = corevideo::modules::programMinusCrosspoints(crosspoints, ret1({"media"}), stripOf);
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0].sourceId, "a");
}

TEST(AudioReturnBus, AuxCarryingAnExcludedStripIsDetected) {
  const std::vector<RoutedAudioCrosspoint> crosspoints = {{"a", "aux-1", 1.0}, {"b", "aux-2", 1.0}};
  EXPECT_FALSE(corevideo::modules::busCarriesExcludedStrip(crosspoints, "aux-1", ret1({"b"}), stripOf));
  EXPECT_TRUE(corevideo::modules::busCarriesExcludedStrip(crosspoints, "aux-2", ret1({"b"}), stripOf));
}

TEST(AudioReturnBus, IdsAndModeNamesRoundTrip) {
  EXPECT_TRUE(corevideo::modules::isAudioReturnBusId("ret-1"));
  EXPECT_TRUE(corevideo::modules::isAudioReturnBusId("ret-4"));
  EXPECT_FALSE(corevideo::modules::isAudioReturnBusId("ret-5"));
  EXPECT_FALSE(corevideo::modules::isAudioReturnBusId("aux-1"));
  EXPECT_EQ(corevideo::modules::audioReturnIndex("ret-3"), 2);
  for (const auto mode : {AudioReturnMode::ProgramMinus, AudioReturnMode::Manual}) {
    EXPECT_EQ(corevideo::modules::parseAudioReturnMode(corevideo::modules::audioReturnModeName(mode)), mode);
  }
  EXPECT_FALSE(corevideo::modules::parseAudioReturnMode("n-1").has_value());
}

TEST(AudioReturnBus, LevelRampReachesTargetAtBlockEnd) {
  std::vector<float> block(960 * 2, 1.0f);
  double applied = 1.0;
  corevideo::modules::applyReturnLevel(block.data(), 960, 0.5, applied);
  EXPECT_NEAR(block.front(), 1.0f, 1e-6);
  EXPECT_NEAR(block[959 * 2], 0.5f, 1e-6);
  EXPECT_NEAR(block[959 * 2 + 1], 0.5f, 1e-6);
  EXPECT_NEAR(applied, 0.5, 1e-9);
  std::vector<float> next(960 * 2, 1.0f);
  corevideo::modules::applyReturnLevel(next.data(), 960, 0.5, applied);
  for (const float sample : next) EXPECT_NEAR(sample, 0.5f, 1e-6);
}

TEST(AudioReturnBus, FirstBlockStartsAtTheTarget) {
  std::vector<float> block(960 * 2, 1.0f);
  double applied = -1.0;
  corevideo::modules::applyReturnLevel(block.data(), 960, 0.25, applied);
  for (const float sample : block) EXPECT_NEAR(sample, 0.25f, 1e-6);
}

TEST(AudioReturnBus, MutedLevelIsSilenceAfterOneBlock) {
  double applied = 1.0;
  std::vector<float> ramp(960 * 2, 0.5f);
  corevideo::modules::applyReturnLevel(ramp.data(), 960, 0.0, applied);
  std::vector<float> block(960 * 2, 0.5f);
  corevideo::modules::applyReturnLevel(block.data(), 960, 0.0, applied);
  for (const float sample : block) ASSERT_EQ(sample, 0.0f);
}
