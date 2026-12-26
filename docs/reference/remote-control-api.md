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
  `audio.monitor.set`, `audio.monitor.volume` and `audio.route.set` into `mon`. A remote
  `audio.monitor.source.set` is allowed because it drives the separate remote monitor bus `rmon`,
  never `mon` (#1475); it is still refused if the surface cannot route it to `rmon` (a surface that
  is not an `IControlClientAwareSurface`). Remote routes to the program, aux and stream buses are
  allowed (`ControlSession.LocalMonitorRefusal`). The local operator, LAN Companion included, is
  unaffected.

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
  surface. At the CVP machine the Studio top bar's REMOTE chip shows the holder and offers
  Release on the holder's row (`ControlLease.ReleaseHolder`: only if that person still holds it)
  and Take back control (`Takeover` as the local operator, then Release control);
  `docs/reference/studio-status-strip.md`.
- While held, every **switcher** call from another remote client fails with `lease-held`. One
  source decides which: each action's own entry (the registry, or a provider's action through the
  catalog: enforcement and the manifest use the same lookup). `Switcher` defaults to true, so a new
  action is covered unless marked; `ReadOnly` marks reads (never covered;
  `ControlLease.ReadOnlyActionIds` is derived from it); and an action that takes one JSON object may
  carry `ExemptFields` (with `ExemptParam`): it is exempt only for a call whose object carries
  nothing but those content fields. All of it is exported in `contracts/control.manifest.json`;
  `npm run contract:generate` writes the gateway's `services/remote-gateway/src/access-rules.ts`, the
  pages' `public/access-rules.js` (`isLeaseCovered(action, args, rules)`, `roleAllows(...)`) and the
  table below from it (`contract:check` fails when any is stale).
- **Classification (owner ruling 2026-12-20, third review of #1500): allow-lists, which fail
  closed.** A graphics call is outside the lease only when it is on the short exempt list: overlay
  play in, play out and take out (`graphics.playIn`, `.playOut`, `.playOutAll`, `.row.toggle`,
  `.row.update`, `.show.next`, `.graphic.toggle`, `.lowerThird.toggle`, `.lowerThird.set`), or
  `graphics.instance.update` carrying only `instanceId`, `expectedRevision`, `target: "program"`
  and `fields` (the template's data values, plus the request envelope); the scoreboard and clocks with
  values only (owner ruling): `graphics.scoreboard.set`, `graphics.playlist.clock` (start, pause,
  resume, reset), `graphics.playlist.clock.sync`, and `graphics.clock.control` on its instance
  (start, pause, resume and reset only; configure, which changes how the clock reads, is covered). Any other field (ties, slot, slot group, tile, stack,
  style, anything new), `target: "cue"`, or arguments CVP cannot read cover the call. Every other
  graphics action is covered, authoring included (a row save replaces the whole row with its ties
  and slot; cues, templates, clock configuration, captions, data and palette change what Show or the
  next Take does). **The target decides too:** an exempt call on a Tile names row or plate, a
  scene-tied row or instance, or a slot group is a switcher call; CVP resolves the rowId or
  instanceId at dispatch (`IControlLeaseTargets`, `GraphicsLeaseTargets`), so `graphics.playIn`,
  `.row.toggle`, `.show.next` (when the step would hide or show such a row), `.playOutAll` (while
  such a plate is up), Q&A and headline calls (when their feed row is tied or Tile names), and
  `instance.update`/clock calls on such an instance are switcher calls. CVP always resolves the
  target for a remote exempt call, on one lease snapshot: a role that can never hold the switcher
  (`gfx`) gets `needs-switcher` even with the lease free; a `td` follows the lease (`lease-held`).
  A call with no argument list never earns an exemption. Q&A
  (`qa.approve`, `.in`, `.next`, `.out`, `ohg.gfx.*`), audio and reads are outside the lease.
  These are exactly the calls the TD page sends for lower thirds and Q&A.
- **CVP advertises its rules** in every state (`leaseRules: 2`, `ControlLease.RulesVersion`). The
  gateway deploys ahead of CVP releases, so a state without it (v1.5.0 and older, and the window
  after a CVP reconnect before its first state) means rules 1: only reads, audio and the lease
  actions are outside the lease, and the pages say nothing about graphics still working. The
  gateway's `gfx` role may invoke the same allow-list under any rules (lower thirds, Q&A,
  scoreboard, clocks, reads): an older CVP applies its own lease on top, exactly as before. Never
  `graphics.layout.*`, `graphics.toPreview`, `transport.*` or any other switcher call. `td` may invoke
  all of them. The gateway remembers the advertised rules in their own persisted field (they survive
  hibernation and are cleared when a CVP connects) and tells pages in its hello.

<!-- lease-table:begin (generated by contracts/generate.mjs from contracts/control.manifest.json; do not edit) -->
| Action | Switcher lease |
|---|---|
| `zoom.join` | covered |
| `zoom.speaker.status` | read (never covered) |
| `zoom.speaker.hold` | covered |
| `zoom.speaker.exclude` | covered |
| `zoom.speaker.include` | covered |
| `zoom.speaker.follow` | covered |
| `zoom.speaker.timing` | covered |
| `zoom.share.cue` | covered |
| `zoom.leave` | covered |
| `transport.ftb.toggle` | covered |
| `transport.ftb.set` | covered |
| `transport.take` | covered |
| `transport.transition.set` | covered |
| `transport.cut` | covered |
| `transport.auto` | covered |
| `transport.record.toggle` | covered |
| `transport.record.set` | covered |
| `transport.stream.toggle` | covered |
| `transport.stream.set` | covered |
| `transport.stream.rtmp.configure` | covered |
| `transport.stream.srt.configure` | covered |
| `transport.ndi.toggle` | covered |
| `transport.ndi.set` | covered |
| `transport.ndi.graphicsKey.set` | covered |
| `transport.engine.toggle` | covered |
| `transport.engine.set` | covered |
| `output.canvas.set` | covered |
| `transport.virtualcam.toggle` | covered |
| `transport.virtualcam.set` | covered |
| `transport.virtualcam.mirror.set` | covered |
| `transport.virtualcam.name.set` | covered |
| `scene.select` | covered |
| `scene.cueWithRoutes` | covered |
| `scene.route.set` | covered |
| `scene.route.framing.set` | covered |
| `scene.list` | read (never covered) |
| `scene.restoreStarters` | covered |
| `scene.dynamicGallery.create` | covered |
| `scene.tiles.autofill.set` | covered |
| `scene.tiles.slot.assign` | covered |
| `scene.tiles.exclusion.set` | covered |
| `scene.tiles.background.set` | covered |
| `scene.tiles.override.set` | covered |
| `scene.tiles.override.clear` | covered |
| `scene.tiles.crop.set` | covered |
| `scene.tiles.names.set` | covered |
| `tiles.hands.pin` | covered |
| `tiles.hands.unpin` | covered |
| `tiles.hands.move` | covered |
| `tiles.hands.add` | covered |
| `tiles.hands.remove` | covered |
| `tiles.hands.state` | read (never covered) |
| `mukana.names.set` | covered |
| `mukana.names.state` | read (never covered) |
| `view.setMode` | covered |
| `media.rundown.load` | covered |
| `media.rundown.preview` | covered |
| `media.rundown.take` | covered |
| `input.assign` | covered |
| `source.capture.online.set` | covered |
| `input.unassign` | covered |
| `input.name` | covered |
| `source.dropout.set` | covered |
| `input.preview` | covered |
| `input.program` | covered |
| `input.inShow.set` | covered |
| `graphics.lowerThird.toggle` | exempt |
| `graphics.lowerThird.set` | exempt |
| `graphics.caption.set` | covered |
| `graphics.graphic.toggle` | exempt |
| `graphics.automation.configure` | covered |
| `graphics.automation.control` | covered |
| `graphics.authority.set` | covered |
| `graphics.slots.configure` | covered |
| `graphics.cut.ties` | covered |
| `graphics.group.trigger` | covered |
| `graphics.instance.create` | covered |
| `graphics.instance.update` | exempt only for a call carrying nothing but `schemaVersion`, `requestId`, `clientId`, `coreEpoch`, `instanceId`, `expectedRevision`, `target` = `program`, `fields`; otherwise covered |
| `graphics.instance.cue` | covered |
| `graphics.instance.trigger` | covered |
| `graphics.clock.control` | exempt only for a call carrying nothing but `schemaVersion`, `requestId`, `clientId`, `coreEpoch`, `instanceId`, `expectedRevision`, `action` = `start` or `pause` or `resume` or `reset`; otherwise covered |
| `graphics.instance.remove` | covered |
| `graphics.program.clear` | covered |
| `graphics.template.install` | covered |
| `graphics.template.remove` | covered |
| `graphics.template.list` | read (never covered) |
| `graphics.template.select` | covered |
| `graphics.cue.create` | covered |
| `graphics.studio.assign` | covered |
| `graphics.image.import` | covered |
| `graphics.logo.import` | covered |
| `graphics.cue.select` | covered |
| `graphics.cue.action` | covered |
| `graphics.cue.save` | covered |
| `graphics.saved.restore` | covered |
| `graphics.playlist.list` | read (never covered) |
| `graphics.playlist.row.set` | covered |
| `graphics.playlist.clock` | exempt with values only: `rowId`, `action` = `start` or `pause` or `resume` or `reset`; any other value or argument is covered |
| `graphics.playlist.clock.sync` | exempt with values only: `rowId`, `remainingMilliseconds`, `running`; any other value or argument is covered |
| `graphics.scoreboard.set` | exempt with values only: `rowId`, `home`, `away`, `period`; any other value or argument is covered |
| `graphics.playlist.row.remove` | covered |
| `graphics.playlist.hotkey.set` | covered |
| `graphics.playlist.slot.set` | covered |
| `graphics.playlist.ties.set` | covered |
| `graphics.slots.settings.set` | covered |
| `graphics.show.export` | covered |
| `graphics.show.import` | covered |
| `graphics.playlist.default` | covered |
| `graphics.playIn` | exempt |
| `graphics.toPreview` | covered |
| `graphics.playOut` | exempt |
| `graphics.preview.remove` | covered |
| `graphics.playOutAll` | exempt |
| `graphics.preview.clear` | covered |
| `graphics.strip` | read (never covered) |
| `graphics.layout.list` | read (never covered) |
| `graphics.layout.set` | covered |
| `graphics.layout.remove` | covered |
| `graphics.layout.cue` | covered |
| `graphics.layout.take` | covered |
| `graphics.row.toggle` | exempt |
| `graphics.row.update` | exempt |
| `graphics.show.next` | exempt |
| `graphics.tileNames.fixName` | covered |
| `graphics.tileNames.person.set` | covered |
| `graphics.palette.updateOnAir` | covered |
| `graphics.layout.cancel` | covered |
| `graphics.data.publish` | covered |
| `qa.list` | read (never covered) |
| `qa.approve` | exempt |
| `qa.in` | exempt |
| `qa.next` | exempt |
| `qa.out` | exempt |
| `ohg.gfx.question.in` | exempt |
| `ohg.gfx.question.out` | exempt |
| `ohg.gfx.headline.in` | exempt |
| `ohg.gfx.headline.out` | exempt |
| `audio.zoomMode.set` | exempt |
| `audio.monitor.set` | exempt |
| `settings.programBuffer.set` | covered |
| `audio.monitor.volume` | exempt |
| `audio.route.set` | exempt |
| `audio.strip.set` | exempt |
| `audio.monitor.source.set` | exempt |
| `audio.masterLimiter.set` | exempt |
| `audio.mastering.set` | exempt |
| `audio.mastering.target` | exempt |
| `audio.vst.scan` | exempt |
| `multiview.layout.set` | covered |
| `multiview.tileCount.set` | covered |
| `multiview.showLabels.set` | covered |
| `multiview.showTally.set` | covered |
| `multiview.showMeters.set` | covered |
| `multiview.showClock.set` | covered |
| `control.lease.acquire` | exempt |
| `control.lease.release` | exempt |
| `control.lease.takeover` | exempt |
| `tally.enabled.set` | covered |
| `account.renew` | exempt |
| `ui.edit.open` | covered |
| `ui.edit.back` | covered |
| `ui.graphics.tileNames.design` | covered |
| `automation.autoAssignInputs.set` | covered |
| `automation.lowerThirds.set` | covered |
| `automation.captions.set` | covered |
| `browser.add` | covered |
| `browser.remove` | covered |
| `browser.reload` | covered |
<!-- lease-table:end -->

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
| `audio.monitor.source.set` | `pgm`, a bus id such as `aux-1` / `aux-2`, or `pfl:<sourceId>` for a mixer strip (the engine's **pre-fader, pre-processing listen**; Program, stream, record, ISO, aux and every program bus byte-identical; one at a time; the bus kept for when PFL is replaced). **Who asks decides which monitor** (owner ruling 2026-12-19): a request with a remote `client` drives the remote monitor bus `rmon` only (`pgm` = master); a request without one (the local operator) drives the local monitor (`pgm` = `mon`, a bus = the Audio page's Listen). A remote action never changes the local monitor. Never Solo. Unknown strip refused. Engine details: `audio-pfl-and-meters.md`. |
| `qa.list` | `{items, currentId, nextId}` (same as `state.qa`). |
| `qa.approve` | Mukana connected: approves the waiting question (`mukana-waiting`), which becomes the Q&A row's text (owner ruling 2026-11-14: the operator approves each Mukana question). Local queue: typed questions are already approved (no-op success for a known id). |
| `qa.in` | With an id, the local queue first points at that question (`GraphicsPlayoutService.LoadQuestionByIdAsync`). Then: off air, Show (the `ohg.gfx.question.in` path); on air, Update (a Show of an on-air row is a no-op, so the new or approved text would never reach viewers). |
| `qa.next` | Local queue: Next; on air the row changes through Update (no out/in, the owner's Next rule), off air it is shown. Mukana: refused (approval already loads the row). |
| `qa.out` | Hides the Q&A row. |
| `scene.route.framing.set` | `{sceneId, routeIndex | routeId, scale: 1..4, offsetX/Y: -1..1, glideMs?: 0..3000, scope?: scene|source}` writes `SourceScale/SourceOffsetX/SourceOffsetY` (normalized like the canvas editor). A scene on Program changes on air at once, and the route carries `framingGlideMs` for the next 2 s + glide so the core eases it; a scene only on Preview changes in Preview; a scene on both with no glide changes the Preview working copy (a pending Take). Scope `source` frames every route showing the same Show Input slot / participant / device, in scenes that already have stored routes (the ones `state.scenes` lists), never the internal one-up scenes; starter routes are never created. |
| `scene.tiles.crop.set` | `{sceneId, sourceId, cropLeft: 0..45, cropRight: 0..45}` (2026-12-21) sets one Tiles member's left/right source crop in the Tiles scene on Preview (`ApplyTilesCrop`): the same `DynamicGallerySettings.Overrides` entry the Tiles editor and `scene.tiles.override.set` write, through `UpdateGallery`, keeping the member's pin rectangle and order (`RemoteControlRules.WithCrop`; a crop never pins an auto-placed member). A scene other than the Tiles scene in Preview, or a source that is not a member choice, is refused; an unchanged crop is a no-op. Remote framing uses it for `tile` boxes of `scenes[].placed`. |

## State additions

`lease`, `transition {type, durationMs}` (0 for cut), `inputs[].online` (assigned and the source is
present: `ShowInputSlotViewModel.IsSourceMissing`), `inputs[].tally` (`pgm`/`pvw`/`none` from the
core's program-tally fact, the same input the panelist tally page uses), `audioStrips[]`
(`trimDb` always null; `audioStatus` (#1577) on a media strip: `none` / `converting` / `unavailable` when its clip is silent for that reason, else null), `audioMonitor {source, volumeDb}` (the LOCAL monitor; null dB when the volume is 0; `source` is `pfl:<id>` while a local PFL is set), `remoteMonitor {busId: "rmon", source, pflSourceId, pflLive}` (**contract addition**: the remote monitor bus remote clients drive; `pflLive` is the engine's report that the PFL source delivered audio in the newest meter frame, null while none flows or no PFL), `audioReturns[] {busId, mode, levelDb, muted, exclude}` (**contract addition**, #1538: the return buses, read-only remotely; [audio-returns.md](audio-returns.md)), `alerts {memoryLevel, commitAvailableMb, programSourcesNotDrawing[] {sourceId, name, reason}, outputsWithoutPicture[]}` (**contract addition**, #1562: low/critical commit memory and Program sources without a picture; [cpu-source-preparation.md](cpu-source-preparation.md); #1612: `outputsWithoutPicture` names each running stream destination whose encode carries no Program picture, [canvas-and-output-sizes.md](canvas-and-output-sizes.md)), `performance {render {p95Ms, budgetMs, deadlineMisses, level}, cpu {processPercent, systemPercent, level}, gpu {percent, usedMb, totalMb, level}, memory {freeMb, limitMb, level}, droppedLevel}` (**contract addition**, 2026-12-24: the Studio footer's performance strip; levels `ok` / `warning` / `error` / `unknown`, values null until measured; only a level change pushes a frame; [studio-status-strip.md](studio-status-strip.md)), `qa`,
`scenes[] {id, name, layout, key, routes[]}` (the rail in the operator's order, internal one-up scenes excluded; `key` (**contract addition**, #1610) is the scene's Remote TD hotkey `q`..`p`, which stays with the scene when it is reordered, `""` for a scene without one, absent from an older CVP ([scenes.md](scenes.md#order-and-hotkeys-1610-2026-12-26)); each route is
`{routeIndex, routeId, sourceId, x, y, w, h, scale, offsetX, offsetY, framingGlideMs}` from the
scene's stored routes: the box is canvas-relative 0..1 and null when the layout places the route;
`sourceId` is null for speaker / share / empty routes; a scene never opened yet lists no routes),
`qa.current {id, text, who, approved}` (the question on the row, also after it aired).
`scenes[].placed[]` (**contract addition**, 2026-12-21, framing from the Preview tile): the boxes the core actually drew for the
scene on Preview, else Program, from the core snapshot `previewPlacement` / `programPlacement` (`RenderedPlacement.h`), so
layout-placed routes and CoreVideo Tiles members have geometry too. Each is `{kind: route|tile, routeIndex, layerId, sourceId, x, y,
w, h, cropLeftPercent, cropRightPercent}` in draw order (last on top), rects 0..1 of the canvas rounded to 4 decimals. A `route`
box carries the `routeIndex` `scene.route.framing.set` takes (its `route:<id>` layer matched to the stored routes; a layer the
shell no longer stores is dropped); a `tile` box is a Tiles member (`routeIndex` null) with its left/right source crop. `placed`
is null for a scene on neither bus and on a core that does not report placement (v1.5.0 and older). Built by
`RemoteControlRules.Placed` and pushed by the same 500 ms check as `multiview`, only when a box changes by value
(`RemoteControlRules.SamePlacement`).
`multiview {width, height, tiles[]}` (**contract addition**, rehearsal 2026-12-20): the core's multiview canvas size and
each tile `{role: pgm|pvw|source, slot, sourceId, label, x, y, w, h, tally}`, rects 0..1 of the canvas rounded to 4
decimals, `slot` the Show Input slot of a source tile (null for Program/Preview); null while the core is not drawing a
multiview (core stopped or recovering, GPU multiview off, or a texture from a previous core: `RemoteControlRules.IsMultiviewLive`);
built by `RemoteControlRules.MultiviewGeometry` from the `multiview-shared-texture` tiles and pushed by a 500 ms check only when
the rounded geometry changes by value (`MultiviewGeometryGate`), never from frame-rate surface updates. The TD page draws its
tiles (tap targets, tally, names, Quick-frame marks) on these rects, inside the video's content box while the multiview plays and
the same way without video; before CVP reports geometry it computes the core's layout from `inputs`, `multiviewLayoutMode` and
`multiviewTileCount` (`public/mvlayout.js`). Its tap targets are rebuilt only when the tile structure changes, never by a state
frame (a frame between press and release used to lose the tap: 2026-12-20, 10 Zoom guests). The TD page also reads `recording`,
`streaming`, `virtualCameraOn`, `ndiOutputOn` (the OUTPUTS strip, `transport.record.set` / `.stream.set` / `.virtualcam.set` /
`.ndi.set` behind a confirmation), `programLoudnessLufs` / `programTruePeakDbfs` (shown only above the -120 floor) and the
`logo`, `liveBug`, `sponsor` and `title` rows of `graphicsPlaylist` (In / Out with `graphics.playIn` / `.playOut`; Hide all is
`graphics.playOutAll`).
`audioMonitor.volumeDb` is `20·log10(volume)` of the linear 0..1 monitor volume that
`audio.monitor.volume` still sets. OSC feedback adds
`input/{slot}/online`, `input/{slot}/tally`, `transition/type`, `transition/durationMs`,
`lease/holderName`.

## `/ws/meters` (#1469)

- `{type: "meters", seq, t, strips, buses}`, checked at 25 Hz while a meters socket is open and
  sent only when the meter source's revision moved (`ControlMeterReading.Revision`, which is the
  frame's `seq`). The WinUI surface moves it on every core meter frame (`AudioMeterFeed.Revision`,
  about 26 Hz) and when a new core snapshot or mixer channel list arrives. A late joiner gets the
  current frame at once. `ControlSession.ReadMeterFrame()` is the producer the gateway uses: send
  when `seq` differs from the last one sent.
- Source: the core's own `audio-meters` event (about 26 Hz, its own stdout lane, never the
  snapshot), merged per read over the last 60 ms so a 25 Hz reader never skips a frame's peak
  (`AudioMeterFeed`). Details, tap point and cost: `audio-pfl-and-meters.md`.
- Strips (**post-fader**, owner ruling 2026-12-19: what each channel contributes, after fader,
  pan, mute, solo and inserts): `peakDbfs`, `rmsDbfs` over the frame window, `lufsM` (400 ms) and
  `lufsS` (3 s) BS.1770, `truePeakDbfs` 4x oversampled. A muted strip meters silence (-120, a
  measurement). Added: `inputPeakDbfs`, `inputRmsDbfs`, the **pre-fader** input (the signal PFL
  plays), null when not measured. LUFS is null until its window has been filled once; a strip with
  no audio in the window is all null.
- Buses: every bus's peak and RMS; `busId: "master"` (the program signal) also carries
  `lufsM/lufsS/lufsI/truePeakDbfs` (the program meter's own values; an all-muted console reads the
  floor). Other buses' LUFS and true peak are null. There is no `pgm` bus id.
- Fallback when no meter frame is fresh (500 ms: a hosted `EngineHost` core, a core restart): the
  snapshot values at about 4 Hz, strips post-fader peak and RMS (the same meaning), LUFS and
  `input*` null. In the snapshot a value at the -120 floor means "not primed" and is sent as null;
  in the core meter frames -120 is measured digital silence.
- #1469: `/state audioSources[].rmsDbfs` used to be filled from `ParticipantAudioMix.Lufs`, which
  actually holds the core's RMS (the field is misnamed), and `peakDbfs` from `TruePeakDb` (a sample
  peak). Both now come from `MeasuredRmsDbfs` / `MeasuredPeakDbfs`, set only from a native channel
  and null otherwise. The Audio page still labels the same values LUFS / dBTP (follow-up).

## Not here yet

Mac shell (rows blocked on `RMT` in `contracts/control.platforms.json`), trim, lease expiry, a
manual T-bar, post-processing PFL (owner ruling, `audio-pfl-and-meters.md`).
