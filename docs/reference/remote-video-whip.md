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
audioRingFull, audioNotConnected, testLoss}`, `encoderCallbackMaxUs`, `sessions {liveGpuEncoders,
sharedEncodeConsumers, recordingActive, probeCeiling, bitrateChangesRefused}`, `connects`,
`reconnects`, `nextRetryInMs`, `connectMs` (POST -> connected). Nested under `compositor` like
`multiviewOutput`, so the observation schema and the generated C# model are unchanged.

## Loud failures

| reason | when | what happens |
|---|---|---|
| `no-multiview-picture` | the multiview is not rendering within 3 s | parked `failed` |
| `no-free-encoder-session` | the NVENC session was refused; the sentence quotes live GPU encoders, recording state and the probed ceiling | parked `failed` |
| `no-hardware-encoder`, `encoder-unhealthy`, `encoder-start-timeout` | encoder missing / device loss / start stuck | parked `failed` |
| `whip-http-<code>` | 4xx other than 408/429 (wrong URL, refused or expired token: the sentence says so for 401/403) | parked `failed`, never retried |
| `whip-http-<code>` | 5xx, 408, 429 | `reconnecting` with backoff |
| `whip-unreachable`, `whip-no-answer`, `whip-bad-answer` | transport error / no SDP / bad SDP | `reconnecting` |
| `whip-no-location` | 201 without `Location` (no way to DELETE) | parked `failed` |
| `ice-failed` | ICE found no path, or the connection was lost / disconnected for 5 s | `reconnecting` |
| `dtls-failed` | ICE connected but DTLS never completed | `reconnecting` |
| `webrtc-unavailable` | a build with `COREVIDEO_WITH_WEBRTC=OFF` | parked `failed` |

Reconnect backoff: 1, 2, 4, 8, 16, 30, 30 ... s. A reconnect keeps the NVENC session and the audio taps,
so another output cannot take the session in the gap. Every state change is one `[remote-video]` log line.

## Design

### Shared encode (`MultiviewEncodeHub`)

Encoder sessions are the show machine's scarce resource (driver ceiling 12; Program recording + 8 ISOs +
a stream + the multiview = 11). The SRT output (`set-multiview-output`) and the WHIP publisher therefore
share ONE encode: `MultiviewEncodeHub` owns the compositor tap (`MultiviewEncodeTap`), the one
`MediaFoundationGpuVideoEncoder` (low-latency H.264, no B-frames, CBR) and the submit -> bitstream
latency, and fans each access unit out to its consumers.

`MultiviewSrtOutput` became a consumer. The fixes from the #1473 review moved into the hub, so both
outputs get them:
- the per-request picture wait (`pictureWaitMs`; -1 waits forever and logs every 10 s, used by the
  environment startup paths);
- `waitingFor`;
- `multiview-export-failed`;
- a new tap session per encoder start (`beginSession`);
- the shared `AnnexBAudPlacement`, still applied only by the SRT muxer path. WebRTC drops AUDs instead.

The SRT output keeps its non-inheritable overlapped pipes, its bounded stop and its redacted FFmpeg
stderr. The upstream review tests pass against the hub.

`SharedGpuVideoEncoderPool` is not used. It shares only identical profiles, while the hub merges
profiles on purpose (the lowest bitrate wins, for WHIP congestion control). The hub's encode is always
`lowLatency`, with the compositor export's source size.

With both attached the encode takes the largest size, the highest fps, the shortest GOP (both ask 1 s) and the LOWEST bitrate any consumer wants, so WHIP congestion control can pull the shared encode
down but never push an SRT viewer above what it asked for. A size/fps/GOP change restarts the encoder (one
IDR gap); a bitrate change is applied live (`GpuVideoEncoder::setTargetBitrateKbps`, implemented in the MF
encoder through `CODECAPI_AVEncCommonMeanBitRate` on its encode thread; a refusal is counted and logged
once). IDR requests are rate-limited to one per 250 ms so a burst of PLIs costs one keyframe.

### Publisher (`WhipPublisher`)

- One libdatachannel `PeerConnection`; `disableAutoNegotiation`, MTU 1280, ICE servers from the request.
  WHIP without trickle: gather (bounded 3 s), POST the complete offer (`Content-Type: application/sdp`,
  `Authorization: Bearer`), 201 + `Location` + SDP answer, DELETE `Location` on stop.
- **Video** `mid=multiview`: H.264 PT 96, `profile-level-id=64001f;packetization-mode=1;level-asymmetry-allowed=1`
  (High, matching the encode). Handler chain: `RtcpObserver` -> `H264RtpPacketizer` (start-code
  separator, 1188-byte fragments, FU-A) -> `ClockedSenderReport` -> `RtcpNackResponder` (2048 packets) ->
  (`TestLossInjector`, harness only). Each access unit goes through `H264ParameterSetCache`: Annex-B or
  AVCC in, Annex-B out, AUD and filler dropped, SPS/PPS put in front of any IDR that lacks them. After a
  (re)connect nothing is sent until an IDR, and an IDR is requested at once.
- **Audio** `mid=pgm-audio` (Opus PT 111, 128 kbps) and `mid=monitor-audio` (Opus PT 112, 96 kbps):
  48 kHz stereo, 20 ms frames, `OPUS_APPLICATION_RESTRICTED_LOWDELAY` (CELT, 2.5 ms look-ahead). The video
  and Program audio share msid `corevideo-multiview` and one CNAME, so a browser lip-syncs them; the monitor
  is its own stream.
- **Threads.** Control thread: signalling, connect, supervise, stats, congestion. Media thread: H.264
  normalisation + RTP send, audio ring drain + Opus encode + send. libdatachannel's own threads only set
  atomics and notify. Nothing here runs on the render, audio or encoder thread except a bounded copy.

### Never blocking the render and audio threads

- Render thread: unchanged from #1473. The compositor only copies into a free decoupled-export slot or
  counts `submitRefused`.
- Encoder thread (hub): the WHIP consumer copies the access unit into a bounded queue (30 units / 8 MiB);
  overflow drops to the next IDR, requests one and counts `videoQueueOverflow`. `encoderCallbackMaxUs`
  reports the worst time spent there.
- Audio worker: `RemoteAudioRing` is a wait-free SPSC ring of preallocated 20 ms slots. A push never locks
  or allocates; when the media thread has not drained it the block is dropped and counted
  (`audioRingFull`). The worker pays one relaxed load per bus while no track wants it.

### Audio taps (read-only)

In the audio worker, right after the bus mix:
- **Program** is the `master` bus, UNDELAYED. The multiview it is lip-synced with is the live render, not
  the buffered Program output.
- **Monitor** is the REMOTE monitor bus `rmon` (`kRemoteMonitorBusId` in `RemoteAudioTap.h`).
  - Owner ruling 2026-12-19: remote PFL must never change the CVP machine's local headphones (`mon`).
  - The bus is added by PR #1475 (feat/engine-pfl-meters). Until it lands, the monitor track carries
    nothing.
  - It never falls back to `mon`, which would leak the local operator's listening.

Both taps are stamped with the block's grid time (`outputScheduled100ns`, the shared stream clock the
RTMP/SRT sender already uses). The buses themselves are not changed: the engine PFL lane owns them.

**One consumer per ring.** A publisher drains and flags only the taps its own tracks use. That lets the
monitor run as its own WHIP session when an ingest takes only one audio track per session (MediaMTX
does).

### A/V sync: one media clock

Every RTP timestamp comes from the process steady clock: video = the compositor's submit time of the
encoded multiview pass (`MultiviewEncodeTap::noteSubmit`); audio = the block's grid time, minus its
length for the first sample (`OpusFrameAssembler` keeps an exact 960-sample cadence and resyncs only
on a gap over 20 ms). `RemoteMediaClock` maps that clock onto 90 kHz and 48 kHz from one epoch, and
`ClockedSenderReport` pairs NTP "now" with the RTP time of "now" on the same mapping. libdatachannel's
stock `RtcpSrReporter` pairs NTP "now" with the last packet's timestamp, which is late by each track's
own send delay (about 6 ms for video, 20-40 ms for audio): a built-in skew of 15-35 ms that this removes.

### Congestion

libdatachannel has a REMB handler but no transport-wide congestion control, and an SFU answers with
receiver reports, NACKs and PLIs rather than REMB. `WhipBitrateController`, once a second on the video
receiver report's fraction lost: over 10 % -> x0.70, over 2 % -> x0.85, under 1 % for 5 s -> x1.08, never
above the configured `videoKbps` nor below max(300, ceiling/8). A REMB, when one arrives, caps it. The
target goes to the hub's live bitrate. The remote encode is its own NVENC session, so this can only ever
lower the REMOTE stream; it cannot take bits or sessions from Program recording or streaming, and backing
off protects a venue uplink the Program stream shares. NACKs are answered from a 2048-packet store.

## Gateway contract (what the gateway lane must broker)

**CVP needs** (sent down the existing CVP socket as `set-remote-video-output`):
- `whipUrl`: the WHIP endpoint for this show's publish session. For Cloudflare Realtime that is the
  WHIP ingest URL the Worker creates for the show (Realtime "WHIP/WHEP" API: one live input per show).
- `bearerToken`: the token that endpoint wants in `Authorization: Bearer`, scoped to publishing this
  one show and short-lived; CVP never stores it on disk and never logs it.
- Optional `iceServers` (STUN/TURN URLs) if the SFU needs them; Cloudflare's WHIP endpoint is public.
- `enabled:true` when the first viewer subscribes, `enabled:false` after the last leaves (with a grace
  period so a page reload does not cost a reconnect). `fps` 60 for the TD multiview.
- CVP reports progress in `compositor.remoteVideoOutput`; the gateway can show `state`/`reason`.

**Browsers need** (handed out by the Durable Object with the invite):
- The WHEP playback URL for the same session, plus its own short-lived viewer token if the SFU wants one
  (`Authorization: Bearer` on the WHEP POST). Browsers POST a recvonly offer (1 video + 2 audio
  transceivers), get a 201 + answer + `Location`, and DELETE it on leave.
- Track mapping: `mid=multiview` video; audio `mid=pgm-audio` = Program, `mid=monitor-audio` = the A1
  monitor bus (`rmon`, the remote monitor bus).
- An SFU may renumber mids on egress. The order is video, Program, monitor.
- MediaMTX also rewrites the H.264 fmtp to `42e01f` and the Opus fmtp to mono on egress. Roles: TD/producer
  play Program audio; A1/A2 play the monitor track. The video and Program audio share a stream id, so the
  browser lip-syncs them.

## Left for the Cloudflare Realtime wiring

- The gateway Worker: create the Realtime app/session per show, mint the publish token and per-viewer
  WHEP tokens, hand CVP its `whipUrl`/`bearerToken` and browsers their WHEP URL, enable/disable on
  viewer presence.
- Verify that Cloudflare's WHIP endpoint takes three tracks (one video, two Opus) in one session.
  - MediaMTX does not. It takes one video and one audio track per session and refuses the rest.
  - If Cloudflare refuses too, the monitor becomes its own WHIP session. The publisher already supports
    that (per-publisher tap ownership; measured here with MediaMTX). The core RPC then needs a second
    output instance, e.g. `set-remote-video-output {output: "monitor", ...}`. That is not built yet.
- Measure A/V sync and loss recovery through Cloudflare.
  - MediaMTX measured a ~37 ms residual after Chrome's sync converged.
  - MediaMTX drops whole access units on late retransmissions.
- Verify against Cloudflare's WHIP endpoint: H.264 High (`64001f`) acceptance (if it insists on
  Constrained Baseline, the encode profile becomes a hub profile field), two Opus tracks, `Location`
  semantics, PATCH/trickle not needed, and whether it forwards REMB or transport-cc.
- WAN measurement (this document measured loopback). TURN for venues that block UDP (WHIP over TCP/TLS
  is not implemented here: `ice-failed` names it).
- Shell/remote UI for the status node; supervisor restart after a parked failure.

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

- `WhipPolicy.*`, `WhipRtcp.*`, `H264AccessUnit.*`, `RemoteMediaClock.*`, `OpusFrameAssembler.*`,
  `RemoteAudioTap.*`, `MultiviewEncodeHub.*`, `RemoteVideoOutputRpc.*`: portable, every build.
- With WebRTC: `WhipRtp.*` (FU-A packetization of a known IDR, byte-exact reassembly, timestamps,
  marker; Opus TOC and RTP timestamps), `WhipHttp.*` (WinHTTP against a local fake server: bearer,
  content type, Location, DELETE, unreachable), `WhipPublisher.*` (in-process WHIP loopback whose ingest
  is a second libdatachannel PeerConnection: 201 + Location, intact IDR with SPS/PPS and no AUD, audio
  frames, IDR on the receiver's PLI, DELETE with the same token, session released; 403 parks after one
  POST; 503 retries with backoff and keeps the session; the token never appears in any log line).
- `WhipLiveHarness.*`: the env-gated measurement harness (`scripts/qa/remote-webrtc/run-whip-live.sh`).
