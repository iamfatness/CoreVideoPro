#include "modules/Interfaces.h"
#include "modules/IsoEncoderInputSeam.h"
#include "modules/IsoOutputWatermark.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace corevideo::modules {
namespace {

bool containsDestination(const std::vector<std::string>& destinations, const std::string& destination) {
  return std::find(destinations.begin(), destinations.end(), destination) != destinations.end();
}

std::string recordingProgramPath(const RecordingSessionRequest& request) {
  std::ostringstream path;
  path << request.targetFolder << "/" << request.filenamePrefix << "-program-0." << request.format;
  return path.str();
}

int64_t bytesPerProgramFrame(const RecordingSessionRequest& request) {
  const int64_t pixels = static_cast<int64_t>(std::max(1, request.width)) * static_cast<int64_t>(std::max(1, request.height));
  const int64_t qualityScale = request.quality == "low" ? 6 : request.quality == "medium" ? 8 : 10;
  return std::max<int64_t>(1, (pixels * qualityScale) / 80);
}

class StubRecordingEncoderSink final : public IEncoderSink {
 public:
  void configureRecording(const RecordingSessionRequest& request) override {
    std::lock_guard<std::mutex> lock(mutex_);
    request_ = request;
    if (!request.isoParticipantIds.empty()) {
      session_.isoParticipantIds = request.isoParticipantIds;
    }
    session_.recordingSessionId = request.sessionId;
    session_.recordingTargetFolder = request.targetFolder;
    session_.recordingFilenamePrefix = request.filenamePrefix;
    session_.recordingFormat = request.format;
    session_.recordingQuality = request.quality;
    session_.recordingContainerFormat = request.format;
    session_.recordingVideoCodec = request.videoCodec;
    session_.recordingAudioCodec = request.audioCodec;
    session_.recordingAudioBitrateKbps = request.audioBitrateKbps;
    session_.recordingFps = request.fps;
    session_.targetBitrateMbps = request.targetBitrateMbps;
  }

  OutputSession start(const std::vector<std::string>& destinations, const std::vector<std::string>& isoParticipantIds) override {
    std::lock_guard<std::mutex> lock(mutex_);
    session_.active = true;
    session_.destinations = destinations;
    session_.isoParticipantIds = isoParticipantIds.empty() ? request_.isoParticipantIds : isoParticipantIds;
    session_.encodedFrameCount = 0;
    session_.encoderName = "software-counting";
    session_.codec = request_.videoCodec.empty() ? "h264" : request_.videoCodec;
    session_.targetBitrateMbps = request_.targetBitrateMbps;
    session_.hardwareAccelerated = false;
    session_.recordingSessionId = request_.sessionId;
    session_.recordingTargetFolder = request_.targetFolder;
    session_.recordingFilenamePrefix = request_.filenamePrefix;
    session_.recordingFormat = request_.format;
    session_.recordingQuality = request_.quality;
    session_.recordingArtifactPath.clear();
    session_.recordingBytesWritten = 0;
    session_.recordingProgramBytesWritten = 0;
    session_.recordingDurationMs = 0;
    session_.recordingVideoFrameCount = 0;
    session_.recordingLastFrameNumber = 0;
    session_.recordingWidth = 0;
    session_.recordingHeight = 0;
    session_.recordingFps = request_.fps;
    session_.recordingContainerFormat.clear();
    session_.recordingVideoCodec.clear();
    session_.recordingAudioCodec.clear();
    session_.recordingAudioBitrateKbps = request_.audioBitrateKbps;
    session_.recordingAudioPacketCount = 0;
    session_.recordingAudioSampleCount = 0;
    session_.recordingAudioChannels = 0;
    session_.recordingAudioSampleRate = 0;
    session_.recordingMetadataValid = false;
    session_.recordingWarning.clear();
    session_.recordingError.clear();
    session_.recordingStatus = containsDestination(destinations, "recording") ? "recording" : "encoding";
    if (containsDestination(destinations, "recording")) {
      session_.recordingArtifactPath = recordingProgramPath(request_);
      session_.recordingContainerFormat = request_.format;
      session_.recordingVideoCodec = session_.codec;
      session_.recordingAudioCodec = request_.audioCodec;
      session_.recordingAudioBitrateKbps = request_.audioBitrateKbps;
      if (request_.format != "mp4") {
        session_.recordingWarning = "Stub recording session accepted non-mp4 format for state tracking only.";
      }
    }
    return session_;
  }

  void submit(const ProgramFrame& frame) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!session_.active) {
      return;
    }

    ++session_.encodedFrameCount;
    if (!containsDestination(session_.destinations, "recording") || session_.recordingStatus == "stopped") {
      return;
    }

    ++session_.recordingVideoFrameCount;
    session_.recordingLastFrameNumber = frame.frameNumber;
    session_.recordingDurationMs = (session_.recordingVideoFrameCount * 1000) / std::max(1, request_.fps);
    session_.recordingWidth = request_.width > 0 ? request_.width : frame.width;
    session_.recordingHeight = request_.height > 0 ? request_.height : frame.height;
    session_.recordingBytesWritten = session_.recordingVideoFrameCount * bytesPerProgramFrame(request_);
    session_.recordingProgramBytesWritten = session_.recordingBytesWritten;
    session_.recordingMetadataValid = session_.recordingWidth > 0 && session_.recordingHeight > 0 && session_.recordingFps > 0 &&
                                      !session_.recordingContainerFormat.empty() && !session_.recordingVideoCodec.empty() &&
                                      !session_.recordingAudioCodec.empty();
  }

  // ISO feeds (platform phase 2, Task 8): the stub has no writer, so each I420
  // feed is "encoded" at its own size. A trial marks a private copy with
  // markIsoI420 (blendI420), so the portable stub gate covers the ISO stage;
  // licensed, the encoder input is the source frame itself (no copy). The
  // encoder input is visible only through the test seam.
  void submitIsoVideo(const std::vector<IsoSourceVideoFrame>& sources) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!session_.active || !containsDestination(session_.destinations, "recording") ||
        session_.recordingStatus == "stopped") {
      return;
    }
    const auto watermark = isoWatermark_.load();  // once per call: one frame per feed
    for (const auto& source : sources) {
      const auto& frame = source.frame;
      if (!frame.hasI420()) continue;
      const int w = frame.i420Width, h = frame.i420Height;
      const int cw = (w + 1) / 2, ch = (h + 1) / 2;
      const size_t bytes = static_cast<size_t>(w) * h + 2 * static_cast<size_t>(cw) * ch;
      if (frame.i420->size() < bytes) continue;
      const uint8_t* data = frame.i420->data();
      if (watermark) {
        auto& copy = isoScratch_[source.sourceId];
        copy.assign(data, data + bytes);
        uint8_t* y = copy.data();
        uint8_t* u = y + static_cast<size_t>(w) * h;
        uint8_t* v = u + static_cast<size_t>(cw) * ch;
        markIsoI420(*watermark, w, h, y, w, u, cw, v, cw);
        data = copy.data();
      }
      observeIsoEncoderInputForTest(source.sourceId, frame.frameId, IsoEncoderInputFormat::I420, w, h, w, data,
                                    bytes);
    }
  }

  void setIsoWatermark(std::shared_ptr<const compositor::WatermarkImage> image) override {
    isoWatermark_.set(std::move(image));
  }

  void submitAudio(const float* interleaved, int frameCount, int channels, int sampleRate) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!session_.active || interleaved == nullptr || frameCount <= 0 || channels <= 0) {
      return;
    }
    if (!containsDestination(session_.destinations, "recording") || session_.recordingStatus == "stopped") {
      return;
    }
    // One muxed audio packet per delivered buffer, plus the real sample total,
    // with the muxed PCM payload folded into the recording size. This is the
    // honest "audio packets observed" signal the recording proof checks.
    ++session_.recordingAudioPacketCount;
    session_.recordingAudioSampleCount += static_cast<int64_t>(frameCount);
    session_.recordingAudioChannels = channels;
    session_.recordingAudioSampleRate = sampleRate;
    session_.recordingBytesWritten += static_cast<int64_t>(frameCount) * channels * 2;  // 16-bit muxed PCM
    session_.recordingProgramBytesWritten = session_.recordingBytesWritten;
  }

  void stopRecording() override {
    std::lock_guard<std::mutex> lock(mutex_);
    // Mirror the Media Foundation sink: a stopped recording is finalized (no
    // more frames/audio accumulate against it) but the encoder session itself
    // stays valid for streaming destinations.
    if (session_.recordingStatus == "recording" || session_.recordingStatus == "warning") {
      session_.recordingStatus = "stopped";
    }
  }

  OutputSession session() const override {
    std::lock_guard<std::mutex> lock(mutex_);
    return session_;
  }

 private:
  // RPC tests can run the synchronous stub directly on the separate video and
  // audio workers. Their outer locks differ; protect the sink's request and
  // snapshot together so telemetry never races a partially applied submission.
  mutable std::mutex mutex_;
  RecordingSessionRequest request_;
  OutputSession session_;
  IsoWatermarkSlot isoWatermark_;
  std::map<std::string, std::vector<uint8_t>> isoScratch_;  // trial only: each feed's marked copy
};

}  // namespace

std::unique_ptr<IEncoderSink> createStubRecordingEncoderSink() {
  return std::make_unique<StubRecordingEncoderSink>();
}

}  // namespace corevideo::modules
