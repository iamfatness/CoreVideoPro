#pragma once
#include "modules/Interfaces.h"
#include "modules/CpuSourceGpuView.h"
#include "modules/CapturePresentationWindow.h"
#include "modules/ReadyCapturePublication.h"
#include "core/ProgramPlayoutTimeline.h"
#include <optional>
#include <algorithm>

namespace corevideo::modules {
// #1669: the longest Program waits, under coreMutex, for a capture-clock source
// (CapturePresentationWindow) to deliver the arrival it named, and for that
// arrival's preparation. Fixed, NOT derived from the Program buffer depth: the
// depth-derived budget ((depth-1) x 16.7 - 8.33 ms) let depth 3 (every canvas
// above 1080p, #1640) block the render thread up to a whole capture period on
// every tick behind a 59.94 capture card. Past it, a late capture is presented
// as a counted hold of the arrival before it (CapturePresentationWindow::resolveLate).
// Every other source (CPU-prepared Zoom feeds, clips, browser frames, completed
// GPU captures) keeps the depth-derived budget, readinessDeadlineNs.
inline constexpr int64_t kProgramSourceReadinessWaitNs = 1'500'000;

// One reservation in the existing Program pool owns these immutable choices.
// CPU and optional-monitor payloads are not retained across composition ticks.
// Preparation may complete later; neither its identity nor observation changes.
struct PreparedProgramComposition {
  static constexpr size_t kMaxSources = 64;
  CompositorRenderPlan plan;
  std::vector<VideoFrame> frames;
  int64_t sequence = 0, productionSlot = -1, anchorNs = 0;
  struct CaptureChoice {
    size_t index;
    std::shared_ptr<CapturePresentationWindow> owner;
    std::optional<CapturePresentationWindow::Choice> choice;
    std::shared_ptr<ReadyCapturePublication> ready;
  };
  std::vector<CaptureChoice> captureChoices;
  // #1669: captures the final resolve presented as a hold of an earlier arrival
  // because the named one was late. Each such frame carries captureHeldForFrameId.
  int heldCaptures = 0;
  // Set by every resolveCaptures(): did the capture-clock choices / the other
  // (completed GPU) capture choices all resolve? waitForSources reads them.
  bool clockCapturesResolved_ = true, otherCapturesResolved_ = true;
  // The final resolve runs once: a second final call returns its result and
  // never re-holds, re-counts or moves a capture clock again.
  bool finalResolved_ = false, finalComplete_ = false;

  bool deferred(size_t index) const {
    return std::any_of(captureChoices.begin(), captureChoices.end(),
        [index](const auto& choice) { return choice.index == index; });
  }
  // Reserve half an output period for composition/submission/GPU completion.
  // Readiness may use only time remaining before this original-slot boundary;
  // it never changes the output deadline or creates another reservation.
  int64_t readinessDeadlineNs(int bufferFrames) const {
    const core::ProgramPlayoutTimeline timeline(bufferFrames, anchorNs);
    return timeline.deadlineNs(productionSlot) - 8'333'334;
  }
  // #1669: the cutoff for the capture-clock sources of a wait that starts at
  // waitStartNs: the original slot boundary, but never more than the fixed cap.
  int64_t readinessCutoffNs(int bufferFrames, int64_t waitStartNs) const {
    return (std::min)(readinessDeadlineNs(bufferFrames), waitStartNs + kProgramSourceReadinessWaitNs);
  }
  // Waits (non-finally) for the reserved sources. Capture-clock sources are
  // waited for until readinessCutoffNs; every other source until
  // readinessDeadlineNs, as before #1669. nowNs() is steady-clock ns since epoch
  // (the anchor's clock); pause(remainingNs) yields at most that long. Returns
  // the ns waited.
  template <class Now, class Pause>
  int64_t waitForSources(int bufferFrames, Now nowNs, Pause pause) {
    const int64_t start = nowNs();
    const int64_t captureCutoff = readinessCutoffNs(bufferFrames, start);
    const int64_t slotCutoff = readinessDeadlineNs(bufferFrames);
    for (;;) {
      (void)resolveCaptures(false);
      const bool clockReady = clockCapturesResolved_ && preparedSourcesReady(SourceKind::ClockCapture);
      const bool othersReady = otherCapturesResolved_ && preparedSourcesReady(SourceKind::Other);
      const int64_t now = nowNs();
      const bool clockDone = clockReady || now >= captureCutoff;
      if ((clockDone && othersReady) || now >= slotCutoff) break;
      pause((othersReady ? captureCutoff : slotCutoff) - now);
    }
    return nowNs() - start;
  }
  enum class SourceKind { All, ClockCapture, Other };
  // True when `index` is a capture-clock choice (CapturePresentationWindow).
  bool clockCapture(size_t index) const {
    return std::any_of(captureChoices.begin(), captureChoices.end(),
        [index](const auto& choice) { return choice.index == index && choice.owner; });
  }
  bool preparedSourcesReady(SourceKind kind) const {
    for (size_t index = 0; index < frames.size(); ++index) {
      if (kind != SourceKind::All && (kind == SourceKind::ClockCapture) != clockCapture(index)) continue;
      const auto& frame = frames[index];
      if (frame.preparedGpu && !frame.gpuPixels && !frame.preparedGpu->acquire(true)) return false;
    }
    return true;
  }
  bool preparedSourcesReady() const { return preparedSourcesReady(SourceKind::All); }
  bool resolveCaptures(bool final = true) {
    if (final && finalResolved_) return finalComplete_;
    bool complete = true;
    clockCapturesResolved_ = otherCapturesResolved_ = true;
    for (const auto& pending : captureChoices) {
      auto& frame = frames[pending.index];
      bool& kindResolved = pending.owner ? clockCapturesResolved_ : otherCapturesResolved_;
      // The clock-owning resolve is non-final here: a final miss is decided below
      // (resolveLate), which needs the production clock still in place to realign it.
      auto resolved = pending.ready ? pending.ready->acquire(frame) :
          pending.choice ? pending.owner->resolve(*pending.choice, false) : std::optional<VideoFrame>{};
      if (!resolved || resolved->participantId != frame.participantId || resolved->sourceEpoch != frame.sourceEpoch) {
        complete = false;
        kindResolved = false;
        if (!final) continue;
        // #1669: the named arrival is late or was skipped by the source. A
        // skipped frame resolves to the next arrival (a real picture). A late one
        // presents the newest arrival before it, labelled as a hold of the named
        // frame (counted, #1038), and the clock steps back to the late arrival.
        if (pending.choice) {
          auto late = pending.owner->resolveLate(*pending.choice);
          if (late && late->frame.participantId == frame.participantId &&
              late->frame.sourceEpoch == frame.sourceEpoch) {
            const auto sourceGeneration = frame.sourceGeneration;
            frame = std::move(late->frame); frame.sourceGeneration = sourceGeneration;
            frame.pixels.reset(); frame.i420.reset(); frame.monitorGpuPixels.reset();
            if (late->held) {
              frame.captureHeldForFrameId = pending.choice->frameId;
              ++heldCaptures;
            }
            frame.capturePresentation.reset();
            frame.readyCapture.reset();
            continue;
          }
        }
        // Never stamp a held image with the scheduled future identity.
        // Keep the weak producer token for lifecycle/error attribution. Its
        // identity cannot match the missing observation, so admission cannot
        // acquire its older pixels as the scheduled frame.
        frame.gpuPixels.reset(); frame.captureTimestamp100ns = 0;
        if (pending.choice) frame.frameId = pending.choice->frameId;
      } else {
        const auto sourceGeneration = frame.sourceGeneration;
        frame = std::move(*resolved); frame.sourceGeneration = sourceGeneration;
        frame.pixels.reset(); frame.i420.reset(); frame.monitorGpuPixels.reset();
      }
      frame.capturePresentation.reset();
      frame.readyCapture.reset();
    }
    if (final) { finalResolved_ = true; finalComplete_ = complete; }
    return complete;
  }

  static std::optional<PreparedProgramComposition> capture(CompositorRenderPlan plan,
      std::vector<VideoFrame> selected, int64_t sequence, int64_t slot, int64_t anchor) {
    if (selected.size() > kMaxSources || sequence <= 0 || slot < 0 || anchor <= 0) return {};
    std::vector<CaptureChoice> choices;
    for (size_t index = 0; index < selected.size(); ++index) {
      auto& frame = selected[index];
      const int width = frame.hasI420() ? frame.i420Width : frame.hasPixels() ? frame.pixelWidth : frame.width;
      const int height = frame.hasI420() ? frame.i420Height : frame.hasPixels() ? frame.pixelHeight : frame.height;
      const auto& token = frame.preparedGpu;
      if (frame.capturePresentation) {
        choices.push_back({index, frame.capturePresentation, frame.capturePresentation->choose(frame, slot, anchor)});
      } else if (frame.readyCapture && frame.gpuPixels) {
        choices.push_back({index, {}, {}, frame.readyCapture});
        frame.gpuPixels.reset(); // do not pin an obsolete capture throughout CPU preparation
      } else if (token && token->sourceId == frame.participantId && token->sourceEpoch == frame.sourceEpoch &&
          token->frameId == frame.frameId && token->captureTimestamp100ns == frame.captureTimestamp100ns &&
          token->width == width && token->height == height)
        (void)token->acquire(true); // demand the chosen identity, never a future arrival
      frame.width = width; frame.height = height;
      frame.pixels.reset(); frame.i420.reset(); frame.monitorGpuPixels.reset();
      frame.capturePresentation.reset();
      frame.readyCapture.reset();
    }
    return PreparedProgramComposition{std::move(plan), std::move(selected), sequence, slot, anchor, std::move(choices)};
  }
};
}
