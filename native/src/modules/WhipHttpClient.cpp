#include "modules/WhipHttpClient.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace corevideo::modules {
namespace {

#if defined(_WIN32)

std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

std::string narrow(const wchar_t* s, size_t length) {
  if (!s || length == 0) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, s, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, s, static_cast<int>(length), out.data(), n, nullptr, nullptr);
  return out;
}

struct InternetHandle {
  HINTERNET h = nullptr;
  InternetHandle() = default;
  explicit InternetHandle(HINTERNET handle) : h(handle) {}
  ~InternetHandle() {
    if (h) WinHttpCloseHandle(h);
  }
  InternetHandle(const InternetHandle&) = delete;
  InternetHandle& operator=(const InternetHandle&) = delete;
};

std::string headerString(HINTERNET request, DWORD query, DWORD* index = WINHTTP_NO_HEADER_INDEX) {
  DWORD bytes = 0;
  WinHttpQueryHeaders(request, query, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER, &bytes, index);
  if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes == 0) return {};
  std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 1, L'\0');
  if (!WinHttpQueryHeaders(request, query, WINHTTP_HEADER_NAME_BY_INDEX, buffer.data(), &bytes, index)) return {};
  return narrow(buffer.data(), bytes / sizeof(wchar_t));
}

// WinHTTP's own timeouts are per phase (resolve, connect, send, receive), so a
// slow server could hold a "8 s" request for ~4x that. Each request here has ONE
// total deadline instead, enforced by closing its request handle from a
// watchdog, which makes the blocked synchronous call return
// ERROR_WINHTTP_OPERATION_CANCELLED. cancelInFlight() does the same at once
// (finding 6: disable and app exit never wait on a hanging ingest).
class WinHttpWhipClient final : public IWhipHttpClient {
 public:
  WhipHttpResponse send(const WhipHttpRequest& request) override {
    WhipHttpResponse response;
    const std::wstring url = widen(request.url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256] = {};
    wchar_t path[2048] = {};
    wchar_t extra[2048] = {};
    parts.lpszHostName = host;
    parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &parts)) {
      response.transportError = "invalid-url";
      return response;
    }
    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    const int totalMs = std::max(200, request.timeoutMs);
    uint64_t startGeneration = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      startGeneration = cancelGeneration_;
    }
    InternetHandle session(WinHttpOpen(L"CoreVideoPro-WHIP/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.h) {
      response.transportError = winError("WinHttpOpen");
      return response;
    }
    WinHttpSetTimeouts(session.h, totalMs, totalMs, totalMs, totalMs);
    InternetHandle connection(WinHttpConnect(session.h, host, parts.nPort, 0));
    if (!connection.h) {
      response.transportError = winError("WinHttpConnect");
      return response;
    }
    std::wstring object = std::wstring(path) + extra;
    if (object.empty()) object = L"/";
    const std::wstring method = widen(request.method);
    HINTERNET handle = WinHttpOpenRequest(connection.h, method.c_str(), object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
    if (!handle) {
      response.transportError = winError("WinHttpOpenRequest");
      return response;
    }
    if (request.testPauseBeforeRegisterMs > 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(request.testPauseBeforeRegisterMs));
    // Register the request so cancelInFlight() and the deadline can close it.
    // A cancel that arrived since this request started (the generation moved)
    // aborts it here, before any network wait.
    uint64_t ticket = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (request.cancellable && cancelGeneration_ != startGeneration) {
        WinHttpCloseHandle(handle);
        response.transportError = "cancelled";
        return response;
      }
      current_ = handle;
      currentCancellable_ = request.cancellable;
      ticket = ++ticket_;
      cancelled_ = false;
    }
    std::mutex doneMutex;
    std::condition_variable doneCv;
    bool done = false;
    std::thread watchdog([&, ticket] {
      std::unique_lock<std::mutex> lock(doneMutex);
      if (!doneCv.wait_for(lock, std::chrono::milliseconds(totalMs), [&] { return done; })) closeCurrent(ticket, false);
    });
    perform(handle, request, response);
    {
      std::lock_guard<std::mutex> lock(doneMutex);
      done = true;
    }
    doneCv.notify_all();
    watchdog.join();
    bool cancelled = false, timedOut = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (current_ == handle && ticket_ == ticket) {
        WinHttpCloseHandle(handle);  // still ours: close it here
        current_ = nullptr;
      }
      cancelled = cancelled_ && ticket_ == ticket;
      timedOut = timedOut_ && ticket_ == ticket;
      timedOut_ = false;
    }
    if (cancelled) {
      response.status = 0;
      response.transportError = "cancelled";
    } else if (timedOut && response.status == 0) {
      response.transportError = "timeout after " + std::to_string(totalMs) + " ms";
    }
    return response;
  }

  // Sticky for every request already started: one in flight is closed now,
  // one still setting up aborts when it registers (the generation moved).
  // Requests started after the cancel are unaffected.
  void cancelInFlight() override {
    uint64_t ticket = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++cancelGeneration_;
      ticket = ticket_;
      // #1698: a request sent with cancellable=false (a teardown DELETE) is
      // left to finish; its own deadline still closes it.
      if (current_ && !currentCancellable_) return;
    }
    closeCurrent(ticket, true);
  }

 private:
  static std::string winError(const char* step) {
    return std::string(step) + " failed (win32 " + std::to_string(GetLastError()) + ")";
  }

  void closeCurrent(uint64_t ticket, bool cancelled) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!current_ || ticket_ != ticket) return;
    WinHttpCloseHandle(current_);  // unblocks the synchronous call on the other thread
    current_ = nullptr;
    if (cancelled) cancelled_ = true;
    else timedOut_ = true;
  }

  void perform(HINTERNET handle, const WhipHttpRequest& request, WhipHttpResponse& response) {
    // The ingest decides where the session lives; never follow a redirect with
    // the bearer token to somewhere else.
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    std::wstring headers;
    if (!request.contentType.empty()) headers += L"Content-Type: " + widen(request.contentType) + L"\r\n";
    if (!request.bearerToken.empty()) headers += L"Authorization: Bearer " + widen(request.bearerToken) + L"\r\n";
    const BOOL sent = WinHttpSendRequest(handle, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                                         headers.empty() ? 0 : static_cast<DWORD>(-1L),
                                         request.body.empty() ? WINHTTP_NO_REQUEST_DATA
                                                              : const_cast<char*>(request.body.data()),
                                         static_cast<DWORD>(request.body.size()),
                                         static_cast<DWORD>(request.body.size()), 0);
    // Wipe the header copy that held the token.
    std::fill(headers.begin(), headers.end(), L'\0');
    if (!sent) {
      response.transportError = winError("WinHttpSendRequest");
      return;
    }
    if (!WinHttpReceiveResponse(handle, nullptr)) {
      response.transportError = winError("WinHttpReceiveResponse");
      return;
    }
    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &size, WINHTTP_NO_HEADER_INDEX);
    response.status = static_cast<int>(status);
    response.location = headerString(handle, WINHTTP_QUERY_LOCATION);
    response.contentType = headerString(handle, WINHTTP_QUERY_CONTENT_TYPE);
    response.etag = headerString(handle, WINHTTP_QUERY_ETAG);
    for (DWORD index = 0;;) {
      const DWORD before = index;
      auto link = headerString(handle, WINHTTP_QUERY_LINK, &index);
      if (link.empty() || index == before) break;
      response.links.push_back(std::move(link));
    }
    constexpr size_t kMaxBody = 256 * 1024;  // an SDP answer is a few KB
    for (;;) {
      DWORD available = 0;
      if (!WinHttpQueryDataAvailable(handle, &available) || available == 0) break;
      std::vector<char> chunk(available);
      DWORD read = 0;
      if (!WinHttpReadData(handle, chunk.data(), available, &read) || read == 0) break;
      response.body.append(chunk.data(), read);
      if (response.body.size() > kMaxBody) {
        response.transportError = "response-too-large";
        break;
      }
    }
  }

  std::mutex mutex_;
  HINTERNET current_ = nullptr;
  bool currentCancellable_ = true;  // the registered request honours cancelInFlight() (#1698)
  uint64_t ticket_ = 0;
  uint64_t cancelGeneration_ = 0;
  bool cancelled_ = false;
  bool timedOut_ = false;
};

#else

class UnsupportedWhipClient final : public IWhipHttpClient {
 public:
  WhipHttpResponse send(const WhipHttpRequest&) override {
    WhipHttpResponse response;
    response.transportError = "whip-http-unsupported-platform";
    return response;
  }
};

#endif

}  // namespace

std::unique_ptr<IWhipHttpClient> createPlatformWhipHttpClient() {
#if defined(_WIN32)
  return std::make_unique<WinHttpWhipClient>();
#else
  return std::make_unique<UnsupportedWhipClient>();
#endif
}

}  // namespace corevideo::modules
