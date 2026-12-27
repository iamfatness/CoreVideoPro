#include "modules/I420SourcePreparation.h"
#include "modules/I420CaptureArrival.h"
#include "modules/CpuVideoArrival.h"
#include "modules/Interfaces.h"
#include "modules/MonitorFrameAdmission.h"
#include "modules/PreparedProgramComposition.h"
#include "modules/MonitorCaptureCadence.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdlib>
#include <thread>
#include <stdexcept>
#include <future>
#include <filesystem>
#include <fstream>

using namespace corevideo::modules;
namespace {
VideoFrame cadenceFrame(int64_t id, uint64_t epoch = 1) {
  VideoFrame frame;
  frame.participantId = "capture:cadence"; frame.frameId = id; frame.sourceEpoch = epoch;
  frame.captureTimestamp100ns = 100000 + id * 166667;
  frame.width = frame.height = frame.i420Width = frame.i420Height = 64;
  frame.i420 = std::make_shared<const std::vector<uint8_t>>(64 * 64 * 3 / 2, static_cast<uint8_t>(id));
  frame.preparedGpu = std::make_shared<CpuSourceGpuView>();
  frame.preparedGpu->demand = std::make_shared<CpuSourceGpuDemand>();
  return frame;
}
}
TEST(CapturePresentationWindow, PhaseCrossingConsumesReadyArrivalInsideExistingPreparationInterval) {
  auto window = std::make_shared<CapturePresentationWindow>(); window->configure(60, 1);
  auto first = cadenceFrame(100); window->publish(first); first.capturePresentation = window;
  auto a = PreparedProgramComposition::capture({}, {first}, 1, 0, 1000);
  ASSERT_TRUE(a); ASSERT_TRUE(a->resolveCaptures()); EXPECT_EQ(a->frames[0].frameId, 100);
  // The next ingest poll still sees 100. Latest-only selection repeats 100,
  // then skips 101 when the following poll sees 102. Both captures arrive
  // before the already-reserved next composition, so no extra delay is needed.
  auto b = PreparedProgramComposition::capture({}, {first}, 2, 1, 1000);
  ASSERT_TRUE(b); ASSERT_TRUE(b->captureChoices[0].choice);
  EXPECT_EQ(b->captureChoices[0].choice->frameId, 101);
  EXPECT_EQ(first.preparedGpu->demand->selectedFrameId.load(), 101);
  auto next = cadenceFrame(101); const auto original = next.i420;
  window->publish(next); window->publish(cadenceFrame(102));
  ASSERT_TRUE(b->resolveCaptures()); EXPECT_EQ(b->frames[0].frameId, 101);
  EXPECT_EQ(b->frames[0].captureTimestamp100ns, next.captureTimestamp100ns);
  EXPECT_FALSE(b->frames[0].i420); EXPECT_EQ(b->productionSlot, 1);
  EXPECT_EQ(b->anchorNs, 1000); EXPECT_EQ(b->sequence, 2);
  EXPECT_EQ((*original)[0], 101);
}
TEST(CapturePresentationWindow, RationalRateRepeatsOnlyAtItsDeclaredConversionCadence) {
  CapturePresentationWindow window; window.configure(60000, 1001);
  auto observed = cadenceFrame(100); window.publish(observed);
  int64_t previous = -1; int repeats = 0;
  for (int64_t slot = 0; slot <= 6006; ++slot) {
    const auto choice = window.choose(observed, slot, 1000); ASSERT_TRUE(choice);
    const auto expected = 100 + slot * 1000 / 1001;
    EXPECT_EQ(choice->frameId, expected);
    if (previous == choice->frameId) ++repeats;
    previous = choice->frameId;
  }
  EXPECT_EQ(repeats, 6);
}
TEST(CapturePresentationWindow, AnchorsToPublishedCaptureRatherThanALaggingIngestDescriptor) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto observed = cadenceFrame(100);
  window.publish(observed); window.publish(cadenceFrame(101)); window.publish(cadenceFrame(102));
  auto choice = window.choose(observed, 0, 1000); ASSERT_TRUE(choice);
  EXPECT_EQ(choice->frameId, 102);
  auto actual = window.resolve(*choice); ASSERT_TRUE(actual);
  EXPECT_EQ(actual->frameId, 102);
}
TEST(MonitorCaptureCadence, IngestSamplingJitterCannotRepeatAndSkipFractionalCapturePictures) {
  auto window = std::make_shared<CapturePresentationWindow>(); window->configure(60000, 1001);
  MonitorCaptureCadence cadence;
  int64_t published = -1, previous = -1; int repeats = 0;
  for (int64_t slot = 0; slot <= 6006; ++slot) {
    const auto expected = 100 + slot * 1000 / 1001;
    if (expected != published) { window->publish(cadenceFrame(expected)); published = expected; }
    auto observed = cadenceFrame(expected - (slot && slot % 7 == 0 ? 1 : 0));
    observed.capturePresentation = window;
    MonitorRenderRequest request; request.captureSlot = slot; request.captureAnchorNs = 1000;
    request.frames = {observed};
    cadence.prepare(request);
    ASSERT_TRUE(request.unavailableInputs.empty());
    EXPECT_EQ(request.frames[0].frameId, expected);
    EXPECT_TRUE(request.frames[0].hasI420());
    EXPECT_FALSE(request.frames[0].capturePresentation);
    EXPECT_FALSE(request.frames[0].preparedGpu);
    EXPECT_FALSE(request.frames[0].gpuPixels);
    repeats += previous == expected; previous = expected;
  }
  EXPECT_EQ(repeats, 6);
}
TEST(MonitorCaptureCadence, OptionalSelectionCannotAdvanceProductionDemandOrRetainItsGpuView) {
  auto window = std::make_shared<CapturePresentationWindow>(); window->configure(60, 1);
  auto observed = cadenceFrame(100);
  observed.preparedGpu = std::make_shared<CpuSourceGpuView>();
  auto demand = observed.preparedGpu->demand = std::make_shared<CpuSourceGpuDemand>();
  demand->selectedFrameId.store(17);
  window->publish(observed); observed.capturePresentation = window;
  MonitorRenderRequest request; request.captureSlot = 0; request.captureAnchorNs = 1000;
  request.frames = {observed};
  MonitorCaptureCadence cadence; cadence.prepare(request);
  EXPECT_EQ(demand->selectedFrameId.load(), 17);
  EXPECT_FALSE(request.frames[0].preparedGpu);
  EXPECT_FALSE(request.frames[0].gpuPixels);
  request.captureSlot = 1; request.frames = {observed}; cadence.prepare(request);
  EXPECT_EQ(request.unavailableInputs.size(), 1u);
  EXPECT_EQ(demand->selectedFrameId.load(), 17);
}
TEST(CapturePresentationWindow, FractionalCapturePhaseLeavesPreparationBudgetForLateArrivals) {
  CapturePresentationWindow window; window.configure(60000, 1001);
  auto observed = cadenceFrame(100); window.publish(observed);
  constexpr int64_t anchor = 1'000'000'000;
  corevideo::core::ProgramPlayoutTimeline timeline(2, anchor);
  int legacyLate = 0, repeats = 0;
  int64_t previous = -1;
  for (int64_t slot = 0; slot <= 6006; ++slot) {
    const auto choice = window.choose(observed, slot, anchor); ASSERT_TRUE(choice);
    // A source observed at the initial slot may subsequently arrive 7 ms late
    // and take 5 ms to prepare. This stays inside the existing 25 ms source
    // budget; selecting a future fractional frame must not consume that slack.
    const auto readyAt = [&](int64_t frame) {
      return anchor + (frame - 100) * 1'001'000'000 / 60 + 12'000'000;
    };
    const auto cutoff = timeline.deadlineNs(slot) - 8'333'334;
    EXPECT_LE(readyAt(choice->frameId), cutoff);
    const auto legacy = 100 + (slot * 1000 + 1000) / 1001;
    legacyLate += readyAt(legacy) > cutoff;
    repeats += previous == choice->frameId; previous = choice->frameId;
  }
  EXPECT_GT(legacyLate, 0);
  EXPECT_EQ(repeats, 6);
}
TEST(CapturePresentationWindow, MissingArrivalFailsWithoutSubstitutionAndNextChoiceCanRecover) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto observed = cadenceFrame(100); window.publish(observed);
  ASSERT_TRUE(window.choose(observed, 0, 1000));
  auto missing = window.choose(observed, 1, 1000); ASSERT_TRUE(missing);
  EXPECT_FALSE(window.resolve(*missing));
  auto current = cadenceFrame(102); window.publish(current);
  auto resumed = window.choose(current, 2, 1000); ASSERT_TRUE(resumed);
  EXPECT_EQ(resumed->frameId, 102); EXPECT_TRUE(window.resolve(*resumed));
}
TEST(CapturePresentationWindow, BoundedHistoryAndSourceReplacementFenceOldChoices) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto old = cadenceFrame(10); auto weak = std::weak_ptr<const std::vector<uint8_t>>(old.i420);
  window.publish(old); auto choice = window.choose(old, 0, 1000); ASSERT_TRUE(choice); old = {};
  for (int id = 11; id <= 13; ++id) window.publish(cadenceFrame(id));
  EXPECT_TRUE(weak.expired()); EXPECT_FALSE(window.resolve(*choice));
  auto replacement = cadenceFrame(10, 2); window.publish(replacement);
  EXPECT_FALSE(window.resolve(*choice));
  auto fresh = window.choose(replacement, 7, 2000); ASSERT_TRUE(fresh);
  EXPECT_EQ(fresh->frameId, 10); EXPECT_EQ(fresh->epoch, 2u);
}
TEST(CapturePresentationWindow, UnqualifiedNativeRatesRetainExistingCaptureSelection) {
  EXPECT_TRUE(CapturePresentationWindow::supportedRate(60, 1));
  EXPECT_TRUE(CapturePresentationWindow::supportedRate(60000, 1001));
  EXPECT_FALSE(CapturePresentationWindow::supportedRate(30, 1));
  EXPECT_FALSE(CapturePresentationWindow::supportedRate(120, 1));
  EXPECT_FALSE(CapturePresentationWindow::supportedRate(0, 0));
}
TEST(CapturePresentationWindow, ConcurrentPublicationNeverRefusesAnOtherwiseValidClockChoice) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto observed = cadenceFrame(1); window.publish(observed);
  std::atomic<bool> go{false};
  std::jthread writer([&] {
    while (!go.load()) std::this_thread::yield();
    for (int id = 2; id < 10002; ++id) window.publish(cadenceFrame(id));
  });
  go.store(true);
  int refused = 0;
  for (int slot = 0; slot < 10000; ++slot) if (!window.choose(observed, slot, 1000)) ++refused;
  EXPECT_EQ(refused, 0);
}
TEST(CapturePresentationWindow, ReadinessProbePreservesTheFutureChoiceUntilTheOriginalBudgetEnds) {
  auto window = std::make_shared<CapturePresentationWindow>(); window->configure(60, 1);
  auto observed = cadenceFrame(100); window->publish(observed); observed.capturePresentation = window;
  ASSERT_TRUE(window->choose(observed, 0, 1000));
  auto selected = PreparedProgramComposition::capture({}, {observed}, 2, 1, 1000);
  ASSERT_TRUE(selected); EXPECT_FALSE(selected->resolveCaptures(false));
  EXPECT_GT(selected->frames[0].captureTimestamp100ns, 0);
  window->publish(cadenceFrame(101));
  EXPECT_TRUE(selected->resolveCaptures(false)); EXPECT_EQ(selected->frames[0].frameId, 101);
  auto next = window->choose(observed, 2, 1000); ASSERT_TRUE(next); EXPECT_EQ(next->frameId, 102);
  corevideo::core::ProgramPlayoutTimeline original(2, 1000);
  EXPECT_EQ(selected->readinessDeadlineNs(2), original.deadlineNs(1) - 8'333'334);
}
TEST(ReadyCapturePublication, ConcurrentReplacementNeverCreatesAnEmptyCompletedPublication) {
  ReadyCapturePublication publication;
  auto selected = cadenceFrame(1);
  auto image = std::make_shared<GpuVideoFrame>(); image->width = image->height = 64;
  selected.gpuPixels = image; publication.publish(selected);
  std::atomic<bool> go{false};
  std::jthread writer([&] {
    while (!go.load()) std::this_thread::yield();
    for (int id = 2; id < 10002; ++id) { auto next = selected; next.frameId = id; publication.publish(next); }
  });
  go.store(true);
  int unavailable = 0;
  for (int i = 0; i < 10000; ++i) if (!publication.acquire(selected)) ++unavailable;
  EXPECT_EQ(unavailable, 0);
}
TEST(ReadyCapturePublication, SelectsCompletedImageAtCompositionAndFencesReplacementWithoutPinningOldCapture) {
  auto publication = std::make_shared<ReadyCapturePublication>();
  auto first = cadenceFrame(100);
  auto image = std::make_shared<GpuVideoFrame>(); image->width = image->height = 64;
  std::weak_ptr<GpuVideoFrame> old = image;
  first.gpuPixels = image; first.readyCapture = publication;
  publication->publish(first);
  auto pending = PreparedProgramComposition::capture({}, {first}, 1, 0, 1000); ASSERT_TRUE(pending);
  EXPECT_FALSE(pending->frames[0].gpuPixels);
  auto second = cadenceFrame(101);
  auto newer = std::make_shared<GpuVideoFrame>(); newer->width = newer->height = 64;
  second.gpuPixels = newer; publication->publish(second);
  first.gpuPixels.reset(); image.reset(); EXPECT_TRUE(old.expired());
  ASSERT_TRUE(pending->resolveCaptures()); EXPECT_EQ(pending->frames[0].frameId, 101);
  EXPECT_EQ(pending->frames[0].gpuPixels.get(), newer.get());
  EXPECT_FALSE(pending->frames[0].i420); EXPECT_FALSE(pending->frames[0].readyCapture);
  auto selected = second;
  second.sourceEpoch = 2; publication->publish(second);
  EXPECT_FALSE(publication->acquire(selected));
  publication->clear(); EXPECT_FALSE(publication->acquire(second));
}
TEST(PreparedProgramCompositionInputs, CapturesTakeAndSourceIdentityWithoutRetainingCpuOrMonitorPixels) {
  VideoFrame frame;
  frame.participantId = "capture:independent"; frame.sourceEpoch = 7; frame.frameId = 3;
  frame.captureTimestamp100ns = 1000;
  frame.width = frame.height = frame.i420Width = frame.i420Height = 64;
  frame.i420 = std::make_shared<const std::vector<uint8_t>>(64 * 64 * 3 / 2, 90);
  auto cpu = frame.i420;
  auto gpu = std::make_shared<GpuVideoFrame>(); gpu->width = gpu->height = 64;
  frame.gpuPixels = gpu;
  auto monitor = std::make_shared<GpuVideoFrame>(); monitor->monitorPrivate = true;
  frame.monitorGpuPixels = monitor;
  const auto cpuOwners = cpu.use_count(), monitorOwners = monitor.use_count();
  CompositorRenderPlan plan; plan.renderPlanId = "selected-take";
  auto captured = PreparedProgramComposition::capture(plan, {frame}, 5, 4, 10000);
  ASSERT_TRUE(captured.has_value()); ASSERT_EQ(captured->frames.size(), 1u);
  plan.renderPlanId = "later-take"; frame.frameId = 4;
  EXPECT_EQ(captured->plan.renderPlanId, "selected-take");
  EXPECT_EQ(captured->frames[0].frameId, 3);
  EXPECT_EQ(captured->frames[0].sourceEpoch, 7u);
  EXPECT_EQ(captured->frames[0].captureTimestamp100ns, 1000);
  EXPECT_EQ(captured->productionSlot, 4); EXPECT_EQ(captured->anchorNs, 10000);
  EXPECT_EQ(captured->frames[0].gpuPixels.get(), gpu.get());
  EXPECT_FALSE(captured->frames[0].i420); EXPECT_FALSE(captured->frames[0].pixels);
  EXPECT_FALSE(captured->frames[0].monitorGpuPixels);
  EXPECT_EQ(cpu.use_count(), cpuOwners); EXPECT_EQ(monitor.use_count(), monitorOwners);
  EXPECT_EQ(frame.i420.get(), cpu.get());
}
TEST(PreparedProgramCompositionInputs, RejectsInvalidClockAndSourceCapacityWithoutChangingTheBudget) {
  CompositorRenderPlan plan;
  EXPECT_FALSE(PreparedProgramComposition::capture(plan, {}, 1, -1, 100));
  EXPECT_FALSE(PreparedProgramComposition::capture(plan, {}, 1, 0, 0));
  EXPECT_FALSE(PreparedProgramComposition::capture(plan, {}, 0, 0, 100));
  std::vector<VideoFrame> sources(PreparedProgramComposition::kMaxSources + 1);
  EXPECT_FALSE(PreparedProgramComposition::capture(plan, sources, 1, 0, 100));
}
TEST(I420CaptureArrival, HeldSnapshotsPreserveCpuIdentityAndReconnectOrResizeChangesEpoch) {
  I420CaptureArrival first("capture:camera", {});
  auto cpu = std::make_shared<std::vector<uint8_t>>(64 * 64 * 3 / 2, 128);
  auto arrival = first.publish(cpu, 64, 64, true, true);
  EXPECT_EQ(arrival.i420, cpu); EXPECT_EQ(arrival.frameId, 1);
  EXPECT_TRUE(arrival.sourceEpoch > 0); EXPECT_TRUE(arrival.captureTimestamp100ns > 0);
  EXPECT_TRUE(arrival.i420FullRange); EXPECT_TRUE(arrival.i420Bt601);
  EXPECT_FALSE(arrival.preparedGpu);
  auto held = arrival;
  auto next = first.publish(cpu, 64, 64, false, false);
  EXPECT_EQ(next.frameId, 2); EXPECT_EQ(next.sourceEpoch, arrival.sourceEpoch);
  EXPECT_EQ(held.frameId, 1); EXPECT_EQ(held.captureTimestamp100ns, arrival.captureTimestamp100ns);
  auto resizedCpu = std::make_shared<std::vector<uint8_t>>(128 * 64 * 3 / 2, 128);
  auto resized = first.publish(resizedCpu, 128, 64, false, true);
  EXPECT_TRUE(resized.sourceEpoch > arrival.sourceEpoch); EXPECT_EQ(resized.frameId, 3);
  I420CaptureArrival reconnected("capture:camera", {});
  auto fresh = reconnected.publish(cpu, 64, 64, false, false);
  EXPECT_TRUE(fresh.sourceEpoch > resized.sourceEpoch); EXPECT_EQ(fresh.frameId, 1);
  EXPECT_EQ(arrival.i420->front(), 128);
}

TEST(I420CaptureArrival, InvalidArrivalsDoNotConsumeIdentityOrPublishPartialPlanes) {
  I420CaptureArrival arrival("capture:camera", {});
  auto cpu = std::make_shared<std::vector<uint8_t>>(64 * 64 * 3 / 2, 128);
  EXPECT_FALSE(arrival.publish({}, 64, 64, false, false).hasContent());
  EXPECT_FALSE(arrival.publish(cpu, 63, 64, false, false).hasContent());
  EXPECT_FALSE(arrival.publish(cpu, 128, 64, false, false).hasContent());
  EXPECT_FALSE(arrival.publish(cpu, 8000, 64, false, false).hasContent());
  EXPECT_EQ(arrival.publish(cpu, 64, 64, false, false).frameId, 1);
}

TEST(CpuVideoArrival, HeldPollingPreservesPlaybackTimeCpuBytesAndObservationIdentity) {
  using namespace corevideo::modules;
  auto owner = std::make_shared<CpuSourcePreparation>(false);
  CpuVideoArrival tap("media:clip", owner);
  VideoFrame first; first.frameId = 12; first.timestampMs = 750;
  first.width = first.pixelWidth = 3; first.height = first.pixelHeight = 2; first.pixelStride = 16;
  first.pixels = std::make_shared<const std::vector<uint8_t>>(32, 90);
  tap.prepare(first);
  const auto original = first.pixels;
  auto held = first; held.timestampMs = 900; tap.prepare(held);
  EXPECT_EQ(held.pixels, original); EXPECT_EQ(held.timestampMs, 900);
  EXPECT_EQ(held.sourceEpoch, first.sourceEpoch); EXPECT_EQ(held.captureTimestamp100ns, first.captureTimestamp100ns);
  auto rewind = first; rewind.frameId = 1; tap.prepare(rewind);
  EXPECT_GT(rewind.sourceEpoch, first.sourceEpoch);
  auto newPixelsSameId = rewind; newPixelsSameId.pixels = std::make_shared<const std::vector<uint8_t>>(32, 190);
  tap.prepare(newPixelsSameId); EXPECT_GT(newPixelsSameId.sourceEpoch, rewind.sourceEpoch);
  CpuVideoArrival disabled("media:clip", {});
  auto legacy = first; legacy.sourceEpoch = 0; legacy.captureTimestamp100ns = 0;
  disabled.prepare(legacy); EXPECT_EQ(legacy.sourceEpoch, 0u); EXPECT_EQ(legacy.captureTimestamp100ns, 0);
}

TEST(CpuSourceGpuView, RejectsWrongIdentityAndCpuDescriptorsDoNotOwnGpuImages) {
  CpuSourceGpuView token;
  token.sourceId = "source"; token.sourceEpoch = 7; token.frameId = 11;
  token.captureTimestamp100ns = 1234; token.width = token.height = 64;
  token.demand = std::make_shared<CpuSourceGpuDemand>();
  auto image = std::make_shared<GpuVideoFrame>();
  image->sourceId = "source"; image->sourceEpoch = 7; image->sourceFrameId = 12;
  image->sourceCaptureTimestamp100ns = 1234; image->width = image->height = 64;
  token.ready.store(image);
  EXPECT_FALSE(token.acquire(true));
  image->sourceFrameId = 11;
  image->sourceId = "another-source";
  EXPECT_FALSE(token.acquire(true));
  image->sourceId = "source";
  EXPECT_TRUE(token.acquire(true));
  EXPECT_EQ(token.demand->selectedFrameId.load(), 11);
  EXPECT_FALSE(token.consumed.load()); // actual read admission, not lookup, consumes
  image.reset();
  EXPECT_FALSE(token.acquire(false));
}
TEST(CpuSourceGpuView, OptionalMonitorCannotAcquireProductionPreparationAfterAdmission) {
  MonitorRenderRequest request; request.previewActive = true;
  VideoFrame frame; frame.participantId = "source";
  frame.preparedGpu = std::make_shared<CpuSourceGpuView>();
  request.frames.push_back(frame);
  ASSERT_TRUE(prepareMonitorFrames(request));
  EXPECT_FALSE(request.frames.front().preparedGpu);
  EXPECT_EQ(request.unavailableInputs.size(), 1u);
  EXPECT_TRUE(frame.preparedGpu); // only optional snapshot changed
}

#include "modules/ProgramSourceAdmission.h"
#include "modules/ProgramFramePreview.h"

TEST(ProgramSourceAdmission, HoldsExactOldImageWithoutCpuLeasesAndNeverHoldsFutureEpochOrDimensions) {
  using namespace corevideo::modules;
  ProgramSourceAdmissionPolicy policy;
  VideoFrame frame; frame.participantId = "source"; frame.sourceEpoch = 1; frame.frameId = 10;
  frame.captureTimestamp100ns = 1000; frame.width = frame.height = frame.pixelWidth = frame.pixelHeight = 64; frame.pixelStride = 256;
  frame.pixels = std::make_shared<std::vector<uint8_t>>(64 * 64 * 4);
  auto gpu = std::make_shared<GpuVideoFrame>(); gpu->width = gpu->height = 64; frame.gpuPixels = gpu;
  auto first = policy.select(frame, 1, [](const auto&) { return true; });
  EXPECT_EQ(first.evidence.state, "ready"); EXPECT_FALSE(first.image.pixels);
  auto newer = frame; newer.frameId = 11; newer.captureTimestamp100ns = 1100; newer.gpuPixels.reset();
  auto held = policy.select(newer, 2, [](const auto&) { return true; });
  EXPECT_EQ(held.evidence.state, "held"); EXPECT_EQ(held.evidence.requestedFrameId, 11);
  EXPECT_EQ(held.evidence.actualFrameId, 10); EXPECT_EQ(held.image.gpuPixels, gpu);
  EXPECT_EQ(frame.pixels.use_count(), 2); // only the original caller descriptors
  auto older = newer; older.frameId = 9; older.captureTimestamp100ns = 900;
  EXPECT_EQ(policy.select(older, 3, [](const auto&) { return true; }).evidence.state, "unavailable");
  newer.sourceEpoch = 2;
  EXPECT_EQ(policy.select(newer, 4, [](const auto&) { return true; }).evidence.state, "unavailable");
  frame.sourceEpoch = 2;
  EXPECT_EQ(policy.select(frame, 5, [](const auto&) { return true; }).evidence.state, "ready");
  newer.width = newer.pixelWidth = 128;
  EXPECT_EQ(policy.select(newer, 6, [](const auto&) { return true; }).evidence.state, "unavailable");
}

TEST(ProgramSourceAdmission, HoldsOnlyVerifiedSameLifetimeDuringFormatReadinessGap) {
  using namespace corevideo::modules;
  ProgramSourceAdmissionPolicy policy;
  VideoFrame old; old.participantId = "guest"; old.sourceEpoch = 1; old.frameId = 10;
  old.captureTimestamp100ns = 1000; old.width = old.height = 64;
  auto gpu = std::make_shared<GpuVideoFrame>(); gpu->width = gpu->height = 64; old.gpuPixels = gpu;
  const auto tokenFor = [](const VideoFrame& f, uint64_t lifetime) {
    auto t = std::make_shared<CpuSourceGpuView>(); t->sourceId = f.participantId;
    t->sourceEpoch = f.sourceEpoch; t->frameId = f.frameId; t->captureTimestamp100ns = f.captureTimestamp100ns;
    t->width = f.width; t->height = f.height; t->continuityLifetime = lifetime;
    t->demand = std::make_shared<CpuSourceGpuDemand>(); return t;
  };
  old.preparedGpu = tokenFor(old, 44);
  EXPECT_EQ(policy.select(old, 1, [](const auto&) { return true; }).evidence.state, "ready");
  auto next = old; next.sourceEpoch = 2; next.frameId = 1; next.captureTimestamp100ns = 1100;
  next.width = next.height = 128; next.gpuPixels.reset(); next.preparedGpu = tokenFor(next, 44);
  auto held = policy.select(next, 2, [](const auto&) { return true; });
  EXPECT_EQ(held.evidence.state, "held"); EXPECT_EQ(held.evidence.reason, "same-lifetime-format-transition");
  EXPECT_EQ(held.evidence.actualEpoch, 1u); EXPECT_EQ(held.evidence.requestedEpoch, 2u);
  EXPECT_EQ(held.evidence.actualLifetime, 44u); EXPECT_EQ(held.evidence.requestedLifetime, 44u);
  ProgramFrame packet; packet.sourceAdmissions.push_back(held.evidence);
  const auto json = programSourceAdmissionJson(packet);
  const auto& row = json.get("sources")->asArray().front();
  EXPECT_EQ(row.getString("requestedLifetime"), "44"); EXPECT_EQ(row.getString("actualLifetime"), "44");
  EXPECT_EQ(held.image.gpuPixels, gpu); EXPECT_EQ(held.image.width, 64);
  auto tooOld = next; tooOld.captureTimestamp100ns = 1'001'001;
  tooOld.preparedGpu = tokenFor(tooOld, 44);
  EXPECT_EQ(policy.select(tooOld, 3, [](const auto&) { return true; }).evidence.state, "held");
  EXPECT_EQ(policy.select(tooOld, 9, [](const auto&) { return true; }).evidence.state, "unavailable");
  next.preparedGpu->continuityLifetime = 45; // reconnect/reassignment may never retain old pixels
  EXPECT_EQ(policy.select(next, 3, [](const auto&) { return true; }).evidence.state, "unavailable");
  next.gpuPixels = gpu; next.width = next.height = 64; next.preparedGpu = tokenFor(next, 45);
  EXPECT_EQ(policy.select(next, 4, [](const auto&) { return true; }).evidence.state, "ready");
  auto invalid = next; invalid.sourceEpoch = 3; invalid.gpuPixels.reset();
  EXPECT_EQ(policy.select(invalid, 5, [](const auto&) { return true; }).evidence.state, "unavailable");
}

TEST(ProgramSourceAdmission, RetiringCapacityKeepsOnlyBoundedVerifiedSameGuestFormatPixels) {
  using namespace corevideo::modules;
  const auto tokenFor = [](const VideoFrame& f, uint64_t lifetime) {
    auto token = std::make_shared<CpuSourceGpuView>(); token->sourceId = f.participantId;
    token->sourceEpoch = f.sourceEpoch; token->frameId = f.frameId; token->captureTimestamp100ns = f.captureTimestamp100ns;
    token->width = f.width; token->height = f.height; token->continuityLifetime = lifetime;
    token->demand = std::make_shared<CpuSourceGpuDemand>(); return token;
  };
  VideoFrame old; old.participantId = "guest"; old.sourceEpoch = 1; old.frameId = 10;
  old.captureTimestamp100ns = 1000; old.width = old.height = 64;
  auto image = std::make_shared<GpuVideoFrame>(); image->width = image->height = 64; old.gpuPixels = image;
  old.preparedGpu = tokenFor(old, 44);
  auto next = old; next.sourceEpoch = 2; next.frameId = 1; next.captureTimestamp100ns = 1100;
  next.width = next.height = 128; next.gpuPixels.reset(); next.preparedGpu = tokenFor(next, 44);
  next.preparedGpu->demand->capacity.store(CpuPreparationCapacity::RetiringGenerations);
  next.preparedGpu->demand->stopped.store(true);
  for (int rejection = 0; rejection < 4; ++rejection) {
    ProgramSourceAdmissionPolicy policy; policy.select(old, 1, [](const auto&) { return true; });
    auto selected = next; selected.preparedGpu = tokenFor(next, rejection == 1 ? 45 : 44);
    selected.preparedGpu->demand->capacity.store(rejection == 2 ? CpuPreparationCapacity::Sources : CpuPreparationCapacity::RetiringGenerations);
    selected.preparedGpu->demand->stopped.store(true);
    if (rejection == 3) { selected.preparedGpu->demand->failed.store(true); selected.preparedGpu->demand->stopped.store(false); }
    const auto result = policy.select(selected, 2, [](const auto&) { return true; });
    EXPECT_EQ(result.evidence.state, rejection ? "unavailable" : "held");
    if (!rejection) {
      EXPECT_EQ(result.image.gpuPixels, image); EXPECT_EQ(result.image.width, 64);
      EXPECT_EQ(result.evidence.reason, "same-lifetime-format-transition");
      EXPECT_EQ(result.evidence.actualEpoch, 1u); EXPECT_EQ(result.evidence.requestedEpoch, 2u);
      EXPECT_EQ(policy.select(selected, 8, [](const auto&) { return true; }).evidence.state, "held");
      EXPECT_EQ(policy.select(selected, 9, [](const auto&) { return true; }).evidence.state, "unavailable");
    }
  }
}

TEST(ProgramSourceAdmission, RefusesWrongGpuIdentityConsumerAndExpiresUndemandedLeases) {
  using namespace corevideo::modules;
  ProgramSourceAdmissionPolicy policy;
  VideoFrame frame; frame.participantId = "source"; frame.sourceEpoch = 1; frame.frameId = 10;
  frame.captureTimestamp100ns = 1000; frame.width = frame.height = 64;
  auto gpu = std::make_shared<GpuVideoFrame>(); gpu->width = gpu->height = 64;
  gpu->sourceId = "other"; frame.gpuPixels = gpu;
  EXPECT_EQ(policy.select(frame, 1, [](const auto&) { return true; }).evidence.reason, "gpu-identity-mismatch");
  gpu->sourceId.clear();
  EXPECT_EQ(policy.select(frame, 2, [](const auto&) { return false; }).evidence.reason, "gpu-consumer-or-read-lease-unavailable");
  EXPECT_EQ(policy.select(frame, 3, [](const auto&) { return true; }).evidence.state, "ready");
  frame.gpuPixels.reset();
  EXPECT_EQ(policy.select(frame, 304, [](const auto&) { return true; }).evidence.state, "unavailable");
  ProgramFrame program; program.cpuSourceReadyOnly = true; program.frameNumber = 12;
  program.sourceAdmissions.push_back(policy.select(frame, 305, [](const auto&) { return true; }).evidence);
  auto evidence = programSourceAdmissionJson(program);
  ASSERT_TRUE(evidence.get("sources"));
  ASSERT_TRUE(evidence.get("readyOnlyRequested"));
  EXPECT_TRUE(evidence.get("readyOnlyRequested")->asBool());
  const auto& rows = evidence.get("sources")->asArray(); ASSERT_EQ(rows.size(), 1u);
  ASSERT_TRUE(rows[0].get("actualFrameId")); EXPECT_TRUE(rows[0].get("actualFrameId")->isNull());
}

TEST(ProgramSourceAdmission, FailedOrStoppedProducerClearsHeldImage) {
  ProgramSourceAdmissionPolicy policy;
  VideoFrame frame; frame.participantId = "source"; frame.sourceEpoch = 1; frame.frameId = 1;
  frame.width = frame.height = 64;
  auto gpu = std::make_shared<GpuVideoFrame>(); gpu->width = gpu->height = 64; frame.gpuPixels = gpu;
  EXPECT_EQ(policy.select(frame, 1, [](const auto&) { return true; }).evidence.state, "ready");
  frame.gpuPixels.reset();
  auto token = std::make_shared<CpuSourceGpuView>();
  token->sourceId = frame.participantId; token->sourceEpoch = frame.sourceEpoch; token->frameId = frame.frameId;
  token->width = token->height = 64; token->demand = std::make_shared<CpuSourceGpuDemand>();
  token->demand->failed.store(true); frame.preparedGpu = token;
  auto failed = policy.select(frame, 2, [](const auto&) { return true; });
  EXPECT_EQ(failed.evidence.reason, "preparation-failed"); EXPECT_FALSE(failed.image.gpuPixels);
  frame.preparedGpu.reset();
  EXPECT_EQ(policy.select(frame, 3, [](const auto&) { return true; }).evidence.state, "unavailable");
  frame.gpuPixels = gpu;
  EXPECT_EQ(policy.select(frame, 4, [](const auto&) { return true; }).evidence.state, "ready");
  frame.gpuPixels.reset(); token->demand->failed.store(false); token->demand->stopped.store(true); frame.preparedGpu = token;
  EXPECT_EQ(policy.select(frame, 5, [](const auto&) { return true; }).evidence.reason, "preparation-stopped");
}

TEST(ProgramSourceAdmission, AbandonedCpuSelectionCannotBlockALaterCompletion) {
  ProgramSourceAdmissionPolicy policy;
  auto frameFor = [](int64_t id) {
    VideoFrame frame; frame.participantId = "source"; frame.sourceEpoch = 1; frame.frameId = id;
    frame.captureTimestamp100ns = id * 100; frame.width = frame.height = 64;
    auto token = std::make_shared<CpuSourceGpuView>(); token->sourceId = frame.participantId;
    token->sourceEpoch = 1; token->frameId = id; token->captureTimestamp100ns = frame.captureTimestamp100ns;
    token->width = token->height = 64; token->demand = std::make_shared<CpuSourceGpuDemand>(); frame.preparedGpu = token;
    return frame;
  };
  auto abandoned = frameFor(1); policy.select(abandoned, 1, [](const auto&) { return true; });
  abandoned.preparedGpu->superseded.store(true);
  auto pending = frameFor(2); policy.select(pending, 2, [](const auto&) { return true; });
  auto gpu = std::make_shared<GpuVideoFrame>(); gpu->sourceId = "source"; gpu->sourceEpoch = 1;
  gpu->sourceFrameId = 2; gpu->sourceCaptureTimestamp100ns = 200; gpu->width = gpu->height = 64;
  pending.preparedGpu->ready.store(gpu); pending.preparedGpu->completionPublished.store(true);
  auto result = policy.select(frameFor(3), 3, [](const auto&) { return true; });
  EXPECT_EQ(result.evidence.state, "held"); EXPECT_EQ(result.evidence.actualFrameId, 2);
  EXPECT_EQ(result.evidence.requestedFrameId, 3);
}

#if defined(_WIN32) && COREVIDEO_WITH_D3D11 && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>
#include "modules/D3DI420VideoFrame.h"
#include "modules/StillMediaFrameCache.h"
#include "modules/BrowserSourceHostAdapter.h"
#include "core/MediaTransports.h"
namespace {
struct PreparationFlags {
  std::string cpu, monitor;
  PreparationFlags() {
    const char* value = std::getenv("COREVIDEO_CPU_SOURCE_PREPARATION"); cpu = value ? value : "";
    value = std::getenv("COREVIDEO_ISOLATE_MONITORS"); monitor = value ? value : "";
    _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "1"); _putenv_s("COREVIDEO_ISOLATE_MONITORS", "0");
  }
  ~PreparationFlags() { _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", cpu.c_str()); _putenv_s("COREVIDEO_ISOLATE_MONITORS", monitor.c_str()); }
};
bool await(const std::function<bool()>& check) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do { if (check()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
  while (std::chrono::steady_clock::now() < deadline);
  return false;
}
VideoFrame sourceFrame(const std::string& id, uint64_t epoch, int64_t identity, uint8_t luma = 128) {
  VideoFrame frame; frame.participantId = id; frame.sourceEpoch = epoch; frame.frameId = identity;
  frame.captureTimestamp100ns = identity * 1000;
  frame.width = frame.height = frame.naturalWidth = frame.naturalHeight = 64;
  frame.i420Width = frame.i420Height = 64;
  auto cpu = std::make_shared<std::vector<uint8_t>>(64 * 64 * 3 / 2, 128);
  std::fill(cpu->begin(), cpu->begin() + 64 * 64, luma); frame.i420 = cpu;
  return frame;
}
CompositorRenderPlan planFor(const std::string& id) {
  CompositorRenderPlan plan; plan.width = plan.height = 64;
  CompositorRenderPlanLayer layer; layer.kind = "participant-video";
  layer.sourceId = layer.participantId = id; layer.rect = {0, 0, 1, 1}; layer.borderStyle = "none";
  plan.layers.push_back(layer); return plan;
}
void offer(I420SourcePreparation& owner, VideoFrame& frame) {
  frame.preparedGpu = owner.offer(frame.participantId, frame.sourceEpoch, frame.frameId,
      frame.captureTimestamp100ns, frame.i420Width, frame.i420Height, frame.i420);
}
}

TEST(I420SourcePreparation, ProductionFactoryUsesReadyOnlySourcesAndIsolatedExportsByDefault) {
  PreparationFlags restore;
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "");
  _putenv_s("COREVIDEO_ISOLATE_MONITORS", "");
  auto compositor = createD3D11Compositor(true);
  ASSERT_TRUE(compositor != nullptr);
  EXPECT_TRUE(compositor->hasIsolatedMonitors());
  CompositorRenderPlan plan; plan.sceneId = "production-default";
  plan.renderPlanId = "production-default:1"; plan.width = plan.height = 64;
  plan.skipCpuReadback = true;
  CompositorRenderPlanLayer layer; layer.layerId = "background";
  layer.participantId = "background:clip"; layer.sourceId = layer.participantId;
  layer.kind = "media-video"; layer.rect = {0, 0, 1, 1}; plan.layers.push_back(layer);
  VideoFrame raw; raw.participantId = layer.participantId; raw.frameId = 1;
  raw.width = raw.pixelWidth = 64; raw.height = raw.pixelHeight = 64;
  raw.pixelStride = 256; raw.pixels = std::make_shared<const std::vector<uint8_t>>(64 * 64 * 4, 255);
  const auto result = compositor->render(plan, {raw});
  EXPECT_TRUE(result.cpuSourceReadyOnly);
  ASSERT_EQ(result.sourceAdmissions.size(), 1u);
  EXPECT_EQ(result.sourceAdmissions.front().state, "unavailable");
  // Without a prepared descriptor the enabled production path must not silently
  // upload CPU bytes or export participant textures on the Program context.
  EXPECT_TRUE(result.participantSharedTextures.empty());
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "0");
  auto legacy = createD3D11Compositor(true);
  ASSERT_TRUE(legacy != nullptr); EXPECT_FALSE(legacy->hasIsolatedMonitors());
  EXPECT_FALSE(legacy->render(plan, {raw}).cpuSourceReadyOnly);
}

TEST(I420SourcePreparation, FutureDecodeArrivalsCannotEvictTheNextCpuPlayoutSelection) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  I420SourcePreparation owner(true);
  std::vector<VideoFrame> playout;
  for (int id = 1; id <= 6; ++id) playout.push_back(sourceFrame("delayed", 1, id, id * 30));
  offer(owner, playout[0]);
  ASSERT_TRUE(await([&] { return bool(playout[0].preparedGpu->acquire(true)); }));
  auto first = compositor->render(planFor("delayed"), {playout[0]});
  ASSERT_EQ(first.sourceAdmissions.front().actualFrameId, 1);
  // Decode arrives before CPU playout/trim. Retain original CPU descriptors,
  // with more arrivals than GPU slots; do not select any of them yet.
  for (size_t index = 1; index < playout.size(); ++index) offer(owner, playout[index]);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  ProgramFrame selected;
  ASSERT_TRUE(await([&] {
    selected = compositor->render(planFor("delayed"), {playout[1]});
    return !selected.sourceAdmissions.empty() && selected.sourceAdmissions.front().actualFrameId == 2;
  })) << "Future preparation recycled frame 2 before CPU playout selected it";
  ASSERT_FALSE(selected.preview.bgra.empty());
  EXPECT_NEAR(selected.preview.bgra.front(), 60, 1);
  EXPECT_EQ(playout[1].i420->front(), 60);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
}

TEST(CpuSourcePreparation, BgraStrideAlphaAndDelayedSelectionMatchIndependentCpuPixels) {
  PreparationFlags flags;
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "0");
  auto reference = createD3D11Compositor();
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "1");
  auto compositor = createD3D11Compositor(); ASSERT_TRUE(reference); ASSERT_TRUE(compositor);
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  CpuVideoArrival arrival("media:clip", owner);
  VideoFrame cpu; cpu.participantId = "media:clip"; cpu.frameId = 1;
  cpu.width = cpu.pixelWidth = cpu.naturalWidth = 63;
  cpu.height = cpu.pixelHeight = cpu.naturalHeight = 65; cpu.pixelStride = 63 * 4 + 8;
  auto bytes = std::make_shared<std::vector<uint8_t>>(cpu.pixelStride * cpu.pixelHeight, 231);
  for (int y = 0; y < cpu.pixelHeight; ++y) for (int x = 0; x < cpu.pixelWidth; ++x) {
    const auto p = y * cpu.pixelStride + x * 4;
    (*bytes)[p] = 30; (*bytes)[p + 1] = 100; (*bytes)[p + 2] = 190; (*bytes)[p + 3] = 127;
  }
  cpu.pixels = bytes;
  auto expected = reference->render(planFor("media:clip"), {cpu});
  arrival.prepare(cpu); ASSERT_TRUE(cpu.preparedGpu);
  ASSERT_TRUE(await([&] { return bool(cpu.preparedGpu->acquire(true)); }));
  auto actual = compositor->render(planFor("media:clip"), {cpu});
  EXPECT_EQ(actual.preview.bgra, expected.preview.bgra);
  EXPECT_EQ(actual.sourceAdmissions.front().state, "ready");
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(cpu.pixels, bytes); EXPECT_EQ(cpu.pixels->back(), 231);
  std::vector<VideoFrame> queued;
  for (int id = 2; id <= 7; ++id) {
    auto frame = cpu; frame.frameId = id;
    auto next = std::make_shared<std::vector<uint8_t>>(*bytes); (*next)[0] = static_cast<uint8_t>(id * 20);
    frame.pixels = next; arrival.prepare(frame); queued.push_back(std::move(frame));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  ASSERT_TRUE(await([&] {
    actual = compositor->render(planFor("media:clip"), {queued.front()});
    return actual.sourceAdmissions.front().actualFrameId == 2;
  }));
  expected = reference->render(planFor("media:clip"), {queued.front()});
  EXPECT_EQ(actual.preview.bgra, expected.preview.bgra);
  EXPECT_EQ(queued.front().pixels->back(), 231);
}

TEST(I420SourcePreparation, IndependentDeviceMatchesCpuColorRangeMatricesAndGradeWithZeroSourceUploads) {
  PreparationFlags flags;
  I420SourcePreparation owner(true);
  for (int mode = 0; mode < 8; ++mode) {
    _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "0");
    auto reference = createD3D11Compositor();
    _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "1");
    auto prepared = createD3D11Compositor();
    ASSERT_TRUE(reference && prepared);
    auto frame = sourceFrame("source", mode + 1, 20);
    auto pattern = std::make_shared<std::vector<uint8_t>>(*frame.i420);
    for (int y = 0; y < 64; ++y) for (int x = 0; x < 64; ++x)
      (*pattern)[y * 64 + x] = static_cast<uint8_t>(x * 4 + y * 7);
    for (size_t p = 4096; p < pattern->size(); ++p) (*pattern)[p] = static_cast<uint8_t>(p * 17);
    frame.i420 = pattern; frame.i420FullRange = (mode & 1) != 0; frame.i420Bt601 = (mode & 2) != 0;
    auto plan = planFor("source");
    if (mode & 4) { plan.layers[0].hasColorGrade = true; plan.layers[0].colorGrade = {.3f, .2f, .1f, .15f}; }
    auto expected = reference->render(plan, {frame});
    const auto originalCpu = frame.i420;
    offer(owner, frame); ASSERT_TRUE(frame.preparedGpu);
    ASSERT_TRUE(await([&] { return bool(frame.preparedGpu->acquire(true)); }));
    auto result = prepared->render(plan, {frame});
    ASSERT_EQ(result.preview.bgra.size(), expected.preview.bgra.size());
    ASSERT_FALSE(result.preview.bgra.empty());
    size_t mismatches = 0;
    for (size_t p = 0; p < result.preview.bgra.size(); ++p)
      if (std::abs(int(result.preview.bgra[p]) - int(expected.preview.bgra[p])) > 1) ++mismatches;
    EXPECT_EQ(mismatches, 0u);
    EXPECT_EQ(prepared->sourceTexStats().cachedUploads, 0u);
    EXPECT_EQ(prepared->sourceTexStats().scratchUploads, 0u);
    EXPECT_EQ(prepared->sourceTexStats().textureCreates, 0u);
    EXPECT_EQ(frame.i420, originalCpu);
    EXPECT_EQ(frame.frameId, 20); EXPECT_EQ(frame.sourceEpoch, mode + 1);
    EXPECT_EQ(frame.captureTimestamp100ns, 20000);
  }
}

TEST(I420CaptureArrival, NativeCaptureTapPreparesRealPixelsAndFencesHeldSnapshotsOnReconnect) {
  PreparationFlags flags;
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "0");
  auto reference = createD3D11Compositor();
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "1");
  auto prepared = createD3D11Compositor(); ASSERT_TRUE(reference && prepared);
  auto owner = std::make_shared<I420SourcePreparation>(true);
  I420CaptureArrival arrival("capture:camera", owner);
  auto plan = planFor("capture:camera");
  VideoFrame held;
  for (int index = 0; index < 3; ++index) {
    auto cpu = std::make_shared<std::vector<uint8_t>>(64 * 64 * 3 / 2, 128);
    std::fill(cpu->begin(), cpu->begin() + 4096, 40 + index * 60);
    auto frame = arrival.publish(cpu, 64, 64, index == 1, index == 2);
    ASSERT_TRUE(frame.preparedGpu);
    ASSERT_TRUE(await([&] { return bool(frame.preparedGpu->acquire(true)); }));
    auto cpuOnly = frame; cpuOnly.preparedGpu.reset();
    auto expected = reference->render(plan, {cpuOnly});
    auto result = prepared->render(plan, {frame});
    ASSERT_EQ(result.preview.bgra.size(), expected.preview.bgra.size());
    ASSERT_FALSE(result.preview.bgra.empty());
    size_t mismatches = 0;
    for (size_t pixel = 0; pixel < result.preview.bgra.size(); ++pixel)
      if (std::abs(int(result.preview.bgra[pixel]) - int(expected.preview.bgra[pixel])) > 1) ++mismatches;
    EXPECT_EQ(mismatches, 0u); EXPECT_EQ(frame.i420, cpu);
    held = frame;
  }
  I420CaptureArrival reconnect("capture:camera", owner);
  auto fresh = reconnect.publish(held.i420, 64, 64, held.i420FullRange, held.i420Bt601);
  ASSERT_TRUE(fresh.preparedGpu); EXPECT_EQ(fresh.frameId, 1);
  EXPECT_TRUE(fresh.sourceEpoch > held.sourceEpoch);
  EXPECT_FALSE(held.preparedGpu->acquire(false));
  ASSERT_TRUE(await([&] { return bool(fresh.preparedGpu->acquire(true)); }));
  auto result = prepared->render(plan, {fresh}); ASSERT_FALSE(result.preview.bgra.empty());
  EXPECT_EQ(prepared->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(prepared->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(prepared->sourceTexStats().textureCreates, 0u);
}

TEST(I420SourcePreparation, SubmittedCompletionSurvivesNewerSelectionAndUnsubmittedTokenIsAbandoned) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  std::atomic<bool> uploaded{false}, release{false}, releaseCurrent{false};
  I420SourcePreparation owner(true, {}, [&](const std::string&) {
    const bool later = uploaded.exchange(true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!(later ? releaseCurrent.load() : release.load()) && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  });
  auto first = sourceFrame("camera", 1, 1, 40); offer(owner, first);
  ProgramSourceAdmissionPolicy policy;
  auto canRead = [](const auto& image) { return bool(image); };
  policy.select(first, 1, canRead);
  ASSERT_TRUE(await([&] { return uploaded.load(); }));
  auto abandoned = sourceFrame("camera", 1, 2, 100); offer(owner, abandoned);
  auto current = sourceFrame("camera", 1, 3, 200); offer(owner, current);
  policy.select(current, 2, canRead); // updates selection while frame 1 is in flight
  release.store(true);
  ASSERT_TRUE(await([&] { return first.preparedGpu->completionPublished.load(); }));
  ASSERT_TRUE(first.preparedGpu->acquire(false));
  auto held = policy.select(current, 3, canRead);
  EXPECT_EQ(held.evidence.actualFrameId, 1); EXPECT_EQ(held.evidence.state, "held");
  EXPECT_EQ(held.evidence.reason, "previous-selection-completed");
  auto pixels = compositor->render(planFor("camera"), {held.image});
  ASSERT_FALSE(pixels.preview.bgra.empty());
  EXPECT_NEAR(pixels.preview.bgra[(32 * 64 + 32) * 4], 40, 1);
  ASSERT_TRUE(await([&] { return abandoned.preparedGpu->superseded.load(); }));
  EXPECT_FALSE(abandoned.preparedGpu->completionPublished.load());
  releaseCurrent.store(true);
  ASSERT_TRUE(await([&] { return bool(current.preparedGpu->acquire(true)); }));
  EXPECT_EQ(current.i420->front(), 200); EXPECT_EQ(first.i420->front(), 40);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
}

TEST(I420SourcePreparation, CpuAndIsoReferencesDoNotPinThreeGpuSlotsOrResurrectReusedImages) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  I420SourcePreparation owner(true);
  std::vector<VideoFrame> cpuHeld;
  std::vector<std::shared_ptr<const GpuVideoFrame>> gpuHeld;
  for (int i = 1; i <= 3; ++i) {
    cpuHeld.push_back(sourceFrame("source", 9, i, i * 30));
    offer(owner, cpuHeld.back());
    ASSERT_TRUE(await([&] {
      auto image = cpuHeld.back().preparedGpu->acquire(true);
      if (image) { cpuHeld.back().preparedGpu->consumed.store(true); gpuHeld.push_back(image); }
      return bool(image);
    }));
  }
  auto fourth = sourceFrame("source", 9, 4, 180); offer(owner, fourth);
  fourth.preparedGpu->acquire(true);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_FALSE(fourth.preparedGpu->acquire(false));
  gpuHeld.erase(gpuHeld.begin()); // CPU/ISO frame1 and token still remain
  ASSERT_TRUE(await([&] { return bool(fourth.preparedGpu->acquire(false)); }));
  EXPECT_FALSE(cpuHeld.front().preparedGpu->acquire(false));
  EXPECT_EQ(cpuHeld.front().i420->front(), 30);
  auto image = fourth.preparedGpu->acquire(false); ASSERT_TRUE(image);
  EXPECT_EQ(image->sourceFrameId, 4); EXPECT_EQ(image->sourceEpoch, 9u);
  EXPECT_LE(D3DVideoImage::residentBytes.load(), 512u * 1024u * 1024u);
}

TEST(I420SourcePreparation, DelayedSelectedSourceResourcesLeaveHealthyGpuPixelsAdvancing) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  std::atomic<bool> faultStarted{false}, faultFinished{false}, releaseFault{false};
  I420SourcePreparation owner(true, [&](const std::string& id) {
    if (id == "bad") {
      faultStarted.store(true);
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!releaseFault.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      faultFinished.store(true);
    }
  });
  struct ReleaseFaultOnExit {
    std::atomic<bool>& release;
    ~ReleaseFaultOnExit() { release.store(true); }
  } releaseOnExit{releaseFault}; // release before owner joins, including assertion failure
  auto good = sourceFrame("good", 1, 1, 50); offer(owner, good);
  ASSERT_TRUE(await([&] { return bool(good.preparedGpu->acquire(true)); }));
  auto plan = planFor("good");
  auto warm = compositor->render(plan, {good}); ASSERT_FALSE(warm.preview.bgra.empty());
  auto bad = sourceFrame("bad", 2, 1, 200); offer(owner, bad); bad.preparedGpu->acquire(true);
  ASSERT_TRUE(await([&] { return faultStarted.load(); }));
  plan.layers[0].rect = {.5f, 0, .5f, 1};
  auto layer = plan.layers[0]; layer.sourceId = layer.participantId = "bad"; layer.rect = {0, 0, .5f, 1};
  plan.layers.push_back(layer);
  for (int i = 2; i <= 5; ++i) {
    good = sourceFrame("good", 1, i, i * 30); offer(owner, good);
    ASSERT_TRUE(await([&] { return bool(good.preparedGpu->acquire(true)); }));
    auto result = compositor->render(plan, {good, bad});
    ASSERT_FALSE(result.preview.bgra.empty());
    EXPECT_NEAR(result.preview.bgra[(32 * 64 + 48) * 4], i * 30, 1);
  }
  EXPECT_FALSE(faultFinished.load());
  EXPECT_EQ(owner.stats().failed, 0u);
}

TEST(I420SourcePreparation, ReconnectFencesSameFrameIdAndRetiresOnlyAfterExternalGpuLeaseReleases) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  I420SourcePreparation owner(true);
  auto old = sourceFrame("source", 4, 20, 50); offer(owner, old);
  std::shared_ptr<const GpuVideoFrame> lease;
  ASSERT_TRUE(await([&] { lease = old.preparedGpu->acquire(true); return bool(lease); }));
  auto fresh = sourceFrame("source", 5, 20, 190); offer(owner, fresh);
  EXPECT_FALSE(old.preparedGpu->acquire(false));
  ASSERT_TRUE(await([&] { return bool(fresh.preparedGpu->acquire(true)); }));
  EXPECT_EQ(lease->sourceEpoch, 4u); EXPECT_EQ(lease->sourceFrameId, 20);
  EXPECT_EQ(old.i420->front(), 50); EXPECT_EQ(fresh.i420->front(), 190);
  EXPECT_EQ(owner.stats().active, 2u);
  // A pinned retired generation must prevent a third allocation for this source.
  auto third = sourceFrame("source", 6, 20, 220); offer(owner, third);
  ASSERT_TRUE(third.preparedGpu);
  EXPECT_EQ(third.preparedGpu->demand->capacity.load(), CpuPreparationCapacity::RetiringGenerations);
  EXPECT_TRUE(third.preparedGpu->demand->stopped.load());
  EXPECT_FALSE(third.preparedGpu->acquire(true));
  EXPECT_EQ(owner.stats().active, 2u);
  EXPECT_TRUE(fresh.preparedGpu->acquire(false));
  lease.reset();
  ASSERT_TRUE(await([&] { return owner.stats().active == 1; }));
  EXPECT_EQ(old.i420->front(), 50); // retained CPU/ISO does not defer GPU retirement
  EXPECT_FALSE(owner.offer("source", 4, 21, 21000, 64, 64, old.i420));
  offer(owner, third); ASSERT_TRUE(third.preparedGpu);
  ASSERT_TRUE(await([&] { return bool(third.preparedGpu->acquire(true)); }));
  EXPECT_EQ(third.i420->front(), 220);
}

TEST(I420SourcePreparation, FormatReplacementDrainsSelectedOldPixelsUntilSuccessorSelection) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  I420SourcePreparation owner(true);
  const auto offerLifetime = [&](VideoFrame& f, uint64_t lifetime) {
    f.preparedGpu = owner.offer(f.participantId, f.sourceEpoch, f.frameId,
        f.captureTimestamp100ns, f.i420Width, f.i420Height, f.i420, lifetime);
  };
  auto old = sourceFrame("guest", 100, 1, 40); offerLifetime(old, 99);
  ASSERT_TRUE(await([&] { return bool(old.preparedGpu->acquire(true)); }));
  auto oldSelected = sourceFrame("guest", 100, 2, 90); offerLifetime(oldSelected, 99);
  auto fresh = sourceFrame("guest", 101, 3, 190); offerLifetime(fresh, 99);
  ASSERT_TRUE(fresh.preparedGpu);
  EXPECT_FALSE(oldSelected.preparedGpu->demand->stopped.load());
  ASSERT_TRUE(await([&] { return bool(oldSelected.preparedGpu->acquire(true)); }));
  auto image = oldSelected.preparedGpu->acquire(false);
  ASSERT_TRUE(image);
  oldSelected.gpuPixels = image;
  auto pixels = compositor->render(planFor("guest"), {oldSelected});
  ASSERT_FALSE(pixels.preview.bgra.empty());
  EXPECT_NEAR(pixels.preview.bgra[(32 * 64 + 32) * 4], 90, 1);
  // A reconnect is still an immediate fence; only explicit same-lifetime
  // resolution replacement may drain the already-selected descriptors.
  ASSERT_TRUE(await([&] { return bool(fresh.preparedGpu->acquire(true)); }));
  EXPECT_TRUE(oldSelected.preparedGpu->demand->stopped.load());
  EXPECT_FALSE(oldSelected.preparedGpu->acquire(false));
  compositor->render(planFor("guest"), {fresh}); // replace the consumer's old-image lease
  pixels = {}; // retained Program packet also owns the exact old source lease
  image.reset(); oldSelected.gpuPixels.reset();
  ASSERT_TRUE(await([&] {
    compositor->render(planFor("guest"), {fresh}); // retire completed consumer reads on their owner
    return owner.stats().active == 1;
  }));
  auto reconnect = sourceFrame("guest", 102, 4, 210); offerLifetime(reconnect, 100);
  EXPECT_FALSE(fresh.preparedGpu->acquire(false));
  ASSERT_TRUE(await([&] { return bool(reconnect.preparedGpu->acquire(true)); }));
}

TEST(I420SourcePreparation, ExpiredUnselectedFormatGenerationsDoNotPermanentlyRefuseLivePixels) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  std::atomic<bool> blocked{false}, release{false};
  I420SourcePreparation owner(true, {}, [&](const std::string& id) {
    if (id != "blocker") return;
    blocked.store(true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!release.load() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  });
  struct ReleaseOnExit { std::atomic<bool>& value; ~ReleaseOnExit() { value.store(true); } } unblock{release};
  auto blocker = sourceFrame("blocker", 1, 1, 50); offer(owner, blocker);
  blocker.preparedGpu->acquire(true);
  ASSERT_TRUE(await([&] { return blocked.load(); }));
  VideoFrame current;
  const auto offerCurrent = [&] {
    current.preparedGpu = owner.offer(current.participantId, current.sourceEpoch, current.frameId,
        current.captureTimestamp100ns, current.i420Width, current.i420Height, current.i420, 99);
  };
  for (uint64_t epoch = 1; epoch <= CpuSourcePreparation::kMaxSources + 2; ++epoch) {
    current = sourceFrame("guest", epoch, static_cast<int64_t>(epoch), 190);
    if (!(epoch & 1)) {
      current.width = current.naturalWidth = current.i420Width = 128;
      auto cpu = std::make_shared<std::vector<uint8_t>>(128 * 64 * 3 / 2, 128);
      std::fill(cpu->begin(), cpu->begin() + 128 * 64, 190); current.i420 = std::move(cpu);
    }
    offerCurrent(); ASSERT_TRUE(current.preparedGpu);
  }
  ASSERT_EQ(current.preparedGpu->demand->capacity.load(), CpuPreparationCapacity::RetiringGenerations);
  EXPECT_EQ(owner.stats().active, 1u); // no guest generation ever owned GPU storage
  release.store(true);
  ASSERT_TRUE(await([&] {
    offerCurrent();
    return current.preparedGpu && !current.preparedGpu->demand->stopped.load();
  }));
  ASSERT_TRUE(await([&] { return bool(current.preparedGpu->acquire(true)); }));
  auto pixels = compositor->render(planFor("guest"), {current});
  ASSERT_EQ(pixels.sourceAdmissions.size(), 1u);
  EXPECT_EQ(pixels.sourceAdmissions.front().state, "ready");
  EXPECT_EQ(pixels.sourceAdmissions.front().actualEpoch, current.sourceEpoch);
  ASSERT_FALSE(pixels.preview.bgra.empty());
  EXPECT_NEAR(pixels.preview.bgra[(32 * 64 + 32) * 4], 190, 1);
  EXPECT_LE(owner.stats().active, 2u);
}

TEST(I420SourcePreparation, UnselectedOldFormatRemainsPreparableWhileItsCpuDescriptorIsLive) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  I420SourcePreparation owner(true);
  auto old = sourceFrame("guest", 1, 1, 60);
  old.preparedGpu = owner.offer("guest", 1, 1, old.captureTimestamp100ns, 64, 64, old.i420, 99);
  auto fresh = sourceFrame("guest", 2, 2, 210);
  fresh.preparedGpu = owner.offer("guest", 2, 2, fresh.captureTimestamp100ns, 64, 64, fresh.i420, 99);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  ASSERT_FALSE(old.preparedGpu->demand->stopped.load());
  ASSERT_TRUE(await([&] { return bool(old.preparedGpu->acquire(true)); }));
  const auto pixels = compositor->render(planFor("guest"), {old});
  ASSERT_EQ(pixels.sourceAdmissions.size(), 1u);
  EXPECT_EQ(pixels.sourceAdmissions.front().actualEpoch, 1u);
  ASSERT_FALSE(pixels.preview.bgra.empty());
  EXPECT_NEAR(pixels.preview.bgra[(32 * 64 + 32) * 4], 60, 1);
  EXPECT_EQ(owner.stats().active, 1u);
}

namespace {
class PreparedStillDecoder final : public IStillImageDecoder {
 public:
  std::atomic<uint64_t> version{1};
  std::optional<uint64_t> fileVersion(const std::string&) override { return version.load(); }
  bool decode(const std::string&, StillImagePixels& out, std::string&) override {
    out.width = out.height = 64;
    auto bytes = std::make_shared<std::vector<uint8_t>>(64 * 64 * 4, 0);
    for (size_t index = 0; index < bytes->size(); index += 4) {
      (*bytes)[index] = 40; (*bytes)[index + 1] = 90;
      (*bytes)[index + 2] = 150; (*bytes)[index + 3] = 127;
    }
    out.bgra = bytes; return true;
  }
};
class PreparedMediaDecoder final : public IMediaDecoder {
 public:
  explicit PreparedMediaDecoder(std::shared_ptr<const std::vector<uint8_t>> bytes) : bytes_(std::move(bytes)) {}
  std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest& request, int64_t) override {
    VideoFrame frame; frame.participantId = request.sourceId;
    frame.width = frame.height = frame.pixelWidth = frame.pixelHeight = 64;
    frame.pixelStride = 256; frame.frameId = 17; frame.timestampMs = 1234;
    frame.pixels = bytes_; return {frame};
  }
 private:
  std::shared_ptr<const std::vector<uint8_t>> bytes_;
};
}

TEST(CpuSourcePreparation, StillWorkerPreparesAliasesAndFencesChangedFileWithoutChangingCpuPixels) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  auto decoder = std::make_unique<PreparedStillDecoder>(); auto* fake = decoder.get();
  StillMediaFrameCache cache(std::move(decoder), StillMediaFrameCache::kDefaultCacheBudgetBytes, owner);
  cache.setDesired({{"media:logo", "logo.png"}, {"media:alias", "logo.png"}});
  ASSERT_TRUE(cache.waitForIdle(5000));
  auto frames = cache.collectFrames(100); ASSERT_EQ(frames.size(), 2u);
  EXPECT_EQ(frames[0].pixels, frames[1].pixels);
  for (auto& frame : frames) {
    ASSERT_TRUE(frame.preparedGpu);
    ASSERT_TRUE(await([&] { return bool(frame.preparedGpu->acquire(true)); }));
    auto result = compositor->render(planFor(frame.participantId), {frame});
    ASSERT_FALSE(result.preview.bgra.empty());
    EXPECT_EQ(result.sourceAdmissions.front().state, "ready");
    EXPECT_EQ(frame.pixels->at(3), 127);
  }
  EXPECT_NE(frames[0].preparedGpu->sourceId, frames[1].preparedGpu->sourceId);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  auto held = cache.collectFrames(200);
  EXPECT_EQ(held[0].pixels, frames[0].pixels);
  EXPECT_EQ(held[0].captureTimestamp100ns, frames[0].captureTimestamp100ns);
  EXPECT_EQ(held[0].timestampMs, 200);
  fake->version.store(2);
  cache.setDesired({{"media:logo", "logo.png"}, {"media:alias", "logo.png"}});
  ASSERT_TRUE(cache.waitForIdle(5000));
  auto updated = cache.collectFrames(300); ASSERT_EQ(updated.size(), 2u);
  EXPECT_GT(updated[0].sourceEpoch, frames[0].sourceEpoch);
  EXPECT_NE(updated[0].pixels, frames[0].pixels);
  EXPECT_EQ(frames[0].pixels->at(3), 127);
  ASSERT_TRUE(updated[0].preparedGpu);
  ASSERT_TRUE(await([&] { return bool(updated[0].preparedGpu->acquire(true)); }));
}

TEST(CpuSourcePreparation, MissingGpuConsumerFailsFutureArrivalsWithAttributableTokens) {
  CpuSourcePreparation owner(true);
  auto first = sourceFrame("source", 1, 1, 80); offer(owner, first);
  ASSERT_TRUE(first.preparedGpu); first.preparedGpu->acquire(true);
  ASSERT_TRUE(await([&] { return !owner.stats().supported; }));
  auto next = sourceFrame("source", 1, 2, 170); offer(owner, next);
  ASSERT_TRUE(next.preparedGpu); ASSERT_TRUE(next.preparedGpu->demand);
  EXPECT_TRUE(next.preparedGpu->demand->failed.load());
  EXPECT_EQ(next.preparedGpu->sourceId, "source");
  EXPECT_EQ(next.preparedGpu->sourceEpoch, 1u); EXPECT_EQ(next.preparedGpu->frameId, 2);
  EXPECT_FALSE(next.preparedGpu->acquire(true)); EXPECT_EQ(next.i420->front(), 170);
}

TEST(CpuSourcePreparation, InitialMissingProductionConsumerRecoversHeldStillWithoutRetryingForMonitorOnlyRegistration) {
  PreparationFlags flags;
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  StillMediaFrameCache cache(std::make_unique<PreparedStillDecoder>(), StillMediaFrameCache::kDefaultCacheBudgetBytes, owner);
  cache.setDesired({{"media:initial-logo", "logo.png"}});
  ASSERT_TRUE(cache.waitForIdle(5000));
  auto frames = cache.collectFrames(100); ASSERT_EQ(frames.size(), 1u);
  auto held = frames.front(); ASSERT_TRUE(held.preparedGpu);
  held.preparedGpu->acquire(true);
  ASSERT_TRUE(await([&] { return !owner->stats().supported; }));
  const auto cpu = held.pixels; const auto epoch = held.sourceEpoch;
  const auto observed = held.captureTimestamp100ns; const auto id = held.frameId;
  ComPtr<ID3D11Device> monitorDevice; ComPtr<ID3D11DeviceContext> monitorContext;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      &monitorDevice, nullptr, &monitorContext)));
  auto monitor = D3DVideoConsumers::add(monitorDevice.Get(), true); ASSERT_TRUE(monitor);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_FALSE(owner->stats().supported); EXPECT_EQ(owner->stats().failed, 1u);
  EXPECT_EQ(owner->stats().active, 0u);
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "0");
  auto reference = createD3D11Compositor(); ASSERT_TRUE(reference);
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "1");
  auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  ASSERT_TRUE(await([&] {
    frames = cache.collectFrames(200); if (frames.empty()) return false;
    held = frames.front(); return held.preparedGpu && bool(held.preparedGpu->acquire(true));
  }));
  auto original = held; original.preparedGpu.reset();
  const auto expected = reference->render(planFor(original.participantId), {original});
  const auto actual = compositor->render(planFor(held.participantId), {held});
  EXPECT_EQ(actual.preview.bgra, expected.preview.bgra);
  EXPECT_EQ(actual.sourceAdmissions.front().state, "ready");
  EXPECT_EQ(held.pixels, cpu); EXPECT_EQ(held.sourceEpoch, epoch);
  EXPECT_EQ(held.captureTimestamp100ns, observed); EXPECT_EQ(held.frameId, id);
  EXPECT_TRUE(owner->stats().supported); EXPECT_EQ(owner->stats().failed, 1u);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().textureCreates, 0u);
}

TEST(CpuSourcePreparation, InjectedDeviceFailureWaitsForOldReadLeaseBeforeRebuildingForReplacementConsumer) {
  PreparationFlags flags;
  auto first = createD3D11Compositor(); ASSERT_TRUE(first);
  std::atomic<bool> failNextUpload{false};
  std::atomic<bool> failDevice{false};
  auto owner = std::make_shared<CpuSourcePreparation>(true, std::function<void(const std::string&)>{},
      [&](const std::string&) {
        if (failNextUpload.exchange(false)) failDevice.store(true);
      }, [&] { return int32_t(failDevice.exchange(false) ? DXGI_ERROR_DEVICE_REMOVED : S_OK); });
  CpuVideoArrival arrival("media:owner-recovery", owner);
  auto frame = sourceFrame("media:owner-recovery", 1, 1, 80); arrival.prepare(frame);
  std::shared_ptr<const GpuVideoFrame> oldLease;
  ASSERT_TRUE(await([&] { oldLease = frame.preparedGpu->acquire(true); return bool(oldLease); }));
  const auto oldToken = frame.preparedGpu;
  failNextUpload.store(true);
  frame = sourceFrame("media:owner-recovery", 1, 2, 180); arrival.prepare(frame);
  const auto originalCpu = frame.i420; const auto epoch = frame.sourceEpoch;
  const auto observed = frame.captureTimestamp100ns;
  frame.preparedGpu->acquire(true);
  ASSERT_TRUE(await([&] { return !owner->stats().supported; }));
  EXPECT_TRUE(oldToken->demand->stopped.load()); EXPECT_FALSE(oldToken->acquire(false));
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "0");
  auto reference = createD3D11Compositor(); ASSERT_TRUE(reference);
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "1");
  auto replacement = createD3D11Compositor(); ASSERT_TRUE(replacement);
  first.reset();
  for (int attempt = 0; attempt < 10; ++attempt) {
    arrival.prepare(frame);
    EXPECT_FALSE(frame.preparedGpu->acquire(true));
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_FALSE(owner->stats().supported); EXPECT_EQ(owner->stats().active, 1u);
  EXPECT_EQ(oldLease->sourceFrameId, 1); EXPECT_EQ(oldLease->sourceEpoch, epoch);
  oldLease.reset();
  ASSERT_TRUE(await([&] { arrival.prepare(frame); return bool(frame.preparedGpu->acquire(true)); }));
  auto original = frame; original.preparedGpu.reset();
  const auto expected = reference->render(planFor(frame.participantId), {original});
  const auto actual = replacement->render(planFor(frame.participantId), {frame});
  EXPECT_EQ(actual.preview.bgra, expected.preview.bgra);
  EXPECT_EQ(actual.sourceAdmissions.front().state, "ready");
  EXPECT_EQ(frame.i420, originalCpu); EXPECT_EQ(frame.sourceEpoch, epoch);
  EXPECT_EQ(frame.frameId, 2); EXPECT_EQ(frame.captureTimestamp100ns, observed);
  EXPECT_EQ(owner->stats().active, 1u); EXPECT_EQ(owner->stats().failed, 1u);
  EXPECT_EQ(replacement->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(replacement->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(replacement->sourceTexStats().textureCreates, 0u);
  EXPECT_LE(D3DVideoImage::residentBytes.load(), 512u * 1024u * 1024u);
}

TEST(CpuSourcePreparation, RecreatedConsumerRecoversHeldStillWithOriginalIdentityAndPixels) {
  PreparationFlags flags;
  auto first = createD3D11Compositor(); ASSERT_TRUE(first);
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  StillMediaFrameCache cache(std::make_unique<PreparedStillDecoder>(),
      StillMediaFrameCache::kDefaultCacheBudgetBytes, owner);
  cache.setDesired({{"media:logo", "logo.png"}});
  ASSERT_TRUE(cache.waitForIdle(5000));
  auto frames = cache.collectFrames(100); ASSERT_EQ(frames.size(), 1u);
  ASSERT_TRUE(frames[0].preparedGpu);
  ASSERT_TRUE(await([&] { return bool(frames[0].preparedGpu->acquire(true)); }));
  const auto original = frames[0];
  const auto retained = original.preparedGpu->acquire(false);
  ASSERT_TRUE(retained);
  const auto expected = first->render(planFor("media:logo"), frames);
  ASSERT_EQ(expected.sourceAdmissions.front().state, "ready");
  // A real replacement compositor registers a different consumer device/id.
  // Retain the old image across recreation to exercise immutable read leases.
  first.reset();
  auto reopened = createD3D11Compositor(); ASSERT_TRUE(reopened);
  ProgramFrame actual;
  ASSERT_TRUE(await([&] {
    frames = cache.collectFrames(200);
    actual = reopened->render(planFor("media:logo"), frames);
    return !actual.sourceAdmissions.empty() && actual.sourceAdmissions.front().state == "ready";
  })) << "Held still never rebuilt views for the recreated consumer";
  EXPECT_NE(frames[0].preparedGpu, original.preparedGpu);
  EXPECT_EQ(frames[0].pixels, original.pixels);
  EXPECT_EQ(frames[0].frameId, original.frameId);
  EXPECT_EQ(frames[0].sourceEpoch, original.sourceEpoch);
  EXPECT_EQ(frames[0].captureTimestamp100ns, original.captureTimestamp100ns);
  EXPECT_EQ(actual.preview.bgra, expected.preview.bgra);
  EXPECT_EQ(retained->sourceFrameId, original.frameId);
  EXPECT_EQ(reopened->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(reopened->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(reopened->sourceTexStats().textureCreates, 0u);
}

TEST(CpuSourcePreparation, I420ConsumerChurnKeepsOneRetiringGenerationAndMonitorRegistrationDoesNotFence) {
  PreparationFlags flags;
  auto first = createD3D11Compositor(); ASSERT_TRUE(first);
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  CpuVideoArrival arrival("media:i420", owner);
  auto frame = sourceFrame("media:i420", 1, 7, 170); arrival.prepare(frame);
  std::shared_ptr<const GpuVideoFrame> oldLease;
  ASSERT_TRUE(await([&] { oldLease = frame.preparedGpu->acquire(true); return bool(oldLease); }));
  const auto oldToken = frame.preparedGpu;
  auto expected = first->render(planFor(frame.participantId), {frame});
  // Monitor-only consumers are not allowed to steal production source views.
  ComPtr<ID3D11Device> monitorDevice; ComPtr<ID3D11DeviceContext> monitorContext;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      &monitorDevice, nullptr, &monitorContext)));
  auto monitor = D3DVideoConsumers::add(monitorDevice.Get(), true); ASSERT_TRUE(monitor);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  EXPECT_FALSE(oldToken->demand->stopped.load()); EXPECT_TRUE(oldToken->acquire(false));
  auto second = createD3D11Compositor(); ASSERT_TRUE(second);
  ASSERT_TRUE(await([&] { return oldToken->demand->stopped.load(); }));
  const auto originalCpu = frame.i420;
  const auto originalEpoch = frame.sourceEpoch;
  const auto originalObservation = frame.captureTimestamp100ns;
  arrival.refreshStopped(frame); ASSERT_NE(frame.preparedGpu, oldToken);
  ASSERT_TRUE(await([&] { return bool(frame.preparedGpu->acquire(true)); }));
  const auto secondToken = frame.preparedGpu;
  auto actual = second->render(planFor(frame.participantId), {frame});
  EXPECT_EQ(actual.preview.bgra, expected.preview.bgra);
  EXPECT_EQ(owner->stats().active, 2u); // old independent read still owns storage
  auto third = createD3D11Compositor(); ASSERT_TRUE(third);
  ASSERT_TRUE(await([&] { return secondToken->demand->stopped.load(); }));
  arrival.refreshStopped(frame);
  ASSERT_TRUE(frame.preparedGpu);
  EXPECT_NE(frame.preparedGpu, secondToken);
  EXPECT_EQ(frame.preparedGpu->demand->capacity.load(), CpuPreparationCapacity::RetiringGenerations);
  auto refused = third->render(planFor(frame.participantId), {frame});
  EXPECT_EQ(refused.sourceAdmissions.front().reason, "preparation-retiring-generation-capacity");
  EXPECT_EQ(refused.sourceAdmissions.front().state, "unavailable");
  EXPECT_LE(owner->stats().active, 2u);
  EXPECT_EQ(oldLease->sourceFrameId, 7);
  // Destroy the old compositor's source cache as well as the independent read.
  first.reset(); oldLease.reset();
  ASSERT_TRUE(await([&] {
    arrival.refreshStopped(frame);
    return frame.preparedGpu && !frame.preparedGpu->demand->stopped.load();
  }));
  ASSERT_TRUE(await([&] { return bool(frame.preparedGpu->acquire(true)); }));
  actual = third->render(planFor(frame.participantId), {frame});
  EXPECT_EQ(actual.sourceAdmissions.front().state, "ready");
  EXPECT_EQ(actual.preview.bgra, expected.preview.bgra);
  EXPECT_EQ(frame.i420, originalCpu); EXPECT_EQ(frame.sourceEpoch, originalEpoch);
  EXPECT_EQ(frame.captureTimestamp100ns, originalObservation); EXPECT_EQ(frame.frameId, 7);
  EXPECT_EQ(third->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(third->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(third->sourceTexStats().textureCreates, 0u);
  EXPECT_LE(D3DVideoImage::residentBytes.load(), 512u * 1024u * 1024u);
}

// OGraf lane 1, Task 5 (#1571): the real CEF host (built beside the test exe,
// or COREVIDEO_BROWSER_HOST_PATH) on the frame ring, clocked like Program
// (sample, then ring, every 16.7 ms), reaches the production D3D11 compositor
// as a GPU frame: admitted "ready", drawn with no upload, the page colour read
// back from Program. Needs a hardware adapter (the host refuses WARP: exit 7).
TEST(BrowserSourceRing, OptInRealHostReachesTheCompositorAsAGpuFrameWithNoUpload) {
  using corevideo::modules::SourceVideoConsumer;
  using corevideo::modules::SourceVideoRepresentation;
  const char* enabled = std::getenv("COREVIDEO_CAPTURE_TESTS");
  if (!enabled || std::string(enabled) != "1") {
    std::fprintf(stderr, "[capture-test] SKIPPED real browser host; enable COREVIDEO_CAPTURE_TESTS=1\n");
    return;
  }
  PreparationFlags flags;
  // Never the owner's profile: the host keeps its CEF profile under
  // COREVIDEO_BROWSER_PROFILE_DIR, here a fresh folder under %TEMP%, checked
  // before the host can start and deleted afterwards.
  struct IsolatedProfile {
    std::filesystem::path dir;
    std::string previous;
    bool hadPrevious = false;
    IsolatedProfile() {
      if (const char* value = std::getenv("COREVIDEO_BROWSER_PROFILE_DIR")) { previous = value; hadPrevious = true; }
      dir = std::filesystem::temp_directory_path() / "CoreVideoPro-tests" /
            ("browser-ring-" + std::to_string(GetCurrentProcessId()));
      std::filesystem::create_directories(dir);
      _putenv_s("COREVIDEO_BROWSER_PROFILE_DIR", dir.string().c_str());
    }
    ~IsolatedProfile() {
      _putenv_s("COREVIDEO_BROWSER_PROFILE_DIR", hadPrevious ? previous.c_str() : "");
      // CEF's subprocesses may hold the folder for a moment after the host ends.
      for (int attempt = 0; attempt < 50; ++attempt) {
        std::error_code error;
        std::filesystem::remove_all(dir, error);
        if (!error && !std::filesystem::exists(dir)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
    }
  } profile;
  {
    const char* local = std::getenv("LOCALAPPDATA");
    const std::string owner = local ? (std::filesystem::path(local) / "CoreVideoPro").string() : std::string();
    const std::string chosen = profile.dir.string();
    ASSERT_TRUE(owner.empty() || _strnicmp(chosen.c_str(), owner.c_str(), owner.size()) != 0)
        << "refusing to run the real host with a profile inside " << owner;
    if (!owner.empty() && _strnicmp(chosen.c_str(), owner.c_str(), owner.size()) == 0) return;
  }
  auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  if (!compositor) return;
  auto target = compositor->programVideoConsumer(); ASSERT_TRUE(target);
  BrowserSourceHostAdapter browser;
  browser.setRenderTarget(target);
  std::string error;
  auto id = browser.addSource("data:text/html,%3Cbody%20style=%22margin:0;background:rgb(40,90,180)%22%3E", 64, 64, 60, error);
  ASSERT_FALSE(id.empty()) << error;
  size_t center = 0;
  uint64_t slot = 0;
  std::vector<VideoFrame> frames;
  ProgramFrame result;
  bool shown = false;
  std::string lastSeen = "no frame";
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  auto next = std::chrono::steady_clock::now();
  while (!shown && std::chrono::steady_clock::now() < deadline) {
    ++slot;
    frames = browser.pollVideoFrames(static_cast<int64_t>(slot) * 16, slot);
    browser.beginFrame(slot, static_cast<int64_t>(slot) * 166'667);
    if (frames.size() == 1) {
      result = compositor->render(planFor(frames[0].participantId), frames);
      // The preview's own size (a fixed downscale), not the 64x64 source.
      center = (static_cast<size_t>(result.preview.height / 2) * result.preview.width + result.preview.width / 2) * 4;
      const bool havePixel = result.preview.width > 0 && result.preview.bgra.size() > center + 3;
      lastSeen = "admission=" + (result.sourceAdmissions.empty() ? std::string("none") :
          result.sourceAdmissions.front().state + "/" + result.sourceAdmissions.front().reason) +
          " preview=" + std::to_string(result.preview.width) + "x" + std::to_string(result.preview.height) +
          (havePixel ? " centre BGRA=" + std::to_string(result.preview.bgra[center]) + "," +
              std::to_string(result.preview.bgra[center + 1]) + "," + std::to_string(result.preview.bgra[center + 2]) +
              "," + std::to_string(result.preview.bgra[center + 3]) : std::string());
      shown = !result.sourceAdmissions.empty() && result.sourceAdmissions.front().state == "ready" && havePixel &&
          std::abs(int(result.preview.bgra[center]) - 180) <= 2 &&
          std::abs(int(result.preview.bgra[center + 1]) - 90) <= 2 &&
          std::abs(int(result.preview.bgra[center + 2]) - 40) <= 2;
    }
    next += std::chrono::microseconds(16'667);
    std::this_thread::sleep_until(next);
  }
  const auto stats = browser.telemetry();
  ASSERT_TRUE(shown) << "the page colour never reached Program (health=" << (stats.empty() ? "" : stats[0].health)
                     << " lastError=" << (stats.empty() ? "" : stats[0].lastError) << " last: " << lastSeen << ")";
  if (!shown) return;
  const auto& frame = frames.front();
  EXPECT_TRUE(frame.hasGpuPixels());
  EXPECT_FALSE(frame.hasPixels());   // no CPU copy of the page anywhere on the way
  EXPECT_FALSE(frame.preparedGpu);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().textureCreates, 0u);
  ASSERT_EQ(stats.size(), 1u);
  EXPECT_GE(stats[0].framesPainted, 1);
  EXPECT_EQ(stats[0].generation, 1u);
  // #1600: an ISO of this (static) page gets CPU pixels, converted off the
  // render thread, with the GPU frame's identity.
  browser.setVideoConsumerDemand({{"capture:" + id, SourceVideoConsumer::Iso, "recording",
                                   SourceVideoRepresentation::Cpu}});
  VideoFrame isoFrame;
  bool isoReceived = false;
  int isoTicks = 0;
  for (int i = 0; i < 300 && !isoReceived; ++i, ++isoTicks) {
    ++slot;
    (void)browser.pollVideoFrames(static_cast<int64_t>(slot) * 16, slot);
    browser.beginFrame(slot, static_cast<int64_t>(slot) * 166'667);
    for (auto& converted : browser.takeCpuVideoFrames()) { isoFrame = converted; isoReceived = true; }
    next += std::chrono::microseconds(16'667);
    std::this_thread::sleep_until(next);
  }
  ASSERT_TRUE(isoReceived) << "no CPU (ISO) frame for the browser source";
  std::fprintf(stderr, "[capture-test] ISO CPU frame after %d ticks of demand\n", isoTicks);
  if (!isoReceived) return;
  const size_t isoCentre = (32 * 64 + 32) * 4;
  EXPECT_EQ(isoFrame.participantId, "capture:" + id);
  EXPECT_EQ(isoFrame.frameId, frame.frameId);
  EXPECT_EQ(isoFrame.sourceEpoch, frame.sourceEpoch);
  ASSERT_TRUE(isoFrame.pixels && isoFrame.pixels->size() > isoCentre + 2);
  if (isoFrame.pixels && isoFrame.pixels->size() > isoCentre + 2) {
    EXPECT_NEAR((*isoFrame.pixels)[isoCentre], 180, 2);
    EXPECT_NEAR((*isoFrame.pixels)[isoCentre + 1], 90, 2);
    EXPECT_NEAR((*isoFrame.pixels)[isoCentre + 2], 40, 2);
  }
  browser.setVideoConsumerDemand({});
  std::fprintf(stderr, "[capture-test] real host on the ring: slot=%llu painted=%lld held=%lld late=%lld adapter=%s\n",
               static_cast<unsigned long long>(slot), static_cast<long long>(stats[0].framesPainted),
               static_cast<long long>(stats[0].framesHeld), static_cast<long long>(stats[0].framesLate),
               stats[0].adapterLuid.c_str());

  // Program-clocked pacing, end to end: an animating page (the rAF frame counter)
  // paints once per doorbell, so after the host's steady flag every tick samples
  // a fresh frame for the previous slot and none is Late. 1 ms timer resolution
  // and a spin for the last 2 ms keep the 60 Hz ticks even, as the render loop is.
  EXPECT_TRUE(browser.removeSource(id));
  const auto page = (std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "scripts" / "qa" /
                     "assets" / "frame-counter.html").generic_string();
  auto counterId = browser.addSource("file:///" + page, 640, 360, 60, error);
  ASSERT_FALSE(counterId.empty()) << error;
  // An ISO records the animating page too: every painted frame must reach it.
  browser.setVideoConsumerDemand({{"capture:" + counterId, SourceVideoConsumer::Iso, "recording",
                                   SourceVideoRepresentation::Cpu}});
  std::vector<int64_t> isoFrameIds;
  bool counting = false;
  timeBeginPeriod(1);
  auto tickOnce = [&] {
    ++slot;
    (void)browser.pollVideoFrames(static_cast<int64_t>(slot) * 16, slot);
    browser.beginFrame(slot, static_cast<int64_t>(slot) * 166'667);
    for (auto& converted : browser.takeCpuVideoFrames())
      if (counting) isoFrameIds.push_back(converted.frameId);
    next += std::chrono::microseconds(16'667);
    std::this_thread::sleep_until(next - std::chrono::milliseconds(2));
    while (std::chrono::steady_clock::now() < next) {}
  };
  next = std::chrono::steady_clock::now();
  const auto steadyBy = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  auto counter = browser.telemetry();
  while (std::chrono::steady_clock::now() < steadyBy &&
         (counter.empty() || counter[0].health != "live" || counter[0].framesPainted < 60)) {
    tickOnce();
    counter = browser.telemetry();
  }
  ASSERT_TRUE(!counter.empty() && counter[0].health == "live")
      << "the frame-counter host never went steady (health=" << (counter.empty() ? "" : counter[0].health) << ")";
  const auto before = counter[0];
  constexpr int kTicks = 600;  // 10 s at 60 Hz
  counting = true;
  for (int i = 0; i < kTicks; ++i) tickOnce();
  const auto after = browser.telemetry();
  for (int i = 0; i < 10; ++i) tickOnce();  // drain the conversions of the window's last frames
  timeEndPeriod(1);
  ASSERT_EQ(after.size(), 1u);
  const auto painted = after[0].framesPainted - before.framesPainted;
  const auto held = after[0].framesHeld - before.framesHeld;
  const auto late = after[0].framesLate - before.framesLate;
  std::fprintf(stderr, "[capture-test] frame counter on the ring, %d ticks after steady: painted=%lld held=%lld late=%lld\n",
               kTicks, static_cast<long long>(painted), static_cast<long long>(held), static_cast<long long>(late));
  EXPECT_EQ(late, 0);
  EXPECT_GE(painted, kTicks - 2);  // an animating page paints every begin frame (spike: every one)
  // ISO: each painted frame converted exactly once, in order, none missing.
  std::sort(isoFrameIds.begin(), isoFrameIds.end());
  const auto unique = static_cast<int64_t>(std::unique(isoFrameIds.begin(), isoFrameIds.end()) - isoFrameIds.begin());
  int64_t missing = 0;
  for (int64_t id = before.framesReceived + 1; id <= before.framesReceived + painted; ++id)
    if (!std::binary_search(isoFrameIds.begin(), isoFrameIds.begin() + unique, id)) ++missing;
  std::fprintf(stderr, "[capture-test] ISO of the frame counter: %lld CPU frames, %lld painted frames missing\n",
               static_cast<long long>(unique), static_cast<long long>(missing));
  EXPECT_EQ(missing, 0);
  browser.setVideoConsumerDemand({});
  EXPECT_TRUE(browser.removeSource(counterId));
  EXPECT_TRUE(browser.pollVideoFrames(static_cast<int64_t>(slot + 1) * 16, slot + 1).empty());
}

TEST(CpuSourcePreparation, OptInActualNdiReceiverPreparesOriginalPixelsAndReconnectsWithoutProgramUploads) {
  const char* enabled = std::getenv("COREVIDEO_REQUIRE_NDI_TEST");
  if (!enabled || std::string(enabled) != "1") {
    std::fprintf(stderr, "[capture-test] SKIPPED prepared NDI receiver; enable COREVIDEO_REQUIRE_NDI_TEST=1\n");
    return;
  }
#if COREVIDEO_WITH_NDI_INGEST && COREVIDEO_WITH_NDI_OUTPUT
  PreparationFlags flags;
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "0");
  auto reference = createD3D11Compositor(); ASSERT_TRUE(reference);
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "1");
  auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  auto sender = createNdiOutputSender();
  auto receiver = createNdiReceiveCaptureDevice(owner);
  ASSERT_TRUE(sender && sender->runtimeAvailableAtConstruction() && receiver)
      << "Actual NDI runtime/receiver unavailable; this is missing evidence";
  OutputDestinationSettings settings;
  settings.id = settings.protocol = "ndi";
  settings.ndiName = "CVPPrepareTest-" + std::to_string(GetCurrentProcessId()); settings.fps = 60;
  ProgramFrame output; output.width = output.preview.width = 1920;
  output.height = output.preview.height = 1080;
  output.preview.bgra.resize(1920u * 1080u * 4);
  for (size_t i = 0; i < output.preview.bgra.size(); i += 4) {
    output.preview.bgra[i] = 180; output.preview.bgra[i + 1] = 90;
    output.preview.bgra[i + 2] = 40; output.preview.bgra[i + 3] = 255;
  }
  struct Video final : ICaptureVideoConsumer {
    VideoFrame latest;
    void publish(VideoFrame frame) override { latest = std::move(frame); }
    void end(const std::string&) override {}
  } sink;
  std::string deviceId;
  auto pump = [&] {
    ++output.frameNumber;
    sender->sync({"ndi"}, &output, output.frameNumber * 16.667, {settings});
    if (deviceId.empty()) for (const auto& device : receiver->enumerate()) {
      if (device.name.find(settings.ndiName) != std::string::npos) {
        deviceId = device.id; receiver->connect(deviceId); break;
      }
    }
    receiver->deliverVideo(sink, output.frameNumber * 16);
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (std::chrono::steady_clock::now() < deadline && !sink.latest.preparedGpu) pump();
  ASSERT_TRUE(sink.latest.preparedGpu) << "Actual NDI arrival never carried preparation";
  const auto original = sink.latest;
  ASSERT_EQ(original.pixelWidth, 1920); ASSERT_EQ(original.pixelHeight, 1080);
  ASSERT_TRUE(await([&] { return bool(original.preparedGpu->acquire(true)); }));
  auto pixels = compositor->render(planFor(original.participantId), {original});
  ASSERT_EQ(pixels.sourceAdmissions.front().state, "ready");
  const auto center = (32 * 64 + 32) * 4;
  auto cpuOnly = original; cpuOnly.preparedGpu.reset();
  auto expected = reference->render(planFor(original.participantId), {cpuOnly});
  std::fprintf(stderr, "[capture-test] NDI CPU BGR=%u,%u,%u; composed BGR=%u,%u,%u\n",
      original.pixels->at(0), original.pixels->at(1), original.pixels->at(2),
      pixels.preview.bgra.at(center), pixels.preview.bgra.at(center + 1), pixels.preview.bgra.at(center + 2));
  EXPECT_EQ(pixels.preview.bgra, expected.preview.bgra);
  // NDI transport may convert/compress the sender's nominal RGB; preparation
  // must exactly preserve the decoded CPU reference, not undo that conversion.
  EXPECT_NEAR(original.pixels->at(0), 180, 8);
  EXPECT_NEAR(original.pixels->at(1), 90, 8);
  EXPECT_NEAR(original.pixels->at(2), 40, 8);
  const auto originalBytes = *original.pixels;
  const auto oldEpoch = original.sourceEpoch;
  receiver->disconnect(deviceId); receiver->connect(deviceId);
  ASSERT_TRUE(await([&] {
    pump();
    return sink.latest.preparedGpu && sink.latest.sourceEpoch > oldEpoch;
  }));
  auto fresh = sink.latest;
  ASSERT_TRUE(await([&] { return bool(fresh.preparedGpu->acquire(true)); }));
  pixels = compositor->render(planFor(fresh.participantId), {fresh});
  EXPECT_EQ(pixels.sourceAdmissions.front().state, "ready");
  EXPECT_EQ(pixels.sourceAdmissions.front().actualEpoch, fresh.sourceEpoch);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().textureCreates, 0u);
  EXPECT_EQ(*original.pixels, originalBytes);
  receiver->disconnect(deviceId);
  sender->sync({}, nullptr, output.frameNumber * 16.667 + 1);
#else
  EXPECT_TRUE(false) << "NDI adapter/output gates unavailable; this is missing evidence";
#endif
}


namespace {
struct OwnedNetworkPublisher {
  PROCESS_INFORMATION process{};
  std::string logPath;
  ~OwnedNetworkPublisher() {
    if (process.hProcess) {
      if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, 0); WaitForSingleObject(process.hProcess, 2000);
      }
      CloseHandle(process.hProcess); CloseHandle(process.hThread);
    }
    if (!logPath.empty()) {
      std::ifstream log(logPath); std::string contents((std::istreambuf_iterator<char>(log)), {});
      std::fprintf(stderr, "[capture-test] publisher log: %s\n%s", logPath.c_str(), contents.substr(0, 4096).c_str());
    }
  }
  bool start(bool rtmp, int port) {
    const std::string endpoint = rtmp
        ? "rtmp://127.0.0.1:" + std::to_string(port) + "/live/held"
        : "srt://127.0.0.1:" + std::to_string(port) + "?mode=caller&latency=120000";
    std::string command = "C:\\ffmpeg\\bin\\ffmpeg.exe -hide_banner -loglevel error -nostdin -re "
        "-f lavfi -i color=c=0x285ab4:s=1920x1080:r=60 -f lavfi -i sine=frequency=997:sample_rate=48000 "
        "-t 10 -map 0:v -map 1:a -c:v h264_nvenc -preset p1 -tune ull -pix_fmt yuv420p "
        "-g 60 -c:a aac -ac 2 -f " + std::string(rtmp ? "flv " : "mpegts ") + endpoint;
    char temp[MAX_PATH]{}; GetTempPathA(MAX_PATH, temp);
    static std::atomic<uint64_t> serial{0};
    logPath = std::string(temp) + "cvp-held-publisher-" + std::to_string(GetCurrentProcessId()) +
        "-" + std::to_string(serial.fetch_add(1)) + (rtmp ? "-rtmp.log" : "-srt.log");
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE log = CreateFileA(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE input = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOA startup{}; startup.cb = sizeof(startup); startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = startup.hStdError = log; startup.hStdInput = input;
    const bool started = CreateProcessA(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                          nullptr, nullptr, &startup, &process) != FALSE;
    CloseHandle(log); CloseHandle(input); return started;
  }
};
void heldNetworkRecovery(bool rtmp) {
  PreparationFlags flags;
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "0");
  auto reference = createD3D11Compositor(); ASSERT_TRUE(reference);
  _putenv_s("COREVIDEO_CPU_SOURCE_PREPARATION", "1");
  auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  auto receiver = rtmp ? createRtmpIngestCaptureDevice(owner) : createSrtIngestCaptureDevice(owner);
  ASSERT_TRUE(receiver) << "Actual network ingest gate missing";
  const int port = 23000 + (GetCurrentProcessId() % 12000) + (rtmp ? 1 : 0);
  const std::string deviceId = rtmp ? "qa-held-rtmp" : "qa-held-srt";
  if (rtmp) {
    RtmpIngestSourceConfig config; config.id = config.deviceId = deviceId; config.name = "Owned held QA";
    config.url = "rtmp://127.0.0.1:" + std::to_string(port) + "/live/held";
    receiver->configureRtmpIngestSources({config});
  } else {
    SrtIngestSourceConfig config; config.id = config.deviceId = deviceId; config.name = "Owned held QA";
    config.host = "127.0.0.1"; config.port = port; receiver->configureSrtIngestSources({config});
  }
  receiver->connect(deviceId);
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  OwnedNetworkPublisher publisher; ASSERT_TRUE(publisher.start(rtmp, port));
  struct Video final : ICaptureVideoConsumer {
    VideoFrame latest; size_t published = 0;
    void publish(VideoFrame frame) override { ++published; latest = std::move(frame); }
    void end(const std::string&) override {}
  } sink;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (std::chrono::steady_clock::now() < deadline && !sink.latest.preparedGpu) {
    receiver->deliverVideo(sink, 100); std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(sink.latest.preparedGpu) << "Actual local publisher produced no prepared CPU descriptor";
  const auto finishDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (WaitForSingleObject(publisher.process.hProcess, 0) == WAIT_TIMEOUT &&
      std::chrono::steady_clock::now() < finishDeadline) {
    receiver->deliverVideo(sink, 150);
    if (sink.latest.preparedGpu) sink.latest.preparedGpu->acquire(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_EQ(WaitForSingleObject(publisher.process.hProcess, 0), DWORD(WAIT_OBJECT_0));
  DWORD exitCode = 1; GetExitCodeProcess(publisher.process.hProcess, &exitCode); ASSERT_EQ(exitCode, 0u);
  ASSERT_TRUE(await([&] { return receiver->enumerate().front().lastFrameAgeMs > 2000; }));
  receiver->deliverVideo(sink, 200);
  const auto held = sink.latest; ASSERT_TRUE(held.hasPixels()); ASSERT_TRUE(held.preparedGpu);
  const auto originalBytes = *held.pixels;
  auto cpuOnly = held; cpuOnly.preparedGpu.reset();
  const auto oldOutput = reference->render(planFor(held.participantId), {cpuOnly});
  EXPECT_NEAR(held.pixels->at(0), 180, 8);
  EXPECT_NEAR(held.pixels->at(1), 90, 8);
  EXPECT_NEAR(held.pixels->at(2), 40, 8);
  const auto before = receiver->enumerate().front(); EXPECT_FALSE(before.signalPresent);
  compositor.reset();
  auto replacement = createD3D11Compositor(); ASSERT_TRUE(replacement);
  ProgramFrame recovered;
  const bool ready = await([&] {
    receiver->deliverVideo(sink, 300);
    recovered = replacement->render(planFor(held.participantId), {sink.latest});
    return !recovered.sourceAdmissions.empty() && recovered.sourceAdmissions.front().state == "ready";
  });
  const auto stats = owner->stats();
  std::fprintf(stderr, "[capture-test] held recovery ready=%d tokenChanged=%d stopped=%d superseded=%d prepared=%llu refused=%llu failed=%llu active=%zu sources=%zu reason=%s\n",
      ready, sink.latest.preparedGpu != held.preparedGpu,
      sink.latest.preparedGpu && sink.latest.preparedGpu->demand && sink.latest.preparedGpu->demand->stopped.load(),
      sink.latest.preparedGpu && sink.latest.preparedGpu->superseded.load(),
      static_cast<unsigned long long>(stats.prepared), static_cast<unsigned long long>(stats.refused),
      static_cast<unsigned long long>(stats.failed), stats.active, stats.sources,
      recovered.sourceAdmissions.empty() ? "no-admission" : recovered.sourceAdmissions.front().reason.c_str());
  ASSERT_TRUE(ready) << "Stalled network held frame never refreshed for replacement production consumer";
  EXPECT_NE(sink.latest.preparedGpu, held.preparedGpu);
  EXPECT_EQ(sink.latest.pixels, held.pixels); EXPECT_EQ(sink.latest.frameId, held.frameId);
  EXPECT_EQ(sink.latest.sourceEpoch, held.sourceEpoch);
  EXPECT_EQ(sink.latest.captureTimestamp100ns, held.captureTimestamp100ns);
  EXPECT_EQ(recovered.preview.bgra, oldOutput.preview.bgra);
  const auto after = receiver->enumerate().front(); EXPECT_FALSE(after.signalPresent);
  EXPECT_EQ(after.decodedFrames, before.decodedFrames);
  EXPECT_EQ(after.decodedAudioSamples, before.decodedAudioSamples);
  EXPECT_EQ(replacement->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(replacement->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(replacement->sourceTexStats().textureCreates, 0u);
  OwnedNetworkPublisher freshPublisher; ASSERT_TRUE(freshPublisher.start(rtmp, port));
  const auto restartDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  bool freshReady = false;
  while (std::chrono::steady_clock::now() < restartDeadline && !freshReady) {
    receiver->deliverVideo(sink, 350);
    auto output = replacement->render(planFor(held.participantId), {sink.latest});
    freshReady = sink.latest.sourceEpoch > held.sourceEpoch && sink.latest.frameId > held.frameId &&
        !output.sourceAdmissions.empty() && output.sourceAdmissions.front().state == "ready" &&
        output.sourceAdmissions.front().actualEpoch == sink.latest.sourceEpoch;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(freshReady) << "Fresh decoder epoch was overwritten or never became ready";
  EXPECT_EQ(*held.pixels, originalBytes); // original CPU descriptor is immutable
  receiver->configureSrtIngestSources({}); receiver->configureRtmpIngestSources({});
  const auto published = sink.published;
  receiver->deliverVideo(sink, 400);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  receiver->deliverVideo(sink, 500);
  EXPECT_EQ(sink.published, published); EXPECT_TRUE(receiver->enumerate().empty());
}
}
TEST(CpuSourcePreparation, OptInActualRtmpHeldFrameRecoversWithoutFreshDecodeOrFalseLiveHealth) {
  const char* enabled = std::getenv("COREVIDEO_REQUIRE_NETWORK_TEST");
  if (!enabled || std::string(enabled) != "1") {
    std::fprintf(stderr, "[capture-test] SKIPPED actual RTMP held recovery; enable COREVIDEO_REQUIRE_NETWORK_TEST=1\n"); return;
  }
  heldNetworkRecovery(true);
}
TEST(CpuSourcePreparation, OptInActualSrtHeldFrameRecoversWithoutFreshDecodeOrFalseLiveHealth) {
  const char* enabled = std::getenv("COREVIDEO_REQUIRE_NETWORK_TEST");
  if (!enabled || std::string(enabled) != "1") {
    std::fprintf(stderr, "[capture-test] SKIPPED actual SRT held recovery; enable COREVIDEO_REQUIRE_NETWORK_TEST=1\n"); return;
  }
  heldNetworkRecovery(false);
}

TEST(CpuSourcePreparation, MediaDecoderWorkerPublishesPreparedPixelsWithoutChangingPlaybackOrCpuIdentity) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  auto bytes = std::make_shared<const std::vector<uint8_t>>(64 * 64 * 4, 255);
  corevideo::core::MediaTransports transports([bytes] { return std::make_unique<PreparedMediaDecoder>(bytes); }, owner);
  corevideo::core::MediaTransportDesired desired;
  desired.sourceId = "media:clip"; desired.assetId = "clip"; desired.path = "clip.mp4";
  desired.kind = "video"; desired.onPreview = true;
  auto changes = transports.apply({desired}, 0); ASSERT_EQ(changes.size(), 1u);
  std::optional<VideoFrame> frame;
  int64_t selectedAt100ns = 0;
  ASSERT_TRUE(await([&] {
    selectedAt100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
    frame = corevideo::core::MediaTransports::selectVideo(*changes[0].entry, selectedAt100ns);
    return frame.has_value();
  }));
  EXPECT_EQ(frame->pixels, bytes); EXPECT_EQ(frame->frameId, 17);
  EXPECT_EQ(frame->timestampMs, selectedAt100ns / 10000);
  {
    std::lock_guard<std::mutex> lock(changes[0].entry->mutex);
    EXPECT_EQ(changes[0].entry->video.hold().timestampMs, 1234);
  }
  ASSERT_TRUE(frame->preparedGpu);
  ASSERT_TRUE(await([&] { return bool(frame->preparedGpu->acquire(true)); }));
  auto result = compositor->render(planFor("media:clip"), {*frame});
  ASSERT_FALSE(result.preview.bgra.empty()); EXPECT_EQ(result.preview.bgra.front(), 255);
  EXPECT_EQ(result.sourceAdmissions.front().actualFrameId, 17);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(bytes->front(), 255);
  const auto oldToken = frame->preparedGpu;
  const auto oldEpoch = frame->sourceEpoch;
  const auto oldObservation = frame->captureTimestamp100ns;
  // Force the existing idle-retirement signal, then exercise the real decoder
  // owner's refresh while the clip remains cued with no new video identity.
  oldToken->demand->stopped.store(true);
  ASSERT_TRUE(await([&] {
    frame = corevideo::core::MediaTransports::selectVideo(*changes[0].entry, selectedAt100ns);
    return frame && frame->preparedGpu != oldToken;
  }));
  EXPECT_EQ(frame->pixels, bytes); EXPECT_EQ(frame->frameId, 17);
  EXPECT_EQ(frame->sourceEpoch, oldEpoch); EXPECT_EQ(frame->captureTimestamp100ns, oldObservation);
  ASSERT_TRUE(await([&] { return bool(frame->preparedGpu->acquire(true)); }));
  auto reopened = compositor->render(planFor("media:clip"), {*frame});
  EXPECT_EQ(reopened.sourceAdmissions.front().state, "ready");
  EXPECT_EQ(reopened.preview.bgra, result.preview.bgra);
}

TEST(I420SourcePreparation, InvalidDuplicateAndBoundedPendingOffersPreserveCpuFrames) {
  I420SourcePreparation disabled(false), owner(true);
  auto frame = sourceFrame("source", 1, 1);
  EXPECT_FALSE(disabled.offer("source", 1, 1, 1000, 64, 64, frame.i420));
  EXPECT_FALSE(owner.offer("source", 0, 1, 1000, 64, 64, frame.i420));
  EXPECT_FALSE(owner.offer("source", 1, -1, 1000, 64, 64, frame.i420));
  EXPECT_FALSE(owner.offer("source", 1, 1, 1000, 63, 64, frame.i420));
  auto shortCpu = std::make_shared<const std::vector<uint8_t>>(1, 128);
  EXPECT_FALSE(owner.offer("source", 1, 1, 1000, 64, 64, shortCpu));
  std::vector<std::shared_ptr<CpuSourceGpuView>> held;
  for (size_t id = 1; id <= I420SourcePreparation::kPendingPerSource; ++id) {
    auto token = owner.offer("source", 1, id, id * 1000, 64, 64, frame.i420);
    ASSERT_TRUE(token); held.push_back(token);
  }
  EXPECT_FALSE(owner.offer("source", 1, 1, 1000, 64, 64, frame.i420));
  EXPECT_FALSE(owner.offer("source", 1, 29, 29000, 32, 64, frame.i420));
  auto refused = owner.offer("source", 1, 29, 29000, 64, 64, frame.i420);
  ASSERT_TRUE(refused); EXPECT_TRUE(refused->demand->stopped.load());
  EXPECT_EQ(refused->demand->capacity.load(), CpuPreparationCapacity::PendingTokens);
  frame.frameId = 29; frame.captureTimestamp100ns = 29000; frame.preparedGpu = refused;
  ProgramSourceAdmissionPolicy admission;
  const auto unavailable = admission.select(frame, 1, [](const auto&) { return true; });
  EXPECT_EQ(unavailable.evidence.reason, "preparation-pending-token-capacity");
  EXPECT_EQ(unavailable.evidence.state, "unavailable");
  EXPECT_EQ(owner.stats().active, 0u); // no Program demand, no GPU allocation
  EXPECT_EQ(owner.stats().refused, 7u);
  EXPECT_EQ(frame.i420->front(), 128);
  held.clear();
  EXPECT_TRUE(owner.offer("source", 1, 29, 29000, 64, 64, frame.i420));
}

TEST(CpuSourcePreparation, ExpiredPendingEntriesBehindRetainedOldTokenDoNotKeepRefusingHeldCurrentFrame) {
  CpuSourcePreparation owner(true);
  auto frame = sourceFrame("source", 1, 1);
  std::vector<std::shared_ptr<CpuSourceGpuView>> tokens;
  for (size_t id = 1; id <= CpuSourcePreparation::kPendingPerSource; ++id) {
    auto token = owner.offer("source", 1, id, id * 1000, 64, 64, frame.i420);
    ASSERT_TRUE(token); tokens.push_back(std::move(token));
  }
  auto refused = owner.offer("source", 1, 29, 29000, 64, 64, frame.i420);
  ASSERT_TRUE(refused); ASSERT_EQ(refused->demand->capacity.load(), CpuPreparationCapacity::PendingTokens);
  const auto retainedOld = tokens.front();
  tokens.clear(); // only the first weak queue entry remains live; 27 have expired
  auto recovered = owner.offer("source", 1, 29, 29000, 64, 64, frame.i420);
  ASSERT_TRUE(recovered);
  EXPECT_FALSE(recovered->demand->stopped.load());
  EXPECT_EQ(recovered->demand->capacity.load(), CpuPreparationCapacity::None);
  EXPECT_EQ(recovered->frameId, 29); EXPECT_EQ(recovered->captureTimestamp100ns, 29000);
  EXPECT_EQ(recovered->sourceEpoch, 1u); EXPECT_EQ(recovered->cpu.lock(), frame.i420);
  EXPECT_FALSE(retainedOld->superseded.load()); EXPECT_FALSE(retainedOld->demand->stopped.load());
  EXPECT_EQ(owner.stats().active, 0u); // no production selection, no GPU allocation
}

TEST(CpuSourcePreparation, SourceCapacityRefusalCarriesIdentityWithoutRetainingCpuPixels) {
  CpuSourcePreparation owner(true);
  auto frame = sourceFrame("capacity", 1, 1);
  std::vector<std::shared_ptr<CpuSourceGpuView>> tokens;
  for (size_t i = 0; i < CpuSourcePreparation::kMaxSources; ++i) {
    auto token = owner.offer("source-" + std::to_string(i), 1, 1, 1000, 64, 64, frame.i420);
    ASSERT_TRUE(token); tokens.push_back(token);
  }
  frame.captureTimestamp100ns = 1000;
  frame.preparedGpu = owner.offer(frame.participantId, 1, 1, 1000, 64, 64, frame.i420, 77);
  ASSERT_TRUE(frame.preparedGpu);
  ProgramSourceAdmissionPolicy policy;
  const auto result = policy.select(frame, 1, [](const auto&) { return true; });
  EXPECT_EQ(result.evidence.reason, "preparation-source-capacity");
  EXPECT_EQ(result.evidence.requestedLifetime, 77u);
  EXPECT_EQ(result.evidence.requestedFrameId, 1);
  EXPECT_EQ(result.evidence.state, "unavailable");
  EXPECT_EQ(owner.stats().sources, CpuSourcePreparation::kMaxSources);
  EXPECT_EQ(owner.stats().active, 0u);
  const auto token = frame.preparedGpu;
  frame.i420.reset();
  EXPECT_TRUE(token->cpu.expired());
}

TEST(CpuSourcePreparation, ActiveCapacityReportsBlockAndRecoversWithoutChangingCpuSelection) {
  PreparationFlags flags;
  auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  CpuSourcePreparation owner(true);
  std::vector<VideoFrame> frames;
  for (size_t i = 0; i < CpuSourcePreparation::kMaxActive; ++i) {
    auto frame = sourceFrame("active-" + std::to_string(i), 1, 1);
    offer(owner, frame); frames.push_back(std::move(frame));
    ASSERT_TRUE(await([&] { return bool(frames.back().preparedGpu->acquire(true)); }));
  }
  auto extra = sourceFrame("extra", 1, 1, 180); offer(owner, extra);
  const auto token = extra.preparedGpu;
  const auto originalCpu = extra.i420;
  token->acquire(true);
  ASSERT_TRUE(await([&] { return token->demand->capacity.load() == CpuPreparationCapacity::ActiveGenerations; }));
  auto blocked = compositor->render(planFor("extra"), {extra});
  EXPECT_EQ(blocked.sourceAdmissions.front().reason, "preparation-active-generation-capacity");
  EXPECT_EQ(blocked.sourceAdmissions.front().state, "unavailable");
  EXPECT_EQ(owner.stats().active, CpuSourcePreparation::kMaxActive);
  frames.front().preparedGpu->demand->stopped.store(true);
  ASSERT_TRUE(await([&] { return bool(token->acquire(true)); }));
  auto recovered = compositor->render(planFor("extra"), {extra});
  EXPECT_EQ(recovered.sourceAdmissions.front().state, "ready");
  EXPECT_NEAR(recovered.preview.bgra.front(), 180, 1);
  EXPECT_EQ(token->demand->capacity.load(), CpuPreparationCapacity::None);
  EXPECT_EQ(extra.i420, originalCpu); EXPECT_EQ(extra.preparedGpu, token);
  EXPECT_EQ(extra.frameId, 1); EXPECT_EQ(extra.sourceEpoch, 1u);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().textureCreates, 0u);
  EXPECT_LE(owner.stats().active, CpuSourcePreparation::kMaxActive);
}

TEST(CpuSourcePreparation, ActualBgraResidencyRefusalReleasesPartialAllocationAndHeldFrameRecovers) {
  PreparationFlags flags;
  auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  const auto startingBytes = D3DVideoImage::residentBytes.load();
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  // Five real 4K three-slot pools consume about 475 MiB. The sixth must be
  // refused by the shared 512 MiB reservation, below the 16-generation limit.
  constexpr int width = 3840, height = 2160;
  auto cpu = std::make_shared<const std::vector<uint8_t>>(size_t(width) * height * 4, 180);
  std::vector<VideoFrame> frames;
  for (int i = 0; i < 5; ++i) {
    VideoFrame frame;
    frame.participantId = "residency-" + std::to_string(i); frame.sourceEpoch = 1;
    frame.frameId = 1; frame.captureTimestamp100ns = 1000;
    frame.width = frame.pixelWidth = width; frame.height = frame.pixelHeight = height;
    frame.pixelStride = width * 4; frame.pixels = cpu;
    frame.preparedGpu = owner->offerBgra(frame.participantId, 1, 1, 1000, width, height, width * 4, cpu);
    ASSERT_TRUE(frame.preparedGpu); frames.push_back(std::move(frame));
    ASSERT_TRUE(await([&] { return bool(frames.back().preparedGpu->acquire(true)); }));
  }
  const auto fullBytes = D3DVideoImage::residentBytes.load();
  EXPECT_EQ(fullBytes - startingBytes, size_t(5) * 3 * width * height * 4);
  CpuVideoArrival arrival("residency-extra", owner);
  auto extra = frames.front(); extra.participantId = "residency-extra"; extra.preparedGpu.reset();
  arrival.prepare(extra); const auto epoch = extra.sourceEpoch;
  const auto observation = extra.captureTimestamp100ns;
  extra.preparedGpu->acquire(true);
  ASSERT_TRUE(await([&] { return extra.preparedGpu->demand->stopped.load(); }));
  auto refused = compositor->render(planFor(extra.participantId), {extra});
  EXPECT_EQ(refused.sourceAdmissions.front().reason, "preparation-residency-capacity");
  EXPECT_EQ(refused.sourceAdmissions.front().state, "unavailable");
  EXPECT_EQ(owner->stats().failed, 0u);
  EXPECT_EQ(D3DVideoImage::residentBytes.load(), fullBytes); // partial slots released
  frames.front().preparedGpu->demand->stopped.store(true);
  ASSERT_TRUE(await([&] {
    arrival.refreshStopped(extra);
    return bool(extra.preparedGpu->acquire(true));
  }));
  auto recovered = compositor->render(planFor(extra.participantId), {extra});
  EXPECT_EQ(recovered.sourceAdmissions.front().state, "ready");
  EXPECT_EQ(extra.pixels, cpu); EXPECT_EQ(extra.sourceEpoch, epoch);
  EXPECT_EQ(extra.frameId, 1); EXPECT_EQ(extra.captureTimestamp100ns, observation);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().textureCreates, 0u);
  EXPECT_LE(D3DVideoImage::residentBytes.load(), 512u * 1024u * 1024u);
}

TEST(I420SourcePreparation, FailedResourceCreationIsUnavailableWithoutBlockingHealthySource) {
  PreparationFlags flags; auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  I420SourcePreparation owner(true, [](const std::string& id) {
    if (id == "bad") throw std::runtime_error("owned resource failure");
  });
  auto bad = sourceFrame("bad", 1, 1, 90); offer(owner, bad);
  bad.preparedGpu->acquire(true);
  ASSERT_TRUE(await([&] { return owner.stats().failed == 1; }));
  EXPECT_FALSE(bad.preparedGpu->acquire(false));
  auto fallback = compositor->render(planFor("bad"), {bad});
  ASSERT_FALSE(fallback.preview.bgra.empty());
  EXPECT_EQ(fallback.health, "degraded");
  ASSERT_EQ(fallback.sourceAdmissions.size(), 1u);
  EXPECT_EQ(fallback.sourceAdmissions.front().state, "unavailable");
  EXPECT_EQ(fallback.sourceAdmissions.front().reason, "preparation-failed");
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().textureCreates, 0u);
  auto good = sourceFrame("good", 1, 1, 180); offer(owner, good);
  ASSERT_TRUE(await([&] { return bool(good.preparedGpu->acquire(true)); }));
  auto ready = compositor->render(planFor("good"), {good});
  ASSERT_FALSE(ready.preview.bgra.empty());
  EXPECT_NEAR(ready.preview.bgra.front(), 180, 1);
  EXPECT_EQ(owner.stats().active, 1u);
  EXPECT_EQ(owner.stats().failed, 1u);
  // The failed build is attributable (owner report 2026-12-24: Program drew no
  // background and empty Tiles while the log said nothing).
  const auto failure = owner.stats().lastFailure;
  EXPECT_EQ(failure.sourceId, "bad");
  EXPECT_EQ(failure.step, "exception");
  EXPECT_EQ(failure.width, 64);
  EXPECT_FALSE(failure.bgra);
}

TEST(I420SourcePreparation, StrictProgramHoldsActualPixelsAcrossInlinePreviewAndRejectsReconnect) {
  PreparationFlags flags;
  auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  I420SourcePreparation owner(true);
  auto first = sourceFrame("source", 1, 1, 70);
  first.i420FullRange = false; first.i420Bt601 = true;
  offer(owner, first);
  ASSERT_TRUE(await([&] { return bool(first.preparedGpu->acquire(true)); }));
  const auto baseline = compositor->render(planFor("source"), {first});
  ASSERT_EQ(baseline.sourceAdmissions.size(), 1u);
  EXPECT_EQ(baseline.sourceAdmissions.front().state, "ready");
  auto next = sourceFrame("source", 1, 2, 180);
  const auto originalCpu = next.i420;
  (void)compositor->renderPreview(planFor("source"), {next});
  const auto before = compositor->sourceTexStats();
  const auto held = compositor->render(planFor("source"), {next});
  const auto after = compositor->sourceTexStats();
  EXPECT_EQ(held.preview.bgra, baseline.preview.bgra);
  ASSERT_EQ(held.sourceAdmissions.size(), 1u);
  EXPECT_EQ(held.sourceAdmissions.front().state, "held");
  EXPECT_EQ(held.sourceAdmissions.front().actualFrameId, 1);
  EXPECT_EQ(held.sourceAdmissions.front().requestedFrameId, 2);
  EXPECT_EQ(held.health, "degraded");
  EXPECT_EQ(after.cachedUploads, before.cachedUploads);
  EXPECT_EQ(after.scratchUploads, before.scratchUploads);
  EXPECT_EQ(after.textureCreates, before.textureCreates);
  EXPECT_EQ(next.i420, originalCpu);
  auto reconnect = sourceFrame("source", 2, 1, 210);
  const auto missing = compositor->render(planFor("source"), {reconnect});
  ASSERT_EQ(missing.sourceAdmissions.size(), 1u);
  EXPECT_EQ(missing.sourceAdmissions.front().state, "unavailable");
  EXPECT_EQ(missing.sourceAdmissions.front().actualFrameId, -1);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, after.cachedUploads);
  offer(owner, reconnect);
  ASSERT_TRUE(await([&] { return bool(reconnect.preparedGpu->acquire(true)); }));
  const auto recovered = compositor->render(planFor("source"), {reconnect});
  ASSERT_EQ(recovered.sourceAdmissions.size(), 1u);
  EXPECT_EQ(recovered.sourceAdmissions.front().state, "ready");
  EXPECT_EQ(recovered.sourceAdmissions.front().actualEpoch, 2u);
  EXPECT_EQ(recovered.sourceAdmissions.front().actualFrameId, 1);
  ASSERT_FALSE(recovered.preview.bgra.empty());
  EXPECT_NEAR(recovered.preview.bgra.front(), 210, 1);
}

static void checkCompositionDeadline(bool deferred, bool completesBeforeComposition, bool stopped, bool completesAfterTick = false) {
  PreparationFlags flags;
  _putenv_s("COREVIDEO_ISOLATE_MONITORS", "1");
  const char* raw = std::getenv("COREVIDEO_PREPARE_PROGRAM_WITHIN_BUDGET");
  struct Restore {
    std::string value;
    ~Restore() { _putenv_s("COREVIDEO_PREPARE_PROGRAM_WITHIN_BUDGET", value.c_str()); }
  } restore{raw ? raw : ""};
  _putenv_s("COREVIDEO_PREPARE_PROGRAM_WITHIN_BUDGET", deferred ? "1" : "0");
  std::promise<void> entered, release;
  auto resume = release.get_future().share();
  auto enteredFuture = entered.get_future();
  std::atomic<bool> hold{false};
  auto owner = std::make_shared<CpuSourcePreparation>(true, std::function<void(const std::string&)>{},
      [&](const std::string&) { if (hold.load()) { entered.set_value(); (void)resume.wait_for(std::chrono::seconds(1)); } });
  struct Release {
    std::promise<void>& promise; bool released = false;
    void now() { if (!released) { released = true; promise.set_value(); } }
    ~Release() { now(); }
  } unblock{release};
  auto compositor = createD3D11Compositor(true); ASSERT_TRUE(compositor);
  auto initial = sourceFrame("capture:deadline", 7, 1, 40); initial.i420FullRange = false;
  offer(*owner, initial); ASSERT_TRUE(await([&] { return bool(initial.preparedGpu->acquire(true)); }));
  auto plan = planFor(initial.participantId); plan.renderPlanId = "selected-take";
  plan.skipCpuReadback = true; plan.fullProgramReadback = true;
  // Warm the exact render/export geometry, then replace only the startup pool.
  // No frame enters the empty three-frame pool. The measured pool is two and
  // its immutable deadline is asserted below, so no extra latency can pass.
  compositor->configureProgramBuffer(2); compositor->prepareProgramBuffer(64, 64);
  (void)compositor->render(plan, {initial});
  compositor->configureProgramBuffer(3); compositor->prepareProgramBuffer(64, 64);
  compositor->configureProgramBuffer(2); compositor->prepareProgramBuffer(64, 64);
  hold.store(true);
  auto frame = sourceFrame("capture:deadline", 7, 2, 90); frame.i420FullRange = false;
  offer(*owner, frame); (void)frame.preparedGpu->acquire(true);
  ASSERT_TRUE(enteredFuture.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
  const auto anchor = std::chrono::steady_clock::now();
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  std::jthread laterCompletion;
  if (completesAfterTick) laterCompletion = std::jthread([&] {
    std::this_thread::sleep_until(anchor + std::chrono::milliseconds(18));
    unblock.now();
  });
  compositor->setProgramProductionTiming(0, anchorNs);
  (void)compositor->render(plan, {frame}); // exact chosen image is still preparing
  if (completesBeforeComposition) {
    unblock.now();
    ASSERT_TRUE(await([&] { return bool(frame.preparedGpu->acquire(false)); }));
  }
  if (stopped) frame.preparedGpu->demand->stopped.store(true);
  ASSERT_LT(std::chrono::steady_clock::now() - anchor, std::chrono::milliseconds(16));
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  ASSERT_TRUE(timer != nullptr);
  struct CloseTimer { HANDLE value; ~CloseTimer() { CloseHandle(value); } } timerLease{timer};
  LARGE_INTEGER due;
  const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor + std::chrono::nanoseconds(16'666'667) - std::chrono::steady_clock::now()).count();
  due.QuadPart = -(std::max)(int64_t(1), (remaining + 99) / 100);
  ASSERT_TRUE(SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE));
  ASSERT_EQ(WaitForSingleObject(timer, 50), WAIT_OBJECT_0);
  compositor->setProgramProductionTiming(1, anchorNs);
  auto later = plan; later.renderPlanId = "later-take";
  const auto composed = compositor->render(later, {frame});
  std::fprintf(stderr, "[composition-deadline-test] elapsed_us=%lld produced=%lld health=%s admissions=%zu submitted=%llu prepared=%llu\n",
      static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - anchor).count()),
      static_cast<long long>(composed.frameNumber), composed.health.c_str(), composed.sourceAdmissions.size(),
      static_cast<unsigned long long>(compositor->programBufferDiagnostics().produced),
      static_cast<unsigned long long>(compositor->programBufferDiagnostics().prepared));
  for (const auto& fact : composed.sourceAdmissions)
    std::fprintf(stderr, "[composition-deadline-test] source=%s state=%s reason=%s wanted=%lld actual=%lld\n",
        fact.sourceId.c_str(), fact.state.c_str(), fact.reason.c_str(),
        static_cast<long long>(fact.requestedFrameId), static_cast<long long>(fact.actualFrameId));
  ProgramFrame delivered;
  ASSERT_TRUE(compositor->takeDeliveredProgramFrame(delivered, 100));
  ASSERT_EQ(delivered.sourceAdmissions.size(), 1u);
  const bool exact = deferred && (completesBeforeComposition || completesAfterTick) && !stopped;
  EXPECT_EQ(delivered.sourceAdmissions.front().state, exact ? "ready" : stopped ? "unavailable" : "held");
  EXPECT_EQ(delivered.sourceAdmissions.front().requestedFrameId, 2);
  EXPECT_EQ(delivered.sourceAdmissions.front().actualFrameId, exact ? 2 : stopped ? -1 : 1);
  EXPECT_EQ(delivered.sourceAdmissions.front().actualEpoch, stopped ? 0u : 7u);
  EXPECT_EQ(delivered.renderPlanId, "selected-take");
  // An extra upstream frame must not silently become a third frame of latency.
  EXPECT_EQ(delivered.timelineTimestamp100ns, (anchorNs + 33'333'334) / 100);
  ASSERT_TRUE(delivered.programNv12Shared && delivered.programNv12Shared->size() >= 64u * 64u);
  if (!stopped) EXPECT_NEAR(delivered.programNv12Shared->at(32 * 64 + 32), exact ? 90 : 40, 3);
  EXPECT_EQ(compositor->programBufferDiagnostics().capacity, 5);
  EXPECT_EQ(compositor->programBufferDiagnostics().underruns, 0u);
}

TEST(PreparedProgramComposition, SelectedImageCompletesWithinOriginalTwoFrameDeadlineWithoutSubstitution) {
  checkCompositionDeadline(true, true, false);
}
TEST(PreparedProgramComposition, CompletionAfterTheNextTickUsesRemainingBudgetWithoutMovingOutputDeadline) {
  checkCompositionDeadline(true, false, false, true);
}
TEST(PreparedProgramComposition, LegacyControlCommitsOlderPixelsDespiteCompletionBeforeOutputDeadline) {
  checkCompositionDeadline(false, true, false);
}
TEST(PreparedProgramComposition, IncompletePreparationRemainsAHeldSourceFailure) {
  checkCompositionDeadline(true, false, false);
}
TEST(PreparedProgramComposition, StoppedProducerCannotPublishAStalePreparedImage) {
  checkCompositionDeadline(true, true, true);
}
namespace {
// skippedSecond (#1669 re-check): frame 2 never comes but frame 3 has arrived (and is
// prepared) before slot 1 composes: the card dropped frame 2, so Program shows frame 3.
void checkClockedCaptureDeadline(bool publishSecond, bool readyDirect = false, bool skippedSecond = false) {
  PreparationFlags flags;
  _putenv_s("COREVIDEO_ISOLATE_MONITORS", "1");
  auto owner = std::make_shared<CpuSourcePreparation>(true);
  auto compositor = createD3D11Compositor(true); ASSERT_TRUE(compositor);
  auto window = std::make_shared<CapturePresentationWindow>(); window->configure(60, 1);
  auto publication = std::make_shared<ReadyCapturePublication>();
  auto first = sourceFrame("capture:clocked", 7, 1, 40); first.i420FullRange = false;
  offer(*owner, first); ASSERT_TRUE(await([&] { return bool(first.preparedGpu->acquire(true)); }));
  if (readyDirect) {
    first.gpuPixels = first.preparedGpu->acquire(false);
    publication->publish(first); first.readyCapture = publication;
  } else { window->publish(first); first.capturePresentation = window; }
  auto plan = planFor(first.participantId); plan.skipCpuReadback = true; plan.fullProgramReadback = true;
  compositor->configureProgramBuffer(2); compositor->prepareProgramBuffer(64, 64);
  (void)compositor->render(plan, {first});
  compositor->configureProgramBuffer(3); compositor->prepareProgramBuffer(64, 64);
  compositor->configureProgramBuffer(2); compositor->prepareProgramBuffer(64, 64);
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  ASSERT_TRUE(timer != nullptr);
  struct Close { HANDLE value; ~Close() { CloseHandle(value); } } close{timer};
  const auto anchor = std::chrono::steady_clock::now();
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  const auto waitSlot = [&](int64_t slot) {
    LARGE_INTEGER due;
    const auto ns = anchorNs + (slot * 1'000'000'000 + 59) / 60 -
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    due.QuadPart = -(std::max)(int64_t(1), (ns + 99) / 100);
    return SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) && WaitForSingleObject(timer, 100) == WAIT_OBJECT_0;
  };
  compositor->setProgramProductionTiming(0, anchorNs); (void)compositor->render(plan, {first});
  ASSERT_TRUE(waitSlot(1));
  compositor->setProgramProductionTiming(1, anchorNs); (void)compositor->render(plan, {first});
  auto second = sourceFrame("capture:clocked", 7, 2, 90); second.i420FullRange = false;
  if (publishSecond) {
    offer(*owner, second); window->publish(second);
    ASSERT_TRUE(await([&] { return bool(second.preparedGpu->acquire(false)); }));
    if (readyDirect) { second.gpuPixels = second.preparedGpu->acquire(false); publication->publish(second); }
  }
  auto third = sourceFrame("capture:clocked", 7, 3, 150); third.i420FullRange = false;
  // A missing frame 2 with nothing newer is a late arrival (a counted hold). Frame
  // 3 is published only after slot 1 composes, unless the case is a skipped id.
  const bool thirdEarly = publishSecond || skippedSecond;
  if (thirdEarly) {
    offer(*owner, third); window->publish(third);
    if (skippedSecond) ASSERT_TRUE(await([&] { return bool(third.preparedGpu->acquire(false)); }));
  }
  third.capturePresentation = window;
  ASSERT_TRUE(waitSlot(2));
  compositor->setProgramProductionTiming(2, anchorNs); (void)compositor->render(plan, {third});
  if (!thirdEarly) { offer(*owner, third); window->publish(third); }
  ProgramFrame delivered;
  ASSERT_TRUE(compositor->takeDeliveredProgramFrame(delivered, 100));
  ASSERT_TRUE(compositor->takeDeliveredProgramFrame(delivered, 100));
  ASSERT_EQ(delivered.sourceAdmissions.size(), 1u);
  // #1669: a late clocked capture is presented as a counted hold of the arrival
  // before it (frame 1), never an empty layer; the evidence names the late frame.
  // A skipped one (frame 3 already here) presents frame 3, a real picture.
  const bool held = !publishSecond && !skippedSecond;
  EXPECT_EQ(delivered.sourceAdmissions[0].state, held ? "held" : "ready");
  if (held) EXPECT_EQ(delivered.sourceAdmissions[0].reason, "capture-arrival-late");
  EXPECT_EQ(delivered.sourceAdmissions[0].requestedFrameId, skippedSecond ? 3 : 2);
  EXPECT_EQ(delivered.sourceAdmissions[0].actualFrameId, publishSecond ? 2 : skippedSecond ? 3 : 1);
  if (held) EXPECT_EQ(delivered.health, "degraded");
  EXPECT_EQ(delivered.timelineTimestamp100ns, (anchorNs + 50'000'000) / 100);
  ASSERT_TRUE(delivered.programNv12Shared && delivered.programNv12Shared->size() >= 64u * 64u);
  if (publishSecond) EXPECT_NEAR(delivered.programNv12Shared->at(32 * 64 + 32), 90, 3);
  else if (skippedSecond) EXPECT_NEAR(delivered.programNv12Shared->at(32 * 64 + 32), 150, 3);  // frame 3
  else EXPECT_NEAR(delivered.programNv12Shared->at(32 * 64 + 32), 40, 3);  // frame 1's picture
  EXPECT_EQ(compositor->programBufferDiagnostics().capacity, 5);
  EXPECT_EQ(compositor->programBufferDiagnostics().activeFrames, 2);
}
}
TEST(PreparedProgramComposition, ClockedCaptureResolvesLatePictureAtOriginalDeadlineWithActualPixels) {
  checkClockedCaptureDeadline(true);
}
TEST(PreparedProgramComposition, MissingClockedCaptureStillDeliversProgramAtOriginalDeadlineAsACountedHold) {
  checkClockedCaptureDeadline(false);
}
TEST(PreparedProgramComposition, SkippedClockedCaptureIdPresentsTheNextArrivalNotAHold) {
  checkClockedCaptureDeadline(false, false, true);
}
TEST(PreparedProgramComposition, DirectGpuCaptureSelectsNewlyCompletedPixelsAtCompositionWithinOriginalDeadline) {
  checkClockedCaptureDeadline(true, true);
}
#endif
