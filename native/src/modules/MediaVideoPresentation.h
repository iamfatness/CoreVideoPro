#pragma once
#include "modules/Interfaces.h"
#include <deque>
#include <functional>

namespace corevideo::modules {
// #1577. What a clip's audio is doing, for the A1 media strip. `Unknown`: the
// decoder cannot say, or has not opened the clip's audio yet. `None`: the file
// has no audio track (silent by nature, not a fault). `Converting`: the
// platform decoder refused the audio and a playable copy is being made (the
// clip is silent until it is ready). `Unavailable`: no decoder could play it.
enum class MediaAudioStatus { Unknown, Ok, None, Converting, Unavailable };
inline const char* mediaAudioStatusName(MediaAudioStatus status) {
  switch (status) {
    case MediaAudioStatus::Ok: return "ok";
    case MediaAudioStatus::None: return "none";
    case MediaAudioStatus::Converting: return "converting";
    case MediaAudioStatus::Unavailable: return "unavailable";
    case MediaAudioStatus::Unknown: break;
  }
  return "unknown";
}
// #1590. How a clip's picture is decoded, published per media source as
// `mediaSources[].videoDecode`. `Hardware`: the platform decoder hands GPU
// frames (Windows: DXVA through Media Foundation) that reach the compositor
// with no CPU copy. `Software`: decoded and colour-converted on the CPU (no
// GPU decoder for the codec, no GPU compositor, or the FFmpeg fallback).
// `Unknown`: nothing decoded yet, a still image, or a decoder that cannot say.
enum class MediaVideoDecode { Unknown, Hardware, Software };
inline const char* mediaVideoDecodeName(MediaVideoDecode decode) {
  switch (decode) {
    case MediaVideoDecode::Hardware: return "hardware";
    case MediaVideoDecode::Software: return "software";
    case MediaVideoDecode::Unknown: break;
  }
  return "unknown";
}
struct ScheduledMediaVideo {
  VideoFrame frame;
  int64_t due100ns = 0;
};
// Optional private decode capability: prefetch yields immutable pixels before
// they become due; only the render consumer chooses presentation time.
class IMediaVideoPrefetch {
 public:
  virtual ~IMediaVideoPrefetch() = default;
  virtual void setMediaWakeCallback(std::function<void()> callback) {}
  virtual std::vector<ScheduledMediaVideo> prefetchMediaVideo(
      const MediaDecodeRequest& request, int64_t nowMs) = 0;
  // Carries a play/pause change to the decoder's playback clock at `nowMs`
  // without reading anything. The owned worker calls it on every transition,
  // so a paused clip's clock freezes (and resumes) at a known instant even
  // though nothing is prefetched while it is paused.
  virtual void syncMediaClock(const MediaDecodeRequest& request, int64_t nowMs) {
    (void)request;
    (void)nowMs;
  }
  // Optional transport telemetry (#535 slice 3b). -1 = the decoder cannot say,
  // which is NOT the same as 0 — a source bus snapshot must never report a
  // position or duration it did not measure.
  virtual int64_t playbackPositionMs() const { return -1; }
  virtual int64_t mediaDurationMs() const { return -1; }
  // END OF STREAM, from the decoder — evidence, not a guess. The owner used to
  // infer "ended" from "no new frameId for 500 ms with an empty queue", which
  // is indistinguishable from a cold open (a Media Foundation open is 95-250 ms
  // and the FFmpeg fallback spawns a process), from an FFmpeg resume-ladder
  // attempt, or from a loaded box. A decoder that genuinely reached the end of
  // its media says so here; one that cannot say returns false and is judged by
  // the owner's much longer backstop instead. NEVER true for a loop — a loop
  // reopens at EOS and has no end.
  virtual bool mediaEnded() const { return false; }
  // False ONLY once the decoder KNOWS the asset has no picture (an audio bed:
  // the file opened and has no video track). Such an asset presents one fixed
  // picture for its whole life, so the owner's "no new frame" backstop must
  // measure its audio instead. Default true: every decoder that cannot say is
  // judged exactly as before.
  virtual bool mediaHasVideo() const { return true; }
  // False while the decoder KNOWS its audio has not ended: its audio reader has
  // not yet reported the end of the track. An empty audio poll is then a
  // reader that is behind (an asynchronous reader says Pending while it
  // decodes), NOT the end of the clip's audio, and the owner must not end the
  // clip on it. Default true: a decoder that cannot say is judged by the empty
  // poll exactly as before.
  virtual bool mediaAudioEnded() const { return true; }
  // #1322. Called by the owner on every worker pass while a clip is CUED (not
  // playing, never yet rolled). A decoder that can opens its audio reader at
  // the clip's start and buffers its first windows, emitting NOTHING, so the
  // Take is heard from the first sample instead of losing the reader's open
  // time. Bounded by the decoder. Default: nothing (the reader opens on the
  // first playing poll, as before).
  virtual void primeMediaAudio(const MediaDecodeRequest&) {}
  // Lossless cold cut. True when the clip's first audio window is buffered from
  // its start, or there is nothing to wait for: no audio track, an audio open
  // that failed, or audio that ended. False while the audio reader is still
  // opening or decoding its first window. The owner reads it after each
  // primeMediaAudio call. Default true: a decoder that cannot say never holds
  // a cut.
  virtual bool mediaAudioReady() const { return true; }
  // #1577. The clip's audio status (see MediaAudioStatus), published per media
  // source in the snapshot. Default Unknown: a decoder that cannot say shows
  // nothing on the strip.
  virtual MediaAudioStatus mediaAudioStatus() const { return MediaAudioStatus::Unknown; }
  // #1590. How the clip's picture is being decoded (see MediaVideoDecode).
  virtual MediaVideoDecode mediaVideoDecode() const { return MediaVideoDecode::Unknown; }
  // Why the picture is decoded in software (empty otherwise), for the UI and
  // the log: "residency-budget: ...", "no GPU compositor", the codec refusal.
  virtual std::string mediaVideoDecodeReason() const { return {}; }
};
// Every gate below is hasContent(), not hasPixels() (N4): a media frame may be
// a native GPU image with no CPU payload (the Mac zero-copy decoder, and the
// Windows hardware decode path since #1590). Frames with CPU pixels take the
// same branch as before.
class MediaVideoPresentation {
 public:
  bool hasRoom() const { return queued_.size() < 3; }
  void push(ScheduledMediaVideo sample) {
    if (!hasRoom() || !sample.frame.hasContent()) return;
    if (hasIdentity_ && sample.frame.frameId == lastFrameId_) return;
    hasIdentity_ = true; lastFrameId_ = sample.frame.frameId;
    queued_.push_back(std::move(sample));
  }
  const VideoFrame& select(int64_t target100ns) {
    while (!queued_.empty() && queued_.front().due100ns <= target100ns) {
      current_ = std::move(queued_.front().frame); queued_.pop_front();
      stale_ = false;
    }
    return current_;
  }
  // A paused clip: keep showing the frame that is on air and do not advance,
  // whatever the queued due times say. With nothing on air yet (a cue poster),
  // the first prepared frame is shown and then held.
  // A STALE held frame (markStale: it belongs to an earlier decoder instance)
  // is shown only until the new decoder's first frame arrives, which then
  // replaces it (#1413): a cue poster is always the clip's own frame 0.
  const VideoFrame& hold() {
    if ((!current_.hasContent() || stale_) && !queued_.empty()) {
      current_ = std::move(queued_.front().frame); queued_.pop_front();
      stale_ = false;
    }
    return current_;
  }
  // Resume: frames prepared before the pause were scheduled against the old
  // epoch. Re-time them by the paused duration (the same shift the playback
  // clock applies to its epoch) so the next image is the clip's next frame,
  // on time. Dropping them instead would skip up to a queue's worth of frames
  // on every resume, because the reader has already moved past them.
  // A cue hand-over (T1.11 / #449): this decoder is being re-keyed onto a new
  // playback identity, so its clock is about to be replaced and the frames
  // queued against the old epoch can never come due — keeping them would freeze
  // the clip on its poster forever. Drop them; KEEP `current_`, because that
  // held poster is exactly what stops Program showing a placeholder while the
  // decoder refills from the running clock. `hasIdentity_` is cleared too: the
  // refilled frames may restart their ids on the new identity, and the dedup
  // must not mistake the first of them for a repeat of the last old one.
  void dropQueued() { queued_.clear(); hasIdentity_ = false; }
  // RestartCued / Ended->Play (#1413): a NEW decoder instance starts at 0. The
  // held frame stays on screen (no placeholder) but it is the earlier run's
  // picture, not this decoder's: it no longer counts as a ready picture
  // (hasFreshPicture) and the first frame the new decoder delivers replaces it.
  // The queue was the earlier decoder's: dropped.
  void markStale() { stale_ = current_.hasContent(); dropQueued(); }
  // The selected picture belongs to the current decoder instance.
  bool hasFreshPicture() const { return current_.hasContent() && !stale_; }
  void shift(int64_t delta100ns) { for (auto& sample : queued_) sample.due100ns += delta100ns; }
  const VideoFrame& current() const { return current_; }
  bool hasFrame() const { return current_.hasContent() || !queued_.empty(); }
  size_t queued() const { return queued_.size(); }
  // Decoder-owner metadata maintenance only. Does not change playout times,
  // queue membership or frame order; the render selector never calls this.
  void refreshPrepared(const std::function<void(VideoFrame&)>& refresh) {
    if (current_.hasContent()) refresh(current_);
    for (auto& sample : queued_) refresh(sample.frame);
  }
 private:
  std::deque<ScheduledMediaVideo> queued_;
  VideoFrame current_;
  bool stale_ = false;  // current_ is an earlier decoder instance's frame (markStale)
  bool hasIdentity_ = false;
  int64_t lastFrameId_ = 0;
};
} // namespace corevideo::modules
