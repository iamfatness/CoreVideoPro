// corevideo-browser-host — the Windows browser-source host on CEF (OGraf lane 1,
// Task 4, #1571; spec docs/superpowers/specs/2026-12-24-ograf-cef-design.md
// §8.1-8.2; plan docs/superpowers/plans/2026-12-24-cef-browser-host-lane1.md).
// The Mac host is main-macos.mm (WKWebView), unchanged.
//
// One process per render target (the zoom-engine isolation pattern: page content
// never runs inside corevideo-native.exe). The host renders --url windowless with
// CEF, clocks every frame from the core's Program tick (a begin-frame doorbell),
// copies each OnAcceleratedPaint texture GPU to GPU into a ring of 3 named
// keyed-mutex textures and publishes one outcome per begin frame in a shared
// control block (cef/FrameRingWriter.h, src/modules/BrowserFrameRing.h).
//
// Layout (Chromium sandbox on): corevideo-browser-host.exe is CEF's console
// bootstrap (bootstrapc.exe, renamed) and this code is corevideo-browser-host.dll,
// entered through RunConsoleMain. CEF's renderer, GPU and utility subprocesses
// run from the same exe. A build with COREVIDEO_BROWSER_HOST_SANDBOX=OFF links
// this file as a plain exe instead (debugging only; the sandbox is then off).
//
// The command line is cef/HostOptions.h. Exit codes: cef/HostExit.h, mirrored
// for the core in src/modules/BrowserHostExitMessage.h.
//
// --version prints "cef <pinned CEF version>" and exits 0, or 3 when the staged
// runtime is missing or another build. It needs no GPU.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include "include/cef_app.h"
#include "include/cef_browser.h"
#include "include/cef_sandbox_win.h"
#include "include/cef_version.h"
#include "include/cef_version_info.h"

#include "cef/CefHostApp.h"
#include "cef/ControlPipe.h"
#include "cef/FrameRingWriter.h"
#include "cef/HostExit.h"
#include "cef/HostOptions.h"
#include "cef/OsrClient.h"
#include "cef/UiTask.h"
#include "modules/BrowserHostExitMessage.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <system_error>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace cvp = corevideo::browserhost;

// The host and the core read the same numbers.
static_assert(cvp::kExitRuntimeMissing == corevideo::modules::kBrowserHostExitRuntimeMissing);
static_assert(cvp::kExitProfileFolderRefused == corevideo::modules::kBrowserHostExitProfileFolderRefused);
static_assert(cvp::kExitAdapterMismatch == corevideo::modules::kBrowserHostExitAdapterMismatch);
static_assert(cvp::kExitDeviceRemoved == corevideo::modules::kBrowserHostExitDeviceRemoved);

namespace {

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string narrow(const std::wstring& value) {
  if (value.empty()) return {};
  const int needed =
      WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
  std::string out(needed > 0 ? static_cast<size_t>(needed) : 0, '\0');
  if (needed > 0) {
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), out.data(), needed, nullptr,
                        nullptr);
  }
  return out;
}

// The arguments after argv[0], as UTF-8, from the real (wide) command line: a
// URL may carry characters the ANSI code page cannot.
std::vector<std::string> utf8Arguments() {
  std::vector<std::string> args;
  int count = 0;
  LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &count);
  if (wide == nullptr) return args;
  for (int i = 1; i < count; ++i) args.push_back(narrow(wide[i]));
  LocalFree(wide);
  return args;
}

bool hasArgument(const std::vector<std::string>& args, const char* name) {
  for (const auto& arg : args) {
    if (arg == name) return true;
  }
  return false;
}

// libcef.dll is delay-loaded: a missing or broken DLL raises a structured
// exception on the first call instead of a loader dialog. No C++ objects here
// (SEH frame).
bool readRuntimeCefVersion(int out[4]) {
  __try {
    for (int entry = 0; entry < 4; ++entry) out[entry] = cef_version_info(entry);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

// The runtime staged beside the exe is the build the headers pin. 0 or exit 3.
int checkRuntime() {
  int runtime[4] = {};
  if (!readRuntimeCefVersion(runtime)) {
    std::fprintf(stderr, "[browser-host] FATAL CEF runtime missing or failed to load (libcef.dll beside the exe)\n");
    return cvp::kExitRuntimeMissing;
  }
  if (runtime[0] != CEF_VERSION_MAJOR || runtime[1] != CEF_VERSION_MINOR || runtime[2] != CEF_VERSION_PATCH ||
      runtime[3] != CEF_COMMIT_NUMBER) {
    std::fprintf(stderr, "[browser-host] FATAL CEF runtime is %d.%d.%d (commit %d), built against %s\n", runtime[0],
                 runtime[1], runtime[2], runtime[3], CEF_VERSION);
    return cvp::kExitRuntimeMissing;
  }
  return 0;
}

int printVersion() {
  std::printf("cef %s\n", CEF_VERSION);
  std::fflush(stdout);
  return checkRuntime();
}

std::wstring environmentValue(const wchar_t* name) {
  const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
  if (needed == 0) return {};
  std::wstring value(needed, L'\0');
  const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
  if (written == 0 || written >= needed) return {};
  value.resize(written);
  return value;
}

bool isAbsoluteWindowsPath(const std::wstring& path) {
  return path.size() >= 3 && ((path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) ||
                              (path[0] == L'\\' && path[1] == L'\\'));
}

// The profile root (Chromium's cache, cookies and logs for browser sources):
//   COREVIDEO_BROWSER_PROFILE_DIR when set (the test-isolation override; was
//     WEBVIEW2_USER_DATA_FOLDER), used as is;
//   else COREVIDEO_APP_DATA_DIR\browser-host (the shell's app folder override,
//     inherited from the core; isolated runs set it);
//   else %LOCALAPPDATA%\CoreVideoPro\browser-host.
// An override that is set but not an absolute path is refused (exit 5, never
// the owner's folder instead), matching CoreVideoAppData.OverrideRefusal. With
// no usable LOCALAPPDATA (a service profile) the per-user temp folder is used,
// loudly.
std::wstring profileRoot(std::string& refusal) {
  const std::wstring explicitDir = environmentValue(L"COREVIDEO_BROWSER_PROFILE_DIR");
  if (!explicitDir.empty()) {
    if (!isAbsoluteWindowsPath(explicitDir)) {
      refusal = "COREVIDEO_BROWSER_PROFILE_DIR is set but is not an absolute folder path; the browser host did not start";
      return {};
    }
    return explicitDir;
  }
  const std::wstring root = environmentValue(L"COREVIDEO_APP_DATA_DIR");
  if (!root.empty()) {
    if (!isAbsoluteWindowsPath(root)) {
      refusal = "COREVIDEO_APP_DATA_DIR is set but is not an absolute folder path; the browser host did not start";
      return {};
    }
    return root + L"\\browser-host";
  }
  const std::wstring local = environmentValue(L"LOCALAPPDATA");
  if (!local.empty() && isAbsoluteWindowsPath(local)) return local + L"\\CoreVideoPro\\browser-host";
  wchar_t temp[MAX_PATH + 1] = {};
  const DWORD tempLength = GetTempPathW(MAX_PATH + 1, temp);
  const std::wstring tempRoot =
      tempLength > 0 && tempLength <= MAX_PATH ? std::wstring(temp, tempLength) : L"C:\\Windows\\Temp\\";
  std::fprintf(stderr,
               "[browser-host] WARNING LOCALAPPDATA is not set to an absolute folder (a service or task profile); "
               "the browser profile goes to %ls instead\n",
               (tempRoot + L"CoreVideoPro\\browser-host").c_str());
  return tempRoot + L"CoreVideoPro\\browser-host";
}

bool createDirectories(const std::wstring& path) {
  if (CreateDirectoryW(path.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) return true;
  const auto slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos || slash < 3) return false;
  return createDirectories(path.substr(0, slash)) &&
         (CreateDirectoryW(path.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
}

// One root_cache_path per host process: Chromium's process singleton refuses
// a second CEF process on the same one, and every browser source is its own
// host. Persistence rule: a host's profile (cookies, localStorage, cache) is
// keyed by the ORIGIN of the source's URL (scheme://host:port; every file: and
// data: URL shares "local"), so a site gets its own login back across sources
// and restarts, and one site's state never reaches an unrelated page through
// slot reuse. Folder: <root>\cef\<host>-<hash8>[-2..-8] (the suffix when that
// origin is already open in another host), held by a named mutex while the
// host runs. A page that navigates elsewhere stores that origin's state in the
// folder it started in. Folders unused for 30 days are deleted at host start
// (a "last-used" file is touched on every claim; held folders are never
// touched).
constexpr int kSlotsPerOrigin = 8;
constexpr int64_t kProfileRetentionDays = 30;

uint32_t fnv1a(const std::string& text) {
  uint32_t hash = 2166136261u;
  for (const unsigned char c : text) {
    hash ^= c;
    hash *= 16777619u;
  }
  return hash;
}

// "<host>-<hash8>" from the URL's origin.
std::wstring profileKey(const std::string& url) {
  std::string lower;
  for (const char c : url) lower.push_back(static_cast<char>(tolower(static_cast<unsigned char>(c))));
  std::string origin = "local";
  std::string label = "local";
  const auto schemeEnd = lower.find("://");
  if (schemeEnd != std::string::npos && (lower.compare(0, schemeEnd, "http") == 0 ||
                                         lower.compare(0, schemeEnd, "https") == 0)) {
    const auto hostStart = schemeEnd + 3;
    auto hostEnd = lower.find_first_of("/?#", hostStart);
    if (hostEnd == std::string::npos) hostEnd = lower.size();
    std::string authority = lower.substr(hostStart, hostEnd - hostStart);
    const auto at = authority.rfind('@');
    if (at != std::string::npos) authority = authority.substr(at + 1);  // never key on credentials
    origin = lower.substr(0, schemeEnd) + "://" + authority;
    label.clear();
    for (const char c : authority) {
      if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-') label.push_back(c);
      else label.push_back('_');
    }
    if (label.size() > 40) label.resize(40);
    if (label.empty()) label = "host";
  }
  char hash[9];
  std::snprintf(hash, sizeof(hash), "%08x", fnv1a(origin));
  const std::string key = label + "-" + hash;
  return std::wstring(key.begin(), key.end());
}

std::wstring slotLockName(const std::wstring& root, const std::wstring& folder) {
  std::wstring lower = root + L"\\" + folder;
  for (auto& c : lower) c = static_cast<wchar_t>(towlower(c));
  return L"Local\\CoreVideoPro.browser-host.profile." + std::to_wstring(std::hash<std::wstring>{}(lower));
}

bool slotHeld(const std::wstring& root, const std::wstring& folder) {
  HANDLE lock = OpenMutexW(SYNCHRONIZE, FALSE, slotLockName(root, folder).c_str());
  if (lock == nullptr) return false;
  CloseHandle(lock);
  return true;
}

void touchLastUsed(const std::wstring& folder) {
  const HANDLE file = CreateFileW((folder + L"\\last-used").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
}

// Deletes <root>\cef\* folders not used for kProfileRetentionDays and not held.
void pruneProfiles(const std::wstring& root) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path cef = fs::path(root) / L"cef";
  if (!fs::is_directory(cef, ec)) return;
  const auto now = fs::file_time_type::clock::now();
  for (const auto& entry : fs::directory_iterator(cef, ec)) {
    if (!entry.is_directory(ec)) continue;
    const std::wstring folder = entry.path().filename().wstring();
    fs::path stamp = entry.path() / L"last-used";
    auto used = fs::last_write_time(fs::exists(stamp, ec) ? stamp : entry.path(), ec);
    if (ec) continue;
    if (now - used < std::chrono::hours(24 * kProfileRetentionDays)) continue;
    if (slotHeld(root, L"cef\\" + folder)) continue;
    const auto removed = fs::remove_all(entry.path(), ec);
    std::fprintf(stderr, "[browser-host] removed browser profile %ls unused for %lld days (%llu files)%s\n",
                 folder.c_str(), static_cast<long long>(kProfileRetentionDays),
                 static_cast<unsigned long long>(ec ? 0 : removed), ec ? " (failed)" : "");
  }
}

std::wstring claimProfileSlot(const std::wstring& root, const std::string& url, HANDLE& slotLock,
                              std::string& refusal) {
  const std::wstring key = profileKey(url);
  for (int n = 1; n <= kSlotsPerOrigin; ++n) {
    const std::wstring folder = L"cef\\" + key + (n == 1 ? L"" : L"-" + std::to_wstring(n));
    HANDLE lock = CreateMutexW(nullptr, TRUE, slotLockName(root, folder).c_str());
    if (lock == nullptr) continue;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
      CloseHandle(lock);
      continue;
    }
    slotLock = lock;
    return root + L"\\" + folder;
  }
  refusal = std::to_string(kSlotsPerOrigin) + " browser sources from this site are already open; close one first";
  return {};
}

int runHost(void* sandboxInfo) {
  const std::vector<std::string> args = utf8Arguments();
  if (hasArgument(args, "--version")) return printVersion();

  // Every process (browser and CEF subprocesses) needs the runtime.
  if (const int code = checkRuntime(); code != 0) return code;

  CefMainArgs mainArgs(GetModuleHandleW(nullptr));
  // CEF subprocesses (renderer, GPU, utility) run from this same exe and end here.
  const int subprocessExit = CefExecuteProcess(mainArgs, nullptr, sandboxInfo);
  if (subprocessExit >= 0) return subprocessExit;

  cvp::HostOptions options;
  std::string parseError;
  if (!cvp::parseHostOptions(args, options, parseError)) {
    std::fprintf(stderr, "[browser-host] FATAL bad arguments: %s\n", parseError.c_str());
    std::fprintf(stderr,
                 "usage: corevideo-browser-host --url <u> --width <w> --height <h> --core-pid <pid> --ordinal <n> "
                 "--generation <g> --adapter-luid <high>:<low> [--shm <name> [--fps <f>]] "
                 "[--free-run-fps <f> --dump-bmp <p.bmp> --dump-after-ms <ms> --exit-after-ms <ms>]\n");
    return cvp::kExitStartFailed;
  }

  // The profile folder first: a refused override ends here, before CEF starts.
  std::string refusal;
  const std::wstring root = profileRoot(refusal);
  if (root.empty()) {
    std::fprintf(stderr, "[browser-host] FATAL %s\n", refusal.c_str());
    return cvp::kExitProfileFolderRefused;  // permanent: the adapter does not respawn
  }
  pruneProfiles(root);
  HANDLE slotLock = nullptr;
  std::string slotRefusal;
  const std::wstring profile = claimProfileSlot(root, options.url, slotLock, slotRefusal);
  if (profile.empty()) {
    std::fprintf(stderr, "[browser-host] FATAL %s\n", slotRefusal.c_str());
    return cvp::kExitStartFailed;
  }
  if (!createDirectories(profile)) {
    std::fprintf(stderr, "[browser-host] FATAL the browser profile folder %ls could not be created\n", profile.c_str());
    CloseHandle(slotLock);
    return cvp::kExitStartFailed;
  }
  touchLastUsed(profile);

  // Shared: the stdin reader thread (detached at teardown) may still request an
  // exit after this function returns.
  const auto exitShared = std::make_shared<cvp::HostExit>();
  cvp::HostExit& exit = *exitShared;
  int code = 0;
  {
    cvp::FrameRingWriter writer(options, exit);
    std::string error;
    if (const int createCode = writer.create(error); createCode != 0) {
      std::fprintf(stderr, "[browser-host] FATAL %s\n", error.c_str());
      CloseHandle(slotLock);
      return createCode;
    }

    CefRefPtr<cvp::CefHostApp> app(new cvp::CefHostApp(writer.adapter()));
    const CefSettings settings = cvp::CefHostApp::settings(profile, sandboxInfo != nullptr);
    if (!CefInitialize(mainArgs, settings, app.get(), sandboxInfo)) {
      // Not exit 3: the runtime loaded and matched (checkRuntime). This is CEF
      // refusing to start (profile in use, sandbox or GPU start failure; cef.log
      // in the profile folder has the reason).
      std::fprintf(stderr, "[browser-host] FATAL CefInitialize failed (CEF exit code %d); see %ls\\cef.log\n",
                   CefGetExitCode(), profile.c_str());
      CloseHandle(slotLock);
      return cvp::kExitStartFailed;
    }
    std::fprintf(stderr, "[browser-host] cef %s, sandbox %s, profile %ls, adapter luid %s\n", CEF_VERSION,
                 sandboxInfo != nullptr ? "on" : "OFF", profile.c_str(),
                 cvp::useAdapterLuidSwitchValue(writer.adapter()).c_str());

    CefRefPtr<cvp::OsrClient> client(new cvp::OsrClient(writer, exit, options.width, options.height));
    CefWindowInfo windowInfo;
    windowInfo.SetAsWindowless(nullptr);
    windowInfo.shared_texture_enabled = 1;
    windowInfo.external_begin_frame_enabled = 1;
    CefBrowserSettings browserSettings;
    browserSettings.windowless_frame_rate = 60;
    browserSettings.background_color = 0;  // transparent page background: real alpha
    if (!CefBrowserHost::CreateBrowser(windowInfo, client, options.url, browserSettings, nullptr, nullptr)) {
      client->markNeverCreated();
      exit.request(cvp::kExitStartFailed, "CefBrowserHost::CreateBrowser failed");
    }
    std::fprintf(stderr, "[browser-host] navigating %dx%d %s\n", options.width, options.height, options.url.c_str());

    writer.startClock([](std::function<void()> fn) { cvp::postToUi(std::move(fn)); },
                      [](std::function<void()> fn, int delayMs) { cvp::postToUiDelayed(std::move(fn), delayMs); },
                      [client] { return client->sendBeginFrame(); }, [client] { client->invalidate(); });

    auto control = std::make_unique<cvp::ControlPipe>(exitShared, [client] { client->reload(); });
    control->start();

    const int64_t start = nowMs();
    bool dumped = options.dumpBmpPath.empty();
    while (WaitForSingleObject(exit.event(), 250) == WAIT_TIMEOUT) {
      writer.tick();
      const int64_t elapsed = nowMs() - start;
      if (!dumped && elapsed >= options.dumpAfterMs) {
        dumped = true;
        writer.dump(options.dumpBmpPath);
      }
      if (options.exitAfterMs > 0 && elapsed >= options.exitAfterMs) {
        exit.request(cvp::kExitOk, "--exit-after-ms elapsed");
      }
    }
    code = exit.code();

    // Teardown never hangs the process: if CEF does not shut down in time the
    // host ends anyway with the decided code (the core is waiting on it).
    std::thread([code] {
      Sleep(8000);
      std::fprintf(stderr, "[browser-host] shutdown did not finish in 8 s; terminating (code=%d)\n", code);
      std::fflush(stderr);
      TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
    }).detach();
    control.reset();  // disarms the reload callback (it holds the client)
    writer.stop();    // clock and bridge stopped, writer callbacks dropped
    client->close();  // also covers a browser still being created (closes in OnAfterCreated)
    if (!client->waitClosed(5000)) {
      std::fprintf(stderr, "[browser-host] WARNING the browser did not close in 5 s\n");
    }
    client = nullptr;
    CefShutdown();
  }
  CloseHandle(slotLock);
  std::fprintf(stderr, "[browser-host] exit (code=%d)\n", code);
  std::fflush(stderr);
  return code;
}

}  // namespace

#if defined(COREVIDEO_BROWSER_HOST_BOOTSTRAP)
// Entered by CEF's console bootstrap (corevideo-browser-host.exe = bootstrapc.exe)
// in every process: the browser process and each sandboxed subprocess.
CEF_BOOTSTRAP_EXPORT int RunConsoleMain(int /*argc*/, char* /*argv*/[], void* sandbox_info,
                                        cef_version_info_t* /*version_info*/) {
  return runHost(sandbox_info);
}
#else
int main() { return runHost(nullptr); }
#endif
