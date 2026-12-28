#pragma once

#include <memory>
#include <string>
#include <vector>

// The WHIP signalling exchange (RFC 9725) is three HTTP requests: POST the SDP
// offer, optionally PATCH trickled candidates, DELETE the session on stop. The
// interface keeps WinHTTP out of the publisher so tests can drive it against a
// local fake server or a scripted client.

namespace corevideo::modules {

struct WhipHttpRequest {
  std::string method;       // "POST" | "DELETE" | "PATCH" | "OPTIONS"
  std::string url;
  std::string contentType;  // "application/sdp" for the offer
  std::string body;
  std::string bearerToken;  // sent as "Authorization: Bearer <token>" when non-empty
  int timeoutMs = 8000;
  // #1698: false for a teardown DELETE. cancelInFlight() leaves it alone, so a
  // later request (a quick re-enable) cannot abandon the previous session's
  // DELETE and leave it live at the ingest; its own timeoutMs still bounds it.
  bool cancellable = true;
  // Tests only: pause this long before the request registers itself for
  // cancellation, to prove a cancel that lands first still aborts it.
  int testPauseBeforeRegisterMs = 0;
};

struct WhipHttpResponse {
  int status = 0;                  // 0 when no HTTP response arrived
  std::string transportError;      // non-empty when the request never completed
  std::string location;            // Location header
  std::string contentType;
  std::string etag;
  std::vector<std::string> links;  // every Link header value (ice-server hints)
  std::string body;
};

class IWhipHttpClient {
 public:
  virtual ~IWhipHttpClient() = default;
  // Blocking; called only on the publisher's control thread, never on a media
  // or render thread. Must honour timeoutMs.
  virtual WhipHttpResponse send(const WhipHttpRequest& request) = 0;
  // Any thread: abandon the request in flight now (it returns transportError
  // "cancelled"). Later requests are unaffected, and so is a request sent with
  // cancellable=false (#1698).
  virtual void cancelInFlight() {}
};

// WinHTTP on Windows; elsewhere a client that answers every request with
// transportError "whip-http-unsupported-platform".
[[nodiscard]] std::unique_ptr<IWhipHttpClient> createPlatformWhipHttpClient();

}  // namespace corevideo::modules
