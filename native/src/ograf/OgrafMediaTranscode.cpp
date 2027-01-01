#include "ograf/OgrafMediaTranscode.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace corevideo::ograf {
namespace fs = std::filesystem;

namespace {

std::string utf8(const fs::path& path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

#if defined(_WIN32)
std::wstring quoteArgument(const std::wstring& argument) {
  std::wstring out = L"\"";
  size_t backslashes = 0;
  for (const wchar_t c : argument) {
    if (c == L'\\') {
      ++backslashes;
      continue;
    }
    if (c == L'"') out.append(backslashes * 2 + 1, L'\\');
    else out.append(backslashes, L'\\');
    backslashes = 0;
    out += c;
  }
  out.append(backslashes * 2, L'\\');
  return out + L"\"";
}

// FFmpeg as a child, below normal priority, no window, output discarded.
int runFfmpeg(const fs::path& ffmpeg, const std::vector<std::string>& args) {
  std::wstring commandLine = quoteArgument(ffmpeg.wstring());
  for (const auto& argument : args) {
    commandLine += L" " + quoteArgument(fs::path(std::u8string(argument.begin(), argument.end())).wstring());
  }
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(ffmpeg.wstring().c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &startup, &process)) {
    return -1;
  }
  CloseHandle(process.hThread);
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hProcess);
  return static_cast<int>(code);
}
#else
int runFfmpeg(const fs::path&, const std::vector<std::string>&) { return -1; }
#endif

}  // namespace

bool isOgrafMp4Media(const fs::path& file) {
  std::string ext = utf8(file.extension());
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext == ".mp4" || ext == ".m4v" || ext == ".mov" || ext == ".m4a" || ext == ".aac";
}

std::vector<std::vector<std::string>> transcodeLadder(const fs::path& source, const fs::path& partialOutput) {
  const std::string in = utf8(source);
  const std::string out = utf8(partialOutput);
  const std::vector<std::string> audio = {"-c:a", "libopus", "-b:a", "160k", "-ar", "48000"};
  const auto job = [&](std::vector<std::string> decode, std::vector<std::string> video) {
    std::vector<std::string> args = {"-hide_banner", "-loglevel", "error", "-nostdin", "-y"};
    args.insert(args.end(), decode.begin(), decode.end());
    args.insert(args.end(), {"-i", in, "-map", "0:v?", "-map", "0:a?"});
    args.insert(args.end(), video.begin(), video.end());
    args.insert(args.end(), audio.begin(), audio.end());
    args.insert(args.end(), {"-f", "webm", out});
    return args;
  };
  // Hardware first (the #1670 encoder-fallback order), then software.
  return {
      job({"-hwaccel", "d3d11va"}, {"-c:v", "av1_nvenc", "-preset", "p5", "-b:v", "8M"}),
      job({"-hwaccel", "qsv"}, {"-c:v", "av1_qsv", "-b:v", "8M"}),
      job({"-hwaccel", "d3d11va"}, {"-c:v", "av1_amf", "-b:v", "8M"}),
      job({}, {"-c:v", "libsvtav1", "-preset", "10", "-crf", "35"}),
      job({}, {"-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "8M"}),
  };
}

OgrafMediaTranscode::OgrafMediaTranscode(fs::path ffmpeg, Runner runner)
    : ffmpeg_(std::move(ffmpeg)), runner_(runner ? std::move(runner) : Runner(runFfmpeg)) {
  thread_ = std::thread([this] { run(); });
}

OgrafMediaTranscode::~OgrafMediaTranscode() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void OgrafMediaTranscode::enqueue(const std::string& revision, std::vector<TranscodeJob> jobs) {
  {
    std::lock_guard lock(mutex_);
    if (revisions_.contains(revision)) return;
    revisions_[revision].jobs = std::move(jobs);
    queue_.push_back(revision);
  }
  wake_.notify_all();
}

void OgrafMediaTranscode::cancel(const std::string& revision) {
  std::lock_guard lock(mutex_);
  if (auto it = revisions_.find(revision); it != revisions_.end()) it->second.cancelled = true;
}

std::string OgrafMediaTranscode::state(const std::string& revision) const {
  std::lock_guard lock(mutex_);
  const auto it = revisions_.find(revision);
  if (it == revisions_.end()) return {};
  const Revision& r = it->second;
  if (!r.failure.empty()) return "media failed: " + r.failure;
  if (r.done >= r.jobs.size()) return "ready";
  return "preparing media " + std::to_string(r.done) + "/" + std::to_string(r.jobs.size());
}

void OgrafMediaTranscode::run() {
  std::unique_lock lock(mutex_);
  for (;;) {
    wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
    if (stopping_) return;
    const std::string revision = queue_.front();
    queue_.pop_front();
    for (;;) {
      Revision& r = revisions_[revision];
      if (r.cancelled || r.done >= r.jobs.size() || !r.failure.empty() || stopping_) break;
      const TranscodeJob job = r.jobs[r.done];
      lock.unlock();
      fs::path partial = job.output;
      partial += ".partial";
      std::error_code ec;
      bool ok = false;
      std::string tried;
      for (const auto& args : transcodeLadder(job.source, partial)) {
        fs::remove(partial, ec);
        const int code = runner_(ffmpeg_, args);
        const auto encoder = std::find(args.begin(), args.end(), std::string("-c:v"));
        tried += (tried.empty() ? "" : ", ") + (encoder != args.end() ? *(encoder + 1) : std::string("?")) + " exit " +
                 std::to_string(code);
        if (code == 0 && fs::is_regular_file(partial, ec) && fs::file_size(partial, ec) > 0) {
          fs::rename(partial, job.output, ec);
          ok = !ec;
          break;
        }
        {
          std::lock_guard check(mutex_);
          if (stopping_ || revisions_[revision].cancelled) break;
        }
      }
      fs::remove(partial, ec);
      lock.lock();
      Revision& after = revisions_[revision];
      if (ok) {
        ++after.done;
      } else {
        after.failure = utf8(job.source.filename()) + " (" + tried + ")";
        std::fprintf(stderr, "[ograf] media copy failed for %s: %s\n", utf8(job.source).c_str(), tried.c_str());
      }
    }
  }
}

}  // namespace corevideo::ograf
