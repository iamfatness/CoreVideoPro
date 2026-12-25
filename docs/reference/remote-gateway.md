# CVP Remote gateway link (outbound connector)

CVP Remote lets a remote crew (EIC, TD, A1, A2, GFX, Producer) run the show from a browser; an EIC (engineer in charge) has every role's controls and admins the panel. The venue opens no ports. CVP dials **out** to a hosted Cloudflare gateway (a Worker plus one Durable Object per show), and the gateway relays browser commands to CVP and fans CVP's state out to the browsers. This page covers the CVP end: `native-shell/CoreVideoPro.Control/Gateway/`. The wire contract is "CVP Remote — protocol contract v0", §5, as amended by §6 (v0.1) (the `cvp-remote-design` repo, `docs/remote-protocol.md`).

## Turning it on (Settings > Remote)

The owner connects CVP from **Settings > Remote** (the gear in the Studio top bar, or Ctrl+,). No environment variables are needed.

1. Sign in at **remote.corevideo.io/admin** and create the show (or open it). Copy its **Show ID**. The page shows the **show secret** once, so copy it then. If it is lost, rotate it on the same page to get a new one.
2. In CVP, open **Settings > Remote**. Leave **Gateway URL** at `https://remote.corevideo.io`, and paste the **Show ID**.
3. Paste the **Show secret** into the password box, then press Enter or click away. CVP saves it encrypted on this PC (DPAPI, for this show only) and clears the box. It is never shown again. To change it later, click **Replace secret**.
4. Turn **Allow remote crew** on. The status line should read **Connected** within a few seconds. Crew members who open the show appear under **Connected now** with their name and role.

The panel:

| Control | What it does |
|---|---|
| **Allow remote crew** | Off by default. When on, CVP connects at startup and stays connected. Turning it off drops the link at once. |
| **Gateway URL** | The gateway's **site address only**, default `https://remote.corevideo.io`. It must be `https://` (or `wss://`). Plain `http://` is accepted only for a loopback host, such as a local `wrangler dev`. A path (for example `/admin/`), `?` or `#` part is refused with "Use the site address only, e.g. https://remote.corevideo.io", because a path would send the dial to the wrong place. A bad URL shows a red line under the field and keeps the link off. The reason is typed (`GatewayUrlProblem`), not matched from error text. |
| **Show ID** | 3 to 64 letters, numbers, `-` or `_` (the gateway's own rule). |
| **Show secret** | Paste only, then Enter or click away. The box is disabled ("Enter the Show ID first") until a valid Show ID is entered. It keeps the pasted text until the save succeeds, so a failed save never loses a secret the admin page shows only once. Once saved, the secret is never displayed back. **Replace secret** shows the box again. Saves are latest-wins per show. |
| **Connect / Disconnect** | **Disconnect** drops the link and keeps it down until **Connect** or the next app start. The toggle stays on. **Connect** redials now. It also retries a link that could not start, and takes the show back after another CVP took it over (4000). |
| **Status** | One line: `Off`, `Connecting`, `Connected`, `Can't reach gateway (retrying in N s)`, `Secret rejected — paste a new one from remote.corevideo.io/admin` (HTTP 401/403 or close 4001; the link is held down until a new secret or Connect), `Show not found — check the Show ID`, `Another CoreVideo Pro took over this show (press Connect to take it back)`, `Couldn't start the gateway link (details in launch.log) — press Connect to retry`, or `Not connected — <why>` when the settings are complete and the toggle is on but the control service the link runs on is not up. When the link is off because something is missing, the line says what, with one `Off — ` prefix. A separate error line under the buttons is plain language. It stays until the same action succeeds, and the raw exception goes to `launch.log` only. |
| **Connected now** | Who the gateway reports in its `presence` frames: name and role (EIC, TD, A1, A2, GFX, Producer). It is empty while the link is down. The Studio top bar's REMOTE chip shows the same people with their pages, the switcher lease, Release, Revoke and the last remote actions (`docs/reference/studio-status-strip.md`). |
| **Open <host>** / **Open admin page** | The first link is labelled from the host it opens, which is the origin of the Gateway URL. The second opens `<site>/admin`. |

Every change takes effect live, with no app restart. `RemoteGatewayController` (`Control/Gateway/RemoteGatewayController.cs`) re-resolves the configuration and starts, stops or restarts the one `GatewayClient`. **Order:** the view model hands each change to the controller from the UI thread. The controller records it synchronously (settings, Disconnect), then applies it on the thread pool, one at a time, always using the newest recorded state. A quick off/on therefore always ends in the state the UI shows. No secret-store I/O runs on the UI thread or under the controller's view lock. The old client is fully disposed before the new one dials, so two links for one show never overlap. A pasted secret is saved under the Show ID the panel shows, passed explicitly, never under the last-applied one. Saving the same values again never drops a live link. A new show id or secret restarts it. Status and presence updates arrive on background threads and are coalesced onto one low-priority UI turn (`StudioViewModel.RefreshRemoteGatewayView`).

### Where the settings live

- **Allow remote crew, Gateway URL, Show ID** are saved in the app settings file (`production-output-preferences.json`, fields `RemoteEnabled`, `RemoteGatewayUrl`, `RemoteShowId`). These fields are additive, with no version bump. An older file loads with remote crew off.
- **The show secret** is saved **only** in its own DPAPI file, `%LOCALAPPDATA%\CoreVideoPro\remote\gateway-secrets.json` (`DpapiGatewaySecretStore`). The file is a map of show id to a `"dpapi:"+base64` value (`DpapiSecretProtector`, CurrentUser), which is the secrets-at-rest rule in [secrets-and-oauth.md](secrets-and-oauth.md). There is one entry per show: saving one show's secret never removes another's, and a secret saved for one show is never sent to another. Changing the Show ID asks for that show's secret unless one is already saved. Plaintext or corrupt entries are ignored, never trusted. A read failure before a save throws, so it can never drop the other shows' entries. The secret is never written to the settings JSON, a log line, the status text, `/state`, `/snapshot` or a support bundle (the bundle collects log tails and its own JSON only). The file sits under the app data root, so a run with `COREVIDEO_APP_DATA_DIR` overridden (probes, drills) never reads or writes the owner's.

### Environment variables (still supported, and they win)

If **any** of the three variables below is set, the environment is in control. The panel locks its fields, and the saved settings and stored secret are ignored. The panel's note names exactly which variables are set and, if only some are set, which are missing (`GatewayStatusText.EnvironmentNote`). All three are then required. If only some are set, the link stays off and the status line reads `Off — environment variables partly set, missing …`. Remove the variables to hand control back to Settings.

| Variable | Meaning |
|---|---|
| `COREVIDEO_GATEWAY_URL` | Gateway origin, for example `wss://remote.example.com`. Must be `wss://` (`https://` is read as `wss://`). Plain `ws://` is accepted only for a loopback host such as a local `wrangler dev`. No query string. |
| `COREVIDEO_GATEWAY_SHOW` | The show id. |
| `COREVIDEO_GATEWAY_KEY` | The show secret. |

Precedence: environment (any variable set) > Settings > Remote > off.

### The dial and the secret

CVP dials `wss://<host>/show/<showId>/cvp` with the header `Authorization: Bearer <secret>` (contract §6). The dial URL has no query string, so the secret is never in a URL. The gateway still accepts `?key=`, but CVP does not use it. Log lines, the status text and `GatewayClientOptions.ToString()` never contain the secret. Any error text is passed through `Redact`, which strips the key (raw and URL-escaped) even when an exception quotes it.

### Why the link is down (`GatewayStatus.Problem`)

The status line comes from `GatewayStatus.Problem`. That value is classified from the handshake's HTTP status and the gateway's close code, never by parsing error text:

| Cause | Problem | Status line |
|---|---|---|
| Handshake HTTP 401 or 403 (the gateway answers a show that was never set up the same way) | `SecretRejected` (held down) | Secret rejected — paste a new one from `<host>/admin` |
| Close code **4001** (the secret was rotated in /admin) | `SecretRotated` | Secret rejected — paste a new one from `<host>/admin` |
| Handshake HTTP 404 (a show id the gateway refuses) | `ShowNotFound` | Show not found — check the Show ID |
| Close code **4000** (another CVP connected to the same show; the newest wins) | `Replaced` | Another CoreVideo Pro took over this show (press Connect to take it back) |
| The client factory threw (set by the controller) | `StartFailed` | Couldn't start the gateway link (details in launch.log) — press Connect to retry |
| DNS, TLS, refused, timeout, 5xx or a dropped link | `Unreachable` | Can't reach gateway (retrying in N s) |

`ClientWebSocketConnectionFactory` sets `CollectHttpResponseDetails` and turns a refused handshake into `GatewayHandshakeRejectedException(statusCode)`. `IGatewayConnection.CloseCode` carries the close code. **4000, 4001 and a 401/403 handshake hold the link down** (`GatewayClient.IsHoldDown`): the client stops redialling. Otherwise two CVPs on one show would take it from each other forever, and a rotated secret would hammer the gateway. The link stays down until **Connect** or **Replace secret**, which restart the client. Every other failure redials with backoff. While it redials, the problem is kept, so the line does not flicker to "Connecting". If the client factory throws, the status reads `Couldn't start the gateway link (details in launch.log)`, the raw reason is logged, and Connect stays offered to retry.

`MainWindow` hands the controller a client factory (`GatewayClient.Create` on the shared control surface) after the OSC and HTTP servers (`StudioViewModel.StartRemoteGatewayAsync`). OSC, HTTP/WS and CVP Remote each start in their own `try`, so if one fails (for example port 8010 taken by another CVP or Companion, or a bad `COREVIDEO_OSC_PORT`) the others still start. If the control surface itself fails, `ReportRemoteGatewayUnavailable` makes the panel say `Not connected — CoreVideo Pro's control service did not start (details in launch.log)`. It stops the controller in `StopControlServerAsync`. `GatewayClient.StartFromEnvironment` is kept for tests and tools.

## What it does

- **Ping.** A gateway `{type:"ping"}` is answered with `{type:"pong"}`. The pong goes in the reply queue, so it is never dropped as stale. `presence` frames (`{type:"presence", clients:[{id, name, role, pages, via}]}`, one entry per person since 2026-12-21; `via` since 2026-12-24) are recorded in `GatewayClient.Presence` (`GatewayPresenceClient`: `pages` defaults to 1 and is clamped to 1..999, `via` is kept only when it is `account` or `invite`) and raise `PresenceChanged` for Settings > Remote. They are never answered, and they are cleared when the link drops. Entries without a string name and role are skipped, and at most 64 are kept. `link`, `error` and any unknown frame types are ignored (contract §6).
- **Invokes.** The gateway sends `{type:"invoke", requestId, action, args, client}`. CVP runs it through `HttpControlRouter.HandleAsync("POST", "/invoke", …)`, the same parse, catalog bind, lease check and surface call that `POST /invoke` uses, in process and without loopback HTTP. The router is built on the **shared** `ControlSession.For(surface)`, the same session `HttpControlServer` uses, so the lease and `seq` are the same for local `/invoke`, `/ws` and the gateway. The gateway rewrites `requestId` as `<connId>.<browserRequestId>` (§6). CVP treats it as opaque and echoes it byte-for-byte. CVP replies `{type:"result", requestId, ok, error, data, seq}`. `seq` is the router's: the session feed frame that shows the effect. A malformed invoke (no `action`, or `args` that is not an array) is answered with `ok:false` on its `requestId`.
- **State.** `SessionStateSource` forwards every `session.Feed.Published` frame as `{type:"state", seq, state}`, with the same seq and JSON as `/ws`. On every connect and reconnect it sends `session.Feed.Snapshot()`: fresh state labelled with the last published seq.
- **Meters.** If the surface has meters (`IControlMeterSource`), a pump calls `session.ReadMeterFrame()` every 40 ms (`MeterInterval`, 25 Hz) while the link is up. It forwards `{type:"meters", seq, t, strips, buses}` only when the frame's `seq` differs from the last one sent on that link. The seq is the meter source's revision, which moves only on new measurements, so an unchanged reading is never resent over the WAN. A `null` read (the read failed) is a transient miss: it is counted in `MeterMisses` and logged once, then at most every 30 s, and polling continues. A surface with no meter source is never polled.
- **Heartbeat.** A WebSocket PING goes out every 15 s (`KeepAliveInterval`). If no PONG arrives within 15 s (`KeepAliveTimeout`), the link is dropped and redialled.
- **Reconnect.** The client redials after 1, 2, 4, 8, 16, then 30 s, each delay scaled by a jitter factor between 0.8 and 1.2 and clamped to 1–30 s. A session that stayed up for at least 10 s resets the backoff. A connect attempt times out after 15 s. Nothing is replayed after a reconnect: invokes still in flight when the link dropped get no reply, and per the contract the gateway fails them with `cvp-offline`.

## Remote video

The gateway turns the core's WHIP publisher on and off with `{type:"video", …}` (`remote-protocol.md` §9). The pieces:

- **Checks and status words.** `RemoteVideoRequest.Parse` (`Gateway/GatewayRemoteVideo.cs`) checks the frame against `GatewayClientOptions.BaseUri`:
  - https on the same host and port, under the gateway's path prefix (http only for a `ws://` loopback gateway, to its own host and port);
  - fps 30/60, 300-20000 kbps, and known tracks;
  - the core's own `whipUrl` and token limits (`MaxWhipUrlLength` 2048, `MaxBearerTokenLength` 4096, printable ASCII), mirrored from `WhipPolicy.h`, which a test reads to catch drift. `RemoteVideoStatusText` turns the core's reason ids into plain words.
- **Sending to the core.** `GatewayVideoLink` (one per `GatewayClient`) keeps a desired state with a generation number. One worker drives the core toward the newest generation, one call at a time.
  - A result is applied only if its generation is still the newest.
  - A core refusal of an enable is followed by an explicit disable, because the core keeps its previous session when it refuses.
  - A failed disable is retried once.
  - A failed start is retried while the gateway still wants video (2 s, 5 s, 10 s, then every 30 s, reset by `live`), but only what waiting can fix: a parked failure the core marks `retryable` (the multiview not rendering yet, the encoder busy or slow), `core-unavailable` (the engine is not running) and `core-restarted` (the core restarted under the request: `BridgeRemoteVideoOutput` counts core instances). The core reconnects WHIP network failures itself. A failure counts only once the core's status carries the `revision` the core gave the request. Any gateway frame, link end or close cancels a pending retry (`GatewayVideoLink`; remote-protocol.md §9 "Who retries what").
  - The video is turned off when a session ends, and in `DisposeAsync` (`CloseAsync`). The controller disposes the client on Disconnect, "Allow remote crew" off, a show or secret change, and app exit, so all of those turn the video off too.
  - After its 3 s wait, the link releases ownership: `IRemoteVideoOutput.Release` makes the shared output refuse its later calls (`superseded`), even calls already queued. A worker that outlives its client can never turn off the next client's video.
- **The core side.** `IRemoteVideoOutput` is implemented by `WinUI/Services/BridgeRemoteVideoOutput.cs`. It sends the root-level `set-remote-video-output` RPC (`MediaCoreCommandBuilder.BuildRemoteVideoOutputRequest`, then `MediaCoreSupervisor.SetRemoteVideoOutputAsync`), and reads status from each snapshot's `compositor.remoteVideoOutput` (`NativeRemoteVideoOutputState`). It sends calls one at a time, in order (a semaphore), and checks the owner after each call gets its turn. Its status is off whenever the core is not running, and `CoreStopped()` (from the bridge's status event) resets it, so "live" never sticks after the engine stops. `StatusObservedAt` dates the last snapshot. An identical re-enable is skipped only if the core reported healthy within the last 5 s.
- **Status.** Each change of state or reason gives one `gateway: video: …` log line, one `VideoStatusChanged`, and one `{type:"video-status"}` frame. The status is computed, numbered and serialized under one lock. The client's slot keeps only the highest number, and listeners re-read the newest status rather than trusting the order of events. Every `video` frame is also answered with the current status. Settings > Remote shows `RemoteGatewayController.VideoStatusLine` under the link status, for example "Video: failed — No free video encoder — close an ISO or stream output". While the link is up and video is not off, the link line gains "· video sending" or "· video failed". A refusal shown before a link drop is cleared when the link ends, so it is not reported again after a reconnect.
- **The token.** It lives only on the request object, kept in memory while the gateway wants video so a failed start can be retried. `RemoteVideoRequest.ToString` prints `token set`. No log, status or frame carries the token.

## Back-pressure

Each link has a single sender.

- **Results and pongs** wait in a queue and are never dropped silently. If more than 256 are waiting, the link is torn down loudly and redialled.
- **State and meters** each have one newest-wins slot. On a slow uplink a newer frame replaces the unsent one, and the counts appear in `GatewayStatus.DroppedStateFrames` / `DroppedMeterFrames`. A state frame with an older `seq` never replaces a newer one.
- **The producer side never waits.** On the UI thread, a state change only swaps the slot and signals the sender. JSON serialization and the network write happen on the sender task.
- **Stalled sends.** A send that cannot complete within 10 s drops the link with "send stalled … (uplink too slow)" and redials.

## Status

`GatewayClient.Status` (`GatewayStatus`) holds the link state (`Disabled`, `Connecting`, `Connected` or `Error`), the last error, consecutive failures, the next retry delay and the drop counters. `StatusChanged` is raised on every change, and each change writes one `control: gateway: …` line to `launch.log`.

The status is **not** in `ControlState`. `ControlSession.GetState` overlays only the lease, so adding the gateway status would need a new `ControlState` field and a session hook, which is more than a one-line change. It is left as a follow-up.

## Frame size guard

The gateway drops CVP frames over 1 MB (§6). CVP never sends a frame larger than `MaxOutboundFrameBytes` (900 KB):

- **State frames carry the remote projection** (`GatewayStateFrame.Project`): `ControlState` with `nativeObservation` null. That field is the whole redacted core snapshot, kept for `GET /state` and the local `/ws`; no page and not the gateway read it. Before this (P0, rehearsal 2026-12-20) it rode every gateway frame: ~355 KB of a ~400 KB state, the graphics template catalog alone ~313 KB (120 rows). Once the Graphics library asks for thumbnails, every catalog row gains `thumbnail.pngBase64` (up to 320x180 PNG), the frames passed 1.1 MB and then 1.5 MB, every one was skipped, and the whole remote crew froze. The gateway frame also skips the projection's per-frame parse of the core JSON.
- **An oversized state frame is trimmed, not skipped** (`GatewayStateFrame.Serialize`). CVP drops top-level state fields largest first until the frame fits: first the fields no page reads, then the page fields (`GatewayStateFrame.PageFields`) outside the essential set (`GatewayStateFrame.Essential`: scene ids, lease, lease rules, transition, inputs, Take, FTB, recording, streaming, engine, lower third on air). The frame lists what it dropped in `trimmed: [field, ...]` beside `state`, and a page reads a missing field as empty for that frame. Each trim is counted in `GatewayClient.TrimmedStateFrames` and logged as `gateway: TRIMMED an oversized state frame (seq N): … dropped <field> <bytes> bytes, …` (largest first; the first time, then at most every 30 s). The log names the field to fix.
- **A state frame whose essential fields alone are over the limit** is skipped, not sent. The state is cached and the next state frame is a full snapshot, so the next push resyncs.
- **An oversized meters frame** is skipped the same way.
- **An oversized invoke result** is replaced by `ok:false, error:"reply-too-large: N bytes"` on the same `requestId`, so the caller is not left waiting.

Every skip is counted in `GatewayClient.OversizeFrames`. The first skip writes a `gateway: SKIPPED an oversized … frame` line to `launch.log`, and further skips write one line at most every 30 s, with the running count.

## Tests

`native-shell/CoreVideoPro.Control.Tests/GatewayClientTests.cs` drives the client against an in-memory link (`GatewayFakes.cs`) and a real `ClientWebSocket` against a loopback `HttpListener` WebSocket server. The tests cover:

- an invoke round-trip with its `requestId` (opaque, echoed unchanged), including refusals and bad arguments;
- the dial URI having no query string, the key arriving only as `Authorization: Bearer`, and close code 4001 being named;
- ping answered with pong, while `link`, `error` and unknown frames are ignored and `presence` is recorded, not answered;
- the snapshot on connect and state frames with rising `seq`;
- results whose `seq` comes from the router and is followed by a state frame at or after it;
- meters sent only when their `seq` changes, in the contract shape; read misses are transient (logged once, polling continues); a surface with no meters is never polled;
- state frames without `nativeObservation`, whose projection is never evaluated for the gateway;
- an oversized state frame trimmed (the dropped field named in `trimmed` and the log) and sent; one whose essential fields are too large skipped with a loud log and the next frame resyncing; and an oversized result turned into `reply-too-large`;
- (`GatewayStateFrameTests.cs`) the trim order: fields no page reads before page fields, essential fields never, and every listed page field a real `ControlState` property;
- reconnect with 1 s then 2 s backoff, and the reset after a stable session;
- the key never appearing in logs or status, including when an exception quotes the full dial URL;
- a stuck uplink dropping 49 of 50 state frames and 9 of 10 meter frames while keeping the newest, never dropping the result, and never blocking the producer.

`native-shell/CoreVideoPro.Control.Tests/RemoteGatewaySettingsTests.cs` covers Settings > Remote. It runs on every CI host:

- precedence: settings drive the link; any environment variable takes over, even with the toggle off; partly set variables keep control, and the line and note name exactly what is set and missing, with no doubled `off:` prefix; and a secret saved for another show is never sent;
- the URL rule (site address only, https/wss for any host, http/ws only for loopback; a path, `?` or `#` is refused with a typed `GatewayUrlProblem`) and the show id rule (one error text, from `IsValidShowId`);
- the status line for every state, including 4001 and 4000, a failed start, and handshake 401/403/404 being classified by HTTP status;
- presence parsing;
- the controller against the fake gateway: no dial before the control surface exists; the same settings never restart the link; a show change stops the old link; a pasted secret goes to the store under the show id passed in, keeping other shows' secrets, and dials with it; Disconnect then Connect; toggle off; dispose; a burst of toggles always ending in the newest state; no secret-store read on the caller's thread or in a getter; a throwing factory giving a plain-language status with the raw detail logged, and Connect retrying; 4000, 4001 and a 401/403 handshake holding the link down with no redial until Connect or **Replace secret**; 25 queued secret saves ending with the newest; complete settings without a control surface never reading a bare `Off`; the secret box accepting a paste only with a valid Show ID; and environment in control;
- a real `ClientWebSocket` against a loopback listener that answers 401 or 404;
- the secret never appearing in a log line, the status line or any frame CVP sends up the link (the state snapshots `/state` serves).

`native-shell/CoreVideoPro.WinUI.Tests/RemoteGatewaySettingsStorageTests.cs` covers storage: URL, show and toggle round-trip through the settings file, and the secret never appears in it; the preferences type has no remote secret field; older files load with remote crew off; the DPAPI store is encrypted at rest, keeps one entry per show across instances, and ignores plaintext or corrupt entries; the store lives under the app data root; the controller saves to the store without logging the secret; the error line stays until the same action succeeds and is plain language; and the site link is labelled from its host. Every store lives in a temp folder. `RemoteGatewaySupportBundleTests.cs` proves the secret never appears in a support bundle: every shape a log line could quote it in (Bearer header, `COREVIDEO_GATEWAY_KEY=`, `?key=`, a JSON field) is redacted; a real controller run's log lines, plus a stray Bearer line, are archived into a bundle zip with no entry containing the secret; and the default bundle sources never include the secrets file.

Remote video tests:
- `native-shell/CoreVideoPro.Control.Tests/GatewayRemoteVideoTests.cs`:
  - frame checks: a different host, a lookalike or sub-domain host, another port, non-https, a user name in the URL, or a path outside the gateway prefix are all refused; so are a bad fps, bitrate, tracks, token or `enabled`;
  - status words for every core state and the main reasons;
  - the `video-status` frame shape;
  - against a fake core: enable and disable send the right request, and a repeated off is not resent; a host mismatch never reaches the core and turns running video off; a gateway disconnect turns video off and the re-enable after the reconnect turns it back on (with the new token), and dispose turns it off again; a client that never enabled video never talks to the core; a core refusal is reported once and never retried; a connector without a media engine reports `unavailable`; the controller shows the video line, appends it to the link line, and turns video off when "Allow remote crew" goes off;
  - the token never appears in a log line, a status or any frame CVP sends.
- `native-shell/CoreVideoPro.MediaCore.Tests/RemoteVideoOutputCommandTests.cs` covers:
  - the root-level request (a disable carries no URL or token);
  - the core's accepted answer and its refusal reason;
  - `compositor.remoteVideoOutput` parsed from a snapshot, and absent from older cores.
- `native-shell/CoreVideoPro.WinUI.Tests/BridgeRemoteVideoOutputTests.cs` covers:
  - every field passed to the core;
  - a refusal and a core that is not running come back as results, not exceptions, and a disable with no core running needs no call;
  - status raised only when the state or reason changes.
- `GatewayVideoReviewTests.cs` has one test for each finding of the #1487 review:
  - a refused enable is followed by a disable;
  - a stale failure never overwrites a newer success;
  - a worker that outlives its client cannot reach the core;
  - a failed disable is retried once, and a disable that keeps failing stays bounded;
  - status frames go out in order;
  - a stale healthy status is not trusted;
  - token and URL limits match `WhipPolicy.h`, which the test reads;
  - no video word on a dropped link, and no stale failure after a reconnect;
  - http is allowed only for a loopback `ws://` gateway.

  `BridgeRemoteVideoOutputTests` adds:
  - a released owner's call that was already queued is refused;
  - the status is off while the core is not running.
