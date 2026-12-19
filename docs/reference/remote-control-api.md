# Remote control API (CVP Remote, protocol v0)

The shell side of remote TD / A1 / GFX surfaces. The design contract is the CVP Remote
`remote-protocol.md` (sections 1-3 and the v0.1 amendments); this page is what the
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
- No `client` = the **local operator** (the CVP machine: its UI, F-keys, loopback HTTP, OSC,
  Companion). A `client` without a string `id` is a 400.
- Status: 200 ok, 400 bad envelope or args, 409 `lease-held`, 422 refused.
- Every v0 action takes one JSON object as `args[0]` (it reaches the surface as its JSON text).
  Actions with an obvious single field also accept the bare value, so OSC works:
  `/cvp/input/preview 3`, `/cvp/audio/monitor/source/set aux-1`, `/cvp/qa/in q-3`.
- `HttpControlRouter.InvokeAsync(InvokeRequest)` and `TryParseInvoke` are public so the gateway
  client can relay without HTTP.

## `seq` and `/ws`

- `/ws` frames are `{type: "state", seq, state}`; the first frame after connect is a full snapshot
  labelled with the last published `seq`. Every later frame is a full snapshot too.
- `ControlStateFeed`: a request for a frame joins the pending one or allocates the next `seq`. One
  loop publishes in `seq` order; it waits 15 ms (coalescing), clears the pending slot, **then**
  reads the state. So the frame named by a reply's `seq` was read after the action completed.
- Pushes come from: every invoke, lease changes, the surface's debounced property changes (150 ms),
  and (v0) scene-list changes and graphics playout `Changed` (playlist, Q&A).
- Each socket has its own bounded send queue (64 frames, drop oldest). Inbound socket frames are
  ignored.
- The Companion module unwraps `type: "state"` frames (`companion-module-corevideopro/src/main.ts`).

## Switcher lease

- `control.lease.acquire` succeeds when free or already the caller's; `control.lease.release`
  frees the caller's own lease; `control.lease.takeover` always succeeds. Keyed on `client.id`
  (the gateway's invite id, stable across page reloads). Answered by the session, never the
  surface.
- While held, a **switcher** action from another remote client fails with `lease-held`:
  `transport.*`, `scene.*`, `input.preview`, `input.program`, `graphics.*`, `qa.*`, and the legacy
  `ohg.gfx.*` Q&A/Headline in/out ids (same effect as `qa.in/out`). Audio is outside the lease, and
  so are reads: every `*.list`, `*.state`, `*.status` action and `graphics.strip`.
- The local operator is never blocked, its acquire always succeeds (it takes the lease), and it can
  release a remote holder's lease. There is no expiry: a holder that disappears keeps the lease
  until someone releases or takes over.
- `state.lease`: `{holderId, holderName, role, since, local}` or `null`.

## Actions

| Action | Behaviour |
|---|---|
| `transport.cut` | The ordinary Take with a one-shot `cut` transition; the selected transition is unchanged. |
| `transport.auto` | The ordinary Take with the selected transition. |
| `transport.transition.set` | Positional `[mode, durationMs?]` or `{type, durationMs?}`. Fade/Dip/Wipe 0-5000 ms (default 300, `TransitionDurationMs`, kept for the session, shown in the Studio picker); Smart move keeps 300/500/750/1000; a time with Cut is ignored; an unknown mode is refused. |
| `input.preview` | The slot's source full-frame on Preview (the multiviewer tile click, `PreviewMultiviewTile`). Empty slot refused. |
| `input.program` | `input.preview`, then `transport.cut`. |
| `audio.strip.set` | `{sourceId, faderDb?: -24..24, mute?, solo?, pan?: -1..1}` on the mixer channel (`MediaCoreAudioMixChannelWire`), one sync, never moves the operator's selection. `trimDb` is refused (one gain stage). Solo is solo-in-place: it restricts the whole mix, Program included. Screen-share audio (`share:` / `zoom-share`) is locked: mute and fader are refused. |
| `audio.monitor.source.set` | `pgm`, a bus id such as `aux-1` / `aux-2`, or `pfl:<sourceId>` for a mixer strip (the engine's **pre-fader, pre-processing listen**; Program, stream, record, ISO, aux and every program bus byte-identical; one at a time; the bus kept for when PFL is replaced). **Who asks decides which monitor** (owner ruling 2026-12-19): a request with a remote `client` drives the remote monitor bus `rmon` only (`pgm` = master); a request without one (the local operator) drives the local monitor (`pgm` = `mon`, a bus = the Audio page's Listen). A remote action never changes the local monitor. Never Solo. Unknown strip refused. Engine details: `audio-pfl-and-meters.md`. |
| `qa.list` | `{items, currentId, nextId}` (same as `state.qa`). |
| `qa.approve` | Mukana connected: approves the waiting question (`mukana-waiting`), which becomes the Q&A row's text (owner ruling 2026-11-14: the operator approves each Mukana question). Local queue: typed questions are already approved (no-op success for a known id). |
| `qa.in` | Shows the Q&A row (the `ohg.gfx.question.in` path). With an id, the local queue first points at that question (`GraphicsPlayoutService.LoadQuestionByIdAsync`). |
| `qa.next` | Local queue: Next; on air the row changes through Update (no out/in, the owner's Next rule), off air it is shown. Mukana: refused (approval already loads the row). |
| `qa.out` | Hides the Q&A row. |
| `scene.route.framing.set` | `{sceneId, routeIndex | routeId, scale: 1..4, offsetX/Y: -1..1, glideMs?: 0..3000, scope?: scene|source}` writes `SourceScale/SourceOffsetX/SourceOffsetY` (normalized like the canvas editor). A scene on Program changes on air at once, and the route carries `framingGlideMs` for the next 2 s + glide so the core eases it; a scene only on Preview changes in Preview; a scene on both with no glide changes the Preview working copy (a pending Take). Scope `source` frames every route in every scene showing the same Show Input slot / participant / device. |

## State additions

`lease`, `transition {type, durationMs}` (0 for cut), `inputs[].online` (assigned and the source is
present: `ShowInputSlotViewModel.IsSourceMissing`), `inputs[].tally` (`pgm`/`pvw`/`none` from the
core's program-tally fact, the same input the panelist tally page uses), `audioStrips[]`
(`trimDb` always null), `audioMonitor {source, volumeDb}` (the LOCAL monitor; null dB when the volume is 0; `source` is `pfl:<id>` while a local PFL is set), `remoteMonitor {busId: "rmon", source, pflSourceId, pflLive}` (**contract addition**: the remote monitor bus remote clients drive; `pflLive` is the engine's report that the PFL source delivered audio in the newest meter frame, null while none flows or no PFL), `qa`,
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

- `{type: "meters", seq, t, strips, buses}` at 25 Hz while a meters socket is open, from
  `IControlMeterSource` (the surface). `ControlSession.ReadMeterFrame()` is the producer the
  gateway uses, so both share one meter numbering.
- Source: the core's own `audio-meters` event (about 26 Hz, its own stdout lane, never the
  snapshot), merged per read over the last 60 ms so a 25 Hz reader never skips a frame's peak
  (`AudioMeterFeed`). Details, tap point and cost: `audio-pfl-and-meters.md`.
- Strips (**post-fader**, owner ruling 2026-12-19: what each channel contributes, after fader,
  pan, mute, solo and inserts): `peakDbfs`, `rmsDbfs` over the frame window, `lufsM` (400 ms) and
  `lufsS` (3 s) BS.1770, `truePeakDbfs` 4x oversampled. A muted strip meters silence. Added:
  `inputPeakDbfs`, `inputRmsDbfs`, the **pre-fader** input (the signal PFL plays), null when not
  measured. LUFS is null until its window has been filled once; a strip with no audio in the window
  is all null.
- Buses: every bus's peak and RMS; `busId: "master"` (the program signal) also carries
  `lufsM/lufsS/lufsI/truePeakDbfs`; other buses' LUFS and true peak are null. There is no `pgm`
  bus id.
- Fallback when no meter frame is fresh (500 ms: a hosted `EngineHost` core, a core restart): the
  snapshot values at about 4 Hz, strips post-fader peak and RMS (the same meaning), LUFS and
  `input*` null.
- #1469: `/state audioSources[].rmsDbfs` used to be filled from `ParticipantAudioMix.Lufs`, which
  actually holds the core's RMS (the field is misnamed), and `peakDbfs` from `TruePeakDb` (a sample
  peak). Both now come from `MeasuredRmsDbfs` / `MeasuredPeakDbfs`, set only from a native channel
  and null otherwise. The Audio page still labels the same values LUFS / dBTP (follow-up).

## Not here yet

Mac shell (rows blocked on `RMT` in `contracts/control.platforms.json`), trim, lease expiry, a
manual T-bar, post-processing PFL (owner ruling, `audio-pfl-and-meters.md`).
