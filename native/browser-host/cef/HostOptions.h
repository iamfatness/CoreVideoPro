#pragma once

// The CEF browser host's command line (OGraf lane 1, Task 4, #1571; spec
// docs/superpowers/specs/2026-12-24-ograf-cef-design.md §8.1-8.2; plan
// docs/superpowers/plans/2026-12-24-cef-browser-host-lane1.md Task 4).
//
// Header-only and portable (no Win32, no CEF) so the native test suite checks it
// on every platform (native/tests/BrowserSourceTest.cpp, HostOptions.*).
//
//   --url <u> --width <w> --height <h>            always; 16..4096 pixels
//   Clocked ring (the core drives every frame; all four or none):
//     --core-pid <pid> --ordinal <n> --generation <g> --adapter-luid <high>:<low>
//     The host writes the frame ring named by browserring::*Name(pid, n, g)
//     (src/modules/BrowserFrameRing.h) and answers each doorbell with one outcome.
//     <high>:<low> is the core's render adapter LUID, both parts decimal
//     (LUID.HighPart is signed, LowPart unsigned). The host passes them to
//     Chromium as --use-adapter-luid=<high>,<low>, also decimal: Chromium's GPU
//     process stops on hex (spike 2026-12-25).
//   BGRA bridge (transitional, Task 4 only; Task 5 deletes it):
//     --shm <name> [--fps <f>]   the BR-1 command line the core still spawns
//     with. The host also writes one BGRA copy of every painted frame into that
//     BrowserSourceShm segment. With no ring arguments nothing rings a doorbell,
//     so the host clocks itself at --fps (1..60, default 30).
//   Self-test (no core):
//     --free-run-fps <f> --dump-bmp <path> [--dump-after-ms <ms>] [--exit-after-ms <ms>]
//     The host clocks itself at <f> (1..60) and dumps the newest frame as a BMP.
//     Free-run without --dump-bmp is refused: in production only the core's
//     Program clock may drive frames (spec §4).
//
// Exactly one thing drives the frame clock: the core's doorbell (ring arguments,
// no free-run), --free-run-fps (self-test), or --fps (the bridge).

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

namespace corevideo::browserhost {

struct AdapterLuid {
  int32_t high = 0;
  uint32_t low = 0;
};

struct HostOptions {
  std::string url;  // UTF-8, as given
  int width = 0;
  int height = 0;

  // Clocked ring.
  bool clocked = false;
  uint32_t corePid = 0;
  uint32_t ordinal = 0;
  uint64_t generation = 0;
  bool hasAdapterLuid = false;
  AdapterLuid adapterLuid{};

  // BGRA bridge (Task 4 only).
  std::string shmName;
  int fps = 30;

  // Self-test.
  int freeRunFps = 0;
  std::string dumpBmpPath;
  int dumpAfterMs = 6000;
  int exitAfterMs = 0;  // 0 = until stdin EOF / quit
};

namespace detail {

// Whole-string decimal integer in [min, max]; no sign unless min < 0, no hex,
// no trailing text.
template <typename T>
inline bool parseDecimal(const std::string& text, long long min, unsigned long long max, T& out) {
  if (text.empty()) return false;
  std::size_t i = 0;
  bool negative = false;
  if (text[0] == '-') {
    if (min >= 0) return false;
    negative = true;
    i = 1;
  }
  if (i >= text.size()) return false;
  unsigned long long value = 0;
  for (; i < text.size(); ++i) {
    const char c = text[i];
    if (c < '0' || c > '9') return false;
    const unsigned digit = static_cast<unsigned>(c - '0');
    if (value > ((std::numeric_limits<unsigned long long>::max)() - digit) / 10) return false;
    value = value * 10 + digit;
  }
  if (negative) {
    if (value > static_cast<unsigned long long>(-(min + 1)) + 1) return false;
    out = value == 0 ? T{0} : static_cast<T>(-static_cast<long long>(value - 1) - 1);
    return true;
  }
  if (value > max) return false;
  out = static_cast<T>(value);
  return true;
}

}  // namespace detail

// "<high>:<low>", both decimal.
inline bool parseAdapterLuid(const std::string& text, AdapterLuid& out) {
  const auto colon = text.find(':');
  if (colon == std::string::npos || text.find(':', colon + 1) != std::string::npos) return false;
  AdapterLuid luid;
  if (!detail::parseDecimal(text.substr(0, colon), (std::numeric_limits<int32_t>::min)(),
                            static_cast<unsigned long long>((std::numeric_limits<int32_t>::max)()), luid.high)) {
    return false;
  }
  if (!detail::parseDecimal(text.substr(colon + 1), 0, (std::numeric_limits<uint32_t>::max)(), luid.low)) {
    return false;
  }
  out = luid;
  return true;
}

// The value for Chromium's --use-adapter-luid switch: "<high>,<low>" in decimal.
inline std::string useAdapterLuidSwitchValue(const AdapterLuid& luid) {
  return std::to_string(luid.high) + "," + std::to_string(luid.low);
}

// The rate the host clocks itself at, or 0 when the core's doorbell drives it.
inline int frameClockFps(const HostOptions& options) {
  if (options.freeRunFps > 0) return options.freeRunFps;
  if (options.clocked) return 0;
  return options.fps;
}

// `args` excludes argv[0]. On failure returns false and sets `error`.
inline bool parseHostOptions(const std::vector<std::string>& args, HostOptions& out, std::string& error) {
  HostOptions options;
  bool sawCorePid = false, sawOrdinal = false, sawGeneration = false, sawFps = false;
  bool sawWidth = false, sawHeight = false;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    auto value = [&](std::string& into) -> bool {
      if (i + 1 >= args.size()) {
        error = arg + " requires a value";
        return false;
      }
      into = args[++i];
      return true;
    };
    std::string v;
    if (arg == "--url") {
      if (!value(options.url)) return false;
    } else if (arg == "--width" || arg == "--height") {
      if (!value(v)) return false;
      int& target = arg == "--width" ? options.width : options.height;
      if (!detail::parseDecimal(v, 0, 1u << 20, target) || target < 16 || target > 4096) {
        error = "--width/--height must be within 16..4096";
        return false;
      }
      (arg == "--width" ? sawWidth : sawHeight) = true;
    } else if (arg == "--core-pid") {
      if (!value(v)) return false;
      if (!detail::parseDecimal(v, 0, (std::numeric_limits<uint32_t>::max)(), options.corePid) ||
          options.corePid == 0) {
        error = "--core-pid must be a process id";
        return false;
      }
      sawCorePid = true;
    } else if (arg == "--ordinal") {
      if (!value(v)) return false;
      if (!detail::parseDecimal(v, 0, (std::numeric_limits<uint32_t>::max)(), options.ordinal)) {
        error = "--ordinal must be a non-negative integer";
        return false;
      }
      sawOrdinal = true;
    } else if (arg == "--generation") {
      if (!value(v)) return false;
      if (!detail::parseDecimal(v, 0, (std::numeric_limits<uint64_t>::max)(), options.generation)) {
        error = "--generation must be a non-negative integer";
        return false;
      }
      sawGeneration = true;
    } else if (arg == "--adapter-luid") {
      if (!value(v)) return false;
      if (!parseAdapterLuid(v, options.adapterLuid)) {
        error = "--adapter-luid must be <high>:<low> in decimal";
        return false;
      }
      options.hasAdapterLuid = true;
    } else if (arg == "--shm") {
      if (!value(options.shmName)) return false;
      if (options.shmName.empty()) {
        error = "--shm requires a value";
        return false;
      }
    } else if (arg == "--fps") {
      if (!value(v)) return false;
      if (!detail::parseDecimal(v, 0, 1000, options.fps) || options.fps < 1 || options.fps > 60) {
        error = "--fps must be within 1..60";
        return false;
      }
      sawFps = true;
    } else if (arg == "--free-run-fps") {
      if (!value(v)) return false;
      if (!detail::parseDecimal(v, 0, 1000, options.freeRunFps) || options.freeRunFps < 1 ||
          options.freeRunFps > 60) {
        error = "--free-run-fps must be within 1..60";
        return false;
      }
    } else if (arg == "--dump-bmp") {
      if (!value(options.dumpBmpPath)) return false;
    } else if (arg == "--dump-after-ms") {
      if (!value(v)) return false;
      if (!detail::parseDecimal(v, 0, 3'600'000, options.dumpAfterMs)) {
        error = "--dump-after-ms must be within 0..3600000";
        return false;
      }
    } else if (arg == "--exit-after-ms") {
      if (!value(v)) return false;
      if (!detail::parseDecimal(v, 0, 3'600'000, options.exitAfterMs)) {
        error = "--exit-after-ms must be within 0..3600000";
        return false;
      }
    } else {
      error = "unknown argument '" + arg + "'";
      return false;
    }
  }

  if (options.url.empty()) {
    error = "--url is required";
    return false;
  }
  if (!sawWidth) options.width = 1920;
  if (!sawHeight) options.height = 1080;

  const bool anyRing = sawCorePid || sawOrdinal || sawGeneration || options.hasAdapterLuid;
  if (anyRing) {
    const char* missing = !sawCorePid      ? "--core-pid"
                          : !sawOrdinal    ? "--ordinal"
                          : !sawGeneration ? "--generation"
                          : !options.hasAdapterLuid ? "--adapter-luid"
                                                    : nullptr;
    if (missing != nullptr) {
      error = std::string(missing) + " is required with the frame ring arguments";
      return false;
    }
    options.clocked = true;
  }
  if (options.freeRunFps > 0 && options.dumpBmpPath.empty()) {
    error = "free-run is self-test only";
    return false;
  }
  if (sawFps && options.shmName.empty()) {
    error = "--fps is the BGRA bridge's rate and needs --shm";
    return false;
  }
  if (!options.clocked && options.freeRunFps == 0 && options.shmName.empty()) {
    error = "nothing drives the frame clock: pass the frame ring arguments, --shm, or --free-run-fps with --dump-bmp";
    return false;
  }
  out = options;
  return true;
}

}  // namespace corevideo::browserhost
