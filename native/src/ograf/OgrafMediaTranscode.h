#pragma once

// OGraf lane 2 Task 7b (the path Task 7a picked, option b): MP4 media inside a
// graphic plays from a WebM copy made when its revision enters the cache, with
// the FFmpeg CVP already ships (the #1670 precedent: a playable copy, the
// original untouched). Video AV1 (or VP9), audio Opus; Chromium's standard build
// decodes both. One job at a time on its own below-normal thread; each output is
// written as <output>.partial and renamed. Encoders are tried in order (hardware
// first) until one succeeds.

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace corevideo::ograf {

struct TranscodeJob {
  std::filesystem::path source, output;
};

// The FFmpeg argument lists tried for one job (argv after the executable), in order.
std::vector<std::vector<std::string>> transcodeLadder(const std::filesystem::path& source,
                                                      const std::filesystem::path& partialOutput);
// MP4-family files (by extension) that get a WebM copy.
bool isOgrafMp4Media(const std::filesystem::path& file);

class OgrafMediaTranscode {
 public:
  // Runs `ffmpeg` with `args`; returns its exit code. Tests replace it.
  using Runner = std::function<int(const std::filesystem::path& ffmpeg, const std::vector<std::string>& args)>;
  explicit OgrafMediaTranscode(std::filesystem::path ffmpeg, Runner runner = {});
  ~OgrafMediaTranscode();
  OgrafMediaTranscode(const OgrafMediaTranscode&) = delete;
  OgrafMediaTranscode& operator=(const OgrafMediaTranscode&) = delete;

  void enqueue(const std::string& revision, std::vector<TranscodeJob> jobs);
  void cancel(const std::string& revision);
  // "" (unknown) | "ready" | "preparing media <n>/<m>" | "media failed: <reason>"
  std::string state(const std::string& revision) const;

 private:
  struct Revision {
    std::vector<TranscodeJob> jobs;
    size_t done = 0;
    std::string failure;
    bool cancelled = false;
  };
  void run();

  std::filesystem::path ffmpeg_;
  Runner runner_;
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::map<std::string, Revision> revisions_;
  std::deque<std::string> queue_;
  bool stopping_ = false;
  std::thread thread_;
};

}  // namespace corevideo::ograf
