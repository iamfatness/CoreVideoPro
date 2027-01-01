#include "cef/OsrClient.h"

#include "cef/FrameRingWriter.h"
#include "cef/HostExit.h"
#include "cef/HostOptions.h"
#include "cef/UiTask.h"

#include <cstdio>
#include <string>

namespace corevideo::browserhost {

OsrClient::OsrClient(FrameRingWriter& writer, HostExit& exit, int width, int height, bool harnessMode)
    : writer_(writer),
      exit_(exit),
      width_(width),
      height_(height),
      harnessMode_(harnessMode),
      closed_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

OsrClient::~OsrClient() {
  if (closed_ != nullptr) CloseHandle(closed_);
}

void OsrClient::reload() {
  CefRefPtr<OsrClient> self(this);
  postToUi([self] {
    if (self->browser_) self->browser_->Reload();
  });
}

void OsrClient::close() {
  CefRefPtr<OsrClient> self(this);
  postToUi([self] {
    if (self->browser_) {
      self->browser_->GetHost()->CloseBrowser(true);
    } else {
      // Not created yet (quit or EOF during start-up): OnAfterCreated closes
      // it. closed_ is set only by the real OnBeforeClose, so teardown never
      // runs CefShutdown with a live browser.
      self->closeRequested_ = true;
    }
  });
}

void OsrClient::markNeverCreated() { SetEvent(closed_); }

void OsrClient::invalidate() {
  if (browser_) browser_->GetHost()->Invalidate(PET_VIEW);
}

void OsrClient::deliverToHarness(std::string json) {
  CefRefPtr<OsrClient> self(this);
  postToUi([self, json = std::move(json)] {
    if (!self->browser_ || self->closeRequested_) return;
    self->browser_->GetMainFrame()->ExecuteJavaScript(
        "globalThis.cvpOgraf && globalThis.cvpOgraf.receive(" + json + ");", kOgrafHarnessUrl, 0);
  });
}

bool OsrClient::OnBeforeBrowse(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool,
                               bool) {
  if (!harnessMode_ || !frame->IsMain()) return false;
  const std::string url = request->GetURL().ToString();
  if (url == kOgrafHarnessUrl) return false;
  std::fprintf(stderr, "[browser-host] OGraf target navigation BLOCKED (%s)\n", url.c_str());
  return true;
}

bool OsrClient::waitClosed(DWORD timeoutMs) { return WaitForSingleObject(closed_, timeoutMs) == WAIT_OBJECT_0; }

bool OsrClient::sendBeginFrame() {
  if (!browser_ || closeRequested_) return false;
  browser_->GetHost()->SendExternalBeginFrame();
  return true;
}

void OsrClient::GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) { rect = CefRect(0, 0, width_, height_); }

bool OsrClient::GetScreenInfo(CefRefPtr<CefBrowser>, CefScreenInfo& screenInfo) {
  screenInfo.device_scale_factor = 1.0f;
  screenInfo.rect = CefRect(0, 0, width_, height_);
  screenInfo.available_rect = screenInfo.rect;
  return true;
}

void OsrClient::OnPaint(CefRefPtr<CefBrowser>, PaintElementType, const RectList&, const void*, int, int) {
  writer_.onSoftwarePaint();
}

void OsrClient::OnAcceleratedPaint(CefRefPtr<CefBrowser>, PaintElementType type, const RectList&,
                                   const CefAcceleratedPaintInfo& info) {
  if (type != PET_VIEW) return;  // popup widgets (a <select> list) are not part of the frame
  writer_.onAcceleratedPaint(info.shared_texture_handle);
}

bool OsrClient::OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString& targetUrl,
                              const CefString&, CefLifeSpanHandler::WindowOpenDisposition, bool, const CefPopupFeatures&, CefWindowInfo&,
                              CefRefPtr<CefClient>&, CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*) {
  std::fprintf(stderr, "[browser-host] popup DENIED (%s)\n", targetUrl.ToString().c_str());
  return true;
}

void OsrClient::OnAfterCreated(CefRefPtr<CefBrowser> browser) {
  browser_ = browser;
  if (closeRequested_) {
    // Not from inside OnAfterCreated (closing there crashed the host with an
    // access violation, quit-at-start-up self-test): as the next UI task.
    std::fprintf(stderr, "[browser-host] browser created after quit; closing it\n");
    CefRefPtr<OsrClient> self(this);
    postToUi([self] {
      if (self->browser_) self->browser_->GetHost()->CloseBrowser(true);
    });
    return;
  }
  writer_.onBrowserCreated();
  std::fprintf(stderr, "[browser-host] browser created %dx%d\n", width_, height_);
}

void OsrClient::OnBeforeClose(CefRefPtr<CefBrowser>) {
  browser_ = nullptr;
  SetEvent(closed_);
}

void OsrClient::OnRenderProcessTerminated(CefRefPtr<CefBrowser>, TerminationStatus status, int errorCode,
                                          const CefString& errorString) {
  char reason[256];
  std::snprintf(reason, sizeof(reason), "CEF renderer process ended (status=%d, code=%d %s)", static_cast<int>(status),
                errorCode, errorString.ToString().c_str());
  exit_.request(kExitRendererEnded, reason);
}

bool OsrClient::CanDownload(CefRefPtr<CefBrowser>, const CefString& url, const CefString&) {
  std::fprintf(stderr, "[browser-host] download CANCELLED (%s)\n", url.ToString().c_str());
  return false;
}

bool OsrClient::OnBeforeDownload(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem>, const CefString&,
                                 CefRefPtr<CefBeforeDownloadCallback>) {
  return false;  // default handling for a windowless (Alloy style) browser: cancel
}

bool OsrClient::OnRequestMediaAccessPermission(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                               const CefString& requestingOrigin, uint32_t,
                                               CefRefPtr<CefMediaAccessCallback> callback) {
  std::fprintf(stderr, "[browser-host] media access DENIED (%s)\n", requestingOrigin.ToString().c_str());
  callback->Cancel();
  return true;
}

bool OsrClient::OnShowPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t, const CefString& requestingOrigin, uint32_t,
                                       CefRefPtr<CefPermissionPromptCallback> callback) {
  std::fprintf(stderr, "[browser-host] permission DENIED (%s)\n", requestingOrigin.ToString().c_str());
  callback->Continue(CEF_PERMISSION_RESULT_DENY);
  return true;
}

void OsrClient::OnLoadEnd(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, int httpStatusCode) {
  if (frame->IsMain()) {
    std::fprintf(stderr, "[browser-host] navigation completed (http=%d)\n", httpStatusCode);
  }
}

void OsrClient::OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode errorCode,
                            const CefString& errorText, const CefString& failedUrl) {
  if (frame->IsMain() && errorCode != ERR_ABORTED) {
    std::fprintf(stderr, "[browser-host] navigation FAILED (%d %s) %s\n", static_cast<int>(errorCode),
                 errorText.ToString().c_str(), failedUrl.ToString().c_str());
  }
}

bool OsrClient::OnJSDialog(CefRefPtr<CefBrowser>, const CefString&, JSDialogType, const CefString&, const CefString&,
                           CefRefPtr<CefJSDialogCallback>, bool& suppressMessage) {
  suppressMessage = true;  // nobody can answer a dialog in a render-only source
  return false;
}

bool OsrClient::OnBeforeUnloadDialog(CefRefPtr<CefBrowser>, const CefString&, bool,
                                     CefRefPtr<CefJSDialogCallback> callback) {
  callback->Continue(true, CefString());  // never block a reload or close
  return true;
}

void OsrClient::OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams>,
                                    CefRefPtr<CefMenuModel> model) {
  model->Clear();
}

}  // namespace corevideo::browserhost
