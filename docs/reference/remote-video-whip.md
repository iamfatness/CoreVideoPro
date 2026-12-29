# Remote video over WHIP/WebRTC (CVP Remote, Phase C step 10, 2026-12-19)

The production video path for CVP Remote. The core publishes the multiview, the Program audio and
the A1 monitor-bus audio as ONE WebRTC session over WHIP (RFC 9725), so remote TD and A1 browsers can
watch through an SFU (Cloudflare Realtime in production, MediaMTX for local tests) with a target delay of
about 100-150 ms. It is stacked on the SRT spike (`remote-multiview-spike.md`, PR #1473) and reuses its
encoder export and low-latency H.264 session.

## Measured (2026-12-19, loopback)

**Rig:** RTX 4090 (driver 621.47), 28 logical CPUs, Windows 11, Release dev build (`corevideo-native.exe`
7,528,448 bytes; the WebRTC stack adds ~2.3 MB). Chrome stable, headless (`--headless=new`), a fresh
profile per phase. MediaMTX v1.22.1 as the WHIP ingest and WHEP server, bound to 127.0.0.1. The owner's
app was running throughout and was left alone: the harness opens no capture devices, and data dirs were
isolated.

**Workload:** `WhipLiveHarness.MeasureGlassToGlassAvSyncAndCost` (`scripts/qa/remote-webrtc/run-whip-live.sh`).
- The real D3D11 compositor renders Program plus a 16-tile 1080p multiview at 60 Hz: one clock tile and
  fifteen tiles of per-frame noise, the encoder's worst case.
- The shipping path carries it: the hub's MF H.264 low-latency session, then `WhipPublisher`, then WHIP
  to MediaMTX, then WHEP to Chrome.
- Program audio: silence with a 5 ms 1 kHz click at every whole second of the system clock. Monitor: a
  440 Hz tone.
- MediaMTX takes one video and one audio track per WHIP session, so the monitor ran as a second session
  (`/cvp-mon/whip`). The one-session, three-track form is covered by the loopback unit test.

**Method.**
- **Measured.** The clock tile carries the system-clock time of the source frame (µs, 48-bit, with a
  16-bit check). In `requestVideoFrameCallback` the page draws the frame to a canvas, decodes the stamp
  and subtracts it from the browser's clock (same machine, same clock). That gives three numbers:
  - `received`: last packet of the frame received.
  - `presented`: the frame handed to the compositor.
  - `expectedDisplay`: Chrome's estimate of when it reaches the screen.
- **Audio, measured.** An AudioWorklet finds each click's onset. `getOutputTimestamp()` maps it to the
  output time, which includes the device latency Chrome reports.
- **Not measured.** Scanout and the panel itself (+0-17 ms at 60 Hz, estimated), and any WAN: the
  network here is loopback.

| Phase (30 s) | video `received` p50/p95 | video `presented` p50/p95 | video glass (`expectedDisplay`) p50/p95/max | Program audio out p50/p95 | A/V (audio late) median | encode ms avg/p95 | NVENC | process CPU (1 core) |
|---|---|---|---|---|---|---|---|---|
| baseline, output off | — | — | — | — | — | — | 0 % | 13.2 % |
| 1080p30 4 Mbps | 8.2 / 10.6 | 49.9 / 66.9 | **60.6 / 77.8 / 82.3** | 113.4 / 114.3 | 52.8 | 5.9 / 9.5 | 4.0 % | 21.6 % |
| 1080p60 6 Mbps | 7.4 / 10.1 | 49.9 / 77.3 | **55.3 / 82.8 / 88.6** | 120.2 / 121.3 | 64.9 | 5.5 / 9.7 | 6.9 % | 24.4 % |
| 1080p60 6 Mbps, 2 % loss (in-process) | 25.0 / 80.7 | 77.0 / 98.9 | **81.9 / 104.2 / 121.1** | 122.0 / 122.4 | 40.1 | 5.7 / 9.3 | 7.3 % | 27.0 % |
| 1080p60 6 Mbps, 5 % loss | 43.6 / 109.5 | 141.7 / 148.1 | **147.2 / 153.6 / 202.9** | 168.7 / 189.7 | 21.5 | 5.5 / 8.2 | 7.9 % | 21.8 % |

Publisher side, every phase:
- `submitRefused` 0, `videoQueueOverflow` 0, `audioRingFull` 0, `videoSendFailed` 0.
- Worst encoder-thread callback 113-177 µs.
- Worst render tick 1.5-1.8 ms, the same as the output-off baseline (1.7 ms).
- One NVENC session.
- WHIP POST to connected: 47 ms.
- Loss phases: the injector dropped 526 / 1352 packets; MediaMTX's NACKs asked for 862 / 2251. The
  congestion controller held 6000 kbps at 2 % (reported fraction lost stayed under 2 % after NACK
  repair) and stepped down to 4682 kbps at 5 %. No freezes in either loss phase. Chrome kept 60 / 56 fps.

**What the numbers mean.**
- **Video glass-to-glass at the start of a session is 33-39 ms p50** (the first 5-10 s of each window,
  and every 12 s smoke run: 35 ms at 30 fps). Chrome's lip-sync then slowly adds video delay to meet the
  audio. Over about 20 s it climbs to 77-82 ms and holds there. The 30 s medians above are a mix of the
  two. A viewer that does not play the Program audio (the TD multiview alone) gets the low figure.
- **Program audio plays at 113-120 ms.** The breakdown is: about 10 ms block capture, 20 ms Opus frame,
  Chrome's audio jitter buffer (25-30 ms here), and 40 ms output latency plus 10 ms base latency as
  reported by Chrome.
- **A/V sync works end to end.** The browser converges to a steady residual of about 37 ms with audio
  late. That is inside EBU R37 (audio up to 60 ms late) and close to the 30 ms dead band of WebRTC's
  stream synchronisation. Before convergence the gap is 80-85 ms. The publisher's mapping is exact by
  construction (one steady clock, clocked sender reports; unit-tested). The residual is the receiver's
  side: device latency and the dead band. Sync through Cloudflare Realtime must be re-measured.
- **Under loss, the damage is partly MediaMTX's.** 18 % (2 %) and 30 % (5 %) of presented frames failed
  the clock-tile check, meaning Chrome showed damaged pictures. The cause: MediaMTX re-depacketizes
  H.264 and drops whole access units when a NACKed retransmission lands after its reorder window. Its
  log shows "invalid FU-A packet (non-starting)", and Chrome then decodes without a reference until the
  next IDR (PLI-driven, 12 and 32 PLIs). A forwarding SFU (Cloudflare Realtime) passes retransmissions
  through to the browser's own jitter buffer. This must be re-measured there.
- **Cost of the WHIP output:**
  - NVENC +4.0 % at 1080p30 and +6.9 % at 1080p60. Both match the SRT spike.
  - Core process CPU +8-11 % of ONE core (under 0.4 % of the machine): encoder event loop, RTP/SRTP,
    two Opus encodes.
  - Two Opus tracks: 101-103 kbps each on the wire, including RTP/SRTP.

**Rerun with WHIP at a 1 s GOP** (run2, the shipped setting; same rig and method):

| Phase (30 s) | video glass p50/p95 | Program audio p50 | A/V median | encode ms avg/p95 | NVENC |
|---|---|---|---|---|---|
| baseline, off | — | — | — | — | — |
| 1080p30 4 Mbps | 55.6 / 72.1 | 113.5 | 58.0 | 5.6 / 8.4 | 4.0 % |
| 1080p60 6 Mbps | 60.4 / 77.1 | 124.1 | 63.6 | 5.3 / 36.3 | 8.0 % |
| 1080p60, 2 % loss | 87.3 / 103.9 | 123.7 | 36.4 | 5.2 / 32.0 | 8.1 % |
| 1080p60, 5 % loss | 126.3 / 147.2 | 114.1 | -12.2 | 5.4 / 29.2 | 8.7 % |

- Glass-to-glass is unchanged.
- The encode p95 rises to about 30-36 ms at 60 fps because an IDR of the noise wall lands every second.
  The average stays at 5.2-5.6 ms.
- At 2 % loss the controller stepped down to 5100 kbps.
- **SRT + WHIP live on one hub with the 1 s GOP:** `restarts=0`, `consumers=2`, one CoreVideo NVENC
  session. A one-sample spike to 9 sessions in nvidia-smi is the existing encoder-capacity probe on a cache
  miss (#1473 behaviour).

**Re-measured after the design rule** (one output never degrades another; same rig, 20 s windows):

| Run | SRT | WHIP video on glass p50/p95 | Lanes / CoreVideo NVENC sessions |
|---|---|---|---|
| A. SRT only, 1080p30 4 Mbps | live; glass-to-glass 130.5 / 142.3 ms; encode 4.8 / 6.5 ms | — | 1 / 1 |
| B. SRT + WHIP, identical 1080p60 6 Mbps | live; 59.8 fps, `consumers=2` | 54.7 / 79.0 ms | 1 / 1 (shared) |
| C. SRT 1080p30 4 Mbps + WHIP 1080p60 6 Mbps | live; 29.9 fps, 3917 kbps, `consumers=1` | 60.3 / 84.0 ms | 2 / 2 |

- **Run C.** WHIP opened lane 0 and SRT opened lane 1. When SRT later detached, only lane 1 stopped: WHIP's
  lane-0 encoder ran 1483 frames without a restart.
- **SRT keeps its own profile.** Its fps and rate stay its own when WHIP attaches or detaches with a
  different profile. The SRT-first order is proven by `MultiviewSrtOutput.AConsumerWithADifferentProfileLeavesSrtUntouched`
  (no stop, 30 fps kept).
- **nvidia-smi counts one extra session.** It shows one more session than CoreVideo holds: a background
  session on this box (present with nothing of ours running), plus one-sample capacity-probe bursts.

**SRT path on the shared hub (regression):** `MultiviewSrtSpike` phase B, 1080p30 4 Mbps, SRT latency
20 ms. Glass-to-glass 130.3 / 142.6 ms (p50/p95), against the spike's 132 / 145. Encode 5.2 / 7.5 ms,
`submitRefused` 0, one session.

**Shared encode, live (one session, SRT + WHIP).** Run with `COREVIDEO_WHIP_ALSO_SRT=1`, 1080p60, 6 Mbps, 20 s.
- WHIP and an SRT output (into an FFmpeg listener) ran on the same hub at the same time.
- SRT: `live`, 59.9 fps, 5999 kbps. Hub: `consumers=2`, `liveGpuEncoders=1`.
- WHIP video on glass: p50 37.3 ms, measured before lip-sync converged.
- nvidia-smi showed 2 sessions. The second was not CoreVideo: Parsec on this box holds one, and 1 session at
  6 % remained with nothing of ours running.
- In this run, attaching SRT restarted the encoder once (`restarts=1`) because SRT asked for a 1 s GOP and
  WHIP then asked for 2 s. **Fixed after this run:** WHIP now asks for 1 s too, so attaching or detaching SRT
  never restarts the shared encode. The GOP-1.0 rerun is below.
- The latency rows above were measured with WHIP at a 2 s GOP.

## Core RPC: `set-remote-video-output`

`{enabled, whipUrl, bearerToken?, fps: 30|60, videoKbps, tracks: ["multiview","pgm-audio","monitor-audio"], iceServers?, width?, height?}`

- Root-level in `JsonRpcServer`, listed in `kCoreRequestTypes`. Fields may sit at the root or under
  `payload`. It returns at once and never takes `coreMutex` or waits for the network; the publisher's
  own control thread applies it.
- Refusals (`ok:false`, reason id): `missing-enabled`, `missing-whip-url`, `unsupported-protocol`
  (http/https only), `invalid-whip-url`, `invalid-bearer-token`, `invalid-fps` (30 or 60),
  `invalid-bitrate` (300-20000), `invalid-size`, `invalid-track`, `no-tracks`, `invalid-ice-server`.
- `tracks` defaults to all three. `iceServers` is optional: a WHIP SFU with a public address is reached
  by host candidates (it sees them as peer-reflexive). `width`/`height` default to 1920x1080.
- Publish only while enabled. The gateway turns it on only while a viewer is watching (later lane),
  so the NVENC session and uplink are used only then.
- Dev drive without a shell: `COREVIDEO_REMOTE_VIDEO_WHIP_URL` (+ `_TOKEN`, `_FPS`, `_KBPS`) before the
  core starts.

**The bearer token is never logged, never echoed and never in the snapshot.** The status says
`bearerToken: "set"|"none"`. URLs in status and logs are redacted (`redactWhipUrl`: query and
`user:pass@` removed). WinHTTP never follows a redirect with the token. The token is kept only on the
session object for its DELETE and wiped from request copies after use.

## Status: `compositor.remoteVideoOutput` (always present)

`state` (`off` | `starting` | `connecting` | `live` | `reconnecting` | `failed`), `reason`, `error`,
`available` (this build has WebRTC), redacted `whipUrl` and `sessionUrl`, `bearerToken`, `fps`,
`videoKbps` (ceiling), `targetKbps` (congestion controller), `tracks`, `pcState`, `iceState`,
`videoKbpsOut` / `audioKbpsOut` / `videoFpsOut` (last second, RTP bytes incl. retransmissions), `rttMs`
(from receiver reports' LSR/DLSR), `packetLossPct` (receiver-reported fraction lost), `cumulativeLost`,
`feedback {nack, nackLostPackets, pli, fir, rembKbps, keyframeRequests}`, `encodeMs {avg, p95, max}`
(compositor submit -> access unit, from the shared hub), `sent {videoFrames, programAudioFrames,
monitorAudioFrames}`, `drops {videoQueueOverflow, videoWaitingForIdr, videoNotConnected, videoSendFailed,
audioRingFull, audioNotConnected, audioBadFormat, audioTrackClosed, audioPacerOverflow, audioPacerRefused,
audioSendFailed, testLoss}` (each audio drop counted where it happens, under its own name), `encoderCallbackMaxUs`, `sessions {liveGpuEncoders,
sharedEncodeConsumers, recordingActive, probeCeiling, bitrateChangesRefused}`, `connects`,
`reconnects`, `nextRetryInMs`, `connectMs` (POST -> connected), `revision` (the
`set-remote-video-output` revision this status describes; an accepted reply carries its `requestRevision`) and `retryable`
(a parked failure that can clear by waiting, `isRetryableParkedReason`; the shell retries it while CVP Remote wants video). Nested under `compositor` like
`multiviewOutput`, so the observation schema and the generated C# model are unchanged.

## Loud failures

| reason | when | what happens |
|---|---|---|
| `no-multiview-exporter` | nothing draws the multiview for the encoder within 3 s: no compositor claimed the encode taps, or the monitor renderer could not start. The sentence gives the reason (review of #1494) | parked `failed`, `retryable` (a restarted monitor renderer claims the taps) |
| `no-multiview-picture` | the multiview is not drawn within 3 s (the sentence says so plainly), or it is drawn but its encoder export was not ready | parked `failed`, `retryable` (the shell retries while CVP Remote wants video) |
| `no-free-encoder-session` | the NVENC session was refused; the sentence quotes live GPU encoders, recording state and the probed ceiling | parked `failed`, `retryable` |
| `no-hardware-encoder`, `encoder-unhealthy`, `encoder-start-timeout` | encoder missing / device loss / start stuck | parked `failed`; `encoder-unhealthy` and `encoder-start-timeout` are `retryable` |
| `whip-http-<code>` | 4xx other than 408/429 (wrong URL, refused or expired token: the sentence says so for 401/403) | parked `failed`, never retried |
| `whip-http-<code>` | 5xx, 408, 429 | `reconnecting` with backoff |
| `whip-unreachable`, `whip-no-answer`, `whip-bad-answer` | transport error / no SDP / bad SDP | `reconnecting` |
| `whip-no-location` | 201 without `Location` (no way to DELETE) | parked `failed` |
| `whip-superseded` | 409 from the CVP Remote gateway: a newer POST from this CVP already won (#1490) | quiet: state `off`, no error, never retried, no DELETE; waits for the next request |
| `ice-failed` | ICE found no path, or the connection was lost / disconnected for 5 s | `reconnecting` |
| `dtls-failed` | ICE connected but DTLS never completed | `reconnecting` |
| `peer-silent` | the WHIP server sent RTCP, then nothing for 10 s (it is gone; ICE consent would take ~30 s) | `reconnecting` |
| `webrtc-unavailable` | a build with `COREVIDEO_WITH_WEBRTC=OFF` | parked `failed` |

A POST whose request was replaced while it was out ends quietly as `Moved`, whatever it was answered.
A stale 201 is still recorded first, so its resource is DELETEd with the token that created it. A
DELETE answered 404 means the ingest already retired the session (the gateway's grace disable, a CVP
link drop, or a newer publish). It is success: it is logged `already-retired` (`whipDeleteOutcome`),
and it is never an error or a retry. No DELETE is ever retried.

Reconnect backoff: 1, 2, 4, 8, 16, 30, 30 ... s. A reconnect keeps the NVENC session and the audio taps,
so another output cannot take the session in the gap. Every state change is one `[remote-video]` log line.

## Design

### Shared encode (`MultiviewEncodeHub`): one output never degrades another

Encoder sessions are the show machine's scarce resource. The driver ceiling is 12, and Program recording + 8
ISOs + a stream + the multiview = 11. They must still never be shared at another output's expense.

**Design rule** (2026-12-19, review of #1476):
- **Identical profile: share.** Consumers share ONE encoder only when their profiles are IDENTICAL: size,
  fps, bitrate and GOP. Every multiview encode is low-latency at the export's source size. Joining a
  running session only asks it for an IDR.
- **Different profile: own session.** It runs on its own LANE. The compositor keeps one encoder export per
  lane (`kMultiviewEncoderLanes` = 2; `ICompositor::addMultiviewEncodeTap`), because a keyed mutex has one
  consumer. An idle lane costs the render thread nothing.
- **No free lane: the newcomer fails.** It gets `no-free-encoder-session` with the profiles in use. The
  running consumers are untouched. NVENC refusing the session has the same effect.
- **No knock-on restarts.** Attaching or detaching never restarts or reconfigures another consumer's
  encoder.
- **Failures stay in their session.** A failure reaches only the consumers of the session that failed. A
  failed session keeps its lane until they detach.
- **Bitrate changes need sole ownership.** A change, which is WHIP congestion control, applies only to a
  session its caller owns alone (`setBitrate` returns false on a shared one). A session whose rate was
  lowered is not joinable at its original profile, so a later SRT output gets its own lane instead of the
  lowered picture.
- **IDR requests are coalesced and deferred, never dropped.** A PLI burst costs one IDR, and IDRs are spaced
  at least 250 ms apart. A request inside the spacing, or made before the encoder exists, is applied as
  soon as it may be.
- **Callbacks stop at detach.** `onUnit` and `onFailure` both run inside a guard that `detach()` waits for,
  so a detached consumer is never called again.
- **Encoder generations are unique across the hub.** They key each consumer's SPS/PPS cache. A session's picture wait is atomic (joiners may extend it while the worker reads it).
- **Encoder starts and stops never hold up another lane, and a lane never runs two encoders.** Each lane
  has its own thread for its encoder's start and stop, in order (FIFO), so a lane's next encoder starts only
  after its previous `stop()` returned, and a slow start or stop on one lane never delays another lane's
  IDRs, bitrate changes, health checks, starts or stops (`OneLanesSlowEncoderStopNeverHoldsUpAnotherLane`,
  `OneLanesSlowEncoderStartNeverHoldsUpAnotherLane`). A stopping encoder's output callback is closed first
  (`SinkGate`), so the session stops hearing from it at once. A start that is stale by the time it runs (its
  session lost its consumers, was replaced on the lane, or failed) is dropped without opening an encoder,
  and a start that finishes after its session failed stops its encoder and leaves the session failed. The MF encoder's `stop()` itself only joins its
  event reader and hands the MFT to `modules/AsyncMftLifecycle` (see `encoder-capacity-probe.md`). Rehearsal
  2026-12-20 (#1506): re-enabling remote video crashed the core inside `nvEncMFTH264x` on an RTWorkQ thread
  (a queued driver item entered a critical section in freed MFT state; #570 was the same signature on HEVC).
- **Per-session behaviour.** Each session waits for its picture (`pictureWaitMs`; -1 waits forever for the
  startup paths, with a log line every 10 s), reports `multiview-export-failed`, opens a new tap session
  per encoder start (`beginSession`), and reopens on an export replacement after a 50 ms beat. The beat
  lets a consumer that changed its request in the meantime detach first, so its stale profile is never
  restarted.

`MultiviewSrtOutput` is a hub consumer:
- It keeps #1473's non-inheritable overlapped pipes, bounded stop, redacted FFmpeg stderr and
  `AnnexBAudPlacement`.
- Its muxer's `-r` is its session's actual encode fps.
- WebRTC drops AUDs instead.

`SharedGpuVideoEncoderPool` (the Program streams' pool, identical profiles only) is a different encoder
source and is not used here.

### Publisher (`WhipPublisher`)

- One libdatachannel `PeerConnection`: `disableAutoNegotiation`, MTU 1280, ICE servers from the request.
- WHIP without trickle:
  - gather (bounded 3 s);
  - POST the complete offer (`Content-Type: application/sdp`, `Authorization: Bearer`);
  - 201 + `Location` + SDP answer;
  - DELETE `Location` on stop.
- **Every HTTP request has one TOTAL deadline:**
  - 8 s for the POST, 1.5 s for the DELETE;
  - enforced by closing its WinHTTP handle from a watchdog;
  - a new `set-remote-video-output`, or destruction, cancels the request in flight at once, except a teardown DELETE (below).
  
  The cancel is sticky for every request already started. Each request records the client's cancel
  generation when it begins; a request that registers after a cancel aborts before any network wait.
  The cancel is taken inside the control lock, before the control thread can see the new request, so it
  only ever reaches the old request's HTTP (#1675). A teardown DELETE is sent with `cancellable = false`
  and is never cancelled: a disable followed by a quick re-enable once abandoned the old session's DELETE
  and left it live at the ingest (#1698). Its own 1500 ms deadline still bounds it, so a disable, a
  re-enable or exit waits at most that long for it.
  Exit sets `exiting` before it cancels, and the control thread checks it right before every POST.
  So disable and app exit never wait on a hanging ingest. Measured: a 1 s request against a server that
  never answers returns within the bound (before: 4000 ms, WinHTTP's per-phase timeouts); a cancel takes
  milliseconds (before: 22 s).
- **libdatachannel callbacks hold only shared objects:**
  - a `Signal` (mutex and condition variable);
  - a `FeedbackBridge` (PLI/FIR flag, REMB value);
  - weak `Session` pointers.
  
  They never hold the publisher itself, so a late callback after destruction is harmless.
- **Video** `mid=multiview`:
  - H.264 PT 96, `profile-level-id=64001f;packetization-mode=1;level-asymmetry-allowed=1`.
  - Handler chain: `RtcpObserver` -> `H264RtpPacketizer` (start-code separator, 1188-byte fragments,
    FU-A) -> `ClockedSenderReport` -> `RtcpNackResponder` (2048 packets) -> (`TestLossInjector`, harness
    only).
  - Each access unit goes through `H264ParameterSetCache`. It is keyed to the ENCODER session (its
    generation), not the PeerConnection, and updated by every unit whether or not a viewer is connected.
  - After a (re)connect nothing is sent until an IDR, and one is requested at once. It carries the
    session's SPS/PPS in band even from an encoder that emitted them only once. A new encoder (resize,
    restart) starts an empty cache.
- **Audio** `mid=pgm-audio` (Opus PT 111, 128 kbps) and `mid=monitor-audio` (Opus PT 112, 96 kbps):
  - 48 kHz stereo, `OPUS_APPLICATION_RESTRICTED_LOWDELAY` (CELT, 2.5 ms look-ahead). Both tracks use 20 ms
    frames, one per audio-worker tick. 10 ms monitor frames were tried and measured no lower glass-to-ear
    (113.5 vs 113 ms median over 16 claps each, #1505 round 2): the producer ticks every 20 ms, and a 10 ms
    `rmon` tick would break the worker's fixed 960-sample block contract (spec 4.2) for every bus.
  - The video and Program audio share msid `corevideo-multiview` and one CNAME, so a browser lip-syncs
    them. The monitor is its own stream. Cloudflare's SFU re-offers every track in its own stream, so on the
    A1 page only (owner ruling 2026-12-20) the page rewrites the SFU offer (`syncSdp`, `WhepPlayer` `syncTracks`)
    to put the picture and the monitor in one stream: the small picture waits for the monitor audio (measured
    3.7 / 11.9 / 10.2 ms apart, median of 6-8 claps, 1080p30). TD and Framing keep the fastest picture.
- **Threads:**
  - Control thread: signalling, connect, supervise, stats, congestion.
  - Media thread: H.264 normalisation + RTP send, and forwarding the bridge's PLI/FIR to the hub. It waits
    for units, a PLI/FIR (`FeedbackBridge::wantKeyframe` wakes it), a session change or exit; it never polls.
  - Audio thread: audio ring drain + Opus encode, then `AudioPacer` sends each frame at its first sample's
    media time plus the producer's lateness. Lateness is sampled once per producer BLOCK (a 20 ms audio-worker
    tick) and estimated as the 95th percentile over the last 100 blocks (2 s, capped at 60 ms), recomputed once
    per block, so a stall of a few blocks never holds the stream. A late frame goes at once; wire order is media
    order. Packets live in a fixed 64-slot pool (no allocation per frame). Audio used to be sent after each
    video batch on the media thread, so frames left in bursts and the browser's NetEq held the monitor ~80 ms
    (60 fps) to ~200 ms (30 fps).
  - The audio thread runs at MMCSS "Pro Audio" (Windows) / user-interactive QoS (Apple), like the core's other
    audio-timed threads, and logs whether the raise took.
  - It sleeps on the taps' wake (`AudioTapWake`: an atomic sequence plus a latched platform event, rung by
    every ring push without locking or blocking, so a push is never lost) until
    the next due packet, the next expected block (a lost-wakeup guard), or a session or ownership change; with
    nothing owned and nothing queued it waits with no timeout. While not connected it drops its queue, so it
    never wakes for overdue packets (`audioWakeDeadline`, never shorter than 1 ms).
  - The audio thread borrows the session for one pump and the media thread for one batch; both hand it back
    and teardown waits for that, so the session (and its PeerConnection) is destroyed on the control thread.
  - Every 10 s each track logs `[remote-video] audio pacing <mid>: <sent> sent, gap p50/p90/max (each
    packet's own send time), <n> not sent, offset, audio thread wakeups`.

### Never blocking the render and audio threads

- **Render thread:** the compositor only copies into a free decoupled-export slot of an enabled lane, or
  counts `submitRefused`.
- **Encoder thread (hub):**
  - The WHIP consumer copies the access unit into a bounded queue (30 units / 8 MiB).
  - Overflow drops to the next IDR, requests one and counts `videoQueueOverflow`.
  - `encoderCallbackMaxUs` reports the worst time spent there.
- **Audio worker:**
  - `RemoteAudioRing` is a wait-free SPSC ring of preallocated 20 ms slots. A push never locks or
    allocates; it rings the consumer's `AudioTapWake` (an atomic bump plus SetEvent / dispatch semaphore
    signal / semaphore release: never a mutex or condition variable on the real-time thread). When the media thread has not drained it, the block is dropped and counted (`audioRingFull`).
  - A drain is only REQUESTED by the control thread and executed by the consumer at its next `peek()`, so
    each index keeps one writer.
  - The worker pays one relaxed load per bus while no track wants it.

### Audio taps (read-only)

In the audio worker, right after the bus mix:
- **Program** is the `master` bus, UNDELAYED. The multiview it is lip-synced with is the live render, not
  the buffered Program output.
- **Monitor** is the REMOTE monitor bus `rmon` (`kRemoteMonitorBusId` in `RemoteAudioTap.h`).
  - Owner ruling 2026-12-19: remote PFL must never change the CVP machine's local headphones (`mon`).
  - The bus is added by PR #1475 (feat/engine-pfl-meters). Until it lands, the monitor track carries
    nothing.
  - It never falls back to `mon`, which would leak the local operator's listening.

**Timestamps.** Each block is stamped with `outputScheduled100ns`. That is the audio worker's SCHEDULED
TICK START, the time of the block's FIRST sample: the convention the shipping RTMP/SRT sender's shared
stream clock uses (#538). The ring carries it as `startSteadyNs`. Earlier revisions treated it as the
block END, which put the audio 20 ms early against the video (finding 7; the red test measured exactly
-20 ms).

The buses themselves are not changed: the engine PFL lane owns them.

**One consumer per ring.** A publisher drains and flags only the taps its own tracks use. That lets the
monitor run as its own WHIP session when an ingest takes only one audio track per session (MediaMTX
does).

### A/V sync: one media clock

Every RTP timestamp comes from the process steady clock:
- **Video:** the compositor's submit time of the encoded multiview pass (`MultiviewEncodeTap::noteSubmit`).
- **Audio:** the block's first-sample time. `OpusFrameAssembler` keeps an exact 20 ms frame cadence
  (960 samples, both tracks) and resyncs only on a gap over 20 ms. Pacing
  (`AudioPacer`) delays when a packet is sent, never its RTP timestamp, so Program's lip-sync with the
  multiview does not depend on it.

`RemoteMediaClock` maps that clock onto 90 kHz and 48 kHz from one epoch. `ClockedSenderReport` pairs NTP
"now" with the RTP time of "now" on the same mapping.

libdatachannel's stock `RtcpSrReporter` pairs NTP "now" with the last packet's timestamp instead. That is
late by each track's own send delay (about 6 ms for video, 20-40 ms for audio): a built-in skew of
15-35 ms, which this design removes.

### Congestion

libdatachannel has a REMB handler but no transport-wide congestion control, and an SFU answers with
receiver reports, NACKs and PLIs rather than REMB.

`WhipBitrateController` runs once a second on the video receiver report's fraction lost:

| Loss | Step |
|---|---|
| over 10 % | ×0.70 |
| over 2 % | ×0.85 |
| under 1 % for 5 s | ×1.08 |

- The target never goes above the configured `videoKbps` nor below max(300, ceiling/8). A REMB, when one
  arrives, caps it.
- **The target is applied only to an encode session WHIP owns alone.**
  - When WHIP shares a session with an SRT output at the identical profile, the hub refuses the change
    (finding 4).
  - WHIP then stays at the shared rate: congestion control is inactive, `sessions.sharedEncode: true`,
    logged once.
  - It never lowers another output's picture.
  - Choosing a different `videoKbps` gives WHIP its own session (and lane), where congestion control works.
- The target is offered every second whenever it differs from what was last applied, or while the encode is shared. The moment WHIP owns its session alone (the other output detached), the target the controller reached meanwhile takes effect, even if continued loss keeps it unchanged from then on.
- The remote encode never takes bits or sessions from Program recording or streaming. Backing off
  protects a venue uplink the Program stream shares.
- NACKs are answered from a 2048-packet store.

## Gateway contract (what the gateway lane must broker)

**CVP needs** (sent down the existing CVP socket as `{type:"video", ...}`, mapped onto `set-remote-video-output`):
- `whipUrl`: `https://<gateway>/show/<id>/whip`. The gateway Worker is the WHIP endpoint and publishes
  into Cloudflare Realtime SFU itself (remote-protocol.md section 8).
- `bearerToken`: the token that endpoint wants in `Authorization: Bearer`, scoped to publishing this
  one show and short-lived; CVP never stores it on disk and never logs it.
- Optional `iceServers` (STUN/TURN URLs) if the SFU needs them; Cloudflare's WHIP endpoint is public.
- `enabled:true` when the first viewer subscribes, `enabled:false` after the last leaves (with a grace
  period so a page reload does not cost a reconnect). `fps` 60 for the TD multiview.
- CVP reports progress in `compositor.remoteVideoOutput`; the gateway can show `state`/`reason`.

**Browsers need** (built; remote-protocol.md section 8):
- `POST /show/<id>/whep?tracks=...` with their invite or session cookie. Every role may view;
  `monitor-audio` only for a1/a2/producer. The gateway answers with the SFU's offer, the browser
  PATCHes its recvonly answer and DELETEs on leave (server offer, Realtime's documented subscribe
  flow, rather than the RFC's client offer).
- Track mapping: `mid=multiview` video; audio `mid=pgm-audio` = Program, `mid=monitor-audio` = the A1
  monitor bus (`rmon`, the remote monitor bus).
- An SFU may renumber mids on egress. The order is video, Program, monitor.
- MediaMTX also rewrites the H.264 fmtp to `42e01f` and the Opus fmtp to mono on egress. Roles: TD/producer
  play Program audio; A1/A2 play the monitor track. The video and Program audio share a stream id, so the
  browser lip-syncs them.

## Cloudflare Realtime wiring (gateway side: built)

The gateway (`services/remote-gateway`, [`remote-protocol.md`](remote-protocol.md) section 8) is the
WHIP endpoint. There is no Cloudflare-hosted WHIP URL for Realtime SFU: the Worker implements WHIP on
the Realtime sessions/tracks API, like Cloudflare's `whip-whep-server` example. In detail:
- Answers CVP-side code must handle:
  - WHIP DELETE may get **404** when the gateway already retired that publish (disable, link drop,
    newer publish). Treat it as done.
  - A stale overlapping POST gets **409 `superseded`**. A newer POST from the same CVP already won.
- It mints a 256-bit publish token per enable, hands CVP `{type:"video", enabled, whipUrl, bearerToken,
  fps:60, videoKbps:6000, tracks}` over the gateway socket, and enables/disables on viewer presence
  (30 s grace).
- It publishes CVP's offer as one Realtime session with one track per mid: `multiview`, `pgm-audio`,
  `monitor-audio`. The API takes up to 64 tracks per `tracks/new` call, so the "three tracks in one
  session" question has no API obstacle. The second monitor session (`output: "monitor"`) is not
  needed unless the live test below shows otherwise.
- It serves browsers their playback sessions.

Still to verify live:
- Three tracks in one session, end to end.
- H.264 High `64001f` accepted and forwarded.
- Measure A/V sync and loss recovery through Cloudflare.
  - MediaMTX measured a ~37 ms residual after Chrome's sync converged.
  - MediaMTX drops whole access units on late retransmissions.
- Verify through the gateway: H.264 High (`64001f`) end to end (if Realtime insists on Constrained
  Baseline, the encode profile becomes a hub profile field), and whether Realtime forwards REMB or
  transport-cc. The gateway's `Location` is absolute and no PATCH/trickle is offered (405).
- WAN measurement (this document measured loopback). TURN for venues that block UDP (WHIP over TCP/TLS
  is not implemented here: `ice-failed` names it).
- Supervisor restart after a parked failure. (The shell side is built: the gateway `video` frame drives this RPC and Settings > Remote shows `compositor.remoteVideoOutput`, see `remote-protocol.md` §9.)

## Dependencies and licensing

Pinned source archives with SHA-256, fetched by `native/cmake/CoreVideoWebRtc.cmake`
(`COREVIDEO_WITH_WEBRTC`, ON in `scripts/build-native-dev.ps1`): libdatachannel v0.24.9 (MPL-2.0) with
its submodules libjuice (MPL-2.0), libsrtp (BSD-3), usrsctp (BSD-3), plog (MIT); libopus v1.5.2
(BSD-3). libdatachannel files are not modified (MPL-2.0 is file-level copyleft); CoreVideo's handlers
derive from its public `MediaHandler` in `native/src/modules/WhipPublisher.cpp`. libdatachannel's
logging goes to the core log through a callback, never to stdout (the JSON pipe).

**DTLS backend: Mbed TLS 3.6.8 (3.6 LTS, Apache-2.0)**, owner-approved 2026-12-19.
- It is pinned the same way: the release tarball, verified by SHA-256.
- It is built static with `native/cmake/mbedtls-cvp-user-config.h`, which enables `MBEDTLS_SSL_DTLS_SRTP`.
  The stock config leaves that off, and libdatachannel's DTLS-SRTP needs it.
- Install rules are skipped for the vendored subprojects (`CMAKE_SKIP_INSTALL_RULES`): nothing is installed.
- The build uses nothing outside the repository and the pinned archives.
- CI: `native-production-windows` configures with `-DCOREVIDEO_WITH_WEBRTC=ON`, and the runner fetches
  the archives at configure time. Release and beta builds go through `scripts/build-native-dev.ps1`, which sets it ON.
- A build with the option OFF compiles the publisher as a stub that fails with `webrtc-unavailable`.
- Full rows: `docs/alpha-third-party-inventory.md`.

## Tests

- `WhipPolicy.*`, `WhipRtcp.*`, `H264AccessUnit.*`, `RemoteMediaClock.*`, `OpusFrameAssembler.*`, `AudioPacer.*`,
  `AudioWake.*`, `WhipAudio.*` (frame sizes and the assembler; no Opus), `RemoteAudioTap.*`, `MultiviewEncodeHub.*`,
  `RemoteVideoOutputRpc.*`: portable, every build (including `COREVIDEO_WITH_WEBRTC=OFF`, which has no libopus).
- With WebRTC: `WhipRtp.*` (FU-A packetization of a known IDR, byte-exact reassembly, timestamps,
  marker; Opus TOC and RTP timestamps), `WhipHttp.*` (WinHTTP against a local fake server: bearer,
  content type, Location, DELETE, unreachable), `WhipPublisher.*` (in-process WHIP loopback whose ingest
  is a second libdatachannel PeerConnection: 201 + Location, intact IDR with SPS/PPS and no AUD, audio
  frames, IDR on the receiver's PLI, DELETE with the same token, session released; 403 parks after one
  POST; 503 retries with backoff and keeps the session; the token never appears in any log line).
- `WhipLiveHarness.*`: the env-gated measurement harness (`scripts/qa/remote-webrtc/run-whip-live.sh`).
