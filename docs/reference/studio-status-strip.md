# Studio status strip and the REMOTE chip

The owner approved the mockup on 2026-12-24 at 20:52 ("LOOKS GOOD"). It has three screens: Main (healthy), Warning (trouble) and RemoteOpen (chip opened). Everything here is labels, values, actions and status, with no explanatory copy. The minimum text size is 11 px. Colours come from `Themes/StudioTheme.xaml`.

## The performance strip (Studio footer, beside PROGRAM and DROPPED)

The strip has four cells after a divider: **RENDER**, **CPU**, **GPU** and **MEMORY**. Each is styled like PROGRAM / DROPPED (`OutputStatLabel`, now 11 px for the whole footer; `OutputStatValue`, 12 px mono), with a 100 x 4 px bar under the value. Amber is the footer's existing warning colour (240, 168, 92) and red is (240, 98, 92), the same colours #1562's alert cells use; the bar is `StudioLiveBrush` green while normal. Program "n not drawing" (#1562) is the PROGRAM cell's status line, as in the Warning mockup.

### Placement

- **Beside DROPPED**, in the telemetry row, when the footer is wide enough for every cell in one row (about 1,800 px and up).
- **Otherwise in the action row**, between OUTPUTS and Take / Fade / FTB (`StudioFooterLayoutPanel`'s fourth child). It takes no extra height, so at 1360 x 768 the Studio above keeps its rail fold.
- **On its own line** above the telemetry only when even the action row is too narrow.
- `StudioWorkspace.PlacePerformanceCells` decides on each footer width change, from the footer's width and the cells' fixed widths only, so it cannot oscillate. The footer never scrolls sideways.
- `StudioWorkspaceLayoutProbe` (`--verify-studio-layout`) passes at 1904, 1600, 1424 and 1360 wide.

### Thresholds

A level is entered at its line and left only a margin below it, so a value hovering at a line does not flicker. Each cell clears on recovery.

| Cell | Value | Bar | Amber | Red | Leaves |
|---|---|---|---|---|---|
| RENDER | `p95 / budget ms`, e.g. `9.4 / 16.7 ms` | p95 / budget | p95 at 80 % of the frame budget or more | 95 % or more, **or any deadline miss in the window** | amber below 75 %, red below 90 % with no miss |
| CPU | `CVP% · PC n%` | PC | the whole PC at 85 % or more | 95 % or more | 5 points below |
| GPU | `n% · used/total GB` | engine load | busiest engine at 85 % or more, or video memory at 90 % of total | 95 %, or video memory at 97 % | 5 points (memory: 3 points) below |
| MEMORY | `n.n GB free`, label `MEMORY LOW` while low or critical | commit used / commit limit | the core's `low` (free commit under 4 GB) | the core's `critical` (under 1 GB) | the core's own hysteresis (512 MB, `SystemMemoryPolicy.h`) |
| DROPPED | unchanged (`n (x.x%)`) | none | the dropped count rose in the last 10 s | | 10 s with no new drop |

CPU is judged on the whole PC, because a saturated PC drops frames whoever uses it. CoreVideo's own share is shown but not judged. The frame budget is `1000 / outputFps` ms (16.7 at 60 fps).

### Data sources

- **RENDER: the core's `renderTiming` node** (`native/src/core/RenderTimingWindow.h`).
  - One sample per display tick of the render worker. It runs from the tick's start to the end of `renderDisplayTick`: the engine pre-read, the coreMutex wait and the render under the lock. That is the CPU time the frame took before the pacer sleeps.
  - The render worker records it after the tick, with coreMutex released: a seqlock ring of 512 slots, lock-free, with no allocation.
  - Snapshot assembly summarises it off-lock: `{windowMs: 1000, samples, tickP95Ms, tickMaxMs, budgetMs, deadlineMisses}`.
  - The p95 is nearest-rank over the ticks that ended in the last second. `deadlineMisses` counts that second's completions past their deadline plus any slots the catch-up skipped.
  - It is not GPU completion and not output delivery. Each output reports its own delivery (CLAUDE.md, frame-delivery acceptance).
  - It includes Program's source readiness wait, which is capped at 1.5 ms (#1669, [program buffer](../program-buffer.md#source-readiness-wait-1669)). `[lock-hold-attribution]` gives that wait as its own `program-ready-wait` phase. The strip has no cell for it: once capped, it cannot dominate the number.
- **CPU: `SystemPerformanceSampler`** (shell, its own background thread, every 500 ms).
  - The PC from `GetSystemTimes`.
  - CoreVideo from `GetProcessTimes` over this shell and every descendant (core, Zoom engines, browser host, encoders, found with a Toolhelp snapshot). A handle is kept per process and checked against its creation time, so a reused pid never counts.
  - Both are a share of all logical CPUs.
- **GPU: PDH and DXGI.**
  - Load comes from PDH `\GPU Engine(*)\Utilization Percentage`. An adapter counts as busy as its busiest engine, with each engine's load summed over every process using it (Task Manager's rule).
  - The adapter is the one CoreVideo's processes use most. When none of them shows an engine instance, it is DXGI adapter 0, which the core's default device uses.
  - Video memory in use is PDH `\GPU Adapter Memory(*)\Dedicated Usage` for that adapter, covering every process. Its total is DXGI `DXGI_ADAPTER_DESC1.DedicatedVideoMemory`.
  - DXGI `QueryVideoMemoryInfo` is not used for the value: it reports only the calling process's own usage and budget.
  - A counter that cannot be read leaves the cell at `—`, with one launch.log line.
- **MEMORY: the core's `operatorAlerts` node** (#1562): `memoryLevel`, `commitAvailableMb` and `commitLimitMb` from the core's `[system-memory]` sampler (`GlobalMemoryStatusEx` available and total commit, once a second).

### Cadence and threads

- **STREAM: No picture** (#1612): while a running stream's `videoPicture.state` is `blank` (its encode carries no Program
  picture while Program moves, `operatorAlerts.outputsWithoutPicture`), the STREAM cell's health line reads "No picture" in
  red instead of Streaming / Degraded. See `canvas-and-output-sizes.md`.
- Snapshot apply only keeps the newest `renderTiming` and `operatorAlerts`; the sampler only stores its newest sample.
- One UI `DispatcherQueueTimer` (500 ms) projects them through `PerformanceStripPresenter`, so the strip updates at most twice a second.
- Bound properties are raised only when a cell changed.
- Nothing here runs on the render thread or under coreMutex.

### `state.performance`

The same values for remote pages (`ControlPerformanceState`; `remote-control-api.md`, "State additions"):

```
performance: {
  render: {p95Ms, budgetMs, deadlineMisses, level},
  cpu:    {processPercent, systemPercent, level},
  gpu:    {percent, usedMb, totalMb, level},
  memory: {freeMb, limitMb, level},
  droppedLevel
}
```

- Each level is `ok`, `warning`, `error` or `unknown` (not measured yet). Values are null until measured.
- The node rides along in every state read, and only a level change pushes a frame. A new value alone never adds gateway traffic.

### Where it lives

| Piece | File |
|---|---|
| Thresholds, text, bars, control node | `native-shell/CoreVideoPro.WinUI/Services/PerformanceStripPresenter.cs` |
| CPU / GPU sampling and its pure math | `Services/SystemPerformanceSampler.cs` (`PerformanceCounterMath`) |
| View model, timer, state push | `ViewModels/StudioViewModel.Performance.cs` |
| Cells | `Views/StudioWorkspace.xaml` (`FooterTelemetry`) |
| Render window | `native/src/core/RenderTimingWindow.h`, `MediaCore::reportRenderTickTiming`, the render loop in `rpc/JsonRpcServer.cpp`, `CoreStateCapture` (`renderTiming`) |

**Tests.**
- `native/tests/RenderTimingWindowTest.cpp` (stub gate) covers the p95 rank, the window expiry and recovery, the ring bound, a reader racing the writer, and the snapshot node against the frame budget.
- `CoreVideoPro.WinUI.Tests/PerformanceStripPresenterTests.cs` covers the mockup values, every threshold and its margin, misses, the GPU worse-of rule, MEMORY LOW, the DROPPED rise and reset, and the level signature.
- `PerformanceCounterMathTests.cs` covers the PDH instance names, the busiest-engine rule, the adapter choice, CPU shares and the process tree.
- `HttpControlRouterTests` covers `performance` in `/state`.

## The REMOTE chip (Studio top bar, before CAPTURE / ZOOM)

### What it shows

| State | Chip |
|---|---|
| Remote is off, the link is not connected, or nobody is connected | hidden |
| People are connected | `REMOTE · n` in cyan on a dark fill (`StudioRemoteTextBrush` on `StudioRemoteTintBrush`, border `StudioRemoteLineBrush`) |
| A remote client holds the switcher lease | solid `REMOTE TD · <name>` (`StudioRemoteBrush` fill, dark text). The tag is the holder's role, so an EIC holder reads `REMOTE EIC · <name>` |

- `n` is the number of people in the gateway's last `presence` frame. One person counts once however many pages or devices they have open.
- If the lease holder has left, the chip stays visible. The lease has no expiry, and the chip is the operator's way to see it and clear it.
- If the local operator holds the lease, the chip shows the count, because that is not a remote switcher.

### The flyout

- **Header:** `REMOTE · <SHOW ID>` and `n connected`. The show id is the effective one, from the environment variables when they are in control.
- **One row per person.** The lease holder comes first; the rest keep the gateway's order. Each row has:
  - the role tag (`TD`, `A1`, `A2`, `GFX`, `PRODUCER`, `EIC`, `TALENT`, or `CREW` when blank), solid cyan on the holder;
  - the name;
  - `SWITCHER` on the lease holder; for everyone else, `n pages` / `1 page`, or `account` for a signed-in person. A holder who has left reads `SWITCHER` and `not connected`.
- **Release** appears on the lease holder's row only. It calls `ControlLease.ReleaseHolder(id)`, which clears the lease only if that person still holds it, in one check under the lease lock. A press aimed at a holder who has since lost the lease never clears someone else's. The desktop has no other "switcher hold" to release.
- **Revoke** appears on invite rows only, those whose presence entry says `via: "invite"`.
  - The first press arms the row and its button reads `Confirm`. A second press within 5 s revokes.
  - Revoking calls `RemoteGatewayController.RevokeInviteAsync`. That sends `DELETE /show/<showId>/invites/<inviteId>` with `Authorization: Bearer <show secret>` (`GatewayInviteRevoke`), using the gateway's existing show-secret invite API (`legacyRevokeInvite` in `services/remote-gateway/src/index.ts`). It is audited as the show secret, and it closes that invite's pages with 4003.
  - This is the same credential CVP already dials the gateway with. No new privileged path was added, and the secret only ever goes into the Authorization header.
  - A successful revoke also releases that person's lease.
  - The outcome shows as one status line in the flyout: `Revoked <name>`, `Invite not found`, `Show secret refused`, `Remote is off` or `Revoke failed`.
- **Accounts have no Revoke.** An account's access is a membership on the admin page (`/admin`, a Google session with CSRF). The desktop holds no credential for it, and the show-secret API answers 404 for an account id.
- **Before the gateway sends `via`:** a gateway older than this change sends no `via`, so no row offers Revoke. Revoke appears once the gateway with the `via` field is deployed.
- **LAST REMOTE ACTIONS:** the newest five actions remote crew ran, each with local time `HH:mm:ss`, role tag and a short label.
  - The label is the action's catalog title, plus the scene for a Take / Cut / Auto (the scene now on Program) and for `scene.select` / `scene.cueWithRoutes` (the scene asked for). It is capped at 40 characters.
  - The source is `StudioControlSurface.InvokeAsync`. After an action from a named remote client (`client` set, not local, not anonymous) succeeds, the label is built on the UI thread and recorded in `StudioViewModel.RemoteActions` (`ControlRemoteActionLog`).
  - The log is an in-memory ring of 8 entries, never persisted. Reads, refusals and the local operator are not recorded. The same person repeating the same action within 2 s, such as an A1 fader drag, updates the newest entry instead of filling the ring.
- **Take back control:** the local operator takes the lease (`ControlLease.Takeover(null)`; the local operator always wins, `remote-control-api.md` "Switcher lease"). Once the local operator holds it, the same button reads `Release control` and frees the lease. A remote TD can still take over (`control.lease.takeover`), as the lease rules already allow.

### Where it lives

| Piece | File |
|---|---|
| Projection (visibility, chip text, rows, Revoke confirm, action rows) | `native-shell/CoreVideoPro.WinUI/Services/RemoteChipPresenter.cs` |
| Action labels | `Services/RemoteActionLabels.cs` |
| View model (bound properties, commands, refresh) | `ViewModels/StudioViewModel.RemoteChip.cs` |
| Presence `pages` and `via` | `Control/Gateway/GatewayClient.cs` (`ParsePresence`, `GatewayPresenceClient`) |
| Release on one row | `Control/ControlLease.cs` (`ReleaseHolder`) |
| The action ring | `Control/ControlRemoteActionLog.cs` |
| Revoke | `Control/Gateway/GatewayInviteRevoke.cs`, `RemoteGatewayController.RevokeInviteAsync` |
| Lease wiring | `MainWindow.xaml.cs` hands `ControlSession.For(surface).Lease` to `StudioViewModel.AttachControlLease` |
| Gateway `via` | `services/remote-gateway/src/show-room.ts` (`presenceFrame`) |

**Threads.** The lease raises `Changed` on the caller's thread, the controller raises `Changed` on background threads, and the action ring raises on the UI thread. All three queue the same coalesced low-priority UI turn as Settings > Remote (`QueueRemoteGatewayView`, then `RefreshRemoteChip`). Bound properties are raised only when the projection changed.

**Accessibility.**
- The chip, Release, Revoke and Take back control are real `Button`s with `AutomationProperties.Name`, for example "Remote: Sam is switching, 3 connected", "Release Sam's switcher", "Revoke Pat's invite" and "Confirm revoke Pat's invite".
- Each row carries a name such as "A1 Pat, 2 pages".
- The flyout opens from the chip with Enter or Space. Tab cycles inside it and Esc closes it.

**Tests.** `CoreVideoPro.Control.Tests/RemoteChipControlTests.cs` covers:
- presence `pages` / `via`;
- `ReleaseHolder`;
- the ring and its repeat window;
- the revoke URI, header and outcome mapping;
- Remote off;
- an unreachable gateway.

`CoreVideoPro.WinUI.Tests/RemoteChipPresenterTests.cs` covers:
- visibility;
- the chip text and the switching state;
- row mapping;
- a holder who left;
- the Revoke confirm window;
- action rows;
- role tags;
- labels.

The gateway's `via` is covered in `services/remote-gateway/test/gateway.test.ts` (invite) and `test/admin.test.ts` (account).
