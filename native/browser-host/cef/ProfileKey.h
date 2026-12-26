#pragma once

// The browser host's profile folder key (OGraf lane 1, Task 4, #1571): the
// ORIGIN of the source URL, so one site's cookies and storage never reach an
// unrelated page (native/browser-host/main.cpp claimProfileSlot). Header-only
// and portable; tested in native/tests/BrowserSourceTest.cpp ProfileKey.*.
//
//   http(s)://[user:pw@]host[:port]/...  ->  "<host[_port]>-<fnv1a8(scheme://host[:port])>"
//   anything else (file:, data:, ...)    ->  "local-<fnv1a8("local")>"
// The authority ends at the first '/', '?', '#' or '\' (browsers treat '\' as
// '/' in http(s) URLs, so http://evil.com\@good.com is evil.com), and anything
// up to the last '@' inside it (credentials) is never part of the key.

#include <cstdint>
#include <cstdio>
#include <string>

namespace corevideo::browserhost {

inline uint32_t fnv1a(const std::string& text) {
  uint32_t hash = 2166136261u;
  for (const unsigned char c : text) {
    hash ^= c;
    hash *= 16777619u;
  }
  return hash;
}

// The origin the key is built from ("local" for non-http(s) URLs).
inline std::string profileOrigin(const std::string& url) {
  std::string lower;
  for (const char c : url) lower.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
  const auto schemeEnd = lower.find("://");
  if (schemeEnd == std::string::npos ||
      (lower.compare(0, schemeEnd, "http") != 0 && lower.compare(0, schemeEnd, "https") != 0)) {
    return "local";
  }
  const auto hostStart = schemeEnd + 3;
  auto hostEnd = lower.find_first_of("/?#\\", hostStart);
  if (hostEnd == std::string::npos) hostEnd = lower.size();
  std::string authority = lower.substr(hostStart, hostEnd - hostStart);
  const auto at = authority.rfind('@');
  if (at != std::string::npos) authority = authority.substr(at + 1);  // never key on credentials
  return lower.substr(0, schemeEnd) + "://" + authority;
}

inline std::string profileKeyUtf8(const std::string& url) {
  const std::string origin = profileOrigin(url);
  std::string label = "local";
  if (origin != "local") {
    label.clear();
    for (const char c : origin.substr(origin.find("://") + 3)) {
      if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-') label.push_back(c);
      else label.push_back('_');
    }
    if (label.size() > 40) label.resize(40);
    if (label.empty()) label = "host";
  }
  char hash[9];
  std::snprintf(hash, sizeof(hash), "%08x", fnv1a(origin));
  return label + "-" + hash;
}

inline std::wstring profileKey(const std::string& url) {
  const std::string key = profileKeyUtf8(url);
  return std::wstring(key.begin(), key.end());
}

}  // namespace corevideo::browserhost
