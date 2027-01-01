#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#endif

#include "modules/HlsUploadRelay.h"

#include "core/BoundedAsyncLog.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>

namespace corevideo::modules {
namespace {

std::string lowercase(std::string text) {
  for (auto& ch : text) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return text;
}

std::string trim(const std::string& text) {
  const auto first = text.find_first_not_of(" \t");
  if (first == std::string::npos) return {};
  const auto last = text.find_last_not_of(" \t");
  return text.substr(first, last - first + 1);
}

// WinHTTP's values, spelled out so the classification compiles (and is tested)
// on every platform.
constexpr std::uint32_t kWinHttpSecureCertDateInvalid = 12037;
constexpr std::uint32_t kWinHttpSecureCertCnInvalid = 12038;
constexpr std::uint32_t kWinHttpSecureInvalidCa = 12045;
constexpr std::uint32_t kWinHttpSecureCertRevFailed = 12057;
constexpr std::uint32_t kWinHttpSecureChannelError = 12157;
constexpr std::uint32_t kWinHttpSecureInvalidCert = 12169;
constexpr std::uint32_t kWinHttpSecureCertRevoked = 12170;
constexpr std::uint32_t kWinHttpSecureFailure = 12175;
constexpr std::uint32_t kWinHttpSecureCertWrongUsage = 12179;
constexpr std::uint32_t kFlagInvalidCa = 0x00000008;
constexpr std::uint32_t kFlagCertCnInvalid = 0x00000010;
constexpr std::uint32_t kFlagCertDateInvalid = 0x00000020;

}  // namespace

HlsRelayOrigin parseHlsRelayOrigin(const std::string& url) {
  HlsRelayOrigin origin;
  const auto lower = lowercase(url);
  std::size_t at = 0;
  if (lower.rfind("https://", 0) == 0) {
    origin.secure = true;
    at = 8;
  } else if (lower.rfind("http://", 0) == 0) {
    at = 7;
  } else {
    return origin;
  }
  const auto pathStart = url.find_first_of("/?#", at);
  std::string authority = url.substr(at, pathStart == std::string::npos ? std::string::npos : pathStart - at);
  std::string rest = pathStart == std::string::npos ? std::string("/") : url.substr(pathStart);
  if (const auto hash = rest.find('#'); hash != std::string::npos) rest.resize(hash);
  if (rest.empty() || rest.front() != '/') rest.insert(rest.begin(), '/');
  if (const auto userEnd = authority.rfind('@'); userEnd != std::string::npos) {
    origin.userinfo = authority.substr(0, userEnd);
    authority.erase(0, userEnd + 1);
  }
  std::string host = authority;
  std::string portText;
  if (!authority.empty() && authority.front() == '[') {
    const auto close = authority.find(']');
    if (close == std::string::npos) return origin;
    host = authority.substr(1, close - 1);
    if (close + 1 < authority.size()) {
      if (authority[close + 1] != ':') return origin;
      portText = authority.substr(close + 2);
    }
  } else if (const auto colon = authority.rfind(':'); colon != std::string::npos) {
    host = authority.substr(0, colon);
    portText = authority.substr(colon + 1);
  }
  if (host.empty() || host.find_first_of(" \t\r\n/\\") != std::string::npos) return origin;
  int port = origin.secure ? 443 : 80;
  if (!portText.empty()) {
    if (portText.find_first_not_of("0123456789") != std::string::npos || portText.size() > 5) return origin;
    port = std::atoi(portText.c_str());
    if (port <= 0 || port > 65535) return origin;
  }
  origin.host = host;
  origin.port = port;
  origin.pathAndQuery = rest;
  origin.valid = true;
  return origin;
}

std::string hlsRelayLocalUrl(const HlsRelayOrigin& origin, int localPort, const std::string& token) {
  std::string url = "http://";
  if (!origin.userinfo.empty()) url += origin.userinfo + "@";
  url += "127.0.0.1:" + std::to_string(localPort) + "/" + token + origin.pathAndQuery;
  return url;
}

std::optional<std::string> hlsRelayOriginPath(const std::string& requestPath, const std::string& token) {
  if (token.empty()) return std::nullopt;
  const std::string prefix = "/" + token;
  if (requestPath.compare(0, prefix.size(), prefix) != 0) return std::nullopt;
  std::string rest = requestPath.substr(prefix.size());
  if (rest.empty() || (rest.front() != '/' && rest.front() != '?')) return std::nullopt;
  if (rest.front() == '?') rest.insert(rest.begin(), '/');
  return rest;
}

std::optional<HlsRelayRequestHead> parseHlsRelayRequestHead(const std::string& head) {
  HlsRelayRequestHead out;
  auto lineEnd = head.find("\r\n");
  if (lineEnd == std::string::npos) return std::nullopt;
  const std::string requestLine = head.substr(0, lineEnd);
  const auto first = requestLine.find(' ');
  const auto second = first == std::string::npos ? std::string::npos : requestLine.find(' ', first + 1);
  if (first == std::string::npos || second == std::string::npos) return std::nullopt;
  out.method = requestLine.substr(0, first);
  out.path = requestLine.substr(first + 1, second - first - 1);
  if (out.method.empty() || out.path.empty() || requestLine.compare(second + 1, 5, "HTTP/") != 0) return std::nullopt;
  std::size_t at = lineEnd + 2;
  while (at < head.size()) {
    lineEnd = head.find("\r\n", at);
    if (lineEnd == std::string::npos) lineEnd = head.size();
    const std::string line = head.substr(at, lineEnd - at);
    at = lineEnd + 2;
    if (line.empty()) break;
    const auto colon = line.find(':');
    if (colon == std::string::npos || colon == 0) return std::nullopt;
    const std::string name = trim(line.substr(0, colon));
    const std::string value = trim(line.substr(colon + 1));
    const std::string key = lowercase(name);
    if (key == "transfer-encoding") {
      out.chunked = lowercase(value).find("chunked") != std::string::npos;
      continue;
    }
    if (key == "content-length") {
      if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
      out.contentLength = std::strtoull(value.c_str(), nullptr, 10);
      continue;
    }
    if (key == "expect") {
      out.expectContinue = lowercase(value) == "100-continue";
      continue;
    }
    if (key == "host" || key == "connection" || key == "keep-alive" || key == "proxy-connection" ||
        key == "proxy-authorization" || key == "te" || key == "trailer" || key == "upgrade") {
      continue;
    }
    out.forwardHeaders.emplace_back(name, value);
  }
  return out;
}

HlsTlsFailure classifyWinHttpTlsFailure(std::uint32_t error, std::uint32_t secureFlags) {
  if (secureFlags & kFlagCertCnInvalid) return HlsTlsFailure::WrongName;
  if (secureFlags & kFlagCertDateInvalid) return HlsTlsFailure::Expired;
  if (secureFlags & kFlagInvalidCa) return HlsTlsFailure::Untrusted;
  switch (error) {
    case kWinHttpSecureCertCnInvalid:
      return HlsTlsFailure::WrongName;
    case kWinHttpSecureCertDateInvalid:
      return HlsTlsFailure::Expired;
    case kWinHttpSecureInvalidCa:
      return HlsTlsFailure::Untrusted;
    case kWinHttpSecureFailure:
    case kWinHttpSecureChannelError:
    case kWinHttpSecureInvalidCert:
    case kWinHttpSecureCertRevoked:
    case kWinHttpSecureCertRevFailed:
    case kWinHttpSecureCertWrongUsage:
      return HlsTlsFailure::Unspecified;
    default:
      return secureFlags != 0 ? HlsTlsFailure::Unspecified : HlsTlsFailure::None;
  }
}

#if defined(_WIN32)
namespace {

std::wstring widen(const std::string& text) {
  if (text.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>((std::max)(0, size)), L'\0');
  if (size > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
  return out;
}

struct SecureFailureSlot {
  std::uint32_t flags = 0;
};

void CALLBACK onWinHttpStatus(HINTERNET, DWORD_PTR context, DWORD status, LPVOID info, DWORD infoLength) {
  if (status != WINHTTP_CALLBACK_STATUS_SECURE_FAILURE || context == 0 || !info || infoLength < sizeof(DWORD)) return;
  reinterpret_cast<SecureFailureSlot*>(context)->flags |= *static_cast<DWORD*>(info);
}

struct RelayState {
  HlsRelayOrigin origin;
  std::string token;
  HINTERNET session = nullptr;
  std::atomic<bool> stopping{false};
  std::atomic<int> tlsFailure{static_cast<int>(HlsTlsFailure::None)};
  std::atomic<std::int64_t> forwarded{0};
  std::atomic<std::int64_t> failed{0};
  std::atomic<int> active{0};
  std::mutex socketsMutex;
  std::vector<SOCKET> sockets;
  bool wsaStarted = false;

  ~RelayState() {
    if (session) WinHttpCloseHandle(session);
    if (wsaStarted) WSACleanup();
  }
};

constexpr std::size_t kMaxHeadBytes = 16 * 1024;
constexpr int kMaxConnections = 16;

class Connection {
 public:
  Connection(std::shared_ptr<RelayState> state, SOCKET client) : state_(std::move(state)), client_(client) {}

  void serve() {
    const int code = handle();
    if (code > 0) reply(code);
    ::shutdown(client_, SD_SEND);
    {
      std::lock_guard<std::mutex> lock(state_->socketsMutex);
      auto& sockets = state_->sockets;
      sockets.erase(std::remove(sockets.begin(), sockets.end(), client_), sockets.end());
    }
    ::closesocket(client_);
    if (request_) WinHttpCloseHandle(request_);
    if (connect_) WinHttpCloseHandle(connect_);
  }

 private:
  bool fill(std::size_t needed) {
    char chunk[64 * 1024];
    while (buffer_.size() < needed) {
      if (state_->stopping.load()) return false;
      const int got = ::recv(client_, chunk, sizeof(chunk), 0);
      if (got <= 0) return false;
      buffer_.append(chunk, static_cast<std::size_t>(got));
    }
    return true;
  }

  bool readLine(std::string& line) {
    for (;;) {
      const auto end = buffer_.find("\r\n", offset_);
      if (end != std::string::npos) {
        line = buffer_.substr(offset_, end - offset_);
        offset_ = end + 2;
        return true;
      }
      if (buffer_.size() - offset_ > kMaxHeadBytes) return false;
      if (!fill(buffer_.size() + 1)) return false;
    }
  }

  // The next `count` body bytes, into out; false when the client went away.
  bool take(std::size_t count, std::string& out) {
    if (!fill(offset_ + count)) return false;
    out.assign(buffer_, offset_, count);
    offset_ += count;
    if (offset_ > 1024 * 1024) {
      buffer_.erase(0, offset_);
      offset_ = 0;
    }
    return true;
  }

  bool send(const std::string& bytes) {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
      const int wrote = ::send(client_, bytes.data() + sent, static_cast<int>(bytes.size() - sent), 0);
      if (wrote <= 0) return false;
      sent += static_cast<std::size_t>(wrote);
    }
    return true;
  }

  void reply(int code) {
    send("HTTP/1.1 " + std::to_string(code) + " Relayed\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
  }

  bool write(const char* data, std::size_t size) {
    while (size > 0) {
      DWORD wrote = 0;
      const DWORD step = static_cast<DWORD>((std::min)(size, static_cast<std::size_t>(1 << 20)));
      if (!WinHttpWriteData(request_, data, step, &wrote) || wrote == 0) return false;
      data += wrote;
      size -= wrote;
    }
    return true;
  }

  // Returns the status to answer FFmpeg with, or 0 when the connection is gone.
  int handle() {
    std::size_t headEnd = std::string::npos;
    while ((headEnd = buffer_.find("\r\n\r\n")) == std::string::npos) {
      if (buffer_.size() > kMaxHeadBytes) return 431;
      if (!fill(buffer_.size() + 1)) return 0;
    }
    const auto head = parseHlsRelayRequestHead(buffer_.substr(0, headEnd + 4));
    offset_ = headEnd + 4;
    if (!head) return 400;
    const auto originPath = hlsRelayOriginPath(head->path, state_->token);
    if (!originPath) return 404;
    const bool isDelete = head->method == "DELETE";
    if (head->method != "PUT" && head->method != "POST" && !isDelete) return 405;
    if (head->expectContinue && !send("HTTP/1.1 100 Continue\r\n\r\n")) return 0;

    // A certificate this relay has already refused is not asked again: the
    // sender fails the destination and its next run brings a new relay.
    if (state_->tlsFailure.load() != static_cast<int>(HlsTlsFailure::None)) {
      ++state_->failed;
      return 502;
    }

    std::string deleteBody;
    if (isDelete && !readWholeBody(*head, deleteBody)) return 0;

    const auto& origin = state_->origin;
    connect_ = WinHttpConnect(state_->session, widen(origin.host).c_str(), static_cast<INTERNET_PORT>(origin.port), 0);
    if (!connect_) return failRequest(GetLastError());
    const std::wstring method = widen(head->method);
    request_ = WinHttpOpenRequest(connect_, method.c_str(), widen(*originPath).c_str(), nullptr, WINHTTP_NO_REFERER,
                                  WINHTTP_DEFAULT_ACCEPT_TYPES, origin.secure ? WINHTTP_FLAG_SECURE : 0);
    if (!request_) return failRequest(GetLastError());
    // A redirect could downgrade to http or move the upload elsewhere: never.
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(request_, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(&secure_);
    WinHttpSetOption(request_, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context));
    WinHttpSetStatusCallback(request_, &onWinHttpStatus, WINHTTP_CALLBACK_FLAG_SECURE_FAILURE, 0);

    std::string headers;
    for (const auto& [name, value] : head->forwardHeaders) headers += name + ": " + value + "\r\n";
    const bool streamChunked = head->chunked && !isDelete;
    if (streamChunked) headers += "Transfer-Encoding: chunked\r\n";
    const std::wstring wideHeaders = widen(headers);
    DWORD total = 0;
    if (streamChunked) total = WINHTTP_IGNORE_REQUEST_TOTAL_LENGTH;
    else if (isDelete) total = static_cast<DWORD>(deleteBody.size());
    else total = static_cast<DWORD>(head->contentLength.value_or(0));
    if (!WinHttpSendRequest(request_, wideHeaders.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : wideHeaders.c_str(),
                            wideHeaders.empty() ? 0 : static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, total, 0)) {
      return failRequest(GetLastError());
    }

    if (isDelete) {
      if (!deleteBody.empty() && !write(deleteBody.data(), deleteBody.size())) return failRequest(GetLastError());
    } else if (streamChunked) {
      for (;;) {
        std::string sizeLine;
        if (!readLine(sizeLine)) return abandon();
        const std::size_t size = std::strtoull(sizeLine.c_str(), nullptr, 16);
        if (size == 0) {
          std::string trailer;
          while (readLine(trailer) && !trailer.empty()) {
          }
          if (!write("0\r\n\r\n", 5)) return failRequest(GetLastError());
          break;
        }
        std::string data;
        if (!take(size, data)) return abandon();
        std::string crlf;
        if (!take(2, crlf)) return abandon();
        char frame[32];
        const int frameLength = std::snprintf(frame, sizeof(frame), "%zx\r\n", size);
        if (!write(frame, static_cast<std::size_t>(frameLength)) || !write(data.data(), data.size()) ||
            !write("\r\n", 2)) {
          return failRequest(GetLastError());
        }
      }
    } else {
      std::uint64_t remaining = head->contentLength.value_or(0);
      while (remaining > 0) {
        const std::size_t step = static_cast<std::size_t>((std::min)<std::uint64_t>(remaining, 256 * 1024));
        std::string data;
        if (!take(step, data)) return abandon();
        if (!write(data.data(), data.size())) return failRequest(GetLastError());
        remaining -= step;
      }
    }

    if (!WinHttpReceiveResponse(request_, nullptr)) return failRequest(GetLastError());
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(request_, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    for (;;) {  // drain the origin's body so the handle closes cleanly
      DWORD available = 0;
      if (!WinHttpQueryDataAvailable(request_, &available) || available == 0) break;
      std::string sink(available, '\0');
      DWORD read = 0;
      if (!WinHttpReadData(request_, sink.data(), available, &read) || read == 0) break;
    }
    if (status >= 200 && status < 300) ++state_->forwarded;
    else ++state_->failed;
    return status > 0 ? static_cast<int>(status) : 502;
  }

  bool readWholeBody(const HlsRelayRequestHead& head, std::string& out) {
    if (head.chunked) {
      for (;;) {
        std::string sizeLine;
        if (!readLine(sizeLine)) return false;
        const std::size_t size = std::strtoull(sizeLine.c_str(), nullptr, 16);
        if (size == 0) {
          std::string trailer;
          while (readLine(trailer) && !trailer.empty()) {
          }
          return true;
        }
        if (out.size() + size > 1024 * 1024) return false;
        std::string data, crlf;
        if (!take(size, data) || !take(2, crlf)) return false;
        out += data;
      }
    }
    const auto length = head.contentLength.value_or(0);
    if (length > 1024 * 1024) return false;
    return take(static_cast<std::size_t>(length), out);
  }

  int failRequest(DWORD error) {
    ++state_->failed;
    const auto failure = classifyWinHttpTlsFailure(error, secure_.flags);
    if (failure != HlsTlsFailure::None) {
      int expected = static_cast<int>(HlsTlsFailure::None);
      if (state_->tlsFailure.compare_exchange_strong(expected, static_cast<int>(failure))) {
        ::corevideo::core::nativeLogf("[hls-relay] certificate refused by WinHTTP: error=%lu flags=0x%08X host=%s\n",
                                     static_cast<unsigned long>(error), static_cast<unsigned>(secure_.flags),
                                     state_->origin.host.c_str());
      }
    } else {
      ::corevideo::core::nativeLogf("[hls-relay] upload to %s failed: WinHTTP error %lu\n",
                                   state_->origin.host.c_str(), static_cast<unsigned long>(error));
    }
    return 502;
  }

  int abandon() {
    ++state_->failed;
    return 0;  // the client is gone: nothing to answer
  }

  std::shared_ptr<RelayState> state_;
  SOCKET client_;
  std::string buffer_;
  std::size_t offset_ = 0;
  HINTERNET connect_ = nullptr;
  HINTERNET request_ = nullptr;
  SecureFailureSlot secure_;
};

class WindowsHlsUploadRelay final : public HlsUploadRelay {
 public:
  WindowsHlsUploadRelay(std::shared_ptr<RelayState> state, SOCKET listener, std::string localUrl)
      : state_(std::move(state)), listener_(listener), localUrl_(std::move(localUrl)) {
    acceptor_ = std::thread([state = state_, listener = listener_] { acceptLoop(state, listener); });
  }

  ~WindowsHlsUploadRelay() override {
    state_->stopping.store(true);
    ::closesocket(listener_);
    if (acceptor_.joinable()) acceptor_.join();
    // Connections own a reference to the state and finish on their own; closing
    // their sockets ends any read they are blocked in.
    std::lock_guard<std::mutex> lock(state_->socketsMutex);
    for (const auto socket : state_->sockets) ::shutdown(socket, SD_BOTH);
  }

  std::string localUrl() const override { return localUrl_; }
  HlsTlsFailure tlsFailure() const override { return static_cast<HlsTlsFailure>(state_->tlsFailure.load()); }
  std::int64_t forwardedRequests() const override { return state_->forwarded.load(); }
  std::int64_t failedRequests() const override { return state_->failed.load(); }

 private:
  static void acceptLoop(std::shared_ptr<RelayState> state, SOCKET listener) {
    while (!state->stopping.load()) {
      const SOCKET client = ::accept(listener, nullptr, nullptr);
      if (client == INVALID_SOCKET) return;  // the listener closed
      DWORD timeoutMs = 30000;
      ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
      ::setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
      if (state->active.load() >= kMaxConnections) {
        const char* busy = "HTTP/1.1 503 Relayed\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        ::send(client, busy, static_cast<int>(std::strlen(busy)), 0);
        ::closesocket(client);
        continue;
      }
      {
        std::lock_guard<std::mutex> lock(state->socketsMutex);
        state->sockets.push_back(client);
      }
      ++state->active;
      std::thread([state, client] {
        Connection(state, client).serve();
        --state->active;
      }).detach();
    }
  }

  std::shared_ptr<RelayState> state_;
  SOCKET listener_;
  std::string localUrl_;
  std::thread acceptor_;
};

std::string randomToken() {
  std::random_device random;
  char text[33];
  for (int i = 0; i < 4; ++i) std::snprintf(text + i * 8, 9, "%08x", static_cast<unsigned>(random()));
  return std::string(text, 32);
}

}  // namespace

std::unique_ptr<HlsUploadRelay> startHlsUploadRelay(const std::string& originUrl, std::string& error) {
  auto state = std::make_shared<RelayState>();
  state->origin = parseHlsRelayOrigin(originUrl);
  if (!state->origin.valid) {
    error = "The HLS playlist URL could not be read.";
    return nullptr;
  }
  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    error = "Windows sockets are unavailable.";
    return nullptr;
  }
  state->wsaStarted = true;
  state->session = WinHttpOpen(L"CoreVideoPro", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0);
  if (!state->session) {
    state->session = WinHttpOpen(L"CoreVideoPro", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                 WINHTTP_NO_PROXY_BYPASS, 0);
  }
  if (!state->session) {
    error = "WinHTTP is unavailable (error " + std::to_string(GetLastError()) + ").";
    return nullptr;
  }
  WinHttpSetTimeouts(state->session, 10000, 10000, 30000, 30000);
  DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
  protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
  if (!WinHttpSetOption(state->session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols))) {
    protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;  // an OS without TLS 1.3 in WinHTTP
    WinHttpSetOption(state->session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
  }
  state->token = randomToken();

  const SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) {
    error = "The HLS upload relay could not open a socket.";
    return nullptr;
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  int length = sizeof(address);
  // Loopback only, and only for this process's token.
  BOOL exclusive = TRUE;
  ::setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
  if (::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || ::listen(listener, 16) != 0 ||
      ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
    ::closesocket(listener);
    error = "The HLS upload relay could not listen on a loopback port.";
    return nullptr;
  }
  const int port = ntohs(address.sin_port);
  auto localUrl = hlsRelayLocalUrl(state->origin, port, state->token);
  return std::make_unique<WindowsHlsUploadRelay>(std::move(state), listener, std::move(localUrl));
}

#else

std::unique_ptr<HlsUploadRelay> startHlsUploadRelay(const std::string&, std::string& error) {
  error = "The HLS upload relay is Windows only.";
  return nullptr;
}

#endif

}  // namespace corevideo::modules
