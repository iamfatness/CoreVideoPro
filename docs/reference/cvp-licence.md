# CoreVideo Pro sign-in and licence (platform phase 2, client)

**Status: L1 (Windows account) built, not yet verified against production; L2 (core watermark stage) built; L3 in progress.**
The WinUI shell signs a PC in to `https://manage.corevideo.io`, keeps its lease renewed in the background, and shows it in
Settings → Account and in the control API's `account` node. Release builds decide the licence at launch (P4, "Build policy");
`npm run app` dev builds do not. No sign-in screen or trial bar yet. The Mac shell has none of this until L4.

The platform side is [`platform-api.md`](platform-api.md); this page does not restate it. The plan is
`.superpowers/sdd/2026-12-20-platform-phase2-cvp-licence/plan/` (Contract, Global Constraints, Review Focus).

Code: `native-shell/CoreVideoPro.Licensing/` (verifiers, key, DPoP, `AccountStore`, `PlatformClient`, `RefreshRotation`,
`LicenceService`, `LaunchGate`, `LaunchLicence`), `native-shell/CoreVideoPro.WinUI/Services/BuildLicencePolicy.cs`,
`Services/LaunchLicenceStartup.cs`, `Services/LicencePolicyProbe.cs`, `native-shell/CoreVideoPro.WinUI/Services/LicenceComposition.cs` (the one place the app builds the
service), `ViewModels/AccountViewModel.cs`, `ViewModels/DeviceSignInFlow.cs`, `Controls/AccountSettingsPanel.xaml`, `Controls/DeviceSignInPanel.xaml`,
`Services/AccountControlNode.cs`.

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

### P2. Core protocol (core side in L2; nothing sends it until L3)

L2 implements the core side; the shell sends nothing to the core until L3 (Task 11), so every core today runs without a
watermark, loads no image and calls no watermark seam.

- `handshake` gains `"outputWatermark": "trial"` (absent = off). The reply echoes `"outputWatermark": "trial"|"off"|"unsupported"`
  when the request carries the field or the watermark is on; a plain handshake reply is unchanged.
  The decision closes at the **first** of: an explicit handshake, the first command other than handshake/ping, and the
  first Program frame delivered to an output. After that a handshake asking for `trial` fails with
  `watermark-only-at-launch` (asking again while it is on is answered). A licensed core that the shell never handshakes
  (it adopts the bootstrap line) is therefore closed by its first command. Details: [`output-watermark.md`](output-watermark.md).
  A core whose compositor has no stage (the stub core; Metal until L4) answers `"unsupported"` and still marks ISO feeds
  and the CPU fallbacks, but not the GPU Program outputs: L3 must not start a trial show on an `unsupported` core.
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
  handshakes with `trial`. Nothing sets the option until L3. Details: [`output-watermark.md`](output-watermark.md).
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
  - **In L1**, `runningTier` is `null`, `watermark` is `"unsupported"` and `enforcement` is `"dev"` in every build, because nothing
    enforces a licence yet. Task 11 fills them from the launch gate and the core's fact.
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
`LaunchLicence`), `LicenceService.DecideLaunchAsync`; WinUI `Services/LaunchLicenceStartup.cs`, `Services/BuildLicencePolicy.cs`.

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
`licence: launch decision failed (<exception type>)`. `App.OnLaunched` awaits `LaunchLicenceStartup.DecideAsync` on the
normal launch path only (every `--verify-*` probe has returned before it) and builds `MainWindow` with the result:
`StudioViewModel(LaunchLicence)` → `StudioStartupBootstrap.Create(store, licence, …)`, whose core bridge carries
`outputWatermark: licence.OutputWatermark` (a trial refuses EngineHost; the supervisor logs that fallback). `launch.log` gets one
line: `licence: dev build, not enforced`, `licence: enforced, licensed`, `licence: enforced, trial, outputs watermarked` or
`licence: enforced, sign in needed (<reason>), outputs watermarked`. **Until the sign-in screen exists, an enforced `SignIn`
starts the Studio with every output watermarked** (never clean). Every `--verify-*` probe builds its Studio with
`LaunchLicence.NotEnforced` and never opens the account (`ProbeGateBypassTests`).

**Hard rule (L1 landing ruling C1).** Release builds: `NonProductionOrigin` => `None` tier at launch, whatever the lease says. A
release build whose configured origin is not `https://manage.corevideo.io` never starts `Licensed` (or `Trial`) on a lease:
`Decide` returns `SignIn("non-production-origin")`. QA drills point `COREVIDEO_PLATFORM_HTTP_PROXY` at production instead, so they
never need another origin.

### Build policy

- The MSBuild property `CoreVideoDevBuild=true` defines `COREVIDEO_DEV_BUILD` (`BuildLicencePolicy.Enforced` false) and stamps
  `[assembly: AssemblyMetadata("CoreVideoLicence", "dev")]`; without it the stamp is `enforced`. Only `scripts/launch-native.ps1`
  (`npm run app`) sets it. On the Mac, `-Xswiftc -DCOREVIDEO_DEV_BUILD` is set only by `scripts/run-mac-shell.sh` (L4).
- `CoreVideoPro.WinUI.exe --verify-licence-policy <report.json>` (`LicencePolicyProbe`) writes `{enforcement, version, commit}`
  and exits 0. `enforcement` is `enforced` or `dev` when the compile constant and the assembly stamp agree, else `mismatch`.
  `Program.Main` runs it right after the startup refusal check: no fault logging, log folder, `launch.log` line, WinUI bootstrap,
  window or account.
- Every packaging path (`scripts/package-native.ps1`, `scripts/package-alpha.ps1`, `.github/workflows/beta-candidate.yml`,
  `scripts/package-native-msix.ps1`) runs `scripts/verify-release-licence.ps1 -Exe <published exe>` (the MSIX script unpacks the
  built `.msix`, or the x64 package inside a `.msixbundle`, and probes its exe; on its layout fallback it probes the layout's
  `CoreVideo Pro.exe`): the probe must say `enforced`, then `node scripts/check-platform-jwks.mjs`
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

## How it runs (`LicenceService`)

- **Startup order.** The constructor does no I/O. `MainWindow` builds the service (`LicenceComposition.TryCreate`) before the
  control surface, then calls `StartBackground()` after the window is built. Initialisation (take the lock, settle an R40 a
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
  PC`. On a licensed PC it reads `Frees this PC's seat in <org>. Your show and Zoom meeting keep running.` A trial holds no seat,
  so a trial PC reads `This trial PC holds no seat. Your show and Zoom meeting keep running.` After the sign-out the page says
  `Signed out of <org>.` When the platform cannot be reached (or refuses), nothing changes. The dialog says `Couldn't reach
  manage.corevideo.io.` and, on a licensed PC, `Signing out anyway leaves the seat taken until <date> or an admin releases it.` It
  offers Try again, Sign out anyway, or Cancel.
- **Ruling M1 (Task 5 design fix round, deviates from the brief's copy).** The brief's confirm ended `The next launch asks you to
  sign in.` That describes the finished phase. In L1 nothing gates launch, so the copy promises nothing about the next launch.
  Task 10 restores that sentence when the launch gate exists, with a test that ties the sentence to the gate.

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
| `non-production-origin`, `revoked` (and every `LeaseProblem` code, `no-account`, `signed-out`, `org-suspended`, `origin-changed`, `account-unreadable`, `key-missing`) | launch decision (`LaunchDecision.SignIn`) | why an enforced launch has no licence (P4) | (launch.log `licence: enforced, sign in needed (<reason>)`; the sign-in screen is not built yet) |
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
- **Trial.** `Trial: no free Pro seats in <org>`, `Trial: seats over limit` or `Trial`. In L1 the page never mentions watermarks,
  and seat copy is tier-correct (a trial holds no seat).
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
- **Deferred (S8).** A QR code of `verification_uri_complete` belongs to Task 10's launch sign-in window, not L1, because it adds a
  dependency.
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

## Tests

- `CoreVideoPro.Licensing.Tests`: the verifiers, key, DPoP, store, client, rotation and service (Tasks 1-4), and
  `AccountStoreProtectorFaultTests`. `LaunchGateTests` (Task 9): dev build reads nothing, licensed, trial with watermark, the
  30 d − 1 s / 30 d + 1 s clock shift, unknown kid without a cache, edge / another machine / org / key, key missing, unreadable,
  every non-production origin (C1), another origin's account, each persisted sign-out reason, forged and damaged leases.
  `LaunchDecisionServiceTests`: dev build initialises nothing, a valid lease makes no call and is decided once, an expired lease
  renews through the rotation then starts, unreachable / `invalid_grant` / a hanging platform end in `SignIn` within the budget,
  an interrupted R40 with a silent platform decides at the one 10 s cap (`SignIn("lease-expired")` on an expired lease, `Start`
  on a valid one) and still settles afterwards through the rotation with the credential presented once by the launch, and a key
  read that throws is `account-unreadable`, logged by type.
- `CoreVideoPro.WinUI.Tests`:
  - `AccountViewModelTests`: lines, aliases, the UI-dispatcher rule, the no-secret node, `account.renew`, sign-out, origin override.
  - `DeviceSignInFlowTests`: code, expired, denied, network and cancel.
  - `AccountSupportBundleTests`: real DPAPI round trip, undecryptable blobs, and the bundle.
  - `ProbeGateBypassTests` (Task 9): every `--verify-*` switch in Program.cs is a known probe that builds its Studio with
    `LaunchLicence.NotEnforced` and never opens the account; the app decides once, after every probe branch; the licence policy
    probe runs before anything else and reports `enforced` for a test build; the dev launch logs `licence: dev build, not enforced`.
- `scripts/tests/licence-build-flag.test.mjs` (build policy above).
- `contracts/control-manifest.test.mjs` and `ControlFixtureTests` (`account-renew-*`, `account-node`).
- `CoreVideoPro.WinUI.exe --verify-account-page <report.json>` (`AccountPageProbe`, also run by `scripts/test-studio-layout.ps1`)
  renders the real compiled `AccountSettingsPanel`, both sign-out dialogs and `DeviceSignInPanel` offscreen from fixture
  snapshots. The states are loading, unavailable, signed out, signed-out reason, licensed, trial, quarantined, ending soon, lock held,
  previous seat held, non-production, after sign-out, the confirm and failed sign-out dialogs, a code on screen and an expired code.
  For each it checks that every visible button and text has a UI Automation name, that buttons are keyboard tab stops, and that
  the page never mentions a watermark or the next launch. It writes a review PNG per state.
