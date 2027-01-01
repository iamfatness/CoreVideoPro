#include "cef/OgrafScheme.h"

#include "cef/OgrafSchemeMap.h"
#include "OgrafHarnessAssets.generated.h"

#include "include/cef_request.h"
#include "include/cef_stream.h"
#include "include/wrapper/cef_stream_resource_handler.h"

#include <cstdio>
#include <string_view>
#include <utility>
#include <vector>

namespace corevideo::browserhost {
namespace {

constexpr size_t kMaxPostBytes = 1u << 20;

CefRefPtr<CefResourceHandler> respond(int status, const char* statusText, const std::string& mime,
                                      CefRefPtr<CefStreamReader> stream) {
  CefResponse::HeaderMap headers;
  headers.emplace("Cache-Control", "no-store");
  return new CefStreamResourceHandler(status, statusText, mime, headers, stream);
}

// `text` is a string literal (static storage), whether or not the reader copies it.
CefRefPtr<CefResourceHandler> respondText(int status, const char* statusText, const char* text) {
  return respond(status, statusText, "text/plain",
                 CefStreamReader::CreateForData(const_cast<char*>(text), std::char_traits<char>::length(text)));
}

std::string urlPath(const std::string& url) {
  const auto scheme = url.find("://");
  if (scheme == std::string::npos) return {};
  const auto slash = url.find('/', scheme + 3);
  return slash == std::string::npos ? std::string("/") : url.substr(slash);
}

std::string postBody(CefRefPtr<CefRequest> request) {
  std::string body;
  CefRefPtr<CefPostData> data = request->GetPostData();
  if (!data) return body;
  CefPostData::ElementVector elements;
  data->GetElements(elements);
  for (const auto& element : elements) {
    if (element->GetType() != PDE_TYPE_BYTES) continue;
    const size_t size = element->GetBytesCount();
    if (body.size() + size > kMaxPostBytes) return {};
    std::vector<char> bytes(size);
    element->GetBytes(size, bytes.data());
    body.append(bytes.data(), size);
  }
  return body;
}

}  // namespace

OgrafSchemeFactory::OgrafSchemeFactory(std::filesystem::path cacheRoot, OnPost onPost)
    : cacheRoot_(std::move(cacheRoot)), onPost_(std::move(onPost)) {}

CefRefPtr<CefResourceHandler> OgrafSchemeFactory::Create(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                                         const CefString&, CefRefPtr<CefRequest> request) {
  const std::string path = urlPath(request->GetURL().ToString());
  const std::string method = request->GetMethod().ToString();
  std::string plain = path;
  if (const auto cut = plain.find_first_of("?#"); cut != std::string::npos) plain.resize(cut);

  if (plain == "/_ready" || plain == "/_result") {
    if (method != "POST") return respondText(405, "Method Not Allowed", "method not allowed");
    if (onPost_) onPost_(plain, postBody(request));
    return respondText(200, "OK", "{}");
  }
  if (method != "GET" && method != "HEAD") return respondText(405, "Method Not Allowed", "method not allowed");

  for (const auto& asset : generated_harness::kOgrafHarnessAssets) {
    if (plain == std::string("/") + asset.path) {
      return respond(200, "OK", schemeMimeType(asset.path),
                     CefStreamReader::CreateForData(const_cast<unsigned char*>(asset.data), static_cast<size_t>(asset.size)));
    }
  }
  if (const auto file = mapSchemeRequest(cacheRoot_, path)) {
    CefRefPtr<CefStreamReader> stream = CefStreamReader::CreateForFile(file->wstring());
    if (stream) return respond(200, "OK", schemeMimeType(file->generic_string()), stream);
  }
  std::fprintf(stderr, "[browser-host] ograf 404 %s\n", path.c_str());
  return respondText(404, "Not Found", "not found");
}

}  // namespace corevideo::browserhost
