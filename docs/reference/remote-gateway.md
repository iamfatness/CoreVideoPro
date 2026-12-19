# CVP Remote gateway link (outbound connector)

CVP Remote lets a remote crew (TD, A1, A2, GFX, Producer) run the show from a browser. The venue opens no ports. CVP dials **out** to a hosted Cloudflare gateway (a Worker plus one Durable Object per show), and the gateway relays browser commands to CVP and fans CVP's state out to the browsers. This page covers the CVP end: `native-shell/CoreVideoPro.Control/Gateway/`. The wire contract is "CVP Remote — protocol contract v0", §5, as amended by §6 (v0.1) (the `cvp-remote-design` repo, `docs/remote-protocol.md`).

## Turning it on

The link is off unless all three variables are set. If only some are set, it stays off and `launch.log` names the missing ones.

| Variable | Meaning |
|---|---|
| `COREVIDEO_GATEWAY_URL` | Gateway origin, for example `wss://remote.example.com`. Must be `wss://` (`https://` is read as `wss://`). Plain `ws://` is accepted only for a loopback host such as a local `wrangler dev`. No query string. |
| `COREVIDEO_GATEWAY_SHOW` | The show id. |
| `COREVIDEO_GATEWAY_KEY` | The show secret. |

CVP dials `wss://<host>/show/<showId>/cvp` with the header `Authorization: Bearer <secret>` (contract §6). The dial URL has no query string, so the secret is never in a URL. The gateway still accepts `?key=`, but CVP does not use it. Log lines, the status text and `GatewayClientOptions.ToString()` never contain the secret. Any error text is passed through `Redact`, which strips the key (raw and URL-escaped) even when an exception quotes it.

If the show secret is rotated, the gateway closes the link with code 4001. The status then reads "show secret rotated, update COREVIDEO_GATEWAY_KEY", and CVP keeps redialling with backoff until the key is updated and the app restarted.

`MainWindow` starts it right after the HTTP control server (`GatewayClient.StartFromEnvironment`) and disposes it in `StopControlServerAsync`.

## What it does

- **Ping.** A gateway `{type:"ping"}` is answered with `{type:"pong"}`. The pong goes in the reply queue, so it is never dropped as stale. `presence`, `link`, `error` and any unknown frame types are ignored (contract §6).
- **Invokes.** The gateway sends `{type:"invoke", requestId, action, args, client}`. CVP runs it through `HttpControlRouter.HandleAsync("POST", "/invoke", …)`, the same parse, catalog bind, lease check and surface call that `POST /invoke` uses, in process and without loopback HTTP. The router is built on the **shared** `ControlSession.For(surface)`, the same session `HttpControlServer` uses, so the lease and `seq` are the same for local `/invoke`, `/ws` and the gateway. The gateway rewrites `requestId` as `<connId>.<browserRequestId>` (§6). CVP treats it as opaque and echoes it byte-for-byte. CVP replies `{type:"result", requestId, ok, error, data, seq}`. `seq` is the router's: the session feed frame that shows the effect. A malformed invoke (no `action`, or `args` that is not an array) is answered with `ok:false` on its `requestId`.
- **State.** `SessionStateSource` forwards every `session.Feed.Published` frame as `{type:"state", seq, state}`, with the same seq and JSON as `/ws`. On every connect and reconnect it sends `session.Feed.Snapshot()`: fresh state labelled with the last published seq.
- **Meters.** If the surface has meters (`IControlMeterSource`), a pump calls `session.ReadMeterFrame()` every 40 ms (`MeterInterval`, 25 Hz) while the link is up. It forwards `{type:"meters", seq, t, strips, buses}` only when the frame's `seq` differs from the last one sent on that link. The seq is the meter source's revision, which moves only on new measurements, so an unchanged reading is never resent over the WAN. A `null` read (the read failed) is a transient miss: it is counted in `MeterMisses` and logged once, then at most every 30 s, and polling continues. A surface with no meter source is never polled.
- **Heartbeat.** A WebSocket PING goes out every 15 s (`KeepAliveInterval`). If no PONG arrives within 15 s (`KeepAliveTimeout`), the link is dropped and redialled.
- **Reconnect.** The client redials after 1, 2, 4, 8, 16, then 30 s, each delay scaled by a jitter factor between 0.8 and 1.2 and clamped to 1–30 s. A session that stayed up for at least 10 s resets the backoff. A connect attempt times out after 15 s. Nothing is replayed after a reconnect: invokes still in flight when the link dropped get no reply, and per the contract the gateway fails them with `cvp-offline`.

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

- **An oversized state frame** is skipped, not sent. The state is cached and the next state frame is a full snapshot, so the next push resyncs.
- **An oversized meters frame** is skipped the same way.
- **An oversized invoke result** is replaced by `ok:false, error:"reply-too-large: N bytes"` on the same `requestId`, so the caller is not left waiting.

Every skip is counted in `GatewayClient.OversizeFrames`. The first skip writes a `gateway: SKIPPED an oversized … frame` line to `launch.log`, and further skips write one line at most every 30 s, with the running count.

## Tests

`native-shell/CoreVideoPro.Control.Tests/GatewayClientTests.cs` drives the client against an in-memory link (`GatewayFakes.cs`) and a real `ClientWebSocket` against a loopback `HttpListener` WebSocket server. The tests cover:

- an invoke round-trip with its `requestId` (opaque, echoed unchanged), including refusals and bad arguments;
- the dial URI having no query string, the key arriving only as `Authorization: Bearer`, and close code 4001 being named;
- ping answered with pong, while `presence`, `link`, `error` and unknown frames are ignored;
- the snapshot on connect and state frames with rising `seq`;
- results whose `seq` comes from the router and is followed by a state frame at or after it;
- meters sent only when their `seq` changes, in the contract shape; read misses are transient (logged once, polling continues); a surface with no meters is never polled;
- an oversized state frame skipped with a loud log and the next frame resyncing, and an oversized result turned into `reply-too-large`;
- reconnect with 1 s then 2 s backoff, and the reset after a stable session;
- the key never appearing in logs or status, including when an exception quotes the full dial URL;
- a stuck uplink dropping 49 of 50 state frames and 9 of 10 meter frames while keeping the newest, never dropping the result, and never blocking the producer.
