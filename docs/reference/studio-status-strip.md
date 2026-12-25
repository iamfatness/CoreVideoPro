# Studio status strip and the REMOTE chip

The owner approved the mockup on 2026-12-24 at 20:52 ("LOOKS GOOD"). It has three screens: Main (healthy), Warning (trouble) and RemoteOpen (chip opened). Everything here is labels, values, actions and status, with no explanatory copy. The minimum text size is 11 px. Colours come from `Themes/StudioTheme.xaml`.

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
