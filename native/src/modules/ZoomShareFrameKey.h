#pragma once

#include <string>
#include <string_view>

namespace corevideo::modules {

// C03: a Zoom screen share is its own picture, not the sharer's camera.
//
// Both engines (Windows engine-share.cpp, macOS main-macos.mm) stamp share
// frames with participant_id = the SHARING user, so a share and that user's
// camera arrive with the same participant id. Keyed by participant alone they
// overwrote each other in one decoded slot and Program interleaved the two
// pictures. The decoded-frame key separates them: a camera stays keyed by the
// raw participant id (every existing consumer, the roster merge and the
// continuity ledger keep working), a share is keyed "share:<pid>".
//
// The share subscription uuid is "screen-share-<pid>-share"
// (ZoomEngineRuntime::syncSpine); any uuid starting "screen-share-" is a share.
inline constexpr std::string_view kZoomShareKeyPrefix = "share:";

inline bool isZoomShareStream(std::string_view sourceUuid) {
  constexpr std::string_view kShareUuidPrefix = "screen-share-";
  return sourceUuid.substr(0, kShareUuidPrefix.size()) == kShareUuidPrefix;
}

inline bool isZoomShareFrameKey(std::string_view key) {
  return key.size() > kZoomShareKeyPrefix.size() &&
         key.substr(0, kZoomShareKeyPrefix.size()) == kZoomShareKeyPrefix;
}

inline std::string zoomDecodedFrameKey(std::string_view sourceUuid, std::string_view participantId) {
  if (isZoomShareStream(sourceUuid)) {
    std::string key(kZoomShareKeyPrefix);
    key.append(participantId);
    return key;
  }
  return std::string(participantId);
}

}  // namespace corevideo::modules
