#pragma once

// OGraf lane 2 Task 4: what the OGraf host's scheme handler
// (https://ograf.corevideo.invalid/, cef/OgrafScheme.h) may serve. A package
// request is /r/<revision>/<relative path>; it maps into
// <cache root>\<revision>\<relative path> and nowhere else (plan Review Focus 3).
// Header-only and CEF-free so the native suite tests it (tests/OgrafSchemeTest.cpp).

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace corevideo::browserhost {

// OGraf lane 2 Task 7b: the catalog writes a WebM (AV1/VP9 + Opus) copy of each
// MP4-family file beside it in the revision cache; a request for the original
// is served that copy.
inline constexpr const char* kOgrafMediaCopySuffix = ".cvp.webm";

namespace ografscheme {

inline bool isRevisionKey(std::string_view text) {
  return text.size() == 16 &&
         std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

inline int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// One path segment, percent-decoded. False for anything that could name another
// folder or file: empty, ".", "..", a decoded '/', '\', ':' or NUL, or a bad escape.
inline bool decodeSegment(std::string_view raw, std::string& out) {
  out.clear();
  for (size_t i = 0; i < raw.size(); ++i) {
    char c = raw[i];
    if (c == '%') {
      if (i + 2 >= raw.size()) return false;
      const int high = hexDigit(raw[i + 1]);
      const int low = hexDigit(raw[i + 2]);
      if (high < 0 || low < 0) return false;
      c = static_cast<char>(high * 16 + low);
      i += 2;
    }
    if (c == '/' || c == '\\' || c == ':' || c == '\0') return false;
    out.push_back(c);
  }
  return !out.empty() && out != "." && out != "..";
}

}  // namespace ografscheme

// nullopt = 404. `urlPath` is the URL's path (a query or fragment is ignored).
inline std::optional<std::filesystem::path> mapSchemeRequest(const std::filesystem::path& cacheRoot,
                                                             std::string_view urlPath) {
  if (const auto cut = urlPath.find_first_of("?#"); cut != std::string_view::npos) urlPath = urlPath.substr(0, cut);
  constexpr std::string_view prefix = "/r/";
  if (urlPath.substr(0, prefix.size()) != prefix) return std::nullopt;
  std::vector<std::string> segments;
  std::string_view rest = urlPath.substr(prefix.size());
  for (;;) {
    const auto slash = rest.find('/');
    std::string decoded;
    if (!ografscheme::decodeSegment(rest.substr(0, slash), decoded)) return std::nullopt;
    segments.push_back(std::move(decoded));
    if (slash == std::string_view::npos) break;
    rest = rest.substr(slash + 1);
  }
  if (segments.size() < 2 || !ografscheme::isRevisionKey(segments.front())) return std::nullopt;
  std::filesystem::path path = cacheRoot / segments.front();
  std::error_code ec;
  if (!std::filesystem::is_directory(path, ec)) return std::nullopt;
  for (size_t i = 1; i < segments.size(); ++i) {
    path /= std::filesystem::path(std::u8string(segments[i].begin(), segments[i].end()));
  }
  if (!std::filesystem::is_regular_file(path, ec)) return std::nullopt;
  std::filesystem::path copy = path;
  copy += kOgrafMediaCopySuffix;
  if (std::filesystem::is_regular_file(copy, ec)) return copy;
  return path;
}

// Content-Type by extension. Module scripts must be a JavaScript type or the
// import fails.
inline std::string schemeMimeType(std::string_view path) {
  const auto dot = path.rfind('.');
  std::string ext = dot == std::string_view::npos ? std::string() : std::string(path.substr(dot + 1));
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  static const std::pair<const char*, const char*> types[] = {
      {"html", "text/html"},       {"htm", "text/html"},          {"js", "text/javascript"},
      {"mjs", "text/javascript"},  {"css", "text/css"},           {"json", "application/json"},
      {"svg", "image/svg+xml"},    {"png", "image/png"},          {"jpg", "image/jpeg"},
      {"jpeg", "image/jpeg"},      {"gif", "image/gif"},          {"webp", "image/webp"},
      {"avif", "image/avif"},      {"ico", "image/x-icon"},       {"woff", "font/woff"},
      {"woff2", "font/woff2"},     {"ttf", "font/ttf"},           {"otf", "font/otf"},
      {"webm", "video/webm"},      {"weba", "audio/webm"},        {"ogg", "audio/ogg"},
      {"opus", "audio/ogg"},       {"wav", "audio/wav"},          {"mp3", "audio/mpeg"},
      {"txt", "text/plain"},       {"wasm", "application/wasm"},  {"xml", "application/xml"},
  };
  for (const auto& [extension, type] : types) {
    if (ext == extension) return type;
  }
  return "application/octet-stream";
}

}  // namespace corevideo::browserhost
