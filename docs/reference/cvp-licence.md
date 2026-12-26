# CoreVideo Pro sign-in and licence (platform phase 2, client)

**Status (2026-12-25): L1 (Windows account, #1516), L2 (core watermark stage, #1523) and L3 (launch gate, sign-in window, running
licence, drill tooling, #1536) merged; the release gate switch merged (#1576, #1573). The live check against a seatless org and the
outage drill are not yet run; the clean-machine acceptance (Task 15) is paused.**
**v1.6.0 ships the launch gate off** (`native-shell/LicenceGate.props`, "Build policy"): licensing is dormant, there is no sign-in at
launch, nothing is watermarked, and Settings → Account still signs in.
The WinUI shell signs a PC in to `https://manage.corevideo.io`, keeps its lease renewed in the background, and shows it in
Settings → Account and in the control API's `account` node. With the gate on, release builds decide the licence at launch (P4,
"Build policy"); `npm run app` dev builds never do. A gated release build with no licence shows the sign-in window before any Studio
or core exists. A trial runs with every output watermarked and the Studio's trial bar; a seat granted while it runs clears the mark
live ("While running").
The Mac shell has none of this until L4.

The platform side is [`platform-api.md`](platform-api.md); this page does not restate it. The plan is
`.superpowers/sdd/2026-12-20-platform-phase2-cvp-licence/plan/` (Contract, Global Constraints, Review Focus).

Code: `native-shell/CoreVideoPro.Licensing/` (verifiers, key, DPoP, `AccountStore`, `PlatformClient`, `RefreshRotation`,
`LicenceService`, `LaunchGate`, `LaunchLicence`), `native-shell/CoreVideoPro.WinUI/Services/BuildLicencePolicy.cs`,
`Services/AppLaunchHost.cs` (the launch gate, `AppLaunchSequence`, `EnrolmentCloseSignOut`), `Views/SignInWindow.xaml`,
`ViewModels/SignInViewModel.cs`, `Controls/QrCodeView.cs`, `Services/QrCode.cs`, `Services/LicencePolicyProbe.cs`, `native-shell/CoreVideoPro.WinUI/Services/LicenceComposition.cs` (the one place the app builds the
service), `ViewModels/AccountViewModel.cs`, `ViewModels/DeviceSignInFlow.cs`, `Controls/AccountSettingsPanel.xaml`, `Controls/DeviceSignInPanel.xaml`,
`Services/AccountControlNode.cs`, `Services/RunningLicence.cs` and `ViewModels/StudioViewModel.RunningLicence.cs` (the running licence, Task 11).

## Contract

### P1. Account folder

The folder is `CoreVideoAppData.AccountDirectory()`: `<app folder>\account`, or `COREVIDEO_ACCOUNT_DIR`. The override must be an
absolute path; a blank or relative value refuses startup (`CoreVideoAppData.StartupRefusal`).

| File | Holds | Written |
|---|---|---|
| `account.json` | `{v:1, origin, issuer, machine_id, org:{id,name}, show:{id,name,slug}\|null, kind, product, key_name, signed_in_by:"device"\|"enrolment", lease, refresh:"dpapi:…", refresh_in_flight:{sent_at, retry_used}\|null, possibly_spent?, signed_out_reason?}` | atomically (temp + `File.Replace`), under the lock |
| `jwks-cache.json` | `{origin, keys}`: the last R1 answer and the origin that served it, `"dpapi:"`-protected (a trust anchor: it adds lease signing keys) | at sign-in, and after a renewal that fetched R1: every renewal of a licensed lease, on a trial at most hourly, and at once when a new lease's key is unknown |
| `.lock` | an exclusive `FileStream` held by the one process that may refresh | for the app's lifetime |

- `refresh` is the refresh credential protected with DPAPI (`DpapiSecretProtector`, current Windows user). The store requires the
  `dpapi:` prefix both ways, so a planted plaintext value is unreadable, never trusted. Any exception from unprotect, of any type,
  reads as `account-unreadable`; it never crashes the read.
- `refresh_in_flight` marks an R40 refresh that was sent and whose answer is not yet saved (Review Focus 1). After a crash or a
  close mid-R40, `LicenceService` initialisation settles it before the first tick or any other refresh
  (`RefreshRotation.RecoverAfterLaunchAsync`): one retry with the same credential if it is still inside 110 s of the first send
  (`RefreshRotation.RetryWindow`, 10 s inside the platform's 120 s), otherwise quarantine without presenting it. On close, an
  operation already on the wire gets up to 5 s to finish and save its answer before it is cancelled.
- **`signed_out_reason`.** Written with every credential drop: `invalid_grant`, `machine-revoked`, `org-suspended` (a 403 from
  R40, R41 or R43 drops the credential the same way) or `refresh-reuse`. Cleared by a successful refresh. It is a short code, so
  the reason survives a restart.
- **`possibly_spent` (refresh quarantine).** Set when the platform may already have rotated the stored credential without the
  answer reaching the app: two ambiguous R40 answers in a row (transport loss, 5xx, an unusable 2xx), or an R40 in flight past the
  retry window. The credential is kept but quarantined. It is presented again only after the platform answers a reachability
  probe, one presentation per probe. A success clears the flag. `invalid_grant` on that presentation means it was spent, so the
  platform revoked the machine for reuse (`refresh-reuse`). While quarantined the app keeps its lease and renews nothing
  (`RenewalResult.Quarantined`, reason `refresh-quarantined`). This is a renewal failure, not a sign-out, so a platform outage
  never signs every machine out.
- The machine's private key is a persisted CNG key named `key_name` (`CoreVideoPro-machine-<32 hex>`). It lives in the Microsoft
  Software Key Storage Provider, user scope, with `ExportPolicy = None`. It never touches a file.
- The bundled JWKS is the embedded resource `CoreVideoPro.Licensing/platform-jwks.json`. Leases verify against it plus the cached
  JWKS.
- **The cache belongs to one origin.** `jwks-cache.json` names the origin that served it, inside the DPAPI blob.
  `AccountStore.LoadJwksCache(origin)` returns nothing unless that origin is exactly the configured one; a cache that names no
  origin is ignored too. Setting or clearing `COREVIDEO_PLATFORM_URL` therefore never leaves a foreign signing key trusted: leases
  then verify against the bundled keys only, until the configured origin's own R1 is cached.
- Every saved account carries its `origin`. When it is not the configured origin (the `COREVIDEO_PLATFORM_URL` override set or
  cleared since sign-in), the account is not trusted for anything: it reads as signed out (`origin-changed`) with no tier and no
  lease, its lease is never verified, and no credential is sent to the other origin. Sign in again.
- The access token (1 h) lives in memory only.

### P2. Core protocol (core side in L2; the shell sends it from L3)

L2 implements the core side. Since L3 a trial launch (`LaunchLicence.OutputWatermark`, Task 9) builds its bridge with the option
on, and a seat granted while running clears it (Task 11, "While running"). A licensed or dev launch never asks for it: its core runs
without a watermark, loads no image and calls no watermark seam.

- `handshake` gains `"outputWatermark": "trial"` (absent = off). The reply echoes `"outputWatermark": "trial"|"off"|"unsupported"`
  when the request carries the field or the watermark is on; a plain handshake reply is unchanged.
  The decision closes at the **first** of: an explicit handshake, the first command other than handshake/ping, and the
  first Program frame delivered to an output. After that a handshake asking for `trial` fails with
  `watermark-only-at-launch` (asking again while it is on is answered). A licensed core that the shell never handshakes
  (it adopts the bootstrap line) is therefore closed by its first command. Details: [`output-watermark.md`](output-watermark.md).
  A core whose compositor has no stage (the stub core; Metal until L4) answers `"unsupported"` and still marks ISO feeds
  and the CPU fallbacks, but not the GPU Program outputs. A trial whose core answers `unsupported` is a watermark mismatch: Task 11
logs it loudly and names it on the Account page; nothing yet refuses the show (see "While running", open item).
- The image is `native/resources/watermark/trial-watermark.png` (owner-approved, 590x156 RGBA, never altered), compiled into the
  core as `native/src/compositor/TrialWatermarkImage.generated.h` by `node scripts/generate-trial-watermark.mjs` (premultiplied
  BGRA plus the PNG's SHA-256; `scripts/tests/trial-watermark.test.mjs` fails when the header is stale, and pins the approved
  PNG's own SHA-256 independently of the header). Placement and the CPU reference blends (both clipped to the frame bounds they
  are given) are in `native/src/compositor/OutputWatermark.h`.
- The D3D11 core has the stage (Task 7, [`output-watermark.md`](output-watermark.md)): it marks a copy of Program that feeds the
  virtual camera (and so the Zoom send), the encoder texture, the Program-buffer NV12 and the NDI graphics key; MediaCore
  marks the CPU thumbnail every output fallback muxes (`outputPreview`), buffered and unbuffered; the display
  texture, multiview, pixel signature and every monitor stay clean. A stage failure fails open (clean outputs, `unavailable`).
- Each ISO feed is marked by its encoder at its own writer size (Task 8). The shell side is in place too: the supervisor
  option `OutputWatermark` sends `trial` on every handshake (a trial ignores the core's bootstrap line and handshakes
  explicitly) until `ClearOutputWatermarkAsync`, after which every respawn handshakes without it; before a clear a respawn
  handshakes with `trial`. A trial launch sets the option (Task 9); `RunningLicence` calls the clear (Task 11). Details:
[`output-watermark.md`](output-watermark.md).
- `set-output-watermark {"enabled": false}` → `{type:"set-output-watermark", state:"off"}`. `{"enabled": true}` after the handshake
  fails with `watermark-only-at-launch` (spec 8.2: a watermark appears only at launch). Turning it off is for good in that core
  process: no later handshake can turn it back on.
- Snapshot `compositor.outputWatermark`: `{state:"off"|"on"|"unavailable"|"unsupported", reason?}`. `unavailable` carries the
  warning `output-watermark-unavailable`.

### P3. Control API (Windows; Mac in L4)

- **State node `account`** in `GET /state` (`ControlState.Account`, built by `AccountControlNode.From`):
  `{signedIn, org:{id,name}|null, show:{id,name}|null, product:"pro", kind:"venue"|"cloud"|null, tier:"none"|"trial"|"licensed",
  leaseExpires, renewAfter, lastRenewal:{at, outcome}|null, runningTier, watermark, enforcement}`. Times are RFC 3339 UTC.
  `outcome` is `renewed`, `unreachable`, `quarantined`, `refused`, `signed-out`, `not-signed-in`, `account-locked`, `failed` or
  `busy`. `tier` is the stored lease's tier: what the app last verified.
  - **Task 11.** `runningTier` is the tier this process runs with (`RunningLicence`: `trial` or `licensed`, decided at launch and only
    ever improved; `null` when not enforced). `watermark` is the core's fact, `compositor.outputWatermark.state` (`off`, `on`,
    `unavailable`, `unsupported`), and `null` until a core reported one (no core yet, or the core stopped): the shell's intent is
    never shown as the fact. `enforcement` is this build's `BuildLicencePolicy.Enforcement` (`enforced`, `dev` or `mismatch`). A
    change of any of them pushes state (the account view model raises it on the UI thread). In L1 they were the placeholders `null`,
    `"unsupported"` and `"dev"`; the `account-node` fixture keeps that L1 sample, which is still a valid shape.
  - The node holds no secret: no key, proof, access token, refresh credential, device code, user code, enrolment token or lease
    JWS (`AccountViewModelTests.Control_state_account_node_has_no_secret_fields`). It is not an OSC feedback address.
- **Action `account.renew`** (no args, outside the switcher lease) asks for one renewal now. It returns at once with data
  `{started:true}`, or `{started:false, reason}` where `reason` is `unavailable` (no service), `loading`, `not-signed-in` or
  `in-progress`. The outcome lands in `account.lastRenewal`. When another CoreVideo Pro holds the account, the renewal starts and
  its outcome is `account-locked`.
- The node and the action are listed in `contracts/control.manifest.json` (the action's description names the node),
  `control.fixtures.json` (`account-renew-*`, and the snapshot case `account-node`, a sample of the node's shape) and `control.platforms.json` (`blocked` on workstream `LIC` until L4).

### P4. Licence decision at launch (Task 9)

Code: `CoreVideoPro.Licensing/LaunchGate.cs` (`LaunchGate.Decide`, `LaunchDecision`), `LaunchLicence.cs` (`LaunchTier`,
`LaunchLicence`), `LicenceService.DecideLaunchAsync`; WinUI `Services/AppLaunchHost.cs`, `Services/BuildLicencePolicy.cs`.

`LaunchGate.Decide(enforced, load, keys, bundled, cached, issuer, nowS)` returns exactly one of these:

- `Start(LaunchLicence)`, when the stored lease verifies: tier `Licensed` or `Trial` (`OutputWatermark` is true for `Trial` only),
  with the verified claims.
- `RenewThenDecide(reason)`, when the lease does not verify (the reason is its problem) but a refresh credential exists.
- `SignIn(reason)`.

In order:

1. A dev build (`enforced` false) returns `Start(NotEnforced)` without calling `load` or `keys`.
2. A configured origin (`issuer`) other than exactly `https://manage.corevideo.io` is `SignIn("non-production-origin")`,
   without reading the account (ruling C1 below).
3. The account: `account-unreadable` (unreadable, or the read threw), `no-account`, `origin-changed` (saved under another
   origin), `wrong-product` (`product` is not `pro`).
4. No refresh credential: `SignIn` with the persisted `signed_out_reason` mapped (`machine-revoked` and `refresh-reuse` are
   `revoked`, `org-suspended` is `org-suspended`, anything else `signed-out`), **whatever the lease says**: the platform signed this
   machine out, and the warning bar already said to sign in before the next launch. With no persisted reason, the lease's problem
   (else `signed-out`). **Ruling (Task 9 fix round 1, M2): this deviates from "Start when the stored lease verifies", accepted:
   a signed-out machine never runs Licensed (or Trial) on what is left of its lease.** A valid lease with no credential and no
   persisted reason is `SignIn("signed-out")`.
5. `key-missing` when the CNG key will not open (or the provider throws).
6. The lease, offline on this clock against `Jwks.Merge(bundled, store.LoadJwksCache(origin))`: `Start`, else
   `RenewThenDecide(problem)` (`lease-expired`, `lease-unknown-key`, `lease-wrong-machine`, `wrong-product`, `lease-invalid`).
   `LicenceService` uses the same check (`StoredLease.Check`), so the snapshot's `LeaseProblem` and the gate always agree.

Launch reasons: `no-account`, `lease-expired`, `lease-wrong-machine`, `lease-unknown-key`, `lease-invalid`, `wrong-product`,
`signed-out`, `revoked`, `org-suspended`, `account-unreadable`, `key-missing`, and two the contract did not list:
`non-production-origin` (C1) and `origin-changed` (an account saved under another origin).

**In the app.** `LicenceService.DecideLaunchAsync(enforced)` decides once per process (every call returns the first call's task).
Not enforced: `Start(NotEnforced)` at once, nothing initialised, locked or read. Enforced, on the thread pool, the **whole
decision has one cap, `LicenceService.LaunchBudget` (10 s, scheduler time, started when the decision is asked for)**:
initialisation (the lock, and an R40 a close or crash interrupted is settled first by `RefreshRotation.RecoverAfterLaunchAsync`,
on its own renewal budget), then the gate; `RenewThenDecide` runs one renewal through the service's one `RefreshRotation` (the
Check now path) and decides again. When the cap runs out first, the gate decides at once on what is stored at that moment (a
`Start` needs a stored lease that verifies with a credential present; otherwise the `SignIn` reason), never waiting longer.
Initialisation, with the R40 it is settling, carries on in the background through the same rotation, and no renewal starts for the
launch after the cap. A lease that still does not verify is `SignIn(reason)`. A process without the lock renews nothing. A local
failure reading the keys (the bundled set or this origin's cache) is `SignIn("account-unreadable")`, and launch.log gets
`licence: launch decision failed (<exception type>)`. At the cap the initialiser may still be replacing `account.json`
(`File.Replace`), so a read that fails with an `IOException` (a sharing violation; `AccountLoad.ReadFailed`) is read once more after
`LicenceService.CapReadRetryDelay` (75 ms), logged `licence: account.json was busy at the launch cap; reading it once more`; a second
failure is `account-unreadable` as before, and a damaged file is decided at once (landing L3 M-1). `DecideLaunchAsync` takes an optional `checking` listener, called once on the
thread pool just before that renewal goes to the platform (a listener that throws changes nothing). After a sign-in in this process,
`LicenceService.DecideAfterSignInAsync` makes a fresh decision the same way (one 10 s cap, one renewal, never `RenewThenDecide`); the
launch decision itself stays the process's first answer.

**The launch in the app (Task 10).** `App.OnLaunched` runs `AppLaunchSequence.RunAsync` on the normal launch path only (every
`--verify-*` probe has returned before it), in this order:

1. `AppActivationCoordinator.TryRedirectToPrimaryAsync`: a second instance hands its launch to the running one and exits, before
   anything opens the account folder or takes its lock.
2. Activation listening (the OAuth callback and the rest).
3. `LicenceComposition.TryCreate` (no I/O) and `AppLaunchHost`, which owns the composition, and so the lock, for the process lifetime.
4. `AppLaunchHost.ResolveAsync`, below.
5. A licence builds `MainWindow(LaunchStartup)` once: `StudioViewModel(LaunchLicence)` → `StudioStartupBootstrap.Create(store, licence,
   …)`, whose core bridge carries `outputWatermark: licence.OutputWatermark` (a trial refuses EngineHost; the supervisor logs that
   fallback). The sign-in window closes only after the Studio's window is up (closing the last window would end the app). Null
   (Quit) releases the lock (bounded by `ShutdownBudget.ShutdownTimeout`) and ends the process with `TerminateProcess`, never
   through WinUI's shutdown drain: no MainWindow, StudioViewModel, core, bridge or control server ever existed.

`AppLaunchHost.ResolveAsync`:

- `COREVIDEO_ENROLMENT_TOKEN` is read once and removed from the process environment first, in every build, before any child process
  (core, engine, browser host) exists. It is never logged or stored. Two limits: the token string stays on the managed heap until
  the garbage collector reclaims it (a .NET string cannot be wiped), so a crash dump taken before then could contain it; and a token
  given to a second launch while one is running is discarded unused (the second instance redirects to the first before the gate).
- A token enrolment that finishes after the person closed the Checking window is Quit, like a decision that does.
- A dev build: `NotEnforced`, nothing read, no window.
- No service (a refused `COREVIDEO_PLATFORM_URL` or account folder): the sign-in window shows the refusal and `Quit`.
- The launch decision. While it renews (`checking`), the sign-in window opens on `Checking your licence…`. `Start` starts the Studio
  (a stored trial lease too: `Start(Trial)` needs no click). Closing the window while it checks quits.
- Otherwise, with an enrolment token: `LicenceService.EnrolAsync` without UI, then `DecideAfterSignInAsync`; a `Start` starts the
  Studio unattended (a trial too). A failed enrolment opens the sign-in window with the reason `enrolment-failed` (refused) or
  `enrolment-unreachable` (timeout, transport, 5xx).
- `non-production-origin` is an error and `Quit` (signing in cannot change the configured origin).
- Any other reason: the sign-in window (below), until it yields a licence or the person quits.

`launch.log` gets: `licence: dev build, not enforced`, `licence: enforced, licensed`, `licence: enforced, trial, outputs watermarked`
or `licence: enforced, sign in needed (<reason>)`; then, when it applies, `licence: sign-in window shown`, `licence: enrolled at
launch` or `licence: enrolment at launch failed (<code>)`, `licence: enforced, <tier>, after sign-in` (or `after enrolment`), and
`licence: quit at sign-in`. Task 9's stand-in (an enforced `SignIn` started the Studio with every output watermarked) is gone.
Activations that arrive while only the sign-in window is up are logged (`activation: ignored while signing in`) and dropped. Every
`--verify-*` probe builds its Studio with `LaunchLicence.NotEnforced` and never opens the account (`ProbeGateBypassTests`).

**Sign-in window (`Views/SignInWindow.xaml`, `SignInViewModel`).** One window titled `Sign in to CoreVideo`, in the Studio's dark
panel style, not resizable or maximisable. Its client area is 640 DIPs wide and exactly as tall as the card plus 28 DIPs above and
below, in every state (`SignInWindow.ClientSizeFor`, scaled by the window's DPI and rounded up; the card is measured before the
first show, and the height follows it when the state changes, keeping the top edge; a card taller than the work area scrolls).
It opens centred on the work area of the display Windows places it on (`DisplayArea.GetFromWindowId`, the primary display as the
fallback). Owner ruling 2026-12-21: no subtitle and no
helper sentence; only these strings:

- the title `Sign in to CoreVideo`;
- the reason line (`SignInText.ReasonLine`), the status sentence alone (landing L3 design review: the title and the code already say
  what to do): `Your licence ended on <date>.` (the date is `LicenceSnapshot.LeaseEnded`, read from the stored lease whose signature, key and account verified and
  only its time passed; `Your licence ended.` without it), `Your licence is for another PC.`, `Your licence couldn't be verified.`,
  `This PC was signed out.`, `This PC was signed out at manage.corevideo.io.` (revoked), `Your organisation is suspended.`,
  `Saved sign-in can't be read.`, `Sign-in key missing.`, `Saved sign-in is for another platform address.`, `Enrolment didn't
  finish.`, `Couldn't reach manage.corevideo.io to enrol.`. A first sign-in (`no-account`), or a reason with no sentence, shows no
  line at all;
- `DeviceSignInPanel` (the code, `Copy code` (its accessible name too), `Code expires at <time>`, the QR, `Open
  manage.corevideo.io/activate`, `Waiting for approval…`, `Get a new code`; `Couldn't open a browser.` when the browser will not
  open) with `Quit` at the right end of its status row (`DeviceSignInPanel.StatusAction`; the footer row is only for the trial result
  and an error, so no row holds Quit alone). The code column and the QR plate align to the top;
- `Checking your licence…` while the launch decision renews and after a sign-in, while `DecideAfterSignInAsync` decides;
- the result. Licensed: the window closes and the Studio starts. Trial: `No free Pro seats in <org>.` (or `Seats over limit in
  <org>.` when the lease's trial reason is `seats-over-limit`), `Outputs will be watermarked.`, then `Start trial` (primary), `Manage seats` (opens `https://manage.corevideo.io/org`) and `Quit`; nothing starts
  until `Start trial`. Another sign-in reason goes back to the panel with its line;
- an error: the message (the composition's refusal, or `COREVIDEO_PLATFORM_URL is set.`) and `Quit`.

Keyboard (landing L3 design review S5): on every state change the state's primary takes focus (`SignInWindow.PrimaryFor`): `Open
manage.corevideo.io/activate` while a code is shown, `Get a new code` after an ending, `Start trial`, or `Quit` in the error state;
nothing while checking or fetching a code. The focus is queued on the window's dispatcher at low priority after the change, only once
the root is loaded, and retried a bounded number of times while the panel is still loading (0xc000027b rules); a person's own Tab
is kept until the primary changes. Tab reaches the primary before `Copy code` (`TabIndex`). Esc is Quit in every state that offers
Quit (a hidden `KeyboardAccelerator`; not while checking).

Closing the window (title bar, Alt+F4) and the `Quit` button do the same: the window hides at once, the gate releases the account
and ends the process. An activation from a second launch while only this window is up (a second double-click) re-activates the
window and brings it to the front (`activation: sign-in window brought to the front; …`), and is otherwise not handled. Before it
redirects, the second launch calls `AllowSetForegroundWindow` for the primary's process (it holds the foreground right, being the
launch the person just started), so a window that opened behind other apps comes forward. The waiting status's `ProgressRing` is
20 DIPs in the accent (at 16 it read as a speck).

**QR code.** `DeviceSignInPanel` (Settings → Account's dialog and the sign-in window) shows a QR of `verification_uri_complete`
beside the code. `Services/QrCode.cs` is a minimal in-repo encoder (ISO/IEC 18004: byte mode, level M, versions 1-10, best mask),
chosen over a package to avoid a dependency and its notices entry for one short URL; `QrCodeTests` pins whole symbols against the
Python `qrcode` package. `Controls/QrCodeView` draws it dark on a white plate with the four-module quiet zone in whole-DIP modules of
at least 4: the activate link is version 4, 33 modules, 164 DIPs. A render of the window decodes with zxing-cpp. The payload embeds
the code: it is drawn, never logged (`DeviceSignInFlow.QrPayload`, redacted in `ToString`).

**Enrolment machines sign out at a clean close.** `MainWindow.ShutdownAsync` (after the close guard finished the outputs) runs
`EnrolmentCloseSignOut.RunAsync` before disposing the service: when the stored account was `signed_in_by: "enrolment"`
(`LicenceSnapshot.SignedInBy`), R42 through `SignOutAsync(force: false)` within `ShutdownBudget.EnrolmentSignOut` (3 s); its token is cancelled at the budget so the service's operation ends and the lock is
released in time. The result, or the failure's type, is logged only; the close goes on. A device sign-in keeps its seat.
**The budget is shared:** the sign-out and the service's dispose run in one task inside the close's single 5 s
`ShutdownBudget.ShutdownTimeout`, alongside the control server stop, the panelist tally "off" and the Studio's disposal. The sign-out
takes at most 3 s, which leaves the dispose at least 2 s (it waits for a running operation, which the cancelled sign-out has
released, then closes the lock). If the whole cleanup overruns 5 s, the close takes its existing force-stop path, and the 6 s
watchdog still ends the process. Not yet run for real: that needs an enrolment token issued by an org admin at
manage.corevideo.io and an enrolled machine, which this task did not create (unit-tested with a hanging fake).

**Hard rule (L1 landing ruling C1).** Release builds: `NonProductionOrigin` => `None` tier at launch, whatever the lease says. A
release build whose configured origin is not `https://manage.corevideo.io` never starts `Licensed` (or `Trial`) on a lease:
`Decide` returns `SignIn("non-production-origin")`. QA drills point `COREVIDEO_PLATFORM_HTTP_PROXY` at production instead, so they
never need another origin.

### Build policy

- The MSBuild property `CoreVideoDevBuild=true` defines `COREVIDEO_DEV_BUILD` (`BuildLicencePolicy.Enforced` false) and stamps
  `[assembly: AssemblyMetadata("CoreVideoLicence", "dev")]`. Only `scripts/launch-native.ps1` (`npm run app`) sets it. On the Mac,
  `-Xswiftc -DCOREVIDEO_DEV_BUILD` is set only by `scripts/run-mac-shell.sh` (L4).
- **The release launch gate** (#1573) is one value, `CoreVideoLicenceGate`, set only in `native-shell/LicenceGate.props`.
  Any value but `on` or `off` fails the build.
  - **`off`** (v1.6.0, owner 2026-12-24): a release build defines `COREVIDEO_LICENCE_DORMANT` and stamps `dormant`. Licensing is
    dormant. `BuildLicencePolicy.Enforced` is false, so the launch decides `NotEnforced` without reading the account and logs
    `licence: release build, launch gate off`. Nothing is watermarked, and Settings → Account still signs in. A sign-in while it
    runs changes nothing on air: the running tier stays `NotEnforced`.
  - **`on`**: a release build stamps `enforced` and gates every launch as below. It is turned on only in the release that passes
    the clean-machine acceptance (Task 15).
- `CoreVideoPro.WinUI.exe --verify-licence-policy <report.json>` (`LicencePolicyProbe`) writes `{enforcement, version, commit}`
  and exits 0. `enforcement` is `enforced`, `dormant` or `dev` when the compile constants and the assembly stamp agree, else
  `mismatch`.
  `Program.Main` runs it right after the startup refusal check: no fault logging, log folder, `launch.log` line, WinUI bootstrap,
  window or account.
- Every packaging path (`scripts/package-native.ps1`, `scripts/package-alpha.ps1`, `.github/workflows/beta-candidate.yml`,
  `scripts/package-native-msix.ps1`) runs `scripts/verify-release-licence.ps1 -Exe <published exe>` (the MSIX script unpacks the
  built `.msix`, or the x64 package inside a `.msixbundle`, and probes its exe; on its layout fallback it probes the layout's
  `CoreVideo Pro.exe`): the probe must say what `LicenceGate.props` asks for (`dormant` with the gate off, `enforced` with it
  on; the outputs drill applies the same rule to `account.enforcement`), then `node scripts/check-platform-jwks.mjs`
  must pass (`https://manage.corevideo.io/healthz` answers 200 and every live JWKS key is in the bundled `platform-jwks.json` with
  the same point; spec 10: no build ships a host until it answers, and a rotated key must be bundled first).
- `scripts/tests/licence-build-flag.test.mjs` fails if the property appears in any file under `scripts/`, `.github/workflows/` or
  `native-shell/` other than `scripts/launch-native.ps1` and the csproj conditions, or in a repo-root `Directory.Build.*` or
  `*.rsp` file, or if a packaging path lacks the step. It is a tripwire; the packaging probe is the real gate (the property can
  also come from an environment variable or a hand-typed command line, which no file scan sees).

**What L1 persists for the gate** (and what `LicenceService` reports at initialisation in `LicenceSnapshot`):

- `account.json` `origin`: an account saved under another origin is `origin-changed` (not trusted; no tier, no lease).
- `account.json` `refresh` (absent once dropped) and `signed_out_reason`: why it was dropped (`invalid_grant`,
  `machine-revoked`, `org-suspended`, `refresh-reuse`; absent: `signed-out`). The snapshot reads `SignedIn = false` with that
  reason.
- `account.json` `lease`: verified at initialisation even when the credential is gone, so a signed-out account still exposes
  `LeaseTier`, `LeaseExpires` and `RenewAfter` (the same shape as a sign-out while running).
- `LicenceSnapshot.LeaseProblem`: why the stored lease did not verify, in the gate's words: `lease-expired`, `lease-unknown-key`,
  `lease-wrong-machine` (another machine, org or key), `wrong-product`, else `lease-invalid`. Null when it verified.
- `jwks-cache.json` with its `origin` (P1). The gate verifies against `Jwks.Merge(bundled, store.LoadJwksCache(origin))`.
- `refresh_in_flight` and `possibly_spent` (P1): `RenewThenDecide` must go through the service's one `RefreshRotation`, which
  settles an interrupted R40 first.

## While running (Task 11, `RunningLicence`)

`Services/RunningLicence.cs`, built once by `MainWindow` from `LaunchStartup.Licence`, the one service (through `IAccountLicence`;
null when no service could be built) and the core bridge's clear (`StudioViewModel.ClearOutputWatermarkAsync`, in the
`StudioViewModel.RunningLicence.cs` partial). `StudioViewModel.AttachRunningLicence` feeds it every bridge snapshot's
`compositor.outputWatermark.state`, `null` when the core stops (a stopped core sends no snapshot, so no stale fact stays), and
the supervisor's `OutputWatermarkClearFailedStatus` (`RunningLicence.ReportClearFailed`). MainWindow's shutdown calls
`StudioViewModel.DetachRunningLicence`, which unhooks both bridge handlers and disposes it.

- **The tier only improves.** It starts at the launch tier. Trial becomes Licensed when the service's snapshot carries a licensed lease
  that verified (`SignedIn`, `LeaseTier == Licensed`, no `LeaseProblem`, and `LeaseExpires` still ahead): a renewal (the 5 min trial loop or Check now), or a sign-in
  in Settings while running. `TierImproved` is raised once, launch.log gets `licence: licensed while running; clearing the output
  watermark`, and the clear runs once, fire and forget on the thread pool, bounded by `RunningLicence.ClearBudget` (15 s). A failure is
  logged (`licence: output watermark clear failed (<type>); ...`) and retried on the next core snapshot that still says `on`; so is
  the supervisor's own failed clear after an in-flight handshake. **Only a failed clear is ever resent**, spaced by a back-off from
  the end of the failed attempt (`RunningLicence.RetryDelay`: 2 s, doubling, at most 60 s; about 64 attempts an hour instead of one per
  snapshot), and it never stops while the core says `on` and the PC is licensed. launch.log gets the first failure and every 10th,
  with the count (`licence: output watermark clear failed (<type>) (x<n>); retrying with back-off while the core says on`); a success
  resets the count. After a clear the core
  answered, snapshots may still say `on` for `RunningLicence.ClearSettle` (2 s), and one more lagging `on` after that is debounced;
  two `on` snapshots in a row past the settle time are a mismatch, named once (one log line per change of the fact) and not resent.
  A core that respawns after the clear handshakes clean (`output-watermark.md`).
- **Licensed never goes back to Trial while running** (spec 8.2), and outputs change only from watermarked to clean. A trial lease, an
  expired lease, a sign-out or a revocation only sets `Warning`, the reason sentence of the Studio's licence warning bar:

  | While running | Warning |
  |---|---|
  | a licensed process's renewal answers `trial` (`seats-over-limit`, `no-free-seats`, or no reason) | `Your organisation has more machines than seats. This PC will start as a trial next time.` |
  | signed out: `invalid_grant`, `machine-revoked`, `revoked`, `refresh-reuse` | `This PC was signed out at manage.corevideo.io.` |
  | signed out: `org-suspended` | `Your organisation is suspended.` |
  | signed out: `refresh-lost`, `refresh-interrupted` (retired codes, mapped anyway) | `CoreVideo could not confirm this PC's sign-in.` |
  | signed out for any other reason (`signed-out` from Settings, `account-unreadable`, ...) | no reason sentence |
  | a lease that is not a trial: its `LeaseProblem` is `lease-expired`, or its end has passed by the clock when a snapshot arrives | `Your licence ended on <d MMMM yyyy>.` (`LeaseEnded`, else `LeaseExpires`) |

  `loading` is not a sign-out. A licensed renewal (or sign-in) clears the warning. The expiry is judged when a snapshot arrives (each
  renewal attempt publishes one, at most 30 min apart while backing off), never by a timer of its own. A trial process warns the same
  way, except that its own trial lease is no warning; a trial lease never reads as an ended licence (a trial has no licence).
- **`NotEnforced` (a dev build or a probe)** never warns, never shows either bar and never clears anything.
- **The watermark shown is the core's fact.** `WatermarkMismatch` is the fact when it contradicts the tier: a trial whose core is not
  `on` (`off`, `unsupported` or `unavailable`), or a licensed or dev process whose core is `on` (at once for a licensed launch, which
  never asked; after an improvement only once the clear failed or the core is still marked twice past `ClearSettle`). Each change logs
  `licence: WATERMARK MISMATCH: running <tier>, core reports <state>` (and `... resolved ...`), and the Account page names it.
  **Open item:** a trial on an `unsupported` core is named and logged, but nothing refuses the show (`output-watermark.md`
  "Unverified" asks the launch gate to; on Windows only a core whose D3D11 compositor failed to start answers that).
- **Never on air.** `ObserveOutputWatermark` runs on the bridge's thread and only compares the fact with the last one (and whether a
  clear is waiting on the core); any work goes to the thread pool. The service's events already arrive there; the constructor's
  first look is scheduled there too, so no licence decision runs on the UI thread. Listeners are called in a fault barrier (a
  throwing one is logged by type).

**The Studio's bars** (`Views/StudioWorkspace.xaml`, the Grid.Row 4 stack beside `PanelistTallyWarningBar`):

- `TrialWatermarkBar`: Informational, not closable, no title, message `Trial: outputs are watermarked. Add a seat to remove it.`, and
  the link `Add a seat` (`AccountViewModel.ManageCommand`: opens `https://manage.corevideo.io/org`). Open while the running tier is
  Trial.
- `LicenceWarningBar`: Warning, not closable, title `Licence`, message `Sign in again before your next launch.` followed by the reason
  sentence. Open while `Warning` is set.
- Both bind plain values on `StudioViewModel.Account` (which raises PropertyChanged when MainWindow sets it): `TrialBarVisible`,
  `LicenceWarningVisible`, `LicenceWarningText`. `AccountViewModel` composes them with the page's running lines into one
  `RunningLines` record and sets them on the UI thread only when it changed (`docs/reference/winui-crash-class-0xc000027b.md`).

## How it runs (`LicenceService`)

- **Startup order.** The constructor does no I/O. The launch gate builds the service (`LicenceComposition.TryCreate`, after the
  single-instance redirect) and decides; `MainWindow` takes the same service, builds Settings → Account and the control node on it,
  then calls `StartBackground()` after the window is built. Initialisation (take the lock, settle an R40 a
  close or crash interrupted, read the account, open the key, verify the lease) runs on the thread pool. Until it finishes, `Current` is signed out with the reason `loading`,
  and the page shows `Loading…`, never `Signed out`.
- **The lock.** One process holds `.lock` for its lifetime. A second CoreVideo Pro on the same Windows user cannot take it. It
  shows the stored account (read-only), never refreshes, signs in or signs out, and says so: `account-locked` (another process)
  or `account-folder-unusable`. Each public call retries the lock once, so Check now works after the other app closes.
- **Renewal.** The loop ticks every 5 min ± 30 s. It renews when the lease is a trial (so a newly granted seat shows within
  5 min), when no lease verifies, when `now >= renew_after`, or while backing off. A renewal runs R40 as needed, then R41, then R43
  (names, best-effort), then R1 into the JWKS cache. On a trial, R43 and R1 run at most hourly, and R1 runs at once if the new
  lease's key is unknown. The new lease is verified offline (bundled plus cached keys, the machine's `jkt`, `product == "pro"`,
  `machine` and `org` against the account) and stored whatever its tier.
- **Lifetimes.** Venue leases are renewed after 1 day and expire after 30 days. Cloud leases are renewed after 1 h and expire
  after 6 h.
- **Failures and backoff.** Failures back off 1, 2, 4, 8, 16, then 30 min; a success resets it. `Busy` (another account
  operation held the service for the whole budget) is not a failure.
- **Never on air.** Each renewal and sign-out is bounded by 15 s on the scheduler, and each HTTP call by its own 15 s timeout, so
  a black-holed platform gives up in time. No platform call, lock or decision runs on a UI, render, output, audio or Zoom thread.
  The page's updates arrive through `UiDispatch`, gated on one `AccountLines` signature. A clock passing the lease's end changes
  no tier; only a renewal's answer does.
- **Sign-out reasons stop the loop.** A sign-out from the platform sets `SignedIn` false with its reason and stops the loop. The
  credential is dropped and the reason is written to `account.json` (`signed_out_reason`), so the next launch reads the same
  facts. The lease stays in the file for the next launch to decide.
- **Sign-in (device flow, R37/R38).** Settings → Account → Sign in opens `DeviceSignInPanel` in a dialog titled `Sign in to
  CoreVideo`. The panel shows the user code large, selectable and copyable, with `Open manage.corevideo.io/activate`
  (it opens `verification_uri_complete`) and, under the code, `Code expires at <time>`. It shows
  `Waiting for approval…` while it waits. An expired code, a denial or a network failure offers `Get a new code`. Cloud detection
  (Azure, AWS and GCP metadata, 800 ms) sets `kind_hint`.
- **Re-sign-in keeps the old licence until the new one is saved.** A sign-in on a PC that is already signed in never drops the
  working licence first. The old key and account stay, and keep renewing, until the new grant is saved. Only then is the old
  machine signed out at the platform (R42, best-effort, with its own key and token, so its seat is freed) and its key deleted. If
  that R42 fails, the old key is still deleted, and the snapshot carries `PreviousSeatHeld` (and `PreviousSeatHeldUntil`, its
  lease's end when known). The page then says the previous sign-in's seat stays taken until then or until an admin releases it.
  A cancelled, expired, denied or failed re-sign-in leaves the old account exactly as it was.
- **Sign-out (R42).** The confirm is titled `Sign this PC out of <org>?`, focuses Cancel, and its primary button is `Sign out this
  PC`. On a licensed PC it reads `Frees this PC's seat in <org>. Your show and Zoom meeting keep running. The next launch asks you to
  sign in.` A trial holds no seat, so a trial PC reads `This trial PC holds no seat. Your show and Zoom meeting keep running. The next
  launch asks you to sign in.` The last sentence appears in a release build only (`BuildLicencePolicy.Enforced`): a dev build has no
  gate and promises nothing about launch. After the sign-out the page says
  `Signed out of <org>.` When the platform cannot be reached (or refuses), nothing changes. The dialog says `Couldn't reach
  manage.corevideo.io.` and, on a licensed PC, `Signing out anyway leaves the seat taken until <date> or an admin releases it.` It
  offers Try again, Sign out anyway, or Cancel.
- **Ruling M1 (Task 5 design fix round).** L1 dropped `The next launch asks you to sign in.` because nothing gated launch. Task 10
  restored it with the gate, tied to `BuildLicencePolicy.Enforced` (`AccountViewModelTests.Sign_out_confirm_names_the_org_is_tier_correct_and_names_the_next_launch_only_when_launch_is_gated`).

## Reasons

`LicenceSnapshot.SignedOutReason` (why `SignedIn` is false) and `RenewalOutcome.Reason` (why a renewal ended as it did) are
short codes, never secrets. The Account page's sentence for each is in `AccountText.SignedOutReason`.

| Code | Where | Meaning | The page says |
|---|---|---|---|
| `loading` | snapshot | initialisation has not finished | `Loading…` |
| (none) / `no-account` | snapshot / renewal | never signed in on this PC (or the account was cleared) | Signed out, no reason |
| `signed-out` | snapshot | signed out from this PC, or no refresh credential stored | (nothing: the headline says Signed out) |
| `origin-changed` | snapshot | the account belongs to another platform origin (override set or cleared) | Saved sign-in is for another platform address. Sign in again. |
| `account-unreadable` | snapshot | `account.json` is damaged, truncated, a wrong version, unprotected, or will not decrypt (copied from another PC or Windows user) | Saved sign-in can't be read. Sign in again. |
| `key-missing` | snapshot | the CNG key named in the account is gone | Sign-in key missing. Sign in again. |
| `account-locked` | last renewal | another CoreVideo Pro on this Windows user holds `.lock` | banner: Another CoreVideo Pro on this PC is using the account. [Try again]; Sign in, Check now and Sign out are off |
| `account-folder-unusable` | last renewal | `.lock` cannot be opened (permissions, a folder planted as `.lock`, an unwritable share) | banner: The account folder can't be used. [Try again] |
| `lease-invalid` | last renewal (`refused`) | the platform's new lease did not verify, even after fetching new keys | warning line: Last check <time>: the new licence couldn't be verified. Licence valid until <date>. |
| `refresh-quarantined` | last renewal (`quarantined`) | the credential may already be spent; held until a probe answers (P1 `possibly_spent`) | warning line: Last check <time>: manage.corevideo.io couldn't confirm it. Licence valid until <date>. |
| `refresh-reuse` | snapshot | a quarantined credential was presented and the platform said `invalid_grant`: it was spent, so the platform revoked the machine | manage.corevideo.io ended this sign-in (credential used twice). Sign in again. |
| `invalid_grant` | snapshot | the platform no longer accepts the credential (signed out, released or revoked elsewhere) | Signed out at manage.corevideo.io. Sign in again. |
| `machine-revoked` | snapshot | 403 from R40, R41 or R43: the machine is not active (the credential is dropped) | Signed out at manage.corevideo.io. Sign in again. |
| `org-suspended` | snapshot | 403 from R40, R41 or R43: the organisation is suspended (the credential is dropped) | Organisation suspended. |
| `timeout`, `transport`, `http-<status>`, `unexpected-answer` | last renewal (`unreachable` or `refused`) | the platform did not answer usably | warning line: Last check <time>: couldn't reach manage.corevideo.io (or: refused the renewal). Licence valid until <date>. |
| `internal-error` | last renewal (`failed`) | an unexpected local failure | warning line: Last check <time>: renewal failed on this PC. Licence valid until <date>. |
| `key-delete-failed` | sign-out result | signed out, but the old CNG key would not delete | (signed out) |
| `lease-expired`, `lease-unknown-key`, `lease-wrong-machine`, `wrong-product`, `lease-invalid` | `LeaseProblem` | why the stored lease did not verify (P4) | (the tier reads `None`; the launch gate names it) |
| `non-production-origin`, `revoked` (and every `LeaseProblem` code, `no-account`, `signed-out`, `org-suspended`, `origin-changed`, `account-unreadable`, `key-missing`) | launch decision (`LaunchDecision.SignIn`) | why an enforced launch has no licence (P4) | the sign-in window's reason line (`SignInText.ReasonLine`); `non-production-origin` is an error and Quit; launch.log `licence: enforced, sign in needed (<reason>)` |
| `enrolment-failed`, `enrolment-unreachable` | sign-in window | `COREVIDEO_ENROLMENT_TOKEN` was refused, or the platform did not answer | `Enrolment didn't finish.` / `Couldn't reach manage.corevideo.io to enrol.` |
| `no-free-seats`, `seats-over-limit` | `TrialReason` | the last trial renewal's reason | `Trial: no free Pro seats in <org>` / `Trial: seats over limit` |

`invalid_grant`, `machine-revoked` and `org-suspended` all mean signed out (platform-api.md "Refresh client rules").
`refresh-lost` and `refresh-interrupted` are retired: since the quarantine ruling nothing produces them, and the page shows its
generic signed-out line for any code it does not know.

## Accepted risks and limits

- **The JWKS cache can be forged by the same Windows user.** It is DPAPI-protected, and any code running as the same Windows
  user can call DPAPI, so such code can add a signing key and mint leases this PC accepts. Accepted (spec 8.1 and the 8.6
  tampering call): code with the user's rights can already patch the app itself. The cache never travels: a copied folder reads
  as no cache. The app itself never carries a key across origins: the cache is bound to the origin that served it (P1), and a
  release build treats any non-production origin as unlicensed (P4).
- **A cloud VM that blocks its metadata service signs in as a venue** and gets a 30-day venue lease. Cloud detection is advisory
  (`CloudKindDetector`): a client cannot prove it is not on a cloud. The kind only decides how long a lease runs and how a seat is
  held. An admin can set the kind (R28) or release the seat (R29). A LAN that answers the metadata addresses can likewise make a
  venue PC look like a cloud.
- **Two Windows users are two machines.** The key, the DPAPI scope and the account folder are all per user. Each user who signs
  in takes a seat.
- **Uninstalling leaves the seat taken** until the PC is signed out (Settings → Account → Sign out before uninstalling) or an
  admin releases it at `manage.corevideo.io/org` (R29). The account folder and the CNG key stay behind on the PC.
- **Sign out anyway** (platform unreachable) clears this PC now, but its seat stays taken until its lease ends or an admin
  releases it. The dialog says so.
- **Two probes run a real core without a licence** (landing L3 M-2). Every `--verify-*` probe bypasses the launch gate and builds
  its Studio with `LaunchLicence.NotEnforced` (`ProbeGateBypassTests`), so in a release build `--verify-engine-host-studio` and
  `--verify-graphics-acceptance` start a real `corevideo-native` with clean (unwatermarked) outputs. Accepted: both are bounded
  (each step has its own timeout and the run ends by itself), run offscreen with no operator UI, keep every store in memory
  (`InMemoryProductionOutputPreferencesStore`; nothing a show could reuse is written) and start no control server, so nothing can
  drive them as a show. A probe added later that runs a real core must keep all four properties or go through the gate.

## Settings → Account

`ProductionSettingsSections` key `account` (aliases `licence`, `license`, `sign-in`), control `AccountSettingsPanel`.

- **Owner ruling 2026-12-21: no explanatory prose in the UI** (CLAUDE.md "UI rules"). The page shows only labels and values,
  buttons and links that name their action, status and errors a person acts on, and confirmations that state their consequence.
  There is no page subtitle and no sign-in hint. Lines about how renewal works or where seats are managed and "Nothing is limited in this version" are gone, and so is
  the brief's verbatim "Or open manage.corevideo.io/activate on any device and enter the code." (owner ruling; the Open button and
  the code carry it).
- **Status.** `Loading…` (with a spinner), `Signed in to <org>`, `Signed out` or `Account unavailable`.
- **Signed in.** Organisation and Show tiles, then one wide Licence tile with the tier, `Licence valid until <date, time> (in N
  days)`, and Machine type (`Venue` or `Cloud`).
- **Trial.** `Trial: no free Pro seats in <org>`, `Trial: seats over limit` or `Trial` (the stored lease). Seat copy is tier-correct
  (a trial holds no seat).
- **RUNNING and WATERMARK (Task 11; landing L3 design review Must 4).** Under the headline, two labelled tiles in the page's
  caption-over-value pattern, shown whenever a running licence is attached (signed in or not). `RUNNING` is the tier this process runs
  with, never the stored lease: `Licensed`, `Trial · watermarked`, or `Not enforced` in a dev build (shown, not hidden, so a dev
  build never reads as licensed). `WATERMARK` is the core's fact (`AccountText.WatermarkValue`): `On`, `Off`, `Unsupported`,
  `Unavailable`, or `Not reported` before a core reported one; in the warning colour with a glyph when it contradicts RUNNING
  (`RunningLicence.WatermarkMismatch`). The stored lease's tile is captioned `SAVED LICENCE`, so a licensed process whose lease
  turned into a trial reads `RUNNING Licensed` and `SAVED LICENCE Trial: seats over limit`: two labelled values, never a contradiction.
  No sentence on the page names a mismatch.
- **Last check.** Muted when it renewed (`Last check <time>: renewed.`). Any other result reads in the warning tone with a glyph,
  as a short status with the licence's end date and no raw codes. When the last check failed and the licence ends within 3 days,
  the banner says `Licence ends <date> and the last check failed. Check this PC's internet connection.`
- **Lock.** When another CoreVideo Pro holds the account (or the folder cannot be used), Sign in, Check now and Sign out are off,
  and the banner offers Try again, which retakes the lock through the service.
- **Actions.**
  - Check now shows `Checking…` with a spinner and ends with `Checked just now: renewed.` (or `not renewed.`).
  - Sign in shows only when it can be used (never a disabled button while loading or unavailable).
  - `MANAGE ON THE WEB` links to `/org`.
- **Non-production.** An amber banner reads `Test platform: <origin> (COREVIDEO_PLATFORM_URL)`.
- **Sign-in dialog.** It shows the code, `Copy code` (then `Copied`), `Code expires at <time>` (warning tone in its last minute),
  `Open manage.corevideo.io/activate`, and `Waiting for approval…`. A new code is announced to screen readers spelled out
  (`Sign-in code B C D F, G H J K`). After an expired, denied, network or failed end, the Open button goes, the status reads in the
  warning tone, and `Get a new code` leads.
- **QR (S8, Task 10).** The dialog's panel shows the QR of `verification_uri_complete` beside the code (P4 "QR code").
- **The Settings window (owner ruling 2026-12-21).** The left column is the "Settings" heading and the section list, nothing else.
  The canvas, stream and record summary cards and the stream summary subtitle are gone, because the Output and Streaming pages show
  all that. The list scrolls as one unit if the window is ever shorter than the list. The window's minimum size is 900x640.
  `SettingsNavLayoutProbe` (inside `--verify-account-page`) requires every section button to be fully inside the visible list,
  and not offscreen to UI Automation, at the default 1180x780 and the minimum size.

`COREVIDEO_PLATFORM_URL` must be `https://host[:port]`, or `http://` on loopback. A malformed value turns sign-in off: the page
names the variable and nothing falls back to production. `COREVIDEO_PLATFORM_HTTP_PROXY` (QA only) accepts
`http://127.0.0.1:<port>` or `http://localhost:<port>`; any other value is shown on the page and ignored.

## Logs and support bundles

`LicenceService` writes only fixed, secret-free lines to `launch.log` (prefix `licence:`). The shell adds the origin's host, the
composition outcome, and the exception type of any failure, never its message. No support bundle source reads the account
folder. The log redactor also scrubs `cvr_`/`cvd_`/`cve_` credentials, `dpapi:` blobs, JWT-shaped tokens (proofs, access tokens,
leases) and the code in an `/activate?code=` link (`AccountSupportBundleTests`).

## QA tools (Task 12)

- **The drill's own account.** `scripts/qa/outputs-drill.ps1` runs a licence build on its own signed-in account,
  `-AccountFolder` (default `%LOCALAPPDATA%\CoreVideoPro-drill-account`) in `COREVIDEO_ACCOUNT_DIR`, created once with
  `-SignInCoreVideo` (the owner approves the drill PC at `/activate`). It refuses the owner's `%LOCALAPPDATA%\CoreVideoPro`
  (equal, inside or holding it) and any evidence folder, clears `COREVIDEO_PLATFORM_URL` and `COREVIDEO_ENROLMENT_TOKEN`
  for the launch, and refuses a run without a usable account with the one-time step named. Details:
  [`outputs-drill.md`](../qa/outputs-drill.md) "Owner data".
- **`scripts/qa/platform-outage-proxy.mjs --port <n> --mode pass|hang|reset|503`.** The value for
  `COREVIDEO_PLATFORM_HTTP_PROXY` in QA: a dependency-free HTTP CONNECT proxy on 127.0.0.1 that tunnels only to
  `manage.corevideo.io:443`. TLS stays end to end, so it never sees a token. `hang` accepts and never answers (and
  silences open tunnels), `reset` destroys the socket, `503` answers 503; `POST /__mode` switches. It logs the mode, the
  connection count and the outcome only. Its control endpoints answer only `Host: 127.0.0.1:<port>` with no `Origin`;
  an upstream that does not connect within 10 s is answered 502. The drill's `-PlatformOutage <mode>` switches it at minute 2 of the measured
  interval and invokes `account.renew` every 60 s; the evidence records every outcome and judges that the control
  renewal renewed, no outage renewal renewed or signed out, and `runningTier` and the core's `watermark` never changed
  ([`outputs-drill.md`](../qa/outputs-drill.md) "-PlatformOutage").
- **`scripts/qa/watermark-verdict.py --png <path> --expect marked|clean <files…>`.** Ports `watermarkPlacement` and
  `blendI420` (OutputWatermark.h/.cpp) to numpy and judges each frame's placement rect on luma: the mean error against
  the image's own luma on its opaque letters, and the letters-minus-plate contrast (the translucent plate keeps 38% of
  what is under it, so a marked frame reads at least ~130 on any background and a clean picture about 0). Each frame is
  `marked`, `clean` (a flat rect, black or a flat fill, cannot be the mark: it is `clean` with `"flat": true`, counted in
  `cleanFlat`), `inconclusive` (a partial match only) or `unjudged` (a stale vcam mapping, an output too small for the
  mark). `--expect marked` needs every frame marked. `--expect clean` fails on any marked frame, on any inconclusive
  frame unless `--inconclusive allow`, and on a file with no non-flat clean frame (an all-black file never passes);
  unjudged always fails, and so does any file that yields no frame (its `error` says `no frames decoded`), in either mode. A decode error (`-xerror`, a non-zero exit or any error ffmpeg prints, its stderr kept in a
  temporary file so it never blocks) fails the file loudly; a truncated MPEG-TS ends without an error ffmpeg reports. Inputs:
  recordings, ISO files, the stream capture and stills through ffmpeg (BT.709 limited range, cropped to the rect), an
  NDI capture `<name>.bgra` from `ndi-receive.py --raw` (each frame sized by its own `.ndjson` line; an index that does
  not account for every byte, or a `--size` that does not divide the file, is refused, never misjudged), and the
  virtual camera's mapping `vcam-frame.shm`, read seqlock-safe and never written (a frame number that never advances is
  a stale mapping, `unjudged`). The `.shm` reader and the letters-minus-plate idea come from the Task 11 vcam checker.
  `--key` marks the inputs as NDI graphics keys (straight alpha, judged on their colour): a key's clean corner is transparent, so
  a flat clean rect counts as clean there (never pass it for a video output). NDI captures for it come from `ndi-receive.py
  --watermark-every N` (`<source>.watermark.bgra` with its own index), not the 500 MB/s `--raw` capture.
- **The drill's licence section (landing L3 I-1, I-2).** On a licence build the drill fails the licence section unless the app's
  own `account.enforcement` is `enforced` (the assemblies' account variables, which find a licence build, are in a dev build too).
  The watermark verdict covers every output the owner ruled carries the mark, against the core's `watermark` at the start: the
  recordings and ISO files and the stream capture (one run), NDI Program (the sampled capture, same run) and the NDI key (`--key`,
  its own run), and the virtual camera (and so the Zoom send) from its mapping, read 10 times 1 s apart 30 s into the measured
  interval while the OS camera receiver takes frames. An output the run could not judge (`-SkipStream`, `-SkipVirtualCamera`, no
  `-GraphicsFtb` for NDI) is named NOT JUDGED in `licence-verdict.json` and the log, and NOT JUDGED fails the run: it never passes on
  the recordings alone. A full licence-build pass therefore needs the camera, the stream and `-GraphicsFtb`.
  `--render-sample <image or video> --out <png> [--height 1080|720]` composites the real image at the real placement
  with the same blend (plus `<out>-region.png`, the rect scaled up 3x), for stills to review. The premultiplied texels
  are pinned to `TrialWatermarkImage.generated.h` and the placement to the core's tests (`test_watermark_verdict.py`).

## Tests

- `CoreVideoPro.Licensing.Tests`: the verifiers, key, DPoP, store, client, rotation and service (Tasks 1-4), and
  `AccountStoreProtectorFaultTests`. `LaunchGateTests` (Task 9): dev build reads nothing, licensed, trial with watermark, the
  30 d − 1 s / 30 d + 1 s clock shift, unknown kid without a cache, edge / another machine / org / key, key missing, unreadable,
  every non-production origin (C1), another origin's account, each persisted sign-out reason, forged and damaged leases.
  `LaunchSignInServiceTests` (Task 10): `DecideAfterSignInAsync` is a fresh bounded decision (and renews), the `checking` listener
  fires only when the launch decision goes to the platform, `SignedInBy` and `LeaseEnded` on the snapshot.
  `LaunchDecisionServiceTests`: dev build initialises nothing, a valid lease makes no call and is decided once, an expired lease
  renews through the rotation then starts, unreachable / `invalid_grant` / a hanging platform end in `SignIn` within the budget,
  an interrupted R40 with a silent platform decides at the one 10 s cap (`SignIn("lease-expired")` on an expired lease, `Start`
  on a valid one) and still settles afterwards through the rotation with the credential presented once by the launch, and a key
  read that throws is `account-unreadable`, logged by type; at the cap one `IOException` reading `account.json` is read once more
  and still starts, and two are `account-unreadable` (landing L3 M-1; `AccountStoreTests` pins `AccountLoad.ReadFailed`).
- `CoreVideoPro.WinUI.Tests`:
  - `AccountViewModelTests`: lines, aliases, the UI-dispatcher rule, the no-secret node, `account.renew`, sign-out, origin override.
  - `DeviceSignInFlowTests`: code, expired, denied, network and cancel; a browser that will not open is `Couldn't open a browser.`.
  - `LicenceLandingL3DesignTests` (landing L3 design review): the RUNNING and WATERMARK values for each tier and fact, no running
    licence shows no tiles, a licensed process with a trial lease reads as RUNNING and SAVED LICENCE, each state's primary, Quit in
    the status row while signing in, focus and Esc wired on the dispatcher after load, Tab order, `Copy code`'s name, the top-aligned
    code and QR, and the Licence warning bar above the trial bar.
  - `AccountSupportBundleTests`: real DPAPI round trip, undecryptable blobs, and the bundle.
  - `ProbeGateBypassTests` (Task 9): every `--verify-*` switch in Program.cs is a known probe that builds its Studio with
    `LaunchLicence.NotEnforced` and never opens the account; the app decides once, after every probe branch; the licence policy
    probe runs before anything else and reports `enforced` for a test build; the dev launch logs `licence: dev build, not enforced`.
  - `AppLaunchGateTests` (Task 10): no valid lease builds no Studio (the sequence's order, and App.xaml.cs builds MainWindow in one
    place, after the gate); a renewal that succeeds within the cap shows Checking then starts; one that times out turns into
    sign-in with the lease's reason and date; the trial result waits for `Start trial`; the copy is labels, values and actions;
    errors are the message and Quit; a second instance redirects before the composition exists; a dev build shows no window.
  - `EnrolmentAtLaunchTests` (Task 10): the token signs in unattended, is used once, is in neither launch.log nor the environment
    afterwards; a failed enrolment opens the window with its reason; the token is removed unused; an enrolment machine signs out
    at close within the budget (a hanging platform is cancelled), a device machine does not.
  - `QrCodeTests` (Task 10): three symbols module for module against an independent encoder; the activate link's version.
  - `RunningLicenceTests` (Task 11): Trial to Licensed clears once and hides the trial bar (a lagging `on` snapshot is no mismatch and no
    second clear); a failed clear is logged and retried on the next `on`; Licensed never returns to Trial (trial lease, expiry by the
    clock); each sign-out reason keeps the tier and warns (both tiers); `loading` is no sign-out; a dev build shows nothing and clears
    nothing; `on` while licensed, and a trial without the mark (`off`, `unsupported`, `unavailable`), are mismatches; still marked past
    `ClearSettle` is one mismatch and never resent; a clear that always fails retries 2, 4, 8, 16, 32 then every 60 s (64 attempts in
    an hour of `on` snapshots every 100 ms) and logs 7 failure lines, the last `(x60)`; after (a minute of `on` snapshots: one clear, one MISMATCH line); one lagging `on` is
    debounced; the supervisor's clear-failed status resends; a trial lease never reads as an ended licence and the end date falls
    back to `LeaseExpires`; an expired licensed lease never improves the tier; the node's `runningTier`, `watermark` and
    `enforcement`.
  - `TrialBarsTests` (Task 11): the bars change only through the UI dispatcher and only on change (thread ids recorded); the exact copy
    and the XAML (beside the tally bar, severities, not closable, bindings, `Add a seat` bound `OneWay` because MainWindow replaces
    `ViewModel.Account` after `InitializeComponent`); `Add a seat` opens `/org`; every Account view model MainWindow builds carries the
    running licence and the UI post, and the Studio detaches it at shutdown.
  - `SignInFixRoundTests` (Task 10 fix round 1): a window closed during a token enrolment quits; a QR that fails to encode draws
    nothing and logs the exception type only; the trial line follows the trial reason; Quit hides the window once; activation
    routing (Studio, else the sign-in window, else nothing) and the second launch's `AllowSetForegroundWindow` before the redirect;
    the client size for a card at 96, 120 and 144 DPI.
- `scripts/tests/licence-build-flag.test.mjs` (build policy above).
- `scripts/tests/platform-outage-proxy.test.mjs` (Task 12): the proxy's target rule, modes and log, and through Windows
  PowerShell 5.1 the drill's account-folder guard, the one-time-step sentence and the outage verdict.
  `scripts/qa/test_watermark_verdict.py` (Task 12): the texels match the core header, the placement matches the core,
  marked and clean frames on scene, white and black backgrounds at 1080p and 720p, a black rect is clean and flat, a
  partial match is inconclusive, a shifted mark is not marked, the vcam mapping (stale = unjudged), NDI `.bgra`
  captures (per-frame sizes, a mismatched index, a `--size` that does not divide), lossless and x264 files, `--expect
  clean` with an all-black file, a mixed file, a partial match (and `--inconclusive allow`) and one marked frame, a
  truncated file, `--every`, nothing judged is no pass, `--render-sample` stills that read marked, and
  `--render-sample` without ffmpeg.
- `contracts/control-manifest.test.mjs` and `ControlFixtureTests` (`account-renew-*`, `account-node`).
- `CoreVideoPro.WinUI.exe --verify-account-page <report.json>` (`AccountPageProbe`, also run by `scripts/test-studio-layout.ps1`)
  renders the real compiled `AccountSettingsPanel`, both sign-out dialogs and `DeviceSignInPanel` offscreen from fixture
  snapshots. The states are loading, unavailable, signed out, signed-out reason, licensed, trial, quarantined, ending soon, lock held,
  previous seat held, non-production, after sign-out, the confirm and failed sign-out dialogs, a code on screen and an expired code.
  Task 10 adds the compiled `SignInWindow`, offscreen and never activated, in each state (`task-10-checking.png`,
  `task-10-sign-in.png` with the reason line, code and QR (at least 160 DIPs, modules of at least 4), `task-10-trial.png`,
  `task-10-error.png`, each also rasterised at 1.5x as `-150.png`): the exact copy, the buttons and their names, no explanatory
  prose, the window exactly the card's height plus its margin (no empty band), and no text, button or QR outside the card.
  For each it checks that every visible button and text has a UI Automation name, that buttons are keyboard tab stops, and that
  the page never mentions a watermark or the next launch. It writes a review PNG per state.
  Task 11 adds the RUNNING, WATERMARK and SAVED LICENCE tiles over a scripted `RunningLicence` (`task-11-account-trial.png`,
  `-licensed.png`, `-licensed-lease-trial.png` (RUNNING Licensed, SAVED LICENCE Trial), `-mismatch.png` and
  `-trial-unsupported.png` (WATERMARK in the warning colour), `-dev.png` (RUNNING Not enforced), each also at 1.5x): each tile's
  value shown once, unclipped, in the warning colour exactly when it mismatches, and no `This PC:` or `mismatch` text; the
  "never mentions a watermark" rule applies to the states without a running licence. Landing L3 adds `task-l3-sign-in-first.png`
  (no reason line) and `task-l3-sign-in-expired.png`, and every sign-in window state checks the focused primary, Tab from Open to
  Copy code, Quit on the status row while signing in (no footer row), the top-aligned code column and QR, and no
  `Sign in to continue.`.
- `CoreVideoPro.WinUI.exe --verify-studio-layout <report.json>` (`StudioWorkspaceLayoutProbe.CheckLicenceBarsAsync`, Task 11) renders the
  real compiled Studio with a scripted running licence: not enforced shows no bar; Trial shows the trial bar (exact copy, `Add a seat`
  a visible tab stop, its command the live account view model's, and invoking it opens `/org` through that view model); a licensed
  run whose lease became a trial shows only the warning; a trial signed out while running shows both.
  Each open bar is inside Studio and has a UI Automation name; with both open, the Licence warning bar is above the trial bar (landing
  L3 Nice 11). It writes `task-11-trial-bar.png`, `task-11-licence-warning-bar.png`, `task-11-both-bars.png` (the bar stack, each also
  at 1.5x as `-150.png`) and `studio-task-11-*.png` (the whole Studio).
