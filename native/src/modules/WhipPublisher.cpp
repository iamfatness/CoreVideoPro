#include "modules/WhipPublisher.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>
#include <random>
#include <thread>

#include "core/BoundedAsyncLog.h"
#include "modules/H264AccessUnit.h"
#include "modules/RemoteMediaClock.h"

#if COREVIDEO_HAS_WEBRTC
#include <opus.h>
#include <rtc/rtc.hpp>
#endif

namespace corevideo::modules {
namespace {

using Clock = std::chrono::steady_clock;

int64_t steadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

std::string formatLog(const char* format, ...) {
  char buffer[1024];
  va_list args;
  va_start(args, format);
  std::vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  return buffer;
}

std::vector<std::string> trackNames(const RemoteVideoOutputRequest& r) {
  std::vector<std::string> names;
  if (r.multiview) names.push_back("multiview");
  if (r.programAudio) names.push_back("pgm-audio");
  if (r.monitorAudio) names.push_back("monitor-audio");
  return names;
}

}  // namespace

#if COREVIDEO_HAS_WEBRTC

namespace {

constexpr uint8_t kVideoPayloadType = 96;
constexpr uint8_t kProgramAudioPayloadType = 111;
constexpr uint8_t kMonitorAudioPayloadType = 112;
// High profile, matching the shared encode (h264Profile "high"); level
// asymmetry lets the receiver take the stream's real level (4.x at 1080p60).
constexpr const char* kH264Fmtp = "profile-level-id=64001f;packetization-mode=1;level-asymmetry-allowed=1";
constexpr const char* kOpusFmtp = "minptime=10;useinbandfec=1;stereo=1;sprop-stereo=1";
constexpr const char* kCname = "corevideo-remote";
constexpr int kProgramOpusKbps = 128;
constexpr int kMonitorOpusKbps = 96;
constexpr size_t kMaxQueuedUnits = 30;
constexpr size_t kMaxQueuedBytes = 8u * 1024u * 1024u;
constexpr size_t kRtpMaxFragment = 1188;  // keeps SRTP packets under a 1280-byte path MTU

const char* pcStateName(rtc::PeerConnection::State s) {
  switch (s) {
    case rtc::PeerConnection::State::New: return "new";
    case rtc::PeerConnection::State::Connecting: return "connecting";
    case rtc::PeerConnection::State::Connected: return "connected";
    case rtc::PeerConnection::State::Disconnected: return "disconnected";
    case rtc::PeerConnection::State::Failed: return "failed";
    case rtc::PeerConnection::State::Closed: return "closed";
  }
  return "unknown";
}

const char* iceStateName(rtc::PeerConnection::IceState s) {
  switch (s) {
    case rtc::PeerConnection::IceState::New: return "new";
    case rtc::PeerConnection::IceState::Checking: return "checking";
    case rtc::PeerConnection::IceState::Connected: return "connected";
    case rtc::PeerConnection::IceState::Completed: return "completed";
    case rtc::PeerConnection::IceState::Failed: return "failed";
    case rtc::PeerConnection::IceState::Disconnected: return "disconnected";
    case rtc::PeerConnection::IceState::Closed: return "closed";
  }
  return "unknown";
}

// Feedback counters for one track, written by libdatachannel's threads.
struct TrackFeedback {
  std::mutex mutex;
  RtcpFeedback latest;   // fraction/cumulative/jitter of the newest report block
  bool newReport = false;
  double rttMs = -1;
  uint64_t nack = 0, nackLost = 0, pli = 0, fir = 0;
  int64_t rembBps = -1;
  uint64_t rtpBytes = 0, rtpPackets = 0;  // sent, all packets incl. retransmissions
  int64_t lastRtcpMs = 0;                 // steady ms of the last RTCP from the peer
};

// Incoming: parse RTCP about this track's SSRC, count it, and act on PLI/FIR
// and REMB. Messages pass through untouched so the NACK responder still sees
// them. CoreVideo's own handler, so libdatachannel's files stay unmodified.
class RtcpObserver final : public rtc::MediaHandler {
 public:
  RtcpObserver(uint32_t ssrc, std::shared_ptr<TrackFeedback> fb, std::function<void()> onKeyframe,
               std::function<void(int64_t)> onRemb)
      : ssrc_(ssrc), fb_(std::move(fb)), onKeyframe_(std::move(onKeyframe)), onRemb_(std::move(onRemb)) {}

  void incoming(rtc::message_vector& messages, const rtc::message_callback&) override {
    for (const auto& message : messages) {
      if (!message || message->type != rtc::Message::Control) continue;
      const auto* data = reinterpret_cast<const uint8_t*>(message->data());
      if (!looksLikeRtcp(data, message->size())) continue;
      RtcpFeedback parsed;
      parseRtcpFeedback(data, message->size(), ssrc_, parsed);
      {
        std::lock_guard<std::mutex> lock(fb_->mutex);
        fb_->lastRtcpMs = steadyMs();
      }
      bool keyframe = false;
      int64_t remb = -1;
      {
        std::lock_guard<std::mutex> lock(fb_->mutex);
        if (parsed.receiverReports > 0) {
          fb_->latest = parsed;
          fb_->newReport = true;
          const double rtt = rtcpRoundTripMs(remoteNtpNow(), parsed.lastSr, parsed.delaySinceLastSr);
          if (rtt >= 0) fb_->rttMs = rtt;
        }
        fb_->nack += static_cast<uint64_t>(parsed.nackPackets);
        fb_->nackLost += static_cast<uint64_t>(parsed.nackLostPackets);
        fb_->pli += static_cast<uint64_t>(parsed.pli);
        fb_->fir += static_cast<uint64_t>(parsed.fir);
        if (parsed.rembBps >= 0) fb_->rembBps = remb = parsed.rembBps;
        keyframe = parsed.pli > 0 || parsed.fir > 0;
      }
      if (keyframe && onKeyframe_) onKeyframe_();
      if (remb >= 0 && onRemb_) onRemb_(remb);
    }
  }

 private:
  uint32_t ssrc_;
  std::shared_ptr<TrackFeedback> fb_;
  std::function<void()> onKeyframe_;
  std::function<void(int64_t)> onRemb_;
};

// Outgoing: RTCP sender reports whose RTP time is "now" on the shared media
// clock (RemoteMediaClock.h explains why the stock reporter skews A/V), plus
// byte/packet counts for the status.
class ClockedSenderReport final : public rtc::MediaHandler {
 public:
  ClockedSenderReport(std::shared_ptr<rtc::RtpPacketizationConfig> config, RemoteMediaClock clock, uint32_t rate,
                      uint32_t base, std::shared_ptr<TrackFeedback> fb)
      : config_(std::move(config)), clock_(clock), rate_(rate), base_(base), fb_(std::move(fb)) {}

  void outgoing(rtc::message_vector& messages, const rtc::message_callback& send) override {
    uint64_t bytes = 0, packets = 0;
    for (const auto& message : messages) {
      if (!message || message->type == rtc::Message::Control || message->size() < sizeof(rtc::RtpHeader)) continue;
      const auto* header = reinterpret_cast<const rtc::RtpHeader*>(message->data());
      if (header->ssrc() != config_->ssrc) continue;
      ++packetCount_;
      payloadOctets_ += static_cast<uint32_t>(message->size() - header->getSize());
      bytes += message->size();
      ++packets;
    }
    if (packets) {
      std::lock_guard<std::mutex> lock(fb_->mutex);
      fb_->rtpBytes += bytes;
      fb_->rtpPackets += packets;
    }
    const auto now = Clock::now();
    if (packetCount_ > 0 && now >= lastReport_ + std::chrono::seconds(1)) {
      lastReport_ = now;
      send(senderReport());
    }
  }

 private:
  rtc::message_ptr senderReport() {
    const auto srSize = rtc::RtcpSr::Size(0);
    auto msg = rtc::make_message(srSize + rtc::RtcpSdes::Size({{static_cast<uint8_t>(config_->cname.size())}}),
                                 rtc::Message::Control);
    auto* sr = reinterpret_cast<rtc::RtcpSr*>(msg->data());
    // NTP and RTP read at the same instant on the same clock pair.
    const uint64_t ntp = remoteNtpNow();
    const uint32_t rtpNow = clock_.rtp(remoteSteadyNowNs(), rate_, base_);
    sr->setNtpTimestamp(ntp);
    sr->setRtpTimestamp(rtpNow);
    sr->setPacketCount(packetCount_);
    sr->setOctetCount(payloadOctets_);
    sr->preparePacket(config_->ssrc, 0);
    auto* sdes = reinterpret_cast<rtc::RtcpSdes*>(msg->data() + srSize);
    auto* chunk = sdes->getChunk(0);
    chunk->setSSRC(config_->ssrc);
    auto* item = chunk->getItem(0);
    item->type = 1;
    item->setText(config_->cname);
    sdes->preparePacket(1);
    return msg;
  }

  std::shared_ptr<rtc::RtpPacketizationConfig> config_;
  RemoteMediaClock clock_;
  uint32_t rate_;
  uint32_t base_;
  std::shared_ptr<TrackFeedback> fb_;
  uint32_t packetCount_ = 0;
  uint32_t payloadOctets_ = 0;
  Clock::time_point lastReport_{};
};

// Harness only: drops a fraction of outgoing RTP media AFTER the NACK
// responder stored it, so a receiver's NACK is answered from that store.
class TestLossInjector final : public rtc::MediaHandler {
 public:
  TestLossInjector(double fraction, std::atomic<uint64_t>* dropped) : fraction_(fraction), dropped_(dropped) {}
  void outgoing(rtc::message_vector& messages, const rtc::message_callback&) override {
    rtc::message_vector kept;
    kept.reserve(messages.size());
    for (auto& message : messages) {
      if (message && message->type != rtc::Message::Control && dist_(rng_) < fraction_) {
        dropped_->fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      kept.push_back(std::move(message));
    }
    messages.swap(kept);
  }

 private:
  double fraction_;
  std::atomic<uint64_t>* dropped_;
  std::mt19937 rng_{0xC0DEu};
  std::uniform_real_distribution<double> dist_{0.0, 1.0};
};

// Review finding 5: libdatachannel calls back on its own threads, possibly
// after the publisher is gone. Callbacks therefore hold only these shared
// objects (and weak Session pointers), never the publisher itself.
struct Signal {
  std::mutex mutex;
  std::condition_variable cv;
};
struct FeedbackBridge {
  std::atomic<bool> keyframeWanted{false};  // a PLI/FIR arrived; the media thread asks the hub
  std::atomic<int64_t> remb{-1};
  std::shared_ptr<Signal> media;  // the media thread's wait: a PLI/FIR wakes it (no polling)
  void wantKeyframe() {
    keyframeWanted.store(true);
    if (media) {
      { std::lock_guard<std::mutex> lock(media->mutex); }
      media->cv.notify_all();
    }
  }
};

struct OpusTrack {
  explicit OpusTrack(const char* mid) : name(mid) {}
  const char* name;  // the track's mid, for the cadence log
  std::shared_ptr<rtc::Track> track;
  std::shared_ptr<rtc::RtpPacketizationConfig> config;
  std::shared_ptr<TrackFeedback> fb = std::make_shared<TrackFeedback>();
  OpusEncoder* encoder = nullptr;
  OpusFrameAssembler assembler;
  AudioPacer pacer;  // the audio thread's: frames leave on the media clock, not in producer bursts
  // Send-cadence evidence (audio thread only), logged every 10 s: frames sent in the window, the gaps between
  // consecutive sends (each packet's own send time; fixed storage, no allocation), and frames not sent.
  static constexpr size_t kMaxGaps = 2048;
  int64_t lastSendNs = 0;
  int64_t nextReportNs = 0;
  uint64_t sentInWindow = 0;
  uint64_t unsentInWindow = 0;
  size_t gapCount = 0;
  std::array<int64_t, kMaxGaps> sendGapsNs{};
  uint32_t base = 0;
  std::atomic<uint64_t> framesSent{0};
  ~OpusTrack() {
    if (encoder) opus_encoder_destroy(encoder);
  }
};

// One WHIP session: a PeerConnection and its tracks. Owned by the control
// thread, which also destroys it (teardown). The media thread borrows it for
// one batch and the audio thread for one pump; both hand it back (mediaHeld,
// audioHeld) and teardown waits for that, so ~PeerConnection never runs on the
// media or audio thread and never stalls sending or pacing.
struct Session {
  std::shared_ptr<rtc::PeerConnection> pc;
  RemoteMediaClock clock;
  std::shared_ptr<rtc::Track> video;
  std::shared_ptr<rtc::RtpPacketizationConfig> videoConfig;
  std::shared_ptr<TrackFeedback> videoFb = std::make_shared<TrackFeedback>();
  uint32_t videoBase = 0;
  std::unique_ptr<OpusTrack> program;
  std::unique_ptr<OpusTrack> monitor;
  std::string location;     // WHIP session URL (absolute)
  std::string bearerToken;  // for this session's DELETE; memory only, never logged
  std::atomic<int> pcState{static_cast<int>(rtc::PeerConnection::State::New)};
  std::atomic<int> iceState{static_cast<int>(rtc::PeerConnection::IceState::New)};
  std::atomic<int> gathering{static_cast<int>(rtc::PeerConnection::GatheringState::New)};
  std::atomic<bool> everIceConnected{false};
  std::atomic<bool> everConnected{false};
};

void initLibraryLoggingOnce() {
  static std::once_flag once;
  std::call_once(once, [] {
    // Never the default console appender: stdout is the core's JSON pipe.
    rtc::InitLogger(rtc::LogLevel::Warning, [](rtc::LogLevel level, std::string message) {
      ::corevideo::core::nativeLogf("[remote-video] libdatachannel %s: %s\n",
                                    level <= rtc::LogLevel::Error ? "error" : "warning", message.c_str());
    });
  });
}

}  // namespace

struct WhipPublisher::Impl {
  explicit Impl(WhipPublisherOptions o) : options(std::move(o)) {
    if (!options.httpFactory) options.httpFactory = [] { return createPlatformWhipHttpClient(); };
    if (!options.log) options.log = [](const std::string& line) { ::corevideo::core::nativeLogf("%s\n", line.c_str()); };
    initLibraryLoggingOnce();
    http = options.httpFactory();
    control = std::thread([this] { runControl(); });
    media = std::thread([this] { runMedia(); });
    audio = std::thread([this] { runAudio(); });
    bridge->media = mediaSignal;
  }

  ~Impl() {
    // Exiting first, then the cancel: the control thread checks `exiting`
    // right before every request, and the client aborts any request that
    // started before the cancel (WhipHttpClient), so exit never waits on one.
    {
      std::lock_guard<std::mutex> lock(controlMutex);
      exiting = true;
    }
    http->cancelInFlight();
    controlCv.notify_all();
    if (control.joinable()) control.join();
    {
      std::lock_guard<std::mutex> lock(mediaMutex);
      mediaExiting = true;
    }
    mediaCv.notify_all();
    if (media.joinable()) media.join();
    audioExiting.store(true, std::memory_order_release);
    wakeAudio();
    if (audio.joinable()) audio.join();
  }

  WhipPublisherOptions options;
  std::unique_ptr<IWhipHttpClient> http;

  // ---- control ---------------------------------------------------------------
  std::shared_ptr<Signal> signal = std::make_shared<Signal>();
  std::mutex& controlMutex = signal->mutex;
  std::condition_variable& controlCv = signal->cv;
  std::shared_ptr<FeedbackBridge> bridge = std::make_shared<FeedbackBridge>();
  RemoteVideoOutputRequest desired;
  uint64_t desiredRevision = 0;
  bool exiting = false;
  std::thread control;

  mutable std::mutex statusMutex;
  RemoteVideoOutputStatus published;

  // ---- shared with the media thread ------------------------------------------
  std::mutex sessionMutex;
  std::shared_ptr<Session> session;  // set while a PeerConnection exists
  std::atomic<bool> live{false};     // PC connected: media may be sent
  std::atomic<bool> needKeyframe{true};

  // Video units from the hub's encoder thread.
  struct Unit {
    std::vector<uint8_t> bytes;
    bool keyframe = false;
    int64_t contentSteadyNs = 0;
    uint64_t generation = 0;  // the encoder session that produced it
  };
  // The media thread waits for units, a PLI/FIR (FeedbackBridge::wantKeyframe), a session change or exit; never
  // polls. The bridge shares the signal, so an RTCP callback can wake it.
  std::shared_ptr<Signal> mediaSignal = std::make_shared<Signal>();
  std::mutex& mediaMutex = mediaSignal->mutex;
  std::condition_variable& mediaCv = mediaSignal->cv;
  std::atomic<uint64_t> sessionEpoch{0};  // bumped when the session is published or torn down
  std::deque<Unit> units;
  size_t unitBytes = 0;
  bool dropToKeyframe = false;
  bool mediaExiting = false;
  std::thread media;

  // Audio leaves on its own thread and clock (AudioPacer), never after a video batch. It sleeps on the taps'
  // wake (rung by every ring push) until a packet is due, the next block is expected, or a notify; with nothing
  // owned and nothing queued it waits without a timeout.
  AudioTapWake ownWake;  // used when there are no taps
  std::atomic<bool> audioExiting{false};
  std::condition_variable sessionCv;   // with sessionMutex: teardown waits for the threads' hand-back
  const Session* audioHeld = nullptr;  // guarded by sessionMutex: the session the audio thread is pumping
  const Session* mediaHeld = nullptr;  // guarded by sessionMutex: the session the media thread is sending on
  std::thread audio;
  AudioTapWake& audioWake() { return options.audioTaps ? options.audioTaps->wake : ownWake; }
  // The wake latches (AudioTapWake), so a notify is never lost between the audio thread's check and its wait.
  void wakeAudio() { audioWake().notify(); }
  void wakeMedia() {
    { std::lock_guard<std::mutex> lock(mediaMutex); }
    mediaCv.notify_all();
  }

  std::atomic<uint64_t> hubConsumer{0};
  bool sharedEncodeLogged = false;
  int appliedKbps = 0;  // the rate last applied to a session this publisher owns (control thread)
  std::atomic<bool> sharedEncode{false};
  WhipBitrateController controller;
  // The taps this publisher owns (each ring has ONE consumer: a second
  // publisher may own the other bus, e.g. monitor audio as its own WHIP
  // session for an ingest that takes one audio track per session).
  std::atomic<bool> ownsProgram{false}, ownsMonitor{false};

  std::atomic<uint64_t> videoFramesSent{0};
  std::atomic<uint64_t> droppedOverflow{0}, droppedWaitingIdr{0}, droppedNotConnected{0}, droppedSendFailed{0};
  std::atomic<uint64_t> droppedAudioNotConnected{0};
  std::atomic<uint64_t> droppedAudioBadFormat{0};      // a tap block not at 48 kHz
  std::atomic<uint64_t> droppedAudioTrackClosed{0};    // due while the track was not open
  std::atomic<uint64_t> droppedAudioPacerOverflow{0};  // the pacer's pool was full (oldest dropped)
  std::atomic<uint64_t> droppedAudioPacerRefused{0};   // larger than any Opus packet
  std::atomic<uint64_t> droppedAudioSendFailed{0};     // sendFrame threw
  std::atomic<uint64_t> audioWakeups{0};  // the audio thread's wakeups (evidence that it never spins)
  std::atomic<uint64_t> droppedTestLoss{0};
  std::atomic<uint64_t> keyframeRequests{0};
  std::atomic<int64_t> callbackMaxNs{0};
  std::atomic<bool> hubFailed{false};
  std::mutex hubFailureMutex;
  std::string hubFailureReason, hubFailureSentence;

  void log(const std::string& line) { options.log(line); }

  void setStatus(const std::function<void(RemoteVideoOutputStatus&)>& edit) {
    std::lock_guard<std::mutex> lock(statusMutex);
    edit(published);
  }

  bool revisionMoved(uint64_t rev) {
    std::lock_guard<std::mutex> lock(controlMutex);
    return exiting || desiredRevision != rev;
  }

  // Sleeps up to `ms`, waking early for a new request or shutdown.
  bool waitOrMoved(uint64_t rev, int ms) {
    std::unique_lock<std::mutex> lock(controlMutex);
    return controlCv.wait_for(lock, std::chrono::milliseconds(ms),
                              [&] { return exiting || desiredRevision != rev; });
  }

  void requestKeyframe() {
    keyframeRequests.fetch_add(1, std::memory_order_relaxed);
    if (const uint64_t id = hubConsumer.load(); options.hub && id != 0) options.hub->requestKeyframe(id);
  }

  // ---- hub consumer (encoder thread) ------------------------------------------
  void onUnit(const MultiviewEncodedUnit& unit) {
    const auto t0 = Clock::now();
    Unit copy;
    copy.bytes.assign(unit.chunk->data, unit.chunk->data + unit.chunk->size);
    copy.keyframe = unit.chunk->keyframe;
    copy.contentSteadyNs = unit.contentSteadyNs;
    copy.generation = unit.encoderGeneration;
    bool askKeyframe = false;
    {
      std::lock_guard<std::mutex> lock(mediaMutex);
      if (dropToKeyframe && !copy.keyframe) {
        droppedWaitingIdr.fetch_add(1, std::memory_order_relaxed);
      } else {
        dropToKeyframe = false;
        if (units.size() >= kMaxQueuedUnits || unitBytes + copy.bytes.size() > kMaxQueuedBytes) {
          droppedOverflow.fetch_add(units.size(), std::memory_order_relaxed);
          units.clear();
          unitBytes = 0;
          if (!copy.keyframe) {
            dropToKeyframe = true;
            askKeyframe = true;
            droppedOverflow.fetch_add(1, std::memory_order_relaxed);
          }
        }
        if (!dropToKeyframe) {
          unitBytes += copy.bytes.size();
          units.push_back(std::move(copy));
        }
      }
    }
    mediaCv.notify_one();
    if (askKeyframe) requestKeyframe();
    const int64_t took = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count();
    int64_t prev = callbackMaxNs.load(std::memory_order_relaxed);
    while (took > prev && !callbackMaxNs.compare_exchange_weak(prev, took)) {
    }
  }

  // ---- media thread ------------------------------------------------------------
  void runMedia() {
    // SPS/PPS belong to the ENCODER session that produced them, not to a
    // PeerConnection (finding 9): a reconnect keeps them so the next IDR can
    // carry them in band; a new encoder (resize, restart) starts empty.
    H264ParameterSetCache parameterSets;
    uint64_t parameterSetsGeneration = 0;
    std::shared_ptr<Session> current;
    uint64_t seenEpoch = sessionEpoch.load();
    for (;;) {
      std::deque<Unit> batch;
      {
        std::unique_lock<std::mutex> lock(mediaMutex);
        mediaCv.wait(lock, [&] {
          return mediaExiting || !units.empty() || bridge->keyframeWanted.load() || sessionEpoch.load() != seenEpoch;
        });
        if (mediaExiting) break;
        seenEpoch = sessionEpoch.load();
        batch.swap(units);
        unitBytes = 0;
      }
      if (bridge->keyframeWanted.exchange(false)) requestKeyframe();  // a receiver's PLI/FIR
      {
        std::lock_guard<std::mutex> lock(sessionMutex);
        current = session;
        mediaHeld = current.get();
      }
      const bool connected = live.load(std::memory_order_acquire) && current;
      // Video.
      for (auto& unit : batch) {
        // Every unit of the encode session updates the SPS/PPS cache, sent or
        // not: the encoder may emit its parameter sets only once, before any
        // viewer connected, and a later IDR still has to carry them.
        if (unit.generation != parameterSetsGeneration) {
          parameterSets.reset();
          parameterSetsGeneration = unit.generation;
        }
        const auto au = parameterSets.normalize(unit.bytes.data(), unit.bytes.size());
        if (!connected || !current->video) {
          droppedNotConnected.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
        if (au.annexB.empty()) {
          droppedSendFailed.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
        if (needKeyframe.load(std::memory_order_relaxed)) {
          if (!au.idr || au.missingParameterSets) {
            droppedWaitingIdr.fetch_add(1, std::memory_order_relaxed);
            if (au.missingParameterSets) requestKeyframe();  // ask again; the hub coalesces
            continue;
          }
          needKeyframe.store(false, std::memory_order_relaxed);
        }
        try {
          if (!current->video->isOpen()) {
            droppedNotConnected.fetch_add(1, std::memory_order_relaxed);
            needKeyframe.store(true);
            continue;
          }
          const uint32_t ts = current->clock.rtp(unit.contentSteadyNs, 90000, current->videoBase);
          current->video->sendFrame(reinterpret_cast<const rtc::byte*>(au.annexB.data()), au.annexB.size(),
                                    rtc::FrameInfo(ts));
          videoFramesSent.fetch_add(1, std::memory_order_relaxed);
        } catch (const std::exception&) {
          droppedSendFailed.fetch_add(1, std::memory_order_relaxed);
        }
      }
      // Hand the session back after each batch: teardown waits for it, so it destroys the session itself.
      {
        std::lock_guard<std::mutex> lock(sessionMutex);
        current.reset();
        mediaHeld = nullptr;
      }
      sessionCv.notify_all();
    }
    std::lock_guard<std::mutex> lock(sessionMutex);
    mediaHeld = nullptr;
  }

  // ---- audio thread ------------------------------------------------------------
  // Drains the rings this publisher owns (whatever the state, so a reconnect never plays stale audio), encodes,
  // and hands each frame to its track's AudioPacer; frames go on the wire when due on the media clock. Sleeps
  // until audioWakeDeadline() or a notify, never in a timeout loop.
  void runAudio() {
    bool raised = false;
    void* priority = raiseAudioThreadPriority(&raised);
    log(raised ? "[remote-video] audio thread raised for audio-timed work (MMCSS Pro Audio / user-interactive QoS)"
               : "[remote-video] audio thread priority NOT raised (MMCSS/QoS unavailable); pacing may jitter under load");
    int64_t lastBlockArrivalNs = 0;
    std::vector<unsigned char> packet(AudioPacer::kMaxPacketBytes);
    for (;;) {
      std::shared_ptr<Session> s;
      {
        std::lock_guard<std::mutex> lock(sessionMutex);
        s = session;
        audioHeld = s.get();
      }
      const bool connected = live.load(std::memory_order_acquire) && s;
      const bool ownsP = ownsProgram.load(std::memory_order_acquire), ownsM = ownsMonitor.load(std::memory_order_acquire);
      if (ownsP) pumpAudio(s.get(), connected, s ? s->program.get() : nullptr, &options.audioTaps->program, packet, lastBlockArrivalNs);
      if (ownsM) pumpAudio(s.get(), connected, s ? s->monitor.get() : nullptr, &options.audioTaps->monitor, packet, lastBlockArrivalNs);
      int64_t nextDue = INT64_MAX;
      if (connected)
        for (OpusTrack* t : {s->program.get(), s->monitor.get()})
          if (t) nextDue = std::min(nextDue, t->pacer.nextDueNs());
      const auto deadline = audioWakeDeadline(AudioWakeInputs{remoteSteadyNowNs(), ownsP || ownsM, connected, nextDue, lastBlockArrivalNs});
      // Hand the session back before sleeping: teardown waits for this, so it destroys the session itself.
      {
        std::lock_guard<std::mutex> lock(sessionMutex);
        s.reset();
        audioHeld = nullptr;
      }
      sessionCv.notify_all();
      if (audioExiting.load(std::memory_order_acquire)) break;
      audioWake().wait(deadline ? std::max<int64_t>(0, *deadline - remoteSteadyNowNs()) : -1);
      if (audioExiting.load(std::memory_order_acquire)) break;
      audioWakeups.fetch_add(1, std::memory_order_relaxed);
    }
    {
      std::lock_guard<std::mutex> lock(sessionMutex);
      audioHeld = nullptr;
    }
    restoreAudioThreadPriority(priority);
  }

  // One log line per track every 10 s: frames sent in the window, the wire cadence the pacer achieved (gap
  // p50/p90/max), frames dropped on a closed track, and the pacer's offset.
  void noteSend(OpusTrack& t, int64_t nowNs, bool sent) {
    if (sent) {
      ++t.sentInWindow;
      if (t.lastSendNs > 0 && t.gapCount < OpusTrack::kMaxGaps) t.sendGapsNs[t.gapCount++] = nowNs - t.lastSendNs;
      t.lastSendNs = nowNs;
    } else {
      ++t.unsentInWindow;
    }
    if (t.nextReportNs == 0) t.nextReportNs = nowNs + 10'000'000'000LL;
    if (nowNs < t.nextReportNs) return;
    std::string gaps = "no gaps";
    if (t.gapCount > 0) {
      auto* begin = t.sendGapsNs.data();
      auto* end = begin + t.gapCount;
      const auto at = [&](size_t q) {
        auto* nth = begin + std::min(t.gapCount - 1, q * t.gapCount / 100);
        std::nth_element(begin, nth, end);
        return static_cast<double>(*nth) / 1e6;
      };
      const double p50 = at(50), p90 = at(90), max = static_cast<double>(*std::max_element(begin, end)) / 1e6;
      gaps = formatLog("gap p50 %.1f p90 %.1f max %.1f ms", p50, p90, max);
    }
    log(formatLog("[remote-video] audio pacing %s: %llu sent, %s, %llu not sent (track closed or send failed), offset %lld ms, audio thread wakeups %llu",
                  t.name, static_cast<unsigned long long>(t.sentInWindow), gaps.c_str(),
                  static_cast<unsigned long long>(t.unsentInWindow), static_cast<long long>(t.pacer.offsetNs() / 1'000'000),
                  static_cast<unsigned long long>(audioWakeups.load(std::memory_order_relaxed))));
    t.sentInWindow = t.unsentInWindow = 0;
    t.gapCount = 0;
    t.nextReportNs = nowNs + 10'000'000'000LL;
  }

  void pumpAudio(Session* s, bool connected, OpusTrack* track, RemoteAudioRing* ring, std::vector<unsigned char>& packet,
                 int64_t& lastBlockArrivalNs) {
    if (!ring) return;
    if (!connected || !track || !track->track) {
      // Nothing can be sent: drop the ring's blocks and anything queued, so no overdue packet is left to wake for.
      if (track) {
        track->assembler.reset();
        track->pacer.reset();
      }
      while (ring->peek()) {
        droppedAudioNotConnected.fetch_add(1, std::memory_order_relaxed);
        ring->release();
      }
      return;
    }
    while (const auto* block = ring->peek()) {
      lastBlockArrivalNs = remoteSteadyNowNs();
      if (block->sampleRate != OpusFrameAssembler::kSampleRate) {
        track->assembler.reset();
        droppedAudioBadFormat.fetch_add(1, std::memory_order_relaxed);
        ring->release();
        continue;
      }
      const int64_t arrivalNs = lastBlockArrivalNs;
      track->pacer.noteBlock(block->startSteadyNs, arrivalNs);  // one lateness sample per producer block
      const uint64_t overflowBefore = track->pacer.overflowed();
      track->assembler.pushEach(block->pcm.data(), block->frames, block->startSteadyNs, [&](const float* pcm, int64_t firstSampleNs) {
        const int bytes = opus_encode_float(track->encoder, pcm, OpusFrameAssembler::kFrameSamples, packet.data(),
                                            static_cast<opus_int32>(packet.size()));
        if (bytes > 0 && track->pacer.add(firstSampleNs, arrivalNs, packet.data(), static_cast<size_t>(bytes)) < 0)
          droppedAudioPacerRefused.fetch_add(1, std::memory_order_relaxed);
      });
      droppedAudioPacerOverflow.fetch_add(track->pacer.overflowed() - overflowBefore, std::memory_order_relaxed);
      ring->release();
    }
    while (const AudioPacer::Packet* p = track->pacer.peekDue(remoteSteadyNowNs())) {
      bool sent = false;
      try {
        if (track->track->isOpen()) {
          const uint32_t ts = s->clock.rtp(p->firstSampleSteadyNs, 48000, track->base);
          track->track->sendFrame(reinterpret_cast<const rtc::byte*>(p->bytes.data()), p->size, rtc::FrameInfo(ts));
          track->framesSent.fetch_add(1, std::memory_order_relaxed);
          sent = true;
        } else {
          droppedAudioTrackClosed.fetch_add(1, std::memory_order_relaxed);
        }
      } catch (const std::exception&) {
        droppedAudioSendFailed.fetch_add(1, std::memory_order_relaxed);
      }
      track->pacer.pop();
      noteSend(*track, remoteSteadyNowNs(), sent);  // this packet's own send time
    }
  }

  // ---- control thread ------------------------------------------------------------
  void runControl() {
    uint64_t applied = 0;
    for (;;) {
      RemoteVideoOutputRequest request;
      {
        std::unique_lock<std::mutex> lock(controlMutex);
        controlCv.wait(lock, [&] { return exiting || desiredRevision != applied; });
        if (exiting) break;
        applied = desiredRevision;
        request = desired;
      }
      teardown(/*sendDelete=*/true);
      if (!request.enabled) {
        setStatus([&](RemoteVideoOutputStatus& s) {
          s = RemoteVideoOutputStatus{};
          s.revision = applied;
          s.webrtcAvailable = true;
        });
        log("[remote-video] disabled");
        continue;
      }
      runEnabled(request, applied);
      // runEnabled returns on a new request (or shutdown) with media stopped
      // only when the request changed; teardown above handles the rest.
    }
    teardown(true);
  }

  // 409 superseded: a newer publish already won at the ingest. Not a failure:
  // release this attempt (no Location, so no DELETE) and wait for the next
  // request without reporting "failed" or retrying.
  void parkSuperseded(uint64_t rev) {
    log("[remote-video] superseded: a newer publish already won; this attempt ended quietly");
    teardown(true);
    setStatus([&](RemoteVideoOutputStatus& s) {
      s.state = "off";
      s.reason = "whip-superseded";
      s.error.clear();
      s.videoKbpsOut = s.audioKbpsOut = s.videoFpsOut = 0;
      s.nextRetryInMs = 0;
    });
    while (!waitOrMoved(rev, 1000)) {
    }
  }

  void failParked(const std::string& reason, const std::string& sentence, uint64_t rev) {
    log("[remote-video] FAILED reason=" + reason + ": " + sentence);
    teardown(true);
    setStatus([&](RemoteVideoOutputStatus& s) {
      s.revision = rev;
      s.state = "failed";
      s.retryable = isRetryableParkedReason(reason);
      s.reason = reason;
      s.error = sentence;
      s.videoKbpsOut = s.audioKbpsOut = s.videoFpsOut = 0;
      s.nextRetryInMs = 0;
    });
    // Parked until the next set-remote-video-output.
    while (!waitOrMoved(rev, 1000)) {
    }
  }

  void runEnabled(const RemoteVideoOutputRequest& request, uint64_t rev) {
    const auto redacted = redactWhipUrl(request.whipUrl);
    setStatus([&](RemoteVideoOutputStatus& s) {
      s = RemoteVideoOutputStatus{};
      s.revision = rev;
      s.enabled = true;
      s.webrtcAvailable = true;
      s.state = "starting";
      s.whipUrl = redacted;
      s.bearerTokenSet = !request.bearerToken.empty();
      s.fps = request.fps;
      s.videoKbps = request.videoKbps;
      s.targetKbps = request.videoKbps;
      s.tracks = trackNames(request);
    });
    log(formatLog("[remote-video] starting whip=%s %dx%d@%d %dkbps tracks=%s%s%s token=%s", redacted.c_str(),
                  request.width, request.height, request.fps, request.videoKbps, request.multiview ? "multiview " : "",
                  request.programAudio ? "pgm-audio " : "", request.monitorAudio ? "monitor-audio" : "",
                  request.bearerToken.empty() ? "none" : "set"));
    controller.reset(request.videoKbps);
    appliedKbps = request.videoKbps;
    // Per-session counters: every enable starts from zero.
    for (auto* c : {&videoFramesSent, &droppedOverflow, &droppedWaitingIdr, &droppedNotConnected, &droppedSendFailed,
                    &droppedAudioNotConnected, &droppedAudioBadFormat, &droppedAudioTrackClosed, &droppedAudioPacerOverflow,
                    &droppedAudioPacerRefused, &droppedAudioSendFailed, &droppedTestLoss, &keyframeRequests})
      c->store(0);
    callbackMaxNs.store(0);
    bridge->remb.store(-1);
    bridge->keyframeWanted.store(false);

    // 1. The shared multiview encode: a session is taken (or refused) BEFORE
    // anything is published, so an exhausted machine fails by name at once.
    if (request.multiview) {
      if (!options.hub) {
        failParked("no-multiview-encoder", "This core has no multiview encoder hub.", rev);
        return;
      }
      hubFailed.store(false);
      MultiviewEncodeHub::Consumer consumer;
      consumer.name = "whip";
      consumer.profile.width = request.width;
      consumer.profile.height = request.height;
      consumer.profile.fps = request.fps;
      consumer.profile.bitrateKbps = request.videoKbps;
      // 1 s, the same as the SRT output, so attaching or detaching SRT never
      // restarts the shared encode (a GOP change needs a new session).
      consumer.profile.gopSeconds = 1.0;
      consumer.profile.pictureWaitMs = request.pictureWaitMs;
      consumer.onUnit = [this](const MultiviewEncodedUnit& unit) { onUnit(unit); };
      consumer.onFailure = [this](const std::string& reason, const std::string& sentence) {
        {
          std::lock_guard<std::mutex> lock(hubFailureMutex);
          hubFailureReason = reason;
          hubFailureSentence = sentence;
        }
        hubFailed.store(true);
        controlCv.notify_all();
      };
      hubConsumer.store(options.hub->attach(std::move(consumer)));
      sharedEncode.store(false);
      sharedEncodeLogged = false;
      // Bounded by the hub's own picture wait (+ the encoder start); the
      // forever form still leaves at once on a new request.
      const bool forever = request.pictureWaitMs < 0;
      const auto deadline = Clock::now() + std::chrono::milliseconds(forever ? 0 : request.pictureWaitMs + 6000);
      for (;;) {
        if (takeHubFailure(rev)) return;
        if (revisionMoved(rev)) return;
        if (options.hub->consumerStatus(hubConsumer.load()).state == "running") break;
        if (!forever && Clock::now() > deadline) {
          failParked("encoder-start-timeout", "The shared multiview encoder did not start in time.", rev);
          return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
    if (options.audioTaps && request.programAudio) {
      options.audioTaps->program.requestDrain();
      ownsProgram.store(true, std::memory_order_release);
      options.audioTaps->program.wanted.store(true, std::memory_order_release);
    }
    if (options.audioTaps && request.monitorAudio) {
      options.audioTaps->monitor.requestDrain();
      ownsMonitor.store(true, std::memory_order_release);
      options.audioTaps->monitor.wanted.store(true, std::memory_order_release);
    }
    wakeAudio();

    // 2. Connect, publish, supervise; reconnect with backoff on network loss.
    int attempt = 0;
    for (;;) {
      if (revisionMoved(rev)) return;
      std::string reason, sentence;
      const auto outcome = connectOnce(request, rev, reason, sentence);
      if (outcome == Outcome::Moved) return;
      if (outcome == Outcome::HubFailed) return;
      if (outcome == Outcome::Superseded) {
        parkSuperseded(rev);
        return;
      }
      if (outcome == Outcome::Permanent) {
        failParked(reason, sentence, rev);
        return;
      }
      if (outcome == Outcome::Live) {
        attempt = 0;
        const auto ended = superviseLive(request, rev, reason, sentence);
        if (ended == Outcome::Moved || ended == Outcome::HubFailed) return;
      }
      // Retry (network loss, ICE/DTLS failure, 5xx).
      teardown(true, /*keepHub=*/true);
      const int delay = whipReconnectDelayMs(attempt++);
      log(formatLog("[remote-video] RECONNECTING reason=%s in %d ms: %s", reason.c_str(), delay, sentence.c_str()));
      setStatus([&](RemoteVideoOutputStatus& s) {
        s.state = "reconnecting";
        s.reason = reason;
        s.error = sentence;
        s.nextRetryInMs = delay;
        s.reconnects += 1;
        s.videoKbpsOut = s.audioKbpsOut = s.videoFpsOut = 0;
      });
      const auto until = Clock::now() + std::chrono::milliseconds(delay);
      while (Clock::now() < until) {
        if (takeHubFailure(rev)) return;
        if (waitOrMoved(rev, 100)) return;
        setStatus([&](RemoteVideoOutputStatus& s) {
          s.nextRetryInMs = std::max<int64_t>(
              0, std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count());
        });
      }
    }
  }

  bool takeHubFailure(uint64_t rev) {
    if (!hubFailed.exchange(false)) return false;
    std::string reason, sentence;
    {
      std::lock_guard<std::mutex> lock(hubFailureMutex);
      reason = hubFailureReason;
      sentence = hubFailureSentence;
    }
    failParked(reason, sentence, rev);
    return true;
  }

  enum class Outcome { Live, Retry, Permanent, Moved, HubFailed, Superseded };

  Outcome connectOnce(const RemoteVideoOutputRequest& request, uint64_t rev, std::string& reason,
                      std::string& sentence) {
    setStatus([&](RemoteVideoOutputStatus& s) {
      s.state = "connecting";
      s.nextRetryInMs = 0;
    });
    auto s = std::make_shared<Session>();
    try {
      rtc::Configuration config;
      for (const auto& ice : request.iceServers) config.iceServers.emplace_back(ice);
      config.disableAutoNegotiation = true;
      config.mtu = 1280;
      s->pc = std::make_shared<rtc::PeerConnection>(config);
      std::weak_ptr<Session> weak = s;
      const std::shared_ptr<Signal> sig = signal;
      s->pc->onStateChange([sig, weak](rtc::PeerConnection::State state) {
        if (auto self = weak.lock()) {
          self->pcState.store(static_cast<int>(state));
          if (state == rtc::PeerConnection::State::Connected) self->everConnected.store(true);
        }
        sig->cv.notify_all();
      });
      s->pc->onIceStateChange([sig, weak](rtc::PeerConnection::IceState state) {
        if (auto self = weak.lock()) {
          self->iceState.store(static_cast<int>(state));
          if (state == rtc::PeerConnection::IceState::Connected || state == rtc::PeerConnection::IceState::Completed)
            self->everIceConnected.store(true);
        }
        sig->cv.notify_all();
      });
      s->pc->onGatheringStateChange([sig, weak](rtc::PeerConnection::GatheringState state) {
        if (auto self = weak.lock()) self->gathering.store(static_cast<int>(state));
        sig->cv.notify_all();
      });
      std::random_device rd;
      s->clock = RemoteMediaClock(remoteSteadyNowNs());
      const std::string streamId = "corevideo-multiview";  // video + Program audio: one lip-sync group
      if (request.multiview) {
        const uint32_t ssrc = rd() | 1u;
        rtc::Description::Video video("multiview", rtc::Description::Direction::SendOnly);
        video.addH264Codec(kVideoPayloadType, std::string(kH264Fmtp));
        video.addSSRC(ssrc, std::string(kCname), streamId, std::string("multiview"));
        s->video = s->pc->addTrack(video);
        s->videoConfig = std::make_shared<rtc::RtpPacketizationConfig>(ssrc, kCname, kVideoPayloadType,
                                                                       rtc::H264RtpPacketizer::ClockRate);
        s->videoBase = rd();
        s->videoConfig->startTimestamp = s->videoBase;
        s->videoConfig->timestamp = s->videoBase;
        auto observer = std::make_shared<RtcpObserver>(
            ssrc, s->videoFb,
            [b = bridge] { b->wantKeyframe(); },
            [b = bridge](int64_t bps) { b->remb.store(bps); });
        auto packetizer = std::make_shared<rtc::H264RtpPacketizer>(rtc::NalUnit::Separator::StartSequence,
                                                                   s->videoConfig, kRtpMaxFragment);
        observer->addToChain(packetizer);
        observer->addToChain(std::make_shared<ClockedSenderReport>(s->videoConfig, s->clock, 90000, s->videoBase,
                                                                   s->videoFb));
        observer->addToChain(std::make_shared<rtc::RtcpNackResponder>(2048));
        if (options.testOutgoingLossFraction > 0)
          observer->addToChain(std::make_shared<TestLossInjector>(options.testOutgoingLossFraction, &droppedTestLoss));
        s->video->setMediaHandler(observer);
      }
      const auto addOpus = [&](const char* mid, uint8_t pt, int kbps, const std::string& msid) {
        auto t = std::make_unique<OpusTrack>(mid);
        const uint32_t ssrc = rd() | 1u;
        rtc::Description::Audio audio(mid, rtc::Description::Direction::SendOnly);
        audio.addOpusCodec(pt, std::string(kOpusFmtp));
        audio.addSSRC(ssrc, std::string(kCname), msid, std::string(mid));
        t->track = s->pc->addTrack(audio);
        t->config = std::make_shared<rtc::RtpPacketizationConfig>(ssrc, kCname, pt, 48000);
        t->base = rd();
        t->config->startTimestamp = t->base;
        t->config->timestamp = t->base;
        auto observer = std::make_shared<RtcpObserver>(ssrc, t->fb, nullptr, nullptr);
        observer->addToChain(std::make_shared<rtc::OpusRtpPacketizer>(t->config));
        observer->addToChain(std::make_shared<ClockedSenderReport>(t->config, s->clock, 48000, t->base, t->fb));
        t->track->setMediaHandler(observer);
        int error = 0;
        // CELT-only low-delay mode: 2.5 ms look-ahead instead of 6.5, full band,
        // the right trade for monitoring at these bitrates.
        t->encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error);
        if (!t->encoder || error != OPUS_OK) throw std::runtime_error("opus_encoder_create failed");
        opus_encoder_ctl(t->encoder, OPUS_SET_BITRATE(kbps * 1000));
        opus_encoder_ctl(t->encoder, OPUS_SET_COMPLEXITY(8));
        return t;
      };
      if (request.programAudio)
        s->program = addOpus("pgm-audio", kProgramAudioPayloadType, kProgramOpusKbps, streamId);
      if (request.monitorAudio)
        s->monitor = addOpus("monitor-audio", kMonitorAudioPayloadType, kMonitorOpusKbps, "corevideo-monitor");
      {
        std::lock_guard<std::mutex> lock(sessionMutex);
        session = s;
      }
      sessionEpoch.fetch_add(1);
      wakeAudio();
      wakeMedia();
      s->pc->setLocalDescription(rtc::Description::Type::Offer);
    } catch (const std::exception& ex) {
      reason = "webrtc-setup-failed";
      sentence = std::string("The WebRTC peer connection could not be created: ") + ex.what();
      return Outcome::Permanent;
    }

    // Gather candidates (bounded), then send the complete offer: WHIP without
    // trickle, so one POST carries everything.
    const auto gatherDeadline = Clock::now() + std::chrono::milliseconds(options.gatherTimeoutMs);
    while (s->gathering.load() != static_cast<int>(rtc::PeerConnection::GatheringState::Complete) &&
           Clock::now() < gatherDeadline) {
      if (takeHubFailure(rev)) return Outcome::HubFailed;
      if (waitOrMoved(rev, 20)) return Outcome::Moved;
    }
    const auto local = s->pc->localDescription();
    if (!local) {
      reason = "webrtc-setup-failed";
      sentence = "No local SDP offer was produced.";
      return Outcome::Retry;
    }
    WhipHttpRequest post;
    post.method = "POST";
    post.url = request.whipUrl;
    post.contentType = "application/sdp";
    post.body = std::string(*local);
    post.bearerToken = request.bearerToken;
    if (revisionMoved(rev)) return Outcome::Moved;  // never start a POST for a stale request or at exit
    const auto postAt = Clock::now();
    const auto response = http->send(post);
    post.bearerToken.assign(post.bearerToken.size(), '\0');
    const bool hasAnswer = response.body.find("v=0") != std::string::npos;
    const auto verdict = classifyWhipResponse(response.status, !response.transportError.empty(), hasAnswer,
                                              !response.location.empty());
    if (verdict.kind == WhipFailureKind::None) {
      // Record the resource first, so even a stale success is DELETEd (with the
      // token that created it) by the teardown that follows.
      s->location = resolveWhipLocation(request.whipUrl, response.location);
      s->bearerToken = request.bearerToken;
    }
    // A newer request arrived while this POST was out: its answer (or 409, or a
    // cancelled transfer) belongs to a stale attempt and ends it quietly.
    if (revisionMoved(rev)) return Outcome::Moved;
    if (verdict.kind == WhipFailureKind::Superseded) {
      reason = verdict.reason;
      sentence = "A newer publish from this CVP already won; this attempt ended.";
      return Outcome::Superseded;
    }
    if (verdict.kind != WhipFailureKind::None) {
      reason = verdict.reason;
      sentence = response.transportError.empty()
                     ? "The WHIP endpoint answered HTTP " + std::to_string(response.status) + "."
                     : "The WHIP endpoint could not be reached (" + response.transportError + ").";
      if (verdict.reason == "whip-no-location") sentence = "The WHIP endpoint answered without a Location header.";
      if (verdict.reason == "whip-no-answer") sentence = "The WHIP endpoint answered without an SDP answer.";
      if (response.status == 401 || response.status == 403)
        sentence += " The bearer token was refused (missing, wrong or expired).";
      return verdict.kind == WhipFailureKind::Permanent ? Outcome::Permanent : Outcome::Retry;
    }
    setStatus([&](RemoteVideoOutputStatus& st) { st.sessionUrl = redactWhipUrl(s->location); });
    try {
      s->pc->setRemoteDescription(rtc::Description(response.body, rtc::Description::Type::Answer));
    } catch (const std::exception& ex) {
      reason = "whip-bad-answer";
      sentence = std::string("The WHIP answer SDP was refused: ") + ex.what();
      return Outcome::Retry;
    }
    // ICE + DTLS, bounded.
    const auto connectDeadline = postAt + std::chrono::milliseconds(options.connectTimeoutMs);
    for (;;) {
      const auto state = static_cast<rtc::PeerConnection::State>(s->pcState.load());
      if (state == rtc::PeerConnection::State::Connected) break;
      if (state == rtc::PeerConnection::State::Failed || state == rtc::PeerConnection::State::Closed ||
          Clock::now() > connectDeadline) {
        reason = s->everIceConnected.load() ? "dtls-failed" : "ice-failed";
        sentence = s->everIceConnected.load()
                       ? "ICE connected but the DTLS handshake with the WHIP server did not complete."
                       : "ICE found no working path to the WHIP server (firewall or UDP blocked?).";
        return Outcome::Retry;
      }
      if (takeHubFailure(rev)) return Outcome::HubFailed;
      if (waitOrMoved(rev, 20)) return Outcome::Moved;
    }
    const auto connectMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - postAt).count();
    needKeyframe.store(true);
    live.store(true, std::memory_order_release);
    requestKeyframe();  // a fresh IDR so the first picture decodes at once
    setStatus([&](RemoteVideoOutputStatus& st) {
      st.state = "live";
      st.reason.clear();
      st.error.clear();
      st.connects += 1;
      st.connectMs = connectMs;
    });
    log(formatLog("[remote-video] live session=%s connect=%lldms", redactWhipUrl(s->location).c_str(),
                  static_cast<long long>(connectMs)));
    return Outcome::Live;
  }

  Outcome superviseLive(const RemoteVideoOutputRequest& request, uint64_t rev, std::string& reason,
                        std::string& sentence) {
    std::shared_ptr<Session> s;
    {
      std::lock_guard<std::mutex> lock(sessionMutex);
      s = session;
    }
    auto lastStats = Clock::now();
    uint64_t lastVideoBytes = 0, lastAudioBytes = 0, lastFrames = videoFramesSent.load();
    Clock::time_point disconnectedSince{};
    for (;;) {
      if (takeHubFailure(rev)) return Outcome::HubFailed;
      if (waitOrMoved(rev, 100)) return Outcome::Moved;
      const auto state = static_cast<rtc::PeerConnection::State>(s->pcState.load());
      if (state == rtc::PeerConnection::State::Failed || state == rtc::PeerConnection::State::Closed) {
        reason = "ice-failed";
        sentence = "The connection to the WHIP server was lost (ICE failed).";
        return Outcome::Retry;
      }
      // A peer that has been sending RTCP and then goes silent is gone (an SFU
      // restart, a vanished viewer side) long before ICE consent expires
      // (~30 s): reconnect after 10 s of silence.
      int64_t lastRtcp = 0;
      for (const auto* fbp : {s->videoFb.get(), s->program ? s->program->fb.get() : nullptr,
                              s->monitor ? s->monitor->fb.get() : nullptr}) {
        if (!fbp) continue;
        std::lock_guard<std::mutex> lock(const_cast<TrackFeedback*>(fbp)->mutex);
        lastRtcp = std::max(lastRtcp, fbp->lastRtcpMs);
      }
      if (lastRtcp > 0 && steadyMs() - lastRtcp > 10000) {
        reason = "peer-silent";
        sentence = "The WHIP server stopped sending RTCP for 10 s; the session is gone.";
        return Outcome::Retry;
      }
      if (state == rtc::PeerConnection::State::Disconnected) {
        if (disconnectedSince == Clock::time_point{}) disconnectedSince = Clock::now();
        if (Clock::now() - disconnectedSince > std::chrono::seconds(5)) {
          reason = "ice-failed";
          sentence = "The connection to the WHIP server has been disconnected for 5 s.";
          return Outcome::Retry;
        }
      } else {
        disconnectedSince = {};
      }
      const auto now = Clock::now();
      const double seconds = std::chrono::duration<double>(now - lastStats).count();
      if (seconds < 1.0) continue;
      lastStats = now;
      // Feedback since the last second.
      double loss = -1;
      RemoteVideoOutputStatus fb;
      uint64_t videoBytes = 0, audioBytes = 0;
      if (s->video) {
        std::lock_guard<std::mutex> lock(s->videoFb->mutex);
        if (s->videoFb->newReport) {
          loss = s->videoFb->latest.fractionLost / 256.0;
          fb.packetLossPct = loss * 100.0;
          fb.cumulativeLost = s->videoFb->latest.cumulativeLost;
          s->videoFb->newReport = false;
        }
        fb.rttMs = s->videoFb->rttMs;
        fb.nackCount = s->videoFb->nack;
        fb.nackLostPackets = s->videoFb->nackLost;
        fb.pliCount = s->videoFb->pli;
        fb.firCount = s->videoFb->fir;
        videoBytes = s->videoFb->rtpBytes;
      }
      for (auto* t : {s->program.get(), s->monitor.get()}) {
        if (!t) continue;
        std::lock_guard<std::mutex> lock(t->fb->mutex);
        audioBytes += t->fb->rtpBytes;
        if (fb.rttMs < 0 && t->fb->rttMs >= 0) fb.rttMs = t->fb->rttMs;
      }
      if (const int64_t r = bridge->remb.exchange(-1); r >= 0) {
        controller.onRemb(static_cast<int>(r / 1000));
        fb.rembKbps = r / 1000;
      }
      if (request.multiview) {
        controller.onSecond(loss);
        // Every second, not only when the target moves: a session that was
        // shared (rate refused) and is now owned alone must receive the target
        // the controller reached meanwhile, even if loss keeps it unchanged.
        if (controller.targetKbps() != appliedKbps || sharedEncode.load()) {
          if (applyTarget())
            log(formatLog("[remote-video] congestion: loss=%.1f%% target=%d kbps", loss * 100.0,
                          controller.targetKbps()));
        }
      }
      const auto hub = options.hub && hubConsumer.load() ? options.hub->consumerStatus(hubConsumer.load())
                                                          : MultiviewEncodeHubStatus{};
      const uint64_t frames = videoFramesSent.load();
      setStatus([&](RemoteVideoOutputStatus& st) {
        st.pcState = pcStateName(static_cast<rtc::PeerConnection::State>(s->pcState.load()));
        st.iceState = iceStateName(static_cast<rtc::PeerConnection::IceState>(s->iceState.load()));
        st.videoKbpsOut = static_cast<double>(videoBytes - lastVideoBytes) * 8.0 / 1000.0 / seconds;
        st.audioKbpsOut = static_cast<double>(audioBytes - lastAudioBytes) * 8.0 / 1000.0 / seconds;
        st.videoFpsOut = static_cast<double>(frames - lastFrames) / seconds;
        if (fb.packetLossPct >= 0) {
          st.packetLossPct = fb.packetLossPct;
          st.cumulativeLost = fb.cumulativeLost;
        }
        st.rttMs = fb.rttMs;
        st.nackCount = fb.nackCount;
        st.nackLostPackets = fb.nackLostPackets;
        st.pliCount = fb.pliCount;
        st.firCount = fb.firCount;
        if (fb.rembKbps >= 0) st.rembKbps = fb.rembKbps;
        st.targetKbps = controller.targetKbps();
        fillCounters(st, hub);
      });
      lastVideoBytes = videoBytes;
      lastAudioBytes = audioBytes;
      lastFrames = frames;
    }
  }

  // Review finding 4: congestion control may change only an encode session this
  // publisher owns alone. On a shared session (an SRT output with the identical
  // profile) the hub refuses and WHIP stays at the shared rate: it never lowers
  // another output's picture. Returns true when the rate was applied.
  bool applyTarget() {
    if (!options.hub || !hubConsumer.load()) return false;
    if (options.hub->setBitrate(hubConsumer.load(), controller.targetKbps())) {
      appliedKbps = controller.targetKbps();
      sharedEncode.store(false);
      sharedEncodeLogged = false;
      return true;
    }
    sharedEncode.store(true);
    if (!sharedEncodeLogged) {
      sharedEncodeLogged = true;
      log(formatLog("[remote-video] congestion control inactive: the encode is shared with another output at the "
                    "same profile; staying at %d kbps", options.hub->consumerStatus(hubConsumer.load()).active.bitrateKbps));
    }
    return false;
  }

  void fillCounters(RemoteVideoOutputStatus& st, const MultiviewEncodeHubStatus& hub) {
    st.encodeMsAvg = hub.encodeMsAvg;
    st.encodeMsP95 = hub.encodeMsP95;
    st.encodeMsMax = hub.encodeMsMax;
    st.liveGpuEncoders = hub.liveGpuEncoders;
    st.sharedEncodeConsumers = hub.consumers;
    st.sharedEncode = sharedEncode.load() || hub.consumers > 1;
    if (st.sharedEncode) st.targetKbps = hub.active.bitrateKbps;
    st.recordingActive = hub.recordingActive;
    st.probeSessionCeiling = hub.probeSessionCeiling;
    st.bitrateChangesRefused = hub.bitrateChangesRefused;
    st.keyframeRequests = keyframeRequests.load();
    st.videoFramesSent = videoFramesSent.load();
    std::shared_ptr<Session> s;
    {
      std::lock_guard<std::mutex> lock(sessionMutex);
      s = session;
    }
    if (s && s->program) st.programAudioFramesSent = s->program->framesSent.load();
    if (s && s->monitor) st.monitorAudioFramesSent = s->monitor->framesSent.load();
    st.droppedVideoQueueOverflow = droppedOverflow.load();
    st.droppedVideoWaitingForIdr = droppedWaitingIdr.load();
    st.droppedVideoNotConnected = droppedNotConnected.load();
    st.droppedVideoSendFailed = droppedSendFailed.load();
    st.droppedAudioNotConnected = droppedAudioNotConnected.load();
    st.droppedAudioBadFormat = droppedAudioBadFormat.load();
    st.droppedAudioTrackClosed = droppedAudioTrackClosed.load();
    st.droppedAudioPacerOverflow = droppedAudioPacerOverflow.load();
    st.droppedAudioPacerRefused = droppedAudioPacerRefused.load();
    st.droppedAudioSendFailed = droppedAudioSendFailed.load();
    st.droppedAudioRingFull =
        options.audioTaps ? options.audioTaps->program.dropped() + options.audioTaps->monitor.dropped() : 0;
    st.droppedTestLoss = droppedTestLoss.load();
    st.encoderCallbackMaxUs = static_cast<double>(callbackMaxNs.load()) / 1000.0;
  }

  // Closes the PeerConnection and DELETEs the WHIP session. keepHub: a
  // reconnect keeps the encode session (and the taps) so the retry cannot
  // lose its NVENC session to another output in the meantime.
  void teardown(bool sendDelete, bool keepHub = false) {
    live.store(false, std::memory_order_release);
    std::shared_ptr<Session> s;
    {
      std::lock_guard<std::mutex> lock(sessionMutex);
      s.swap(session);
    }
    if (s) {
      if (sendDelete && !s->location.empty()) {
        WhipHttpRequest del;
        del.method = "DELETE";
        del.url = s->location;
        del.bearerToken = s->bearerToken;
        del.timeoutMs = 1500;  // total: disable and exit never wait longer
        // #1698: a later request never abandons this DELETE. Cancelling it
        // (a disable then a quick re-enable) left the old session live at the
        // ingest, and the next publish could be refused 409. Bounded by its
        // 1.5 s timeout, which the deadline still enforces.
        del.cancellable = false;
        const auto response = http->send(del);
        del.bearerToken.assign(del.bearerToken.size(), '\0');
        // 404 = the ingest already retired it: success. Never an error, never retried.
        log(formatLog("[remote-video] DELETE session=%s status=%d %s", redactWhipUrl(s->location).c_str(),
                      response.status, whipDeleteOutcome(response.status, !response.transportError.empty())));
      }
      try {
        if (s->pc) s->pc->close();
      } catch (const std::exception&) {
      }
      // Explicit hand-off: the audio thread borrows a session for one pump and the media thread for one batch;
      // wait until both have handed `s` back, so ~PeerConnection runs here (the control thread), never on the
      // audio or media thread.
      sessionEpoch.fetch_add(1);
      wakeAudio();
      wakeMedia();
      std::unique_lock<std::mutex> lock(sessionMutex);
      sessionCv.wait(lock, [&] { return audioHeld != s.get() && mediaHeld != s.get(); });
    }
    if (!keepHub) {
      if (hubConsumer != 0 && options.hub) {
        options.hub->detach(hubConsumer);
        hubConsumer = 0;
      }
      if (options.audioTaps && ownsProgram.exchange(false))
        options.audioTaps->program.wanted.store(false, std::memory_order_release);
      if (options.audioTaps && ownsMonitor.exchange(false))
        options.audioTaps->monitor.wanted.store(false, std::memory_order_release);
      std::lock_guard<std::mutex> lock(mediaMutex);
      units.clear();
      unitBytes = 0;
      dropToKeyframe = false;
    }
  }
};

WhipPublisher::WhipPublisher(WhipPublisherOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {
  impl_->setStatus([](RemoteVideoOutputStatus& s) { s.webrtcAvailable = true; });
}

WhipPublisher::~WhipPublisher() = default;

bool WhipPublisher::available() { return true; }

RemoteVideoValidation WhipPublisher::configure(const RemoteVideoOutputRequest& request) {
  auto validation = validateRemoteVideoRequest(request);
  if (!validation.ok) {
    impl_->log("[remote-video] refused reason=" + validation.reason + ": " + validation.message);
    return validation;
  }
  {
    std::lock_guard<std::mutex> lock(impl_->controlMutex);
    impl_->desired = request;
    validation.revision = ++impl_->desiredRevision;
    // Whatever the control thread is waiting on over HTTP belongs to the old
    // request: abandon it now (finding 6). #1675: abandon it BEFORE the
    // control thread can see the new request. The cancel used to run after
    // the notify, so under load the control thread could already have adopted
    // this request and started its teardown DELETE, and the cancel meant for
    // the old request killed this request's own DELETE: the ingest never heard
    // the session end. With the cancel inside the lock, every request the
    // control thread sends for the new revision starts after it.
    impl_->http->cancelInFlight();
  }
  impl_->controlCv.notify_all();
  return validation;
}

RemoteVideoOutputStatus WhipPublisher::status() const {
  std::lock_guard<std::mutex> lock(impl_->statusMutex);
  return impl_->published;
}

#else  // !COREVIDEO_HAS_WEBRTC

struct WhipPublisher::Impl {
  WhipPublisherOptions options;
  mutable std::mutex mutex;
  RemoteVideoOutputStatus status;
  uint64_t revision = 0;
};

WhipPublisher::WhipPublisher(WhipPublisherOptions options) : impl_(std::make_unique<Impl>()) {
  impl_->options = std::move(options);
}

WhipPublisher::~WhipPublisher() = default;

bool WhipPublisher::available() { return false; }

RemoteVideoValidation WhipPublisher::configure(const RemoteVideoOutputRequest& request) {
  auto validation = validateRemoteVideoRequest(request);
  if (!validation.ok) return validation;
  if (!request.enabled) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->status = RemoteVideoOutputStatus{};
    impl_->status.revision = validation.revision = ++impl_->revision;
    return validation;
  }
  const std::string sentence =
      "This core was built without WebRTC (COREVIDEO_WITH_WEBRTC=OFF), so it cannot publish over WHIP.";
  ::corevideo::core::nativeLogf("[remote-video] FAILED reason=webrtc-unavailable: %s\n", sentence.c_str());
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->status = RemoteVideoOutputStatus{};
  impl_->status.revision = validation.revision = ++impl_->revision;
  impl_->status.enabled = true;
  impl_->status.state = "failed";
  impl_->status.reason = "webrtc-unavailable";
  impl_->status.error = sentence;
  impl_->status.whipUrl = redactWhipUrl(request.whipUrl);
  impl_->status.bearerTokenSet = !request.bearerToken.empty();
  impl_->status.fps = request.fps;
  impl_->status.videoKbps = request.videoKbps;
  impl_->status.tracks = trackNames(request);
  return validation;
}

RemoteVideoOutputStatus WhipPublisher::status() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->status;
}

#endif

}  // namespace corevideo::modules
