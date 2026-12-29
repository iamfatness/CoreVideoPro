#pragma once
// #1707: a local HTTP server for tests that need an upload destination (the HLS
// sender PUTs its playlist and segments). Stores every PUT/POST body under a
// folder by the request path's file name, plain or chunked, and accepts DELETE.
// Windows only; include before <windows.h> (winsock2 must come first).
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX  // this header can be the first to pull in <windows.h>
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace corevideo::tests {

class LocalHttpPutServer {
 public:
  // Binds 127.0.0.1 on a free port; `port()` is 0 when it could not.
  explicit LocalHttpPutServer(std::filesystem::path folder) : folder_(std::move(folder)) {
    WSADATA wsa{};
    started_ = ::WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    std::error_code ignored;
    std::filesystem::create_directories(folder_, ignored);
    listener_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener_ == INVALID_SOCKET) return;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    int length = sizeof(address);
    if (::bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::listen(listener_, 16) != 0 ||
        ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
      ::closesocket(listener_);
      listener_ = INVALID_SOCKET;
      return;
    }
    port_ = ntohs(address.sin_port);
    acceptor_ = std::thread([this] { acceptLoop(); });
  }
  ~LocalHttpPutServer() {
    stopping_ = true;
    if (listener_ != INVALID_SOCKET) ::closesocket(listener_);
    if (acceptor_.joinable()) acceptor_.join();
    std::vector<std::thread> connections;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      connections.swap(connections_);
    }
    for (auto& connection : connections)
      if (connection.joinable()) connection.join();
    if (started_) ::WSACleanup();
  }
  LocalHttpPutServer(const LocalHttpPutServer&) = delete;
  LocalHttpPutServer& operator=(const LocalHttpPutServer&) = delete;

  [[nodiscard]] int port() const { return port_; }
  [[nodiscard]] int storedFiles() const { return stored_.load(); }

 private:
  void acceptLoop() {
    while (!stopping_) {
      const SOCKET client = ::accept(listener_, nullptr, nullptr);
      if (client == INVALID_SOCKET) return;  // the listener closed
      DWORD timeoutMs = 10000;
      ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
      std::lock_guard<std::mutex> lock(mutex_);
      connections_.emplace_back([this, client] { serve(client); });
    }
  }

  // Reads until `buffer` holds `needed` bytes; false when the peer closes.
  static bool fill(SOCKET client, std::string& buffer, size_t needed) {
    char chunk[65536];
    while (buffer.size() < needed) {
      const int got = ::recv(client, chunk, sizeof(chunk), 0);
      if (got <= 0) return false;
      buffer.append(chunk, static_cast<size_t>(got));
    }
    return true;
  }
  static bool readLine(SOCKET client, std::string& buffer, size_t& offset, std::string& line) {
    for (;;) {
      const auto end = buffer.find("\r\n", offset);
      if (end != std::string::npos) {
        line = buffer.substr(offset, end - offset);
        offset = end + 2;
        return true;
      }
      if (!fill(client, buffer, buffer.size() + 1)) return false;
    }
  }

  void serve(SOCKET client) {
    std::string buffer;
    size_t offset = 0;
    while (!stopping_) {
      std::string requestLine;
      if (!readLine(client, buffer, offset, requestLine)) break;
      if (requestLine.empty()) continue;
      const auto firstSpace = requestLine.find(' ');
      const auto secondSpace = requestLine.find(' ', firstSpace + 1);
      if (firstSpace == std::string::npos || secondSpace == std::string::npos) break;
      const std::string method = requestLine.substr(0, firstSpace);
      std::string path = requestLine.substr(firstSpace + 1, secondSpace - firstSpace - 1);
      size_t contentLength = 0;
      bool chunked = false;
      std::string header;
      while (readLine(client, buffer, offset, header) && !header.empty()) {
        std::string lower = header;
        for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower.rfind("content-length:", 0) == 0) contentLength = std::strtoull(header.c_str() + 15, nullptr, 10);
        if (lower.rfind("transfer-encoding:", 0) == 0 && lower.find("chunked") != std::string::npos) chunked = true;
      }
      std::string body;
      if (chunked) {
        for (;;) {
          std::string sizeLine;
          if (!readLine(client, buffer, offset, sizeLine)) return finish(client);
          const size_t size = std::strtoull(sizeLine.c_str(), nullptr, 16);
          if (!fill(client, buffer, offset + size + 2)) return finish(client);
          body.append(buffer, offset, size);
          offset += size + 2;
          if (size == 0) break;
        }
      } else {
        if (!fill(client, buffer, offset + contentLength)) break;
        body.assign(buffer, offset, contentLength);
        offset += contentLength;
      }
      buffer.erase(0, offset);
      offset = 0;
      const char* response = "HTTP/1.1 204 No Content\r\nContent-Length: 0\r\n\r\n";
      if (method == "PUT" || method == "POST") {
        const auto query = path.find('?');
        if (query != std::string::npos) path.resize(query);
        const auto name = std::filesystem::path(path).filename();
        if (!name.empty()) {
          std::ofstream out(folder_ / name, std::ios::binary | std::ios::trunc);
          out.write(body.data(), static_cast<std::streamsize>(body.size()));
          ++stored_;
        }
        response = "HTTP/1.1 201 Created\r\nContent-Length: 0\r\n\r\n";
      }
      ::send(client, response, static_cast<int>(std::strlen(response)), 0);
    }
    finish(client);
  }
  static void finish(SOCKET client) { ::closesocket(client); }

  std::filesystem::path folder_;
  bool started_ = false;
  SOCKET listener_ = INVALID_SOCKET;
  int port_ = 0;
  std::atomic<bool> stopping_{false};
  std::atomic<int> stored_{0};
  std::thread acceptor_;
  std::mutex mutex_;
  std::vector<std::thread> connections_;
};

}  // namespace corevideo::tests
#endif
