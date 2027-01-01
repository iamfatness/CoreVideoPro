#pragma once

// The off-screen browser client (OGraf lane 1, Task 4, #1571; spec §8.1):
// windowless, transparent, shared-texture paints, external begin frames, and
// the browser-source hardening: popups, downloads, permission prompts, JS
// dialogs and context menus refused; top-level navigation unrestricted (owner
// call, spec §8.1: file:, data: and cross-origin redirects keep working);
// devtools never opened (no remote debugging port, no ShowDevTools).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "include/cef_client.h"

#include <string>

namespace corevideo::browserhost {

class FrameRingWriter;
class HostExit;

class OsrClient : public CefClient,
                  public CefRenderHandler,
                  public CefLifeSpanHandler,
                  public CefRequestHandler,
                  public CefDownloadHandler,
                  public CefPermissionHandler,
                  public CefLoadHandler,
                  public CefJSDialogHandler,
                  public CefContextMenuHandler {
 public:
  // `harnessMode` (OGraf lane 2 Task 4): the main frame never leaves the harness
  // page (OnBeforeBrowse); subresource requests (fonts, data) stay open.
  OsrClient(FrameRingWriter& writer, HostExit& exit, int width, int height, bool harnessMode = false);
  ~OsrClient() override;

  // Any thread.
  void reload();
  // Closes the browser, or (before OnAfterCreated) marks it to be closed the
  // moment it exists.
  void close();
  // CreateBrowser itself failed: there will be no OnBeforeClose to wait for.
  void markNeverCreated();
  // Waits for the real OnBeforeClose; false on timeout.
  bool waitClosed(DWORD timeoutMs);
  // CEF UI thread. False while there is no browser yet (or it is closing).
  bool sendBeginFrame();
  // CEF UI thread: repaint the whole view (after a lost paint).
  void invalidate();
  // Any thread (harness mode): globalThis.cvpOgraf.receive(<json>) in the page, on the UI thread.
  void deliverToHarness(std::string json);

  // CefClient
  CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
  CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
  CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }
  CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }
  CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
  CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override { return this; }
  CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }

  // CefRenderHandler
  void GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect) override;
  bool GetScreenInfo(CefRefPtr<CefBrowser> browser, CefScreenInfo& screenInfo) override;
  void OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type, const RectList& dirtyRects, const void* buffer,
               int width, int height) override;
  void OnAcceleratedPaint(CefRefPtr<CefBrowser> browser, PaintElementType type, const RectList& dirtyRects,
                          const CefAcceleratedPaintInfo& info) override;

  // CefLifeSpanHandler
  bool OnBeforePopup(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int popupId,
                     const CefString& targetUrl, const CefString& targetFrameName,
                     CefLifeSpanHandler::WindowOpenDisposition targetDisposition, bool userGesture, const CefPopupFeatures& popupFeatures,
                     CefWindowInfo& windowInfo, CefRefPtr<CefClient>& client, CefBrowserSettings& settings,
                     CefRefPtr<CefDictionaryValue>& extraInfo, bool* noJavascriptAccess) override;
  void OnAfterCreated(CefRefPtr<CefBrowser> browser) override;
  void OnBeforeClose(CefRefPtr<CefBrowser> browser) override;

  // CefRequestHandler
  bool OnBeforeBrowse(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request,
                      bool userGesture, bool isRedirect) override;
  void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status, int errorCode,
                                 const CefString& errorString) override;

  // CefDownloadHandler
  bool CanDownload(CefRefPtr<CefBrowser> browser, const CefString& url, const CefString& requestMethod) override;
  bool OnBeforeDownload(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDownloadItem> downloadItem,
                        const CefString& suggestedName, CefRefPtr<CefBeforeDownloadCallback> callback) override;

  // CefPermissionHandler
  bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                      const CefString& requestingOrigin, uint32_t requestedPermissions,
                                      CefRefPtr<CefMediaAccessCallback> callback) override;
  bool OnShowPermissionPrompt(CefRefPtr<CefBrowser> browser, uint64_t promptId, const CefString& requestingOrigin,
                              uint32_t requestedPermissions,
                              CefRefPtr<CefPermissionPromptCallback> callback) override;

  // CefLoadHandler
  void OnLoadEnd(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int httpStatusCode) override;
  void OnLoadError(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, ErrorCode errorCode,
                   const CefString& errorText, const CefString& failedUrl) override;

  // CefJSDialogHandler
  bool OnJSDialog(CefRefPtr<CefBrowser> browser, const CefString& originUrl, JSDialogType dialogType,
                  const CefString& messageText, const CefString& defaultPromptText,
                  CefRefPtr<CefJSDialogCallback> callback, bool& suppressMessage) override;
  bool OnBeforeUnloadDialog(CefRefPtr<CefBrowser> browser, const CefString& messageText, bool isReload,
                            CefRefPtr<CefJSDialogCallback> callback) override;

  // CefContextMenuHandler
  void OnBeforeContextMenu(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                           CefRefPtr<CefContextMenuParams> params, CefRefPtr<CefMenuModel> model) override;

 private:
  FrameRingWriter& writer_;
  HostExit& exit_;
  const int width_;
  const int height_;
  const bool harnessMode_;
  CefRefPtr<CefBrowser> browser_;  // CEF UI thread
  bool closeRequested_ = false;    // CEF UI thread
  HANDLE closed_;
  IMPLEMENT_REFCOUNTING(OsrClient);
};

}  // namespace corevideo::browserhost
