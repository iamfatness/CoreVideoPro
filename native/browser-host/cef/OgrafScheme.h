#pragma once

// OGraf lane 2 Task 4: the scheme handler for https://ograf.corevideo.invalid/
// (registered in the browser process only; a standard scheme on a reserved
// .invalid host needs no OnRegisterCustomSchemes in the subprocesses, and ES
// module imports work in its secure context).
//   GET  /harness.html, /harness.mjs   the embedded harness (browser-host/ograf/)
//   GET  /r/<revision>/<path>          the revision cache, cef/OgrafSchemeMap.h; else 404
//   POST /_ready, /_result             the harness's reports, handed to `onPost`
// Nothing else answers; every other method or path is 404/405.

#include "include/cef_scheme.h"

#include <filesystem>
#include <functional>
#include <string>

namespace corevideo::browserhost {

class OgrafSchemeFactory : public CefSchemeHandlerFactory {
 public:
  // `onPost(path, body)` runs on CEF's IO thread; path is "/_ready" or "/_result".
  using OnPost = std::function<void(const std::string& path, const std::string& body)>;
  OgrafSchemeFactory(std::filesystem::path cacheRoot, OnPost onPost);

  CefRefPtr<CefResourceHandler> Create(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                       const CefString& schemeName, CefRefPtr<CefRequest> request) override;

  static constexpr const char* kScheme = "https";
  static constexpr const char* kDomain = "ograf.corevideo.invalid";

 private:
  std::filesystem::path cacheRoot_;
  OnPost onPost_;
  IMPLEMENT_REFCOUNTING(OgrafSchemeFactory);
};

}  // namespace corevideo::browserhost
