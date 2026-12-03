// Real sender rows captured from a current Release core. DO NOT hand-edit the literals.
//
// How they were captured (2026-12-03): the Release `corevideo-native` and
// `corevideo-zoom-engine-fake` from the mac-finish-plan worktree's
// native/build-metal were COPIED to a scratch folder and run there over stdio
// (JSON lines, the shape scripts/validate-gpu-encode.mjs uses): zoom-join on the
// fake engine, load-scene-graph, sync-audio-routing-matrix, then
// start-program-output with ONE rtmp destination, then `media-core-sync` polls
// read outputSenderSession.senders[] for destination "rtmp".
//   - refused: streamOutputProfile.codec h265, allowEnhancedRtmp false,
//     url rtmp://no-such-host.invalid/live (nothing was ever contacted).
//   - sender failed: codec h264, same .invalid url.
// HONEST LIMITS. (1) No bundled LGPL ffmpeg exists on this machine outside
// ~/Library, so the sender ran Homebrew's ffmpeg (ffmpegBinDirectory
// /opt/homebrew/bin; test tooling only), which rejects the core's
// thread_queue_size option. The "sender failed" rows therefore fail on that
// option error, NOT on DNS resolution, and no sample caught a preparing state,
// a reconnect with failures > 0, or a healthy producing row.
// (2) The producing and preparing rows used by the tests are DERIVED by
// overriding fields of a captured row (c15Producing / c15Preparing in
// ShellTestsC15Status.swift list every override), using the lifecycle health and
// supervisor values the core emits for those states. Fallback, interrupted and
// retrying variants are derived the same way. Nothing was streamed to a real
// endpoint.

import Foundation

enum C15CapturedRows {
    /// CAPTURED (refused start, 0.5 s after start-program-output).
    static let capturedRefusedEarly: String = #"""
{
  "asyncWorker": {
    "droppedSyncs": 0,
    "operation": "idle",
    "operationAgeMs": 0,
    "queuedItems": 2,
    "stage": ""
  },
  "audioBytesSent": 0,
  "audioChannels": 0,
  "audioFramesSent": 0,
  "audioSampleRate": 0,
  "bitrateMbps": 6,
  "bytesSent": 0,
  "destination": "rtmp",
  "destinationHealth": "failed",
  "droppedAudioPackets": 0,
  "encodePath": null,
  "framesPacerRejected": 0,
  "framesSent": 0,
  "lastError": "Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination.",
  "lastResultCode": "supervisor-gave-up",
  "lifecycle": {
    "desiredActive": true,
    "error": "Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination.",
    "finalized": false,
    "health": "failed",
    "sessionId": "rtmp:program",
    "state": "failed"
  },
  "retryCount": 0,
  "runtimeDetail": "available:/opt/homebrew/bin/ffmpeg H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.",
  "sendArtifactPath": "/var/folders/vk/p6xpf5c95sg7ql50r7j6k08r0000gn/T/corevideo-rtmp-send-proof-1796302552482.jsonl",
  "sendBytesWritten": 1202,
  "senderId": "rtmp:program",
  "status": "failed",
  "supervisor": {
    "acceptedUnits": 0,
    "consecutiveFailures": 0,
    "failureClass": "terminal",
    "gaveUp": true,
    "generation": 1,
    "healthy": false,
    "inProcessRisk": false,
    "interruptible": true,
    "lastProgressAgeMs": -1,
    "malformedObservations": 0,
    "nextAttemptInMs": 0,
    "reason": "Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination.",
    "restarts": 0,
    "staleEventsRejected": 0
  },
  "warning": "Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination."
}
"""#
    /// CAPTURED (refused start, 70 s after).
    static let capturedRefusedGaveUp: String = #"""
{
  "asyncWorker": {
    "droppedSyncs": 0,
    "operation": "idle",
    "operationAgeMs": 0,
    "queuedItems": 1,
    "stage": ""
  },
  "audioBytesSent": 0,
  "audioChannels": 0,
  "audioFramesSent": 0,
  "audioSampleRate": 0,
  "bitrateMbps": 6,
  "bytesSent": 0,
  "destination": "rtmp",
  "destinationHealth": "failed",
  "droppedAudioPackets": 0,
  "encodePath": null,
  "framesPacerRejected": 0,
  "framesSent": 0,
  "lastError": "Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination.",
  "lastResultCode": "supervisor-gave-up",
  "lifecycle": {
    "desiredActive": true,
    "error": "Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination.",
    "finalized": false,
    "health": "failed",
    "sessionId": "rtmp:program",
    "state": "failed"
  },
  "retryCount": 0,
  "runtimeDetail": "available:/opt/homebrew/bin/ffmpeg H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.",
  "sendArtifactPath": "/var/folders/vk/p6xpf5c95sg7ql50r7j6k08r0000gn/T/corevideo-rtmp-send-proof-1796302552482.jsonl",
  "sendBytesWritten": 2306,
  "senderId": "rtmp:program",
  "status": "failed",
  "supervisor": {
    "acceptedUnits": 0,
    "consecutiveFailures": 0,
    "failureClass": "terminal",
    "gaveUp": true,
    "generation": 1,
    "healthy": false,
    "inProcessRisk": false,
    "interruptible": true,
    "lastProgressAgeMs": -1,
    "malformedObservations": 0,
    "nextAttemptInMs": 0,
    "reason": "Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination.",
    "restarts": 0,
    "staleEventsRejected": 0
  },
  "warning": "Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination."
}
"""#
    /// CAPTURED (h264 rtmp to an .invalid host; sender failed, GPU-direct path published; 1 s).
    static let capturedSenderFailedEarly: String = #"""
{
  "asyncWorker": {
    "droppedSyncs": 3,
    "operation": "idle",
    "operationAgeMs": 0,
    "queuedItems": 0,
    "stage": ""
  },
  "audioBytesSent": 13,
  "audioChannels": 2,
  "audioFramesSent": 1024,
  "audioSampleRate": 48000,
  "bitrateMbps": 6,
  "bytesSent": 65536,
  "childGuard": false,
  "destination": "rtmp",
  "destinationHealth": "failed",
  "droppedAudioPackets": 0,
  "encodePath": {
    "codec": "h264",
    "path": "gpu-direct",
    "reason": "gpu-direct"
  },
  "framesPacerRejected": 0,
  "framesSent": 6,
  "lastError": "FFmpeg stdin write failed; the rtmp process stopped or rejected frames. ffmpeg: Option thread_queue_size (set the maximum number of queued packets per stream on the muxer) cannot be applied to input url pipe:0 -- you are trying to apply an input option to an output file or vice versa. Move this option before the file it belongs to. | Error parsing options for input file pipe:0. | Error opening input files: Invalid argument",
  "lastFrameNumber": 204,
  "lastResultCode": "ffmpeg-retry-backoff",
  "lifecycle": {
    "desiredActive": true,
    "error": "FFmpeg stdin write failed; the rtmp process stopped or rejected frames. ffmpeg: Option thread_queue_size (set the maximum number of queued packets per stream on the muxer) cannot be applied to input url pipe:0 -- you are trying to apply an input option to an output file or vice versa. Move this option before the file it belongs to. | Error parsing options for input file pipe:0. | Error opening input files: Invalid argument",
    "finalized": false,
    "health": "failed",
    "sessionId": "rtmp:program",
    "state": "failed"
  },
  "retryCount": 1,
  "runtimeDetail": "available:/opt/homebrew/bin/ffmpeg",
  "sendArtifactPath": "/var/folders/vk/p6xpf5c95sg7ql50r7j6k08r0000gn/T/corevideo-rtmp-send-proof-1796302631227.jsonl",
  "sendBytesWritten": 4304,
  "senderId": "rtmp:program",
  "startedAtMs": 17,
  "status": "failed",
  "supervisor": {
    "acceptedUnits": 1030,
    "consecutiveFailures": 0,
    "failureClass": "none",
    "gaveUp": false,
    "generation": 1,
    "healthy": true,
    "inProcessRisk": false,
    "interruptible": true,
    "lastProgressAgeMs": 508,
    "malformedObservations": 0,
    "nextAttemptInMs": 0,
    "reason": "Destination is serving its own bounded restart backoff (ffmpeg-retry-backoff); the supervisor is standing off.",
    "restarts": 0,
    "staleEventsRejected": 0
  },
  "warning": "FFmpeg stdin write failed; the rtmp process stopped or rejected frames. ffmpeg: Option thread_queue_size (set the maximum number of queued packets per stream on the muxer) cannot be applied to input url pipe:0 -- you are trying to apply an input option to an output file or vice versa. Move this option before the file it belongs to. | Error parsing options for input file pipe:0. | Error opening input files: Invalid argument Retry paused for 5s (consecutive failures: 1)."
}
"""#
    /// CAPTURED (same run, 90 s: supervisor not healthy, never gave up).
    static let capturedSenderFailedLate: String = #"""
{
  "asyncWorker": {
    "droppedSyncs": 3,
    "operation": "idle",
    "operationAgeMs": 0,
    "queuedItems": 0,
    "stage": ""
  },
  "audioBytesSent": 13,
  "audioChannels": 2,
  "audioFramesSent": 1024,
  "audioSampleRate": 48000,
  "bitrateMbps": 6,
  "bytesSent": 65536,
  "childGuard": false,
  "destination": "rtmp",
  "destinationHealth": "failed",
  "droppedAudioPackets": 0,
  "encodePath": {
    "codec": "h264",
    "path": "gpu-direct",
    "reason": "gpu-direct"
  },
  "framesPacerRejected": 0,
  "framesSent": 16,
  "lastError": "FFmpeg stdin write failed; the rtmp process stopped or rejected frames. ffmpeg: Option thread_queue_size (set the maximum number of queued packets per stream on the muxer) cannot be applied to input url pipe:0 -- you are trying to apply an input option to an output file or vice versa. Move this option before the file it belongs to. | Error parsing options for input file pipe:0. | Error opening input files: Invalid argument",
  "lastFrameNumber": 4724,
  "lastResultCode": "ffmpeg-retry-backoff",
  "lifecycle": {
    "desiredActive": true,
    "error": "FFmpeg stdin write failed; the rtmp process stopped or rejected frames. ffmpeg: Option thread_queue_size (set the maximum number of queued packets per stream on the muxer) cannot be applied to input url pipe:0 -- you are trying to apply an input option to an output file or vice versa. Move this option before the file it belongs to. | Error parsing options for input file pipe:0. | Error opening input files: Invalid argument",
    "finalized": false,
    "health": "failed",
    "sessionId": "rtmp:program",
    "state": "failed"
  },
  "retryCount": 5,
  "runtimeDetail": "available:/opt/homebrew/bin/ffmpeg",
  "sendArtifactPath": "/var/folders/vk/p6xpf5c95sg7ql50r7j6k08r0000gn/T/corevideo-rtmp-send-proof-1796302631227.jsonl",
  "sendBytesWritten": 12692,
  "senderId": "rtmp:program",
  "startedAtMs": 75483,
  "status": "failed",
  "supervisor": {
    "acceptedUnits": 1040,
    "consecutiveFailures": 0,
    "failureClass": "none",
    "gaveUp": false,
    "generation": 1,
    "healthy": false,
    "inProcessRisk": false,
    "interruptible": true,
    "lastProgressAgeMs": 14230,
    "malformedObservations": 0,
    "nextAttemptInMs": 0,
    "reason": "Destination is serving its own bounded restart backoff (ffmpeg-retry-backoff); the supervisor is standing off.",
    "restarts": 0,
    "staleEventsRejected": 0
  },
  "warning": "FFmpeg stdin write failed; the rtmp process stopped or rejected frames. ffmpeg: Option thread_queue_size (set the maximum number of queued packets per stream on the muxer) cannot be applied to input url pipe:0 -- you are trying to apply an input option to an output file or vice versa. Move this option before the file it belongs to. | Error parsing options for input file pipe:0. | Error opening input files: Invalid argument Retry paused for 46s (consecutive failures: 5)."
}
"""#
}
