// #1329: https HLS uploads on Windows go through the core's certificate-checking
// relay (modules/HlsUploadRelay.h). The pure half runs everywhere; the relay and
// the sender that uses it are proven on Windows against local servers.
#include "LocalHttpPutServer.h"  // winsock2 before <windows.h>

#include "modules/HlsUploadRelay.h"
#include "modules/Interfaces.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

namespace {
using namespace corevideo::modules;

TEST(HlsUploadRelay, ReadsTheOriginUrl) {
  const auto plain = parseHlsRelayOrigin("https://ingest.example.com/live/show/index.m3u8?token=a");
  ASSERT_TRUE(plain.valid);
  EXPECT_TRUE(plain.secure);
  EXPECT_EQ(plain.host, "ingest.example.com");
  EXPECT_EQ(plain.port, 443);
  EXPECT_EQ(plain.pathAndQuery, "/live/show/index.m3u8?token=a");
  EXPECT_TRUE(plain.userinfo.empty());

  const auto full = parseHlsRelayOrigin("HTTPS://user:pa%40ss@[::1]:8443/p.m3u8#frag");
  ASSERT_TRUE(full.valid);
  EXPECT_EQ(full.host, "::1");
  EXPECT_EQ(full.port, 8443);
  EXPECT_EQ(full.userinfo, "user:pa%40ss");
  EXPECT_EQ(full.pathAndQuery, "/p.m3u8");

  const auto http = parseHlsRelayOrigin("http://127.0.0.1:9000/a.m3u8");
  ASSERT_TRUE(http.valid);
  EXPECT_FALSE(http.secure);
  EXPECT_EQ(http.port, 9000);

  EXPECT_FALSE(parseHlsRelayOrigin("rtmp://host/live").valid);
  EXPECT_FALSE(parseHlsRelayOrigin("https://host:99999/a").valid);
  EXPECT_FALSE(parseHlsRelayOrigin("https:///a").valid);
}

TEST(HlsUploadRelay, TheLocalUrlCarriesTheTokenAndTheOriginPathOnly) {
  const auto origin = parseHlsRelayOrigin("https://u:p@ingest.example.com/live/index.m3u8?k=1");
  ASSERT_TRUE(origin.valid);
  const auto local = hlsRelayLocalUrl(origin, 50123, "abc123");
  EXPECT_EQ(local, "http://u:p@127.0.0.1:50123/abc123/live/index.m3u8?k=1");
  // What FFmpeg then asks for maps back to the origin's path; anything without
  // the token is refused.
  EXPECT_EQ(hlsRelayOriginPath("/abc123/live/index.m3u8?k=1", "abc123"), "/live/index.m3u8?k=1");
  EXPECT_EQ(hlsRelayOriginPath("/abc123/live/seg7.ts", "abc123"), "/live/seg7.ts");
  EXPECT_FALSE(hlsRelayOriginPath("/live/seg7.ts", "abc123").has_value());
  EXPECT_FALSE(hlsRelayOriginPath("/abc1234/live/seg7.ts", "abc123").has_value());
  EXPECT_FALSE(hlsRelayOriginPath("/abc123", "abc123").has_value());
  EXPECT_FALSE(hlsRelayOriginPath("/x", "").has_value());
}

TEST(HlsUploadRelay, ParsesFfmpegsRequestHeadAndDropsHopByHopHeaders) {
  const std::string head =
      "PUT /t/live/seg0.ts HTTP/1.1\r\n"
      "Transfer-Encoding: chunked\r\n"
      "User-Agent: Lavf/62.18.100\r\n"
      "Accept: */*\r\n"
      "Connection: close\r\n"
      "Host: 127.0.0.1:50123\r\n"
      "Icy-MetaData: 1\r\n"
      "Authorization: Basic dTpw\r\n"
      "\r\n";
  const auto parsed = parseHlsRelayRequestHead(head);
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed->method, "PUT");
  EXPECT_EQ(parsed->path, "/t/live/seg0.ts");
  EXPECT_TRUE(parsed->chunked);
  EXPECT_FALSE(parsed->contentLength.has_value());
  std::string names;
  for (const auto& [name, value] : parsed->forwardHeaders) names += name + ";";
  EXPECT_EQ(names, "User-Agent;Accept;Icy-MetaData;Authorization;");

  const auto sized = parseHlsRelayRequestHead("DELETE /t/a.ts HTTP/1.1\r\nContent-Length: 0\r\nExpect: 100-continue\r\n\r\n");
  ASSERT_TRUE(sized.has_value());
  EXPECT_EQ(sized->contentLength, 0u);
  EXPECT_TRUE(sized->expectContinue);

  EXPECT_FALSE(parseHlsRelayRequestHead("garbage\r\n\r\n").has_value());
  EXPECT_FALSE(parseHlsRelayRequestHead("PUT /a HTTP/1.1\r\nContent-Length: 12x\r\n\r\n").has_value());
}

TEST(HlsUploadRelay, WinHttpRefusalsMapToTheSendersCertificateWords) {
  EXPECT_EQ(classifyWinHttpTlsFailure(12038, 0), HlsTlsFailure::WrongName);
  EXPECT_EQ(classifyWinHttpTlsFailure(12037, 0), HlsTlsFailure::Expired);
  EXPECT_EQ(classifyWinHttpTlsFailure(12045, 0), HlsTlsFailure::Untrusted);
  // The generic SECURE_FAILURE carries its reason in the callback flags.
  EXPECT_EQ(classifyWinHttpTlsFailure(12175, 0x10), HlsTlsFailure::WrongName);
  EXPECT_EQ(classifyWinHttpTlsFailure(12175, 0x20), HlsTlsFailure::Expired);
  EXPECT_EQ(classifyWinHttpTlsFailure(12175, 0x08), HlsTlsFailure::Untrusted);
  EXPECT_EQ(classifyWinHttpTlsFailure(12175, 0), HlsTlsFailure::Unspecified);
  EXPECT_EQ(classifyWinHttpTlsFailure(12157, 0), HlsTlsFailure::Unspecified);
  // Not a certificate: a refused connect, a timeout, DNS.
  EXPECT_EQ(classifyWinHttpTlsFailure(12029, 0), HlsTlsFailure::None);
  EXPECT_EQ(classifyWinHttpTlsFailure(12002, 0), HlsTlsFailure::None);
  EXPECT_EQ(classifyWinHttpTlsFailure(12007, 0), HlsTlsFailure::None);
}

#if defined(_WIN32)
// A raw HTTP/1.1 client: what FFmpeg's http protocol sends for an upload.
std::string rawRequest(int port, const std::string& request) {
  const SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return {};
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(static_cast<u_short>(port));
  DWORD timeoutMs = 20000;
  ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
  std::string reply;
  if (::connect(s, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
    ::send(s, request.data(), static_cast<int>(request.size()), 0);
    char buffer[4096];
    for (;;) {
      const int got = ::recv(s, buffer, sizeof(buffer), 0);
      if (got <= 0) break;
      reply.append(buffer, static_cast<std::size_t>(got));
    }
  }
  ::closesocket(s);
  return reply;
}

int portOf(const std::string& url) {
  const auto colon = url.find(':', url.find("127.0.0.1"));
  return std::atoi(url.c_str() + colon + 1);
}

std::string pathOf(const std::string& url) {
  return url.substr(url.find('/', url.find("127.0.0.1")));
}

struct Wsa {
  Wsa() { WSADATA wsa{}; ::WSAStartup(MAKEWORD(2, 2), &wsa); }
  ~Wsa() { ::WSACleanup(); }
};

// An origin that is not TLS at all: it answers the TLS ClientHello with plain
// HTTP, so no certificate can ever be accepted. It records whether an HTTP
// request (the upload) ever reached it in the clear.
class NotTlsOrigin {
 public:
  NotTlsOrigin() {
    listener_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof(address);
    if (::bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || ::listen(listener_, 8) != 0 ||
        ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
      return;
    }
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] {
      for (;;) {
        const SOCKET client = ::accept(listener_, nullptr, nullptr);
        if (client == INVALID_SOCKET) return;
        ++connections_;
        char buffer[4096];
        const int got = ::recv(client, buffer, sizeof(buffer), 0);
        if (got > 0) {
          const std::string text(buffer, static_cast<std::size_t>(got));
          if (text.find("PUT ") != std::string::npos || text.find("POST ") != std::string::npos ||
              text.find("#EXTM3U") != std::string::npos)
            ++cleartextRequests_;
        }
        const char* answer = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        ::send(client, answer, static_cast<int>(std::strlen(answer)), 0);
        ::closesocket(client);
      }
    });
  }
  ~NotTlsOrigin() {
    ::closesocket(listener_);
    if (thread_.joinable()) thread_.join();
  }
  int port() const { return port_; }
  int connections() const { return connections_.load(); }
  int cleartextRequests() const { return cleartextRequests_.load(); }

 private:
  SOCKET listener_ = INVALID_SOCKET;
  int port_ = 0;
  std::atomic<int> connections_{0};
  std::atomic<int> cleartextRequests_{0};
  std::thread thread_;
};

TEST(HlsUploadRelay, ForwardsAChunkedUploadToTheOriginAndRefusesAnyOtherPath) {
  Wsa wsa;
  const auto folder = std::filesystem::temp_directory_path() / ("corevideo-hls-relay-" + std::to_string(::GetCurrentProcessId()));
  std::error_code ignored;
  std::filesystem::remove_all(folder, ignored);
  corevideo::tests::LocalHttpPutServer origin(folder);
  ASSERT_GT(origin.port(), 0);
  std::string error;
  auto relay = startHlsUploadRelay("http://127.0.0.1:" + std::to_string(origin.port()) + "/live/index.m3u8", error);
  ASSERT_NE(relay, nullptr) << error;
  const int port = portOf(relay->localUrl());
  const std::string playlistPath = pathOf(relay->localUrl());
  const std::string segmentPath = playlistPath.substr(0, playlistPath.rfind('/')) + "/seg0.ts";

  const std::string chunked = "PUT " + segmentPath +
                              " HTTP/1.1\r\nTransfer-Encoding: chunked\r\nUser-Agent: Lavf\r\n\r\n"
                              "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n";
  const auto reply = rawRequest(port, chunked);
  EXPECT_EQ(reply.rfind("HTTP/1.1 201", 0), 0u) << "the origin's status is relayed: " << reply;
  std::ifstream stored(folder / "seg0.ts", std::ios::binary);
  const std::string body((std::istreambuf_iterator<char>(stored)), std::istreambuf_iterator<char>());
  EXPECT_EQ(body, "hello world");
  EXPECT_EQ(relay->forwardedRequests(), 1);

  const auto sized = rawRequest(port, "PUT " + playlistPath + " HTTP/1.1\r\nContent-Length: 7\r\n\r\n#EXTM3U");
  EXPECT_EQ(sized.rfind("HTTP/1.1 201", 0), 0u) << sized;

  const auto stranger = rawRequest(port, "PUT /live/evil.ts HTTP/1.1\r\nContent-Length: 1\r\n\r\nx");
  EXPECT_EQ(stranger.rfind("HTTP/1.1 404", 0), 0u) << "a request without the token reached the origin: " << stranger;
  EXPECT_EQ(origin.storedFiles(), 2);
  EXPECT_EQ(relay->tlsFailure(), HlsTlsFailure::None);
  relay.reset();
  std::filesystem::remove_all(folder, ignored);
}

// An "https" origin that cannot complete a TLS handshake (a plain-HTTP server
// on that port): WinHTTP refuses before a single request byte is sent, the relay
// records the refusal, and the origin stores nothing.
TEST(HlsUploadRelay, AnOriginWhoseCertificateIsNotAcceptedReceivesNothing) {
  Wsa wsa;
  NotTlsOrigin origin;
  ASSERT_GT(origin.port(), 0);
  std::string error;
  auto relay = startHlsUploadRelay("https://127.0.0.1:" + std::to_string(origin.port()) + "/live/index.m3u8", error);
  ASSERT_NE(relay, nullptr) << error;
  const auto reply = rawRequest(portOf(relay->localUrl()),
                                "PUT " + pathOf(relay->localUrl()) + " HTTP/1.1\r\nContent-Length: 7\r\n\r\n#EXTM3U");
  EXPECT_EQ(reply.rfind("HTTP/1.1 502", 0), 0u) << reply;
  EXPECT_NE(relay->tlsFailure(), HlsTlsFailure::None);
  EXPECT_GE(origin.connections(), 1) << "the relay never tried the origin";
  EXPECT_EQ(origin.cleartextRequests(), 0) << "an upload reached an origin whose TLS was never accepted";
  // Latched: the next request is refused without asking the origin again.
  const auto again = rawRequest(portOf(relay->localUrl()),
                                "PUT " + pathOf(relay->localUrl()) + " HTTP/1.1\r\nContent-Length: 7\r\n\r\n#EXTM3U");
  EXPECT_EQ(again.rfind("HTTP/1.1 502", 0), 0u) << again;
  relay.reset();
}

// The whole path on the real sender: an https HLS destination whose origin is
// refused fails loudly with the certificate sentence, reads "verified" (the
// uploads WERE checked), and uploads nothing.
TEST(HlsUploadRelay, TheHlsSenderFailsARefusedOriginAndUploadsNothing) {
  std::error_code missing;
  if (!std::filesystem::exists(std::filesystem::path("C:\\ffmpeg\\bin") / "ffmpeg.exe", missing)) {
    std::fprintf(stderr, "[  SKIPPED ] HlsUploadRelay.TheHlsSenderFailsARefusedOriginAndUploadsNothing"
                         " (ffmpeg absent at C:\\ffmpeg\\bin) - this test did NOT run\n");
    return;
  }
  Wsa wsa;
  NotTlsOrigin origin;
  ASSERT_GT(origin.port(), 0);
  auto sender = createHlsOutputSender();
  ASSERT_NE(sender, nullptr);
  ProgramFrame frame{64, 36, 2, 7, "hls-relay", "d3d11"};
  frame.programFullBgra.width = 64;
  frame.programFullBgra.height = 36;
  frame.programFullBgra.bgra.assign(64u * 36u * 4u, 0x10);
  OutputDestinationSettings settings;
  settings.id = "hls";
  settings.label = "HLS";
  settings.protocol = "hls";
  settings.url = "https://127.0.0.1:" + std::to_string(origin.port()) + "/live/index.m3u8";
  settings.ffmpegBinDirectory = "C:\\ffmpeg\\bin";
  settings.videoCodec = "h264";
  OutputSender record;
  bool sawVerified = false;
  const auto wallStart = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - wallStart < std::chrono::seconds(30)) {
    const double elapsedMs = static_cast<double>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - wallStart).count());
    ++frame.frameNumber;
    const auto session = sender->sync({"hls"}, &frame, elapsedMs, {settings});
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
    if (session.senders.empty()) continue;
    record = session.senders.front();
    if (record.lastResultCode == "ffmpeg-missing" || record.lastResultCode == "runtime-missing") {
      std::fprintf(stderr, "[  SKIPPED ] (%s) - this test did NOT run\n", record.lastResultCode.c_str());
      return;
    }
    sawVerified = sawVerified || record.tlsVerification == "verified";
    if (record.lastResultCode == kHlsTlsVerificationFailedCode) break;
  }
  EXPECT_EQ(record.lastResultCode, kHlsTlsVerificationFailedCode) << record.lastError;
  EXPECT_EQ(record.status, "failed");
  EXPECT_EQ(record.lastError.rfind("The HLS server's certificate could not be verified, so nothing was uploaded.", 0), 0u)
      << record.lastError;
  EXPECT_EQ(record.lastError.find("company certificate authority"), std::string::npos) << record.lastError;
  EXPECT_TRUE(sawVerified) << "the sender never said its uploads are certificate-checked";
  EXPECT_EQ(origin.cleartextRequests(), 0) << "a segment or playlist reached a refused origin";
  (void)sender->sync({}, nullptr, 60'000, {settings});
  sender.reset();
}
#endif

}  // namespace
