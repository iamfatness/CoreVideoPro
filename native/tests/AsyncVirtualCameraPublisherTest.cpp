#include "modules/AsyncVirtualCameraPublisher.h"
#include "modules/GpuWebcamFramer.h"
#include "FramerRenders.h"
#include <gtest/gtest.h>
#include <atomic>
#include <cstdio>
#include <chrono>
#include <future>
using namespace corevideo::modules;
using namespace std::chrono_literals;
namespace {
// The Mac virtual-camera build (COREVIDEO_WITH_MAC_VIRTUALCAM) has a real factory too.
#if !COREVIDEO_WITH_VIRTUALCAM && !COREVIDEO_WITH_MAC_VIRTUALCAM
TEST(AsyncVirtualCameraPublisher, DisabledCameraFactoryReportsFramerIntentAsUnavailable) {
  auto camera=createVirtualCameraPublisher();
  EXPECT_FALSE(camera->status().framerEnabled);
  camera->setFramerEnabled(true);
  EXPECT_TRUE(camera->status().framerEnabled);
  EXPECT_EQ(camera->status().framerState,"unavailable");
  EXPECT_FALSE(camera->status().framerWarning.empty());
  camera->setFramerEnabled(false);
  EXPECT_FALSE(camera->status().framerEnabled);
  EXPECT_EQ(camera->status().framerState,"off");
  EXPECT_TRUE(camera->status().framerWarning.empty());
}
#endif
struct SlowCamera : IVirtualCameraPublisher {
  std::promise<void> entered, release;
  std::shared_future<void> gate = release.get_future().share();
  std::atomic<int> stopped{0};
  VirtualCameraStatus current;
  bool start(int, int, int) override { entered.set_value(); gate.wait(); current.enabled=true; current.state="live"; return true; }
  void stop() override { ++stopped; current.enabled=false; current.state="off"; }
  void publish(const ProgramFrame&) override {}
  VirtualCameraStatus status() const override { return current; }
};
TEST(AsyncVirtualCameraPublisher, SlowStartDoesNotBlockCommandsAndLateCompletionCannotUndoStop) {
  auto inner = std::make_unique<SlowCamera>(); auto* backend = inner.get();
  auto entered = backend->entered.get_future();
  AsyncVirtualCameraPublisher camera(std::move(inner));
  auto command = std::async(std::launch::async, [&] { return camera.start(1920,1080,60); });
  const bool enteredStart = entered.wait_for(2s) == std::future_status::ready;
  const bool commandReturned = command.wait_for(2s) == std::future_status::ready;
  auto stop = std::async(std::launch::async, [&] { camera.stop(); return camera.status(); });
  const bool stopReturned = stop.wait_for(2s) == std::future_status::ready;
  VirtualCameraStatus pending;
  if (stopReturned) pending = stop.get();
  backend->release.set_value(); // release even on regression so cleanup finishes
  EXPECT_TRUE(enteredStart); EXPECT_TRUE(commandReturned); EXPECT_TRUE(stopReturned);
  EXPECT_FALSE(pending.enabled); EXPECT_EQ(pending.state, "stopping");
  const auto deadline = std::chrono::steady_clock::now()+2s;
  while (camera.status().state != "off" && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  EXPECT_EQ(camera.status().state, "off"); EXPECT_FALSE(camera.status().enabled);
  EXPECT_TRUE(backend->stopped.load() >= 2);
}
struct FailedCamera : IVirtualCameraPublisher {
  bool start(int,int,int) override { return false; }
  void stop() override {}
  void publish(const ProgramFrame&) override {}
  VirtualCameraStatus status() const override { VirtualCameraStatus s; s.state="failed"; s.warning="OS rejected camera"; return s; }
};
struct RepairableCamera : IVirtualCameraPublisher {
  std::atomic<int> attempts{0};
  std::atomic<bool> repaired{false};
  std::atomic<int> rearms{0};
  void rearmRetryBudget() override { ++rearms; }
  VirtualCameraStatus current;
  bool start(int,int,int) override {
    ++attempts;
    current.enabled = repaired.load();
    current.state = current.enabled ? "live" : "failed";
    current.warning = current.enabled ? "" : "CAMERA_USER_REGISTRATION_CONFLICT: test ownership mismatch";
    return current.enabled;
  }
  void stop() override { current.enabled=false; current.state="off"; }
  void publish(const ProgramFrame&) override { if(current.enabled) ++current.framesPublished; }
  VirtualCameraStatus status() const override { return current; }
};
TEST(AsyncVirtualCameraPublisher, RegistrationRepairRecoversWithoutToggleOrRestart) {
  auto inner=std::make_unique<RepairableCamera>(); auto* backend=inner.get();
  AsyncVirtualCameraPublisher camera(std::move(inner));
  camera.start(1920,1080,60);
  auto deadline=std::chrono::steady_clock::now()+2s;
  while(camera.status().state!="failed" && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  ASSERT_EQ(camera.status().state,"failed");
  // High-rate media must not cause a registration attempt for every frame.
  ProgramFrame frame;
  auto until=std::chrono::steady_clock::now()+200ms;
  while(std::chrono::steady_clock::now()<until) { camera.publish(frame); std::this_thread::sleep_for(1ms); }
  EXPECT_EQ(backend->attempts.load(),1);
  backend->repaired=true;
  // No new media/control wake is required: the owned worker wakes for recovery.
  deadline=std::chrono::steady_clock::now()+2s;
  while(camera.status().state!="live" && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  ASSERT_EQ(camera.status().state,"live");
  EXPECT_TRUE(camera.status().warning.empty());
  EXPECT_EQ(backend->attempts.load(),2);
  camera.publish(frame);
  deadline=std::chrono::steady_clock::now()+2s;
  while(!camera.status().framesPublished && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  EXPECT_GT(camera.status().framesPublished,0u);
}
// The macOS sink helper has a bounded retry budget. Only the operator turning
// the camera on renews it; the worker's own 1 s retry must not, or a helper
// that keeps failing would never be given up on.
TEST(AsyncVirtualCameraPublisher, OnlyAnOperatorEnableRearmsTheBackendsRetryBudget) {
  auto inner=std::make_unique<RepairableCamera>(); auto* backend=inner.get();
  AsyncVirtualCameraPublisher camera(std::move(inner));
  camera.start(1920,1080,60);
  auto deadline=std::chrono::steady_clock::now()+4s;
  while(backend->attempts.load()<3 && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(5ms);
  ASSERT_GE(backend->attempts.load(),3) << "the 1 s retry ran";
  EXPECT_EQ(backend->rearms.load(),1) << "retries are not operator enables";
  camera.stop();
  deadline=std::chrono::steady_clock::now()+2s;
  while(camera.status().state!="off" && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  camera.start(1920,1080,60);
  deadline=std::chrono::steady_clock::now()+2s;
  while(backend->rearms.load()<2 && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  EXPECT_EQ(backend->rearms.load(),2);
}

TEST(AsyncVirtualCameraPublisher, StopCancelsPendingRegistrationRetry) {
  auto inner=std::make_unique<RepairableCamera>(); auto* backend=inner.get();
  AsyncVirtualCameraPublisher camera(std::move(inner)); camera.start(1920,1080,60);
  auto deadline=std::chrono::steady_clock::now()+2s;
  while(camera.status().state!="failed" && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  ASSERT_EQ(camera.status().state,"failed");
  camera.stop(); backend->repaired=true;
  deadline=std::chrono::steady_clock::now()+2s;
  while(camera.status().state!="off" && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  ASSERT_EQ(camera.status().state,"off");
  std::this_thread::sleep_for(1100ms);
  EXPECT_EQ(backend->attempts.load(),1);
  EXPECT_FALSE(camera.status().enabled);
}
struct CaptureCamera : IVirtualCameraPublisher {
  std::mutex captureMutex;
  std::condition_variable changed;
  std::shared_ptr<const std::vector<uint8_t>> last;
  int64_t sequence=0, deliveredAt=0;
  int lastWidth=0, lastHeight=0;
  VirtualCameraStatus current;
  bool start(int,int,int) override { current.enabled=true; current.state="live"; return true; }
  void stop() override { current.enabled=false; current.state="off"; }
  void publish(const ProgramFrame&) override {}
  void publishNv12IdentifiedOnWorker(std::shared_ptr<const std::vector<uint8_t>> bytes,
      int w,int h,int64_t seq,int64_t at) override {
    std::lock_guard<std::mutex> lock(captureMutex);
    last=std::move(bytes); sequence=seq; deliveredAt=at; lastWidth=w; lastHeight=h;
    ++current.framesPublished; changed.notify_all();
  }
  VirtualCameraStatus status() const override { return current; }
  bool await(int64_t expected) {
    std::unique_lock<std::mutex> lock(captureMutex);
    return changed.wait_for(lock,2s,[&]{ return sequence==expected; });
  }
};
TEST(AsyncVirtualCameraPublisher, FramerForkPreservesSourceAttributionAndOffIdentity) {
  auto inner=std::make_unique<CaptureCamera>(); auto* backend=inner.get();
  AsyncVirtualCameraPublisher camera(std::move(inner));
  camera.setFramerEnabled(true); camera.start(1920,1080,60);
  auto clean=std::make_shared<const std::vector<uint8_t>>(1920*1080*3/2,100);
  camera.publishNv12Identified(clean,1920,1080,401,9001);
  ASSERT_TRUE(backend->await(401));
  // #1403: preparation decodes the stage PNG and compiles shaders off the publish thread. On the
  // paravirtual Metal device of a shared macOS runner that alone can outlast 2 s (main-red 2026-12-11,
  // still "waiting"). The wait is bounded and polls state; nothing it accepts changes.
  const auto readyDeadline=std::chrono::steady_clock::now()+30s;
  while (camera.status().framerState != "active" && camera.status().framerState != "unavailable"
         && std::chrono::steady_clock::now()<readyDeadline) {
    std::this_thread::sleep_for(2ms);
    camera.publishNv12Identified(clean,1920,1080,401,9001);
  }
  EXPECT_NE(camera.status().framerState,"waiting");
  std::shared_ptr<const std::vector<uint8_t>> decorated;
  { std::lock_guard<std::mutex> lock(backend->captureMutex);
    decorated=backend->last;
    EXPECT_EQ(backend->deliveredAt,9001);
  }
#if defined(COREVIDEO_FRAMER_RENDERS)
  EXPECT_NE(decorated.get(),clean.get());
  EXPECT_EQ(decorated->at(950*1920+960),58);
#else
  EXPECT_EQ(decorated.get(),clean.get());
#endif
  EXPECT_EQ(clean->at(950*1920+960),100);
  camera.setFramerEnabled(false);
  camera.publishNv12Identified(clean,1920,1080,402,9002);
  ASSERT_TRUE(backend->await(402));
  { std::lock_guard<std::mutex> lock(backend->captureMutex);
    EXPECT_EQ(backend->last.get(),clean.get());
    EXPECT_EQ(backend->deliveredAt,9002);
  }
  EXPECT_FALSE(camera.status().framerEnabled);
  EXPECT_EQ(camera.status().framerState,"off");
  // A retained decorated image must remain immutable after another publication.
#if defined(COREVIDEO_FRAMER_RENDERS)
  constexpr int expectedTint=58;
#else
  constexpr int expectedTint=100;
#endif
  EXPECT_EQ(decorated->at(950*1920+960),expectedTint);
}
TEST(AsyncVirtualCameraPublisher, FramerFallbackKeepsFixedCameraSizeAndIdentity) {
  auto inner=std::make_unique<CaptureCamera>(); auto* backend=inner.get();
  AsyncVirtualCameraPublisher camera(std::move(inner));
  camera.setFramerEnabled(true); camera.start(1920,1080,60);
  auto primer=std::make_shared<const std::vector<uint8_t>>(1920*1080*3/2,100);
  const auto readyDeadline=std::chrono::steady_clock::now()+2s;
  do {
    camera.publishNv12Identified(primer,1920,1080,400,9000);
    std::this_thread::sleep_for(2ms);
  } while (camera.status().framerState != "active" && camera.status().framerState != "unavailable"
           && std::chrono::steady_clock::now()<readyDeadline);
  EXPECT_NE(camera.status().framerState,"waiting");
  ProgramFrame frame;
  frame.frameNumber=403; frame.deliveredAt100ns=9003;
  frame.preview.width=8; frame.preview.height=8; frame.preview.bgra.assign(8*8*4,100);
  camera.publish(frame);
  ASSERT_TRUE(backend->await(403));
  { std::lock_guard<std::mutex> lock(backend->captureMutex);
    EXPECT_EQ(backend->lastWidth,1920); EXPECT_EQ(backend->lastHeight,1080);
    EXPECT_EQ(backend->last->size(),1920u*1080*3/2);
    EXPECT_EQ(backend->deliveredAt,9003);
  }
}
// Trial output watermark (Task 7 fix round 2): a framer tick with no NV12 falls
// back to the CPU thumbnail. On a trial that is the marked outputPreview, never
// the clean `preview` (the Studio thumbnail), so the camera (and Zoom) carries
// the mark; licensed it is `preview`, exactly as before.
TEST(AsyncVirtualCameraPublisher, FramerThumbnailFallbackCarriesTheTrialMark) {
  auto inner=std::make_unique<CaptureCamera>(); auto* backend=inner.get();
  AsyncVirtualCameraPublisher camera(std::move(inner));
  camera.setFramerEnabled(true); camera.start(1920,1080,60);
  auto primer=std::make_shared<const std::vector<uint8_t>>(1920*1080*3/2,100);
  const auto readyDeadline=std::chrono::steady_clock::now()+30s;
  do {
    camera.publishNv12Identified(primer,1920,1080,500,9500);
    std::this_thread::sleep_for(2ms);
  } while (camera.status().framerState != "active" && camera.status().framerState != "unavailable"
           && std::chrono::steady_clock::now()<readyDeadline);
  EXPECT_NE(camera.status().framerState,"waiting");
  // One picture through the framer fallback: the published bytes, copied.
  int64_t sequence=600;
  const auto publish=[&](uint8_t previewValue, int outputPreviewValue) {
    ProgramFrame frame;
    frame.frameNumber=++sequence; frame.deliveredAt100ns=9000+sequence;
    frame.preview.width=8; frame.preview.height=8; frame.preview.bgra.assign(8*8*4,previewValue);
    if (outputPreviewValue >= 0) {
      frame.outputPreview.width=8; frame.outputPreview.height=8;
      frame.outputPreview.bgra.assign(8*8*4,static_cast<uint8_t>(outputPreviewValue));
    }
    camera.publish(frame);
    EXPECT_TRUE(backend->await(sequence));
    std::lock_guard<std::mutex> lock(backend->captureMutex);
    return backend->last ? *backend->last : std::vector<uint8_t>{};
  };
  const auto licensed=publish(60,-1);          // licensed: clean preview only
  const auto licensedAgain=publish(60,-1);
  const auto cleanAsMark=publish(200,-1);      // what the marked picture alone produces
  const auto trial=publish(60,200);            // trial: clean preview + marked outputPreview
  ASSERT_EQ(licensed.size(),1920u*1080*3/2);
  EXPECT_TRUE(licensed==licensedAgain);         // licensed is the clean preview, deterministic
  EXPECT_TRUE(trial==cleanAsMark);              // the trial frame published the marked thumbnail
  EXPECT_FALSE(trial==licensed);                // not the clean one
}
struct QueuedCamera : IVirtualCameraPublisher {
  std::promise<void> entered, release;
  std::shared_future<void> gate = release.get_future().share();
  std::atomic<int> sharedCalls{0}, workerCalls{0}, lastPixel{0};
  std::atomic<int64_t> lastProgramSequence{0};
  VirtualCameraStatus current;
  bool start(int,int,int) override { current.enabled = true; current.state = "live"; return true; }
  void stop() override { current.enabled = false; }
  void publish(const ProgramFrame&) override {}
  void publishNv12Shared(std::shared_ptr<const std::vector<uint8_t>>, int, int) override { ++sharedCalls; }
  void publishNv12OnWorker(std::shared_ptr<const std::vector<uint8_t>> bytes, int, int) override {
    if (++workerCalls == 1) { entered.set_value(); gate.wait(); }
    lastPixel.store(bytes->front());
    ++current.framesPublished;
  }
  void publishNv12IdentifiedOnWorker(std::shared_ptr<const std::vector<uint8_t>> bytes,
      int w, int h, int64_t sequence, int64_t) override {
    publishNv12OnWorker(std::move(bytes), w, h);
    lastProgramSequence.store(sequence);
  }
  VirtualCameraStatus status() const override { return current; }
};
TEST(AsyncVirtualCameraPublisher, OneLatestSlotCountsReplacementAndUsesDirectWorkerPublication) {
  auto inner = std::make_unique<QueuedCamera>();
  auto* backend = inner.get();
  auto entered = backend->entered.get_future();
  AsyncVirtualCameraPublisher camera(std::move(inner));
  camera.start(2, 2, 60);
  camera.publishNv12Identified(std::make_shared<const std::vector<uint8_t>>(6, 1), 2, 2, 101, 1000);
  const bool blocked = entered.wait_for(2s) == std::future_status::ready;
  if (!blocked) backend->release.set_value();
  ASSERT_TRUE(blocked);
  for (int i = 2; i <= 30; ++i)
    camera.publishNv12Identified(std::make_shared<const std::vector<uint8_t>>(6, static_cast<uint8_t>(i)), 2, 2, 100 + i, 1000 + i);
  const auto pending = camera.status();
  EXPECT_EQ(pending.framesAccepted, 30u);
  EXPECT_EQ(pending.pendingFramesReplaced, 28u);
  backend->release.set_value();
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (camera.status().framesPublished != 2 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(1ms);
  EXPECT_EQ(camera.status().framesPublished, 2u);
  EXPECT_EQ(backend->lastPixel.load(), 30);
  EXPECT_EQ(backend->lastProgramSequence.load(), 130);
  EXPECT_EQ(backend->sharedCalls.load(), 0);
  EXPECT_EQ(camera.status().publicationExceptions, 0u);
}
TEST(AsyncVirtualCameraPublisher, PublishesBackendStartFailure) {
  AsyncVirtualCameraPublisher camera(std::make_unique<FailedCamera>());
  EXPECT_TRUE(camera.start(1920,1080,60));
  const auto deadline = std::chrono::steady_clock::now()+2s;
  while (camera.status().state == "starting" && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  EXPECT_EQ(camera.status().state,"failed");
  EXPECT_EQ(camera.status().warning,"OS rejected camera");
  EXPECT_FALSE(camera.status().enabled);
}

// Mac (roadmap M9.2): the extension can restart mid-stream. The backend reports it
// as a publication-time CAMERA_ failure; the owned worker must retry on its 1 s
// cadence with no toggle from the caller.
struct LosingCamera : IVirtualCameraPublisher {
  explicit LosingCamera(std::string lossWarning) : warning(std::move(lossWarning)) {}
  std::string warning;
  std::atomic<int> starts{0};
  mutable std::mutex m;
  VirtualCameraStatus current;
  bool start(int,int,int) override {
    ++starts; std::lock_guard<std::mutex> lock(m);
    current.enabled=true; current.state="live"; current.warning.clear(); return true;
  }
  void stop() override { std::lock_guard<std::mutex> lock(m); current.enabled=false; current.state="off"; }
  void publish(const ProgramFrame&) override {}
  void publishNv12IdentifiedOnWorker(std::shared_ptr<const std::vector<uint8_t>>, int, int, int64_t, int64_t) override {
    std::lock_guard<std::mutex> lock(m);
    if (!current.enabled) return;
    current.enabled=false; current.state="failed"; current.warning=warning;
  }
  VirtualCameraStatus status() const override { std::lock_guard<std::mutex> lock(m); return current; }
};
bool awaitState(AsyncVirtualCameraPublisher& camera, const std::string& state, std::chrono::milliseconds limit) {
  const auto deadline=std::chrono::steady_clock::now()+limit;
  while (camera.status().state!=state && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  return camera.status().state==state;
}
TEST(AsyncVirtualCameraPublisher, PublicationLossSchedulesTheRegistrationRetry) {
  auto inner=std::make_unique<LosingCamera>("CAMERA_EXTENSION_LOST: CoreVideo Pro Camera restarted; reconnecting.");
  auto* backend=inner.get();
  AsyncVirtualCameraPublisher camera(std::move(inner));
  camera.start(1920,1080,60);
  ASSERT_TRUE(awaitState(camera,"live",2s));
  ASSERT_EQ(backend->starts.load(),1);
  camera.publishNv12Identified(std::make_shared<const std::vector<uint8_t>>(1920*1080*3/2,16),1920,1080,1,0);
  ASSERT_TRUE(awaitState(camera,"failed",2s));
  // No stop()/start() from the caller: the worker reconnects on its own.
  const auto deadline=std::chrono::steady_clock::now()+2500ms;
  while (backend->starts.load()<2 && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
  EXPECT_GE(backend->starts.load(),2);
  EXPECT_TRUE(awaitState(camera,"live",1s));
}
TEST(AsyncVirtualCameraPublisher, NonCameraPublicationFailureDoesNotRetry) {
  auto inner=std::make_unique<LosingCamera>("Virtual camera operation failed.");
  auto* backend=inner.get();
  AsyncVirtualCameraPublisher camera(std::move(inner));
  camera.start(1920,1080,60);
  ASSERT_TRUE(awaitState(camera,"live",2s));
  camera.publishNv12Identified(std::make_shared<const std::vector<uint8_t>>(1920*1080*3/2,16),1920,1080,1,0);
  ASSERT_TRUE(awaitState(camera,"failed",2s));
  std::this_thread::sleep_for(2500ms);
  EXPECT_EQ(backend->starts.load(),1);
  EXPECT_EQ(camera.status().state,"failed");
}
// Needs a framer that actually renders on this platform (FramerRenders.h: the
// Windows D3D11 framer or the Metal framer behind COREVIDEO_WITH_MAC_VIRTUALCAM).
#if defined(COREVIDEO_FRAMER_RENDERS)
struct UpstreamMirrorCamera : CaptureCamera {
  bool mirrorAppliedUpstream() const override { return true; }
};
std::shared_ptr<const std::vector<uint8_t>> framedThroughCamera(std::unique_ptr<CaptureCamera> inner,
    const std::shared_ptr<const std::vector<uint8_t>>& clean) {
  auto* backend=inner.get();
  AsyncVirtualCameraPublisher camera(std::move(inner));
  camera.setFramerEnabled(true); camera.setMirror(true); camera.start(1920,1080,60);
  int64_t sequence=500;
  const auto deadline=std::chrono::steady_clock::now()+3s;
  do {
    camera.publishNv12Identified(clean,1920,1080,++sequence,0);
    if (!backend->await(sequence)) break;
  } while (camera.status().framerState!="active" && std::chrono::steady_clock::now()<deadline);
  camera.publishNv12Identified(clean,1920,1080,++sequence,0);
  if (!backend->await(sequence)) return {};
  std::lock_guard<std::mutex> lock(backend->captureMutex);
  return backend->last;
}
TEST(AsyncVirtualCameraPublisher, UpstreamMirrorIsNotAppliedTwiceToTheFramer) {
  std::vector<uint8_t> pixels(1920*1080*3/2,128);
  std::fill(pixels.begin(),pixels.begin()+1920*1080,16);
  auto clean=std::make_shared<const std::vector<uint8_t>>(std::move(pixels));
  GpuWebcamFramer reference;
#if defined(__APPLE__)
  if (!reference.prepare(1920,1080) && reference.warning().find("no Metal device")!=std::string::npos) {
    std::fprintf(stderr,"[metal-test] unavailable: %s\n",reference.warning().c_str()); return;
  }
#endif
  ASSERT_TRUE(reference.prepare(1920,1080)) << reference.warning();
  // The publisher always draws the camera LUFS panel (WebcamLoudnessState::read()
  // reports show=true); with no meter update it is the not-ready panel.
  const auto meter=WebcamLoudnessState{}.read();
  const auto unmirrored=reference.apply(clean,1920,1080,false,meter);
  const auto mirrored=reference.apply(clean,1920,1080,true,meter);
  ASSERT_TRUE(unmirrored && mirrored);
  ASSERT_EQ(unmirrored->at(400*1920+420),74);
  ASSERT_EQ(mirrored->at(400*1920+1499),74);
  // Mac backend: the Metal tap already mirrored, so the framer must not flip again.
  const auto upstream=framedThroughCamera(std::make_unique<UpstreamMirrorCamera>(),clean);
  ASSERT_TRUE(upstream);
  EXPECT_TRUE(*upstream==*unmirrored);
  EXPECT_EQ(upstream->at(400*1920+420),74);
  // Windows-default backend under the same inputs: the framer applies the mirror.
  const auto windows=framedThroughCamera(std::make_unique<CaptureCamera>(),clean);
  ASSERT_TRUE(windows);
  EXPECT_TRUE(*windows==*mirrored);
  EXPECT_EQ(windows->at(400*1920+1499),74);
}
#endif
}

