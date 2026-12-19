# Remote control API (CVP Remote, protocol v0)

The shell side of remote TD / A1 / GFX surfaces. The design contract is the CVP Remote
[`remote-protocol.md`](remote-protocol.md) (sections 1-3 and the v0.1 amendments); this page is what the
Windows shell implements and where. Code: `native-shell/CoreVideoPro.Control/`
(`ControlSession`, `ControlLease`, `ControlStateFeed`, `ControlMeters`,
`ControlRequestObject`, `Http/*`), `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs`,
`Services/RemoteControlRules.cs` (pure rules, unit-tested) and
`ViewModels/StudioViewModel.RemoteControl.cs`.

## Transports and the shared session

- `HttpControlServer` (`127.0.0.1:8011`; LAN only with `COREVIDEO_HTTP_LAN=1` and a token),
  `OscControlRouter` (UDP `:8010`) and the gateway client all invoke through **one
  `ControlSession` per surface** (`ControlSession.For(surface)`). The session owns the switcher
  lease and the numbered state feed, so every transport agrees on the lease holder and on `seq`.
- `GET /state` = the surface state with `lease` overlaid. `GET /manifest`, `GET /snapshot` unchanged.

## `/invoke` envelope

```
POST /invoke {action, args[], requestId?, client?: {id, name, role}}
-> {requestId, ok, error?, data?, previewSceneId?, seq}
```

- **v0 callers** (a `requestId` or a `client`) get `requestId` echoed byte for byte (it is opaque:
  the gateway rewrites it to `<connId>.<browserRequestId>`) and `seq`. **Legacy callers** (no
  `requestId`, no `client`: Companion, scripts, the cross-platform fixtures) keep the original
  `{ok, error?, data?, previewSceneId?}` reply unchanged.
- **Identity comes from the transport, never the body.** Owner ruling 2026-12-19: a caller with
  no `client` that the **transport authenticates** is the **local operator**, wherever it sits.
  It is never blocked by a remote lease, and it can take or override the lease. That covers:
  - a loopback HTTP connection with no `X-Forwarded-For` / `Forwarded` / `X-Real-IP` header;
  - an HTTP request carrying the valid `COREVIDEO_CONTROL_TOKEN` bearer (`?token=` on a WebSocket
    upgrade). A LAN bind (`COREVIDEO_HTTP_LAN=1`) requires this token, so Companion or a Stream
    Deck on another PC is local;
  - any OSC sender the server accepts: loopback, or a LAN sender when the operator opted OSC onto a
    trusted network (`COREVIDEO_OSC_TRUSTED_NETWORK=1`). `LoopbackOnly` actions are still refused
    to a LAN sender.
  (`HttpControlServer.OriginOf`, `OscControlRouter`.)
- A body `client` is always a **remote** identity, whatever the transport. That is how the
  gateway connector arrives: in-process, with the gateway's `client` in the body. A `client`
  without a string `id`, or with the reserved id `local` or any id starting with `anonymous`, is a
  400.
- A caller with no `client` and no transport authentication is an **anonymous remote caller**,
  named per transport and address (`anonymous:http:<address>`). It is covered by the lease and can
  never acquire or take over the lease (`lease-needs-identity`, 409): an address is not an
  identity. Two paths lead here:
  - a loopback relay that adds a forwarding header when no token is configured;
  - the in-process `HttpControlRouter.HandleAsync(method, path, body)` default.

  A LAN caller without the token cannot reach the router at all: a LAN bind refuses to start
  without a token, and every request is checked.

- **The local monitor belongs to the CVP machine** (owner ruling 2026-12-19). A remote caller (any
  body `client`, or an unauthenticated caller) gets `local-monitor-only` (403) for
  `audio.monitor.set`, `audio.monitor.volume`, `audio.monitor.source.set` (on this branch it picks
  what the local monitor listens to; the remote monitor bus `rmon` comes with #1475) and
  `audio.route.set` into `mon`. Remote routes to the program, aux and stream buses are allowed
  (`ControlSession.LocalMonitorRefusal`). The local operator, LAN Companion included, is unaffected.

## `seq`, `/ws` and `/ws/v2`

- `/ws` is unchanged for released clients (Companion, third parties, the Mac shell's contract):
  the raw camelCase `ControlState` on connect and on every change (it gains the additive v0
  fields).
- `/ws/v2` frames are `{type: "state", seq, state}`; the first frame after connect is a full
  snapshot labelled with the last published `seq`. Every later frame is a full snapshot too.
  Both sockets are fed by the same frames. The gateway connector uses the session in-process
  (`Feed.Published`, `Feed.SnapshotAsync`), not either socket.
- `ControlStateFeed`: a request for a frame joins the pending one or allocates the next `seq`. One
  loop publishes in `seq` order; it waits 15 ms (coalescing), clears the pending slot, **then**
  reads the state. So the frame named by a reply's `seq` was read after the action completed.
- The state is read on the surface's own thread (`IControlStateReader`: the WinUI surface
  marshals to the UI thread, because the state enumerates UI-owned scenes, routes and Show
  Inputs). A read that fails or takes longer than 2 s (`ControlStateFeed.ReadTimeout`: a blocked
  UI thread) is retried for the same `seq` (backing off to 1 s); an older state is never published
  under a newer `seq`.
- A stalled feed is never silent: `GET /health` answers `{ok, lastSeq, feed: {stalled,
  stalledSince, consecutiveFailures, lastError, pendingSeq}}` without reading state; every v0
  invoke reply carries `"feedStalled": true` while it lasts; launch.log gets
  `control: STATE FEED STALLED …` on the first failure and at most every 10 s, and one
  `state feed recovered` line (`IControlFeedObserver`).
- Reads (`ControlLease.ReadOnlyActionIds`) and refused actions change nothing, so their reply
  carries the last published `seq` and no frame is built.
- Pushes come from: every invoke, lease changes, the surface's debounced property changes (150 ms),
  and (v0) scene-list changes and graphics playout `Changed` (playlist, Q&A).
- Each socket has its own bounded send queue (64 frames, drop oldest). Inbound socket frames are
  ignored.

## Switcher lease

- `control.lease.acquire` succeeds when free or already the caller's; `control.lease.release`
  frees the caller's own lease; `control.lease.takeover` always succeeds. Keyed on `client.id`
  (the gateway's account id for a Google sign-in, or the invite id for a guest; both stable
  across page reloads). Answered by the session, never the
  surface.
- While held, every action from another remote client fails with `lease-held`, except the
  explicit exemptions: reads (`ControlLease.ReadOnlyActionIds`: `scene.list`, `qa.list`,
  `zoom.speaker.status`, `tiles.hands.state`, `mukana.names.state`, `graphics.playlist.list`,
  `graphics.layout.list`, `graphics.template.list`, `graphics.strip`), audio (`audio.*`) and the
  lease actions. An allow-list of exemptions, so a new Program-changing action is covered by
  default (a test walks the whole registry).
- The local operator is never blocked, its acquire always succeeds (it takes the lease), and it can
  release a remote holder's lease. There is no expiry: a holder that disappears keeps the lease
  until someone releases or takes over.
- `state.lease`: `{holderId, holderName, role, since, local}` or `null`.

## Actions

| Action | Behaviour |
|---|---|
| `transport.cut` | The ordinary Take with a one-shot `cut` transition passed as a parameter (`TransportCoordinator.TakeAsync(transitionOverride)` → `ITransportHost.SyncTakeAsync` → `SyncActiveSceneAsync`); the selected transition is unchanged. A guarded Shot Layout Take keeps its own. |
| `transport.auto` | The ordinary Take with the selected transition. |
| `transport.transition.set` | Positional `[mode, durationMs?]` or `{type, durationMs?}`. Fade/Dip/Wipe 0-5000 ms (default 300, `TransitionDurationMs`, kept for the session, shown in the Studio picker); Smart move keeps 300/500/750/1000; a time with Cut is ignored; an unknown mode is refused. |
| `input.preview` | The slot's source full-frame on Preview (the multiviewer tile click, `PreviewMultiviewTile`). Empty slot refused. |
| `input.program` | `input.preview`, then `transport.cut`. |
| `audio.strip.set` | `{sourceId, faderDb?: -24..24, mute?, pan?: -1..1}` on the mixer channel (`MediaCoreAudioMixChannelWire`), one sync, never moves the operator's selection. `trimDb` is refused (one gain stage). `solo` is refused: it is solo-in-place (it restricts the whole mix, Program included, and would drop the locked share audio); a remote A1 listens with PFL. Screen-share audio (`share:` / `zoom-share`) is locked: mute and fader are refused. |
| `audio.monitor.source.set` | Local operator only on this branch (see the monitor ruling above). `pgm` (no bus listened), or a bus id such as `aux-1` / `aux-2` (the Audio page's exclusive Listen). `pfl:<sourceId>` is refused: the engine has no pre-fader listen tap and Solo would cut Program. |
| `qa.list` | `{items, currentId, nextId}` (same as `state.qa`). |
| `qa.approve` | Mukana connected: approves the waiting question (`mukana-waiting`), which becomes the Q&A row's text (owner ruling 2026-11-14: the operator approves each Mukana question). Local queue: typed questions are already approved (no-op success for a known id). |
| `qa.in` | With an id, the local queue first points at that question (`GraphicsPlayoutService.LoadQuestionByIdAsync`). Then: off air, Show (the `ohg.gfx.question.in` path); on air, Update (a Show of an on-air row is a no-op, so the new or approved text would never reach viewers). |
| `qa.next` | Local queue: Next; on air the row changes through Update (no out/in, the owner's Next rule), off air it is shown. Mukana: refused (approval already loads the row). |
| `qa.out` | Hides the Q&A row. |
| `scene.route.framing.set` | `{sceneId, routeIndex | routeId, scale: 1..4, offsetX/Y: -1..1, glideMs?: 0..3000, scope?: scene|source}` writes `SourceScale/SourceOffsetX/SourceOffsetY` (normalized like the canvas editor). A scene on Program changes on air at once, and the route carries `framingGlideMs` for the next 2 s + glide so the core eases it; a scene only on Preview changes in Preview; a scene on both with no glide changes the Preview working copy (a pending Take). Scope `source` frames every route showing the same Show Input slot / participant / device, in scenes that already have stored routes (the ones `state.scenes` lists), never the internal one-up scenes; starter routes are never created. |

## State additions

`lease`, `transition {type, durationMs}` (0 for cut), `inputs[].online` (assigned and the source is
present: `ShowInputSlotViewModel.IsSourceMissing`), `inputs[].tally` (`pgm`/`pvw`/`none` from the
core's program-tally fact, the same input the panelist tally page uses), `audioStrips[]`
(`trimDb` always null), `audioMonitor {source, volumeDb}` (null dB when the volume is 0), `qa`,
`scenes[] {id, name, layout, routes[]}` (the rail, internal one-up scenes excluded; each route is
`{routeIndex, routeId, sourceId, x, y, w, h, scale, offsetX, offsetY, framingGlideMs}` from the
scene's stored routes: the box is canvas-relative 0..1 and null when the layout places the route;
`sourceId` is null for speaker / share / empty routes; a scene never opened yet lists no routes),
`qa.current {id, text, who, approved}` (the question on the row, also after it aired).
`audioMonitor.volumeDb` is `20·log10(volume)` of the linear 0..1 monitor volume that
`audio.monitor.volume` still sets. OSC feedback adds
`input/{slot}/online`, `input/{slot}/tally`, `transition/type`, `transition/durationMs`,
`lease/holderName`.

## `/ws/meters` (#1469)

- `{type: "meters", seq, t, strips, buses}`, checked at 25 Hz while a meters socket is open and
  sent only when the meter source's revision moved (`ControlMeterReading.Revision`, which is the
  frame's `seq`). The WinUI surface moves it when a new core snapshot or mixer channel list
  arrives; a faster meter source (the core meter stream in #1475) just moves it more often. A late
  joiner gets the current frame at once. `ControlSession.ReadMeterFrame()` is the producer the
  gateway uses: send when `seq` differs from the last one sent.
- Strips: `peakDbfs` (the core's post-fader **sample** peak) and `rmsDbfs` (post-fader RMS) from
  the native mix channel; null until the core measured the source, and null at the -120 floor
  (the same primed rule as buses). `lufsM`, `lufsS` and
  `truePeakDbfs` per strip are null: the core does not measure them per source.
- Strip meters are **post-fader** (after mute, fader and pan), like the Audio page's output meters.
- Buses: `peakDbfs`/`rmsDbfs` from the routing matrix bus taps (only buses that carried signal that
  tick; a tap with no frames or a value at the -120 floor is null); the Program bus is `busId: "master"` (post-mastering) and also carries BS.1770
  `lufsM/lufsS/lufsI/truePeakDbfs` (null while unprimed, -120); it is listed even when no tap
  carried signal that tick. There is no `pgm` bus id.
- The shell sees these values at the snapshot cadence (about 4 Hz), so consecutive frames repeat.
- #1469: `/state audioSources[].rmsDbfs` used to be filled from `ParticipantAudioMix.Lufs`, which
  actually holds the core's RMS (the field is misnamed), and `peakDbfs` from `TruePeakDb` (a sample
  peak). Both now come from `MeasuredRmsDbfs` / `MeasuredPeakDbfs`, set only from a native channel
  and null otherwise. The Audio page still labels the same values LUFS / dBTP (follow-up).

## Not here yet

Mac shell (rows blocked on `RMT` in `contracts/control.platforms.json`), a real `pfl:` tap, trim,
lease expiry, a manual T-bar, per-strip loudness.
