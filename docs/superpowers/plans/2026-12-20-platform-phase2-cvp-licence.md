# Platform phase 2: CVP sign-in and licence Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** CoreVideo Pro signs in to `manage.corevideo.io` with a device code (or an enrolment token), holds a DPoP-bound machine identity and a signed lease, refuses to start its engine at launch without a valid lease, and runs as a watermarked trial when the organisation has no free seat. It does this on Windows first and on the Mac later, with zero effect on a running show.

**Architecture:** A new .NET library, `native-shell/CoreVideoPro.Licensing`, holds everything that is not UI: the machine key (CNG, non-exportable P-256), DPoP proofs, a C# port of the platform's lease verifier (proved against vectors signed by the platform's own code), the platform client (R1, R37 to R43), the refresh-rotation rules, cloud detection, the account store and the background `LicenceService`. The WinUI shell composes it. It adds Settings → Account, a sign-in window shown before `MainWindow` exists (so no engine can start), and the Studio info bars. It tells the core the launch tier in the core handshake. The native core gets one output-watermark stage. The D3D11 compositor applies it once to a copy of Program that feeds every output tap, never to the texture the monitors show. ISO writers apply the same image per ISO feed. Licensed runs never enter the stage. The Mac follows in its own landing with a Swift port, Keychain storage and the Metal stage.

**Tech Stack:** .NET 9 (`System.Security.Cryptography`: `ECDsa`, `CngKey`, `ProtectedData` through the existing `DpapiSecretProtector`), xunit 2.9.2, WinUI 3 (Windows App SDK 2.3.6), C++20 native core (D3D11, gtest, WARP for GPU tests), Node 22 for the vector generator and QA tools, Python 3 for pixel verdicts. Mac: Swift, CryptoKit `P256`, Keychain, Metal.

**Spec:** `docs/superpowers/specs/2026-12-19-corevideo-platform-design.md`. Sections 7.2, 8.1 to 8.6, 9.1, 10, 11 (outage table) and 12 row "2. CVP sign-in and licence" set the scope. Section 12.1 sets the execution rules. The binding wire contract is `docs/reference/platform-api.md` C1 to C5, R37 to R43 and "Refresh client rules". The owner rulings of 2026-12-20 below override the spec where they differ.

**Owner rulings 2026-12-20 (binding):**
1. A venue lease lasts **30 days** offline (PR #1510). Renewal happens about daily whenever the machine is online, and each renewal gives a fresh 30 days. Cloud leases last **6 h**.
2. The trial watermark is a **fixed PNG overlay**. One stage composites it after the Program composite and before the output fan-out. It goes onto **every output**: stream, recording, each ISO recording, NDI **output**, virtual camera and Zoom send. Incoming NDI sources, operator monitors (Program and Preview monitors included) and the multiview stay clean. The app offers no way to remove, move or hide it. There is no anti-tamper work. With a `licensed` lease the stage does not run, and licensed outputs stay **bit-identical** to builds without the stage. The owner approves the PNG before phase 2 merges.
3. Windows first, then Mac. The Mac lane is a separate, later landing, and its CI is advisory.
4. The licence is enforced only at launch. A running app never gains a watermark. It loses the watermark at once when a licensed lease arrives. Development builds skip the check and never watermark, and release builds never skip it. A platform outage mid-show has zero output impact.
5. Merge as we go. Never stack PRs. Execution is subagent-driven, with Fable attack reviews on key storage, DPoP, refresh rotation, lease verification and the launch gate.

**Target repo:** the CVP monorepo. Every landing starts from fresh `origin/main` in its own worktree under `D:\dev`. For example:
`git -C D:\dev\cvp-platform-core fetch origin && git -C D:\dev\cvp-platform-core worktree add -b feat/cvp-licence-account D:\dev\cvp-licence-l1 origin/main`.
Build a matched shell and core pair first (memory: "Matched build before code hunt"; `CLAUDE.md` "Build & run"). Always pass `--config Release` to native builds and check the binary before trusting a native number.

**Out of scope:** Stripe and billing pages (phase 4; the info-bar link goes to `https://manage.corevideo.io/org` until then), the questions, tally and remote services moving to machine tokens (phase 3), Edge (phase 6), Volt (phase 7), and email.

## Global Constraints

- Owner answers (2026-12-20): the NDI graphics key (fill and key) carries the watermark on a trial. A trial machine checks for a seat every 5 min, and also has `Check now`. Test machines are on Azure: one small Windows VM serves both the clock-shifted 30-day test and the cloud enrolment test. Ask the owner before creating anything billable.
- Platform origin and issuer `https://manage.corevideo.io`. JWKS at `/.well-known/jwks.json`. Product `pro`. The Zoom OAuth broker `https://corevideo.iamfatness.us` is untouched.
- Lease (C2): `typ` `cvp-lease+jwt`. Venue `renew_after = issued + 86400`, `expires = issued + 2592000` (30 d, ruling 1). Cloud `renew_after = issued + 3600`, `expires = issued + 21600`. The app verifies offline against the bundled keys plus the cached JWKS, on its own clock, with no skew on `expires` and no check of `issued` against the clock. It also checks `jkt` against its own key, `product == "pro"`, `machine` and `org` against the stored account, and reads `tier`.
- Access token (C1) `exp = iat + 3600`, kept in memory only and never written to disk. DPoP (C3): ES256, header `{typ:"dpop+jwt",alg:"ES256",jwk:{kty,crv,x,y}}`, claims `jti` (16 random bytes, base64url), `htm`, `htu` (origin + path, no query), `iat`, and `ath` whenever an access token is sent. The platform accepts `|iat − now| ≤ 300 s`.
- Refresh client rules (platform-api.md "Refresh client rules"), verbatim:
  - Keep only the credential from the answer to the latest R40 request.
  - Retry a lost answer once, with the same credential, within 120 s of the first send.
  - Never retry twice.
  - Serialise R40.
  - `invalid_grant`, 403 `machine-revoked` and 403 `org-suspended` all mean signed out.
- Never on air (spec 8.2):
  - No platform call, file lock or licence decision sits on a render, output, audio, Zoom or UI-thread path.
  - A running app's outputs change only from watermarked to clean.
  - An expired, revoked or seatless lease while running shows a warning and changes no output.
- Exact copy:
  - Trial bar: `Trial: outputs are watermarked. Add a seat to remove it.` Its link `Add a seat` opens `https://manage.corevideo.io/org`.
  - Licence warning bar: title `Licence`, message `Sign in again before your next launch.` followed by the reason sentence.
  - Sign-in screen title: `Sign in to CoreVideo`.
- Build policy:
  - The MSBuild property `CoreVideoDevBuild=true` defines `COREVIDEO_DEV_BUILD`, and only `scripts/launch-native.ps1` (`npm run app`) sets it.
  - On the Mac, `-Xswiftc -DCOREVIDEO_DEV_BUILD` is set only by `scripts/run-mac-shell.sh`.
  - Every packaging path (`scripts/package-native.ps1`, `scripts/package-alpha.ps1`, `.github/workflows/beta-candidate.yml`, `scripts/release-macos.sh`) builds without it and proves that with a probe.
- Secrets:
  - The machine private key never leaves the CNG key store (Windows) or the Keychain (Mac).
  - The refresh credential is stored only through `DpapiSecretProtector` on Windows and the Keychain on the Mac.
  - No log, snapshot, `/state` node, support bundle or telemetry event holds a key, proof, access token, refresh credential, device code, user code or enrolment token. The user code appears on screen only.
- Every state file lives under `CoreVideoAppData.PathOf("account")`. The override `COREVIDEO_ACCOUNT_DIR` must be an absolute path. A blank or relative value refuses startup, through `CoreVideoAppData.StartupRefusal`.
- Watermark (ruling 2):
  - One image, `native/resources/watermark/trial-watermark.png`, compiled into the core as `native/src/compositor/TrialWatermarkImage.generated.h`.
  - Placement is bottom-right. Height is `round(0.065 × output height)`, the margin is `round(0.03 × output height)`, and both are even-aligned. The designer may change these two fractions in Task 13 only.
  - No setting, control action or command can move, hide or resize it.
  - A stage failure fails open: the output carries the clean frame, raises the loud warning `output-watermark-unavailable`, and never goes black.
- The repo's own rules apply:
  - `CLAUDE.md` outputs release gate (zero tolerance, licensed).
  - `docs/reference/winui-crash-class-0xc000027b.md` for every XAML change.
  - `docs/reference/honest-reporting.md` for every value the operator sees.
  - `docs/reference/studioviewmodel-strangler.md`: nothing new goes in `StudioViewModel.cs` beyond one property per new view model.
  - Docs move with the code in the same task. Run the a11y scan on new UI.
- Mac CI never gates a merge (memory "Mac CI advisory"). Windows, Node and platform jobs must be green.

## Execution

Follows spec 12.1. "Fable" means the most capable model at execution time; confirm it still is before starting. Reviewers get only the task text, the spec sections it names, the Contract section and the diff, never the implementer's report.

The attack brief is: *find a way to start the engine without a valid lease, run clean outputs on a trial lease, use a lease, token or credential from another machine or another Windows user, make the app present a refresh credential twice (revoking the machine), leak a secret to a log, file or snapshot, or make a platform fault touch a running output; report exploits and output impact, not style.*

| Task | Method | Builds | Reviews | Why |
|---|---|---|---|---|
| 1. Verifiers and conformance vectors | Subagent-driven | Opus | per-task **Fable, attack** | Lease verification |
| 2. Machine key, DPoP, account store | Subagent-driven | Opus | per-task **Fable, attack** | Key storage, proof of possession |
| 3. Platform client and refresh rotation | Subagent-driven | Opus | per-task **Fable, attack** (also retries, time) | Refresh rotation, clock skew |
| 4. Cloud detection and LicenceService | Subagent-driven | Opus | per-task **Fable** (time, concurrency) | Background renewal, never on air |
| 5. Settings → Account, control node, docs | Subagent **with impeccable** | Opus | impeccable design review, then Sonnet spec check | UI surface |
| 6. Portable watermark, protocol, stub | Subagent-driven | Opus | per-task Sonnet (spec) | Shared interfaces for 7, 8 |
| 7. D3D11 stage and program-buffer split | Subagent-driven | Opus | per-task **Fable** (output path, bit identity) | Release gate risk |
| 8. ISO stage and shell supervisor plumbing | Subagent-driven | Opus | per-task **Fable** | Every output, core respawn |
| 9. Build policy and launch-gate decision | Subagent-driven | Opus | per-task **Fable, attack** | The launch gate |
| 10. Sign-in window, App wiring, enrolment at launch | Subagent **with impeccable** | Opus | per-task **Fable, attack** + impeccable review | Launch gate, unattended sign-in |
| 11. Trial wiring: live removal, info bars | Subagent-driven | Opus | per-task **Fable** | Never on air |
| 12. Drill and QA tooling | Subagent-driven | Opus | per-task Sonnet | Test harness for the acceptance |
| 13. Watermark placement on real show frames | **Native only** | session | owner | The owner looks at real stills |
| 14. Landing review (once per landing) | Fresh subagent | n/a | **Fable**, attack brief + Review Focus | Independent read |
| 15. Windows phase-2 acceptance | **Native only** | session | owner | Live production, owner verification |
| 16. Mac licensing client | Subagent-driven | Opus | per-task **Fable, attack** | Key storage, DPoP, lease (Swift) |
| 17. Mac Metal stage and ISO | Subagent-driven | Opus | per-task **Fable** | Output path on Metal |
| 18. Mac gate, sign-in, Settings, info bars | Subagent **with impeccable** | Opus | per-task **Fable, attack** + impeccable | Launch gate (Mac) |
| 19. Mac acceptance | **Native only** | session | owner | Owner verification |

### Landings: merge as we go, never stack (owner)

Each landing branches from fresh `origin/main`, runs Task 14 on its own diff, and merges before the next one starts. If `main` goes red after a merge, fix it first.

| Landing | Branch | Tasks | Gate before merge |
|---|---|---|---|
| L1 Account (Windows) | `feat/cvp-licence-account` | 1-5 | Task 14; PR #1510 merged (Task 1's parity test fails until it is); the owner signs this PC in from Settings → Account against production and signs out |
| L2 Watermark stage (Windows core) | `feat/cvp-output-watermark` | 6-8 | Task 14; the golden bit-identity tests green on WARP **and** on the owner's GPU (`--config Release`) |
| L3 Launch gate and trial (Windows) | `feat/cvp-licence-gate` | 9-13 | Task 14; **owner has seen the mark on real show frames (Task 13)**; Task 15 steps 1-4 pass on the PR's packaged build |
| L4 Mac | `feat/cvp-licence-mac` | 16-19 | Task 14 on Mac; Windows checks green; Mac CI advisory |

- L2 is inert in every build: nothing sends the handshake field until L3. This is deliberate, so the output-path change gets its own review and its own bit-identity gate. If the owner prefers, L2 and L3 can merge as one PR (see the owner questions in the summary). The stage is never left unwired on `main` for longer than one landing.
- Task 15 (Windows acceptance) runs from merged `main` after L3. Its docs fixes ship as a small follow-up PR from fresh `main`.

## Review Focus

1. **A refresh credential presented twice.** Causes: the app crashes between sending R40 and saving the answer; a probe or drill shares the owner's account folder; two app instances run at once. Expected: never revoked. After a crash the app retries once if it is still inside 110 s of the first send. Otherwise it drops the credential and asks for sign-in at the next launch, without presenting it. A second process gets `AccountLockedException` and never refreshes. Tests: Task 3 `crash after send: retry within 110 s, drop after`, `late answer to an earlier request is discarded`, `second retry is never sent`; Task 2 `second process cannot take the account lock`; Task 12 `drill refuses the owner's account folder`.
2. **The platform hangs or black-holes mid-show.** A TCP connect never completes, or TLS stalls. Expected: no output, UI, Take or audio deadline moves, and renewal gives up within its timeout and backs off. The running tier is unchanged. Tests: Task 4 `hanging platform: renew returns within timeout and the loop backs off`; Task 15 drill `-PlatformOutage hang` with the outputs gate passing.
3. **The machine clock is wrong.** Expected:
   - 10 minutes off: DPoP is refused, the client corrects from `Date` and retries once.
   - Set back a day: the lease still verifies, because the app has no `issued` check.
   - Jumps 31 days forward mid-show: the outputs are untouched, a warning shows, and the sign-in screen appears at the next launch.

   Tests: Task 3 `dpop 401 with Date 600 s ahead: one corrected retry, nothing spent`; Task 1 vectors `issued in the future still verifies`; Task 4 `expiry while running changes no tier`; Task 9 `clock-shifted: 30 d − 1 s starts, 30 d + 1 s needs sign-in`.
4. **Every output, but no monitor.** A trial must mark:
   - stream, recording, each ISO, NDI output, the virtual camera (and so Zoom send);
   - a 720p stream rendition and a 4K canvas;
   - a core respawn mid-show.

   The Program and Preview monitors, the multiview and the Studio pixel signature must stay clean. Licensed must be bit-identical to `main`. Tests: Task 7 `licensed outputs match pre-stage golden`, `trial marks vcam, encoder and slot NV12 but not the display texture`, `placement scales at 1280x720 and 3840x2160`; Task 8 `each ISO feed is marked at its own size`, `respawn handshake re-sends trial, or off after clear`.
5. **The account state is unusable.** Causes: the folder was copied to another PC or Windows user, the DPAPI blob will not decrypt, the CNG key was deleted, the JSON is truncated, or the bundled JWKS lacks a rotated key. Expected: a loud "sign in again" reason at launch, never a crash, a hang or a fail-open start. Tests: Task 2 `unreadable refresh blob reads as signed out with reason`, `missing CNG key reads as signed out`; Task 9 `lease with unknown kid and no cached JWKS needs sign-in, reason named`.

---

## Contract

The platform side is `docs/reference/platform-api.md`. Do not restate it; link it. Phase 2 adds the client half below. Task 5 creates `docs/reference/cvp-licence.md` from this section, and each later task keeps its rows current there.

### P1. Account folder (`CoreVideoAppData.PathOf("account")`, or `COREVIDEO_ACCOUNT_DIR`)

| File | Holds | Written |
|---|---|---|
| `account.json` | `{v:1, origin, issuer, machine_id, org:{id,name}, show:{id,name,slug}\|null, kind, product, key_name, signed_in_by:"device"\|"enrolment", lease, refresh:"dpapi:…", refresh_in_flight:{sent_at, retry_used}\|null}` | atomically (temp + `File.Replace`), under the lock |
| `jwks-cache.json` | the last R1 answer | after each successful renewal |
| `.lock` | an exclusive `FileStream` held by the one process that may refresh | for the app's lifetime |

The private key is a persisted CNG key named `key_name` (`CoreVideoPro-machine-<32 hex>`). It lives in the Microsoft Software Key Storage Provider, user scope, with `ExportPolicy = None`. The bundled JWKS is the embedded resource `CoreVideoPro.Licensing/platform-jwks.json`. When `origin` is not the production origin (dev override), leases are accepted only while the same override is set.

### P2. Core protocol (native core, both shells)

- `handshake` gains `"outputWatermark": "trial"` (absent = off). The reply echoes `"outputWatermark": "trial"|"off"|"unsupported"`. Sticky for the core process.
- `set-output-watermark {"enabled": false}` → `{type:"set-output-watermark", state:"off"}`. `{"enabled": true}` after the handshake → failure `watermark-only-at-launch` (spec 8.2: a watermark appears only at launch).
- Snapshot `compositor.outputWatermark`: `{state:"off"|"on"|"unavailable"|"unsupported", reason?}`. `unavailable` carries the warning `output-watermark-unavailable`.

### P3. Control API (WinUI first; Mac in L4)

- State node `account`: `{signedIn, org, show, product, kind, tier, leaseExpires, renewAfter, lastRenewal:{at, outcome}, runningTier, watermark:"off"|"on"|"unavailable"|"unsupported", enforcement:"enforced"|"dev"}`. It holds no secrets and is listed in `contracts/control.manifest.json`, `control.fixtures.json` and `control.platforms.json`.
- Action `account.renew` (no args) asks for one renewal now and returns at once with `{started:true}` or `{started:false, reason}`.

### P4. Licence decision at launch (Task 9)

`LaunchGate.Decide` returns exactly one of these:
- `Start(tier)`, when the stored lease verifies.
- `RenewThenDecide`, when the lease is invalid or missing but a refresh credential exists; the gate tries for up to 10 s.
- `SignIn(reason)`.

A dev build returns `Start(NotEnforced)` without reading anything. Reasons:
- `no-account`, `lease-expired`, `lease-wrong-machine`, `lease-unknown-key`, `lease-invalid`, `wrong-product`;
- `signed-out`, `revoked`, `org-suspended`;
- `account-unreadable`, `key-missing`.

---

### Task 1: Verifiers and conformance vectors

**Files:**
- Create: `native-shell/CoreVideoPro.Licensing/CoreVideoPro.Licensing.csproj` (`net9.0`, `Nullable` enabled, `InternalsVisibleTo` the tests, `<EmbeddedResource Include="platform-jwks.json" />`)
- Create: `native-shell/CoreVideoPro.Licensing/Jose/Base64Url.cs`, `Jose/Jwk.cs`, `Jose/Jwks.cs`, `Jose/PlatformJws.cs`, `Jose/TokenException.cs`
- Create: `native-shell/CoreVideoPro.Licensing/Leases/LeaseClaims.cs`, `Leases/LeaseLifetimes.cs`, `Leases/LeaseVerifier.cs`
- Create: `native-shell/CoreVideoPro.Licensing/platform-jwks.json` (fetched now: `curl -s https://manage.corevideo.io/.well-known/jwks.json`)
- Create: `native-shell/CoreVideoPro.Licensing.Tests/CoreVideoPro.Licensing.Tests.csproj` (xunit as in `CoreVideoPro.Control.Tests`), `LeaseVectorTests.cs`, `JoseTests.cs`, `LeaseLifetimeParityTests.cs`, `Fixtures/lease-vectors.json`
- Create: `services/platform/scripts/lease-vectors.mjs`, `services/platform/scripts/lib/loadTs.mjs` (the `loadTs` hook moved out of `device-client.mjs`, which then imports it)
- Modify: `native-shell/CoreVideoPro.WinUI.slnx`, `package.json` (`test:native-shell` runs the new tests first)

**Interfaces:**
- Produces (namespace `CoreVideoPro.Licensing`):
  - `static class Base64Url { string Encode(ReadOnlySpan<byte>); byte[]? Decode(string) }` (no padding; non-canonical input → null)
  - `sealed record PublicJwk(string X, string Y)`; `static class JwkThumbprint { string Of(PublicJwk) }` (RFC 7638 over `{"crv":"P-256","kty":"EC","x":…,"y":…}`)
  - `sealed record JwksKey(string Kid, string X, string Y, string? Alg, string? Use)`; `sealed record Jwks(IReadOnlyList<JwksKey> Keys) { static Jwks Parse(string json); static Jwks Bundled(); static Jwks Merge(Jwks bundled, Jwks? cached); }` (`Merge` concatenates and drops exact duplicates; a kid with two different points stays twice, so it verifies as `unknown-kid`, as in TS)
  - `enum TokenErrorReason { Malformed, BadAlg, WrongType, UnknownKid, BadSignature, Expired, IatInFuture, BadIss, BadClaims, WrongMachine }`, `string Wire(this TokenErrorReason)` (`"bad-claims"`…), `sealed class TokenException(TokenErrorReason Reason)`
  - `static class PlatformJws { IReadOnlyDictionary<string, JsonElement> Verify(string jws, Jwks jwks, string typ) }`
  - `sealed record LeaseClaims(string Iss, string Lid, string Org, string Machine, string Product, string Jkt, long Issued, long RenewAfter, long Expires, string Kind, string Tier) { bool Licensed => Tier == "licensed"; }`
  - `static class LeaseLifetimes { const long VenueRenewAfterS = 86_400, VenueTtlS = 2_592_000, CloudRenewAfterS = 3_600, CloudTtlS = 21_600; }`
  - `static class LeaseVerifier { LeaseClaims Verify(string jws, Jwks jwks, string issuer, long nowS, string jkt) }`
- Port rule: `PlatformJws` and `LeaseVerifier` port `services/platform/src/verify/jws.ts` and `lease.ts` line for line. The port keeps:
  - max length 8192, three `[A-Za-z0-9_-]+` segments, and header members exactly `alg`, `typ`, `kid`;
  - a 64-byte `r||s` signature, verified with `ECDsa.VerifyData(…, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation)`;
  - `isText(…, 64)` and the id prefixes;
  - `issued < renew_after <= expires` and `expires − issued <= ttl[kind]`;
  - `expires <= now` → `Expired`, then the `jkt` check;
  - safe-integer seconds.

- [ ] **Step 1: Generator.** `node services/platform/scripts/lease-vectors.mjs --out native-shell/CoreVideoPro.Licensing.Tests/Fixtures/lease-vectors.json` builds a throwaway `SIGNING_KEYS` (two keys, `node:crypto`) and signs each case with `loadSigningKeys(env).sign(payload, typ)`. Raw signing lets it build invalid claims. It then runs the TS `verifyLease` on each case to record the expected outcome. The output is `{jwks, issuer, jkt, nowS, cases:[{name, jws, expect:"ok"|"<reason>", claims?}]}`. Cases:
  - valid venue and cloud leases, `trial` and `licensed`;
  - venue lifetime exactly 2592000 (ok) and 2592001 (`bad-claims`);
  - cloud 21601 (`bad-claims`);
  - `expires == now` (`expired`), `issued` an hour in the future (ok), another `jkt` (`wrong-machine`);
  - `typ: at+jwt` (`wrong-type`), unknown kid, kid listed twice in the JWKS (`unknown-kid`), `alg: ES384` (`bad-alg`);
  - extra header `jku` (`malformed`), padded base64 (`malformed`), a 63-byte signature (`bad-signature`), a flipped payload bit (`bad-signature`);
  - `tier` missing or `"gold"` (`bad-claims`), `product: "edge"` (ok at this layer), `renew_after == issued` (`bad-claims`).
- [ ] **Step 2: Write the failing tests**

```csharp
[Theory, MemberData(nameof(Vectors))] void Vector_matches_platform_verifier(LeaseVector v)  // ok => claims equal; else TokenException.Reason.Wire() == v.Expect
[Fact] void Thumbprint_matches_rfc7638_vector()                                          // RFC 7638 §3.1-style P-256 vector computed by node:crypto in the fixture
[Fact] void Merge_keeps_conflicting_kid_twice_so_it_is_unknown()
[Fact] void Bundled_jwks_parses_and_has_a_key()
[Fact] void Venue_ttl_matches_platform_source()   // reads services/platform/src/verify/lease.ts, regex venue ttlS, == LeaseLifetimes.VenueTtlS (fails until PR #1510 merges)
```

- [ ] **Step 3: Run to verify they fail.** Run `dotnet test native-shell/CoreVideoPro.Licensing.Tests`. Expected: FAIL (types missing).
- [ ] **Step 4: Implement** the files listed.
- [ ] **Step 5: Run.** Run `dotnet test native-shell/CoreVideoPro.Licensing.Tests` and `cd services/platform && npm test`. Expected: PASS (the parity test PASS only once #1510 is on `main`; until then it is the one expected failure and L1 does not merge).
- [ ] **Step 6: Commit** `feat(licence): lease and JWS verifiers ported from the platform, proved by signed vectors`.

### Task 2: Machine key, DPoP proofs, account store

**Files:**
- Create: `native-shell/CoreVideoPro.Licensing/Keys/IMachineKey.cs`, `Keys/CngMachineKeyStore.cs`, `Keys/InMemoryMachineKeyStore.cs` (tests and nothing else; `internal`)
- Create: `native-shell/CoreVideoPro.Licensing/Dpop/PlatformClock.cs`, `Dpop/DpopProofs.cs`
- Create: `native-shell/CoreVideoPro.Licensing/Storage/AccountState.cs`, `Storage/AccountStore.cs`, `Storage/AccountLockedException.cs`
- Create: tests `MachineKeyTests.cs`, `DpopProofTests.cs`, `AccountStoreTests.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/CoreVideoAppData.cs` (`AccountDirVariable = "COREVIDEO_ACCOUNT_DIR"`; `StartupRefusal` also checks it; `AccountDirectory()` = override or `PathOf("account")`)

**Interfaces:**
- Produces:
  - `interface IMachineKey { string Name { get; } PublicJwk PublicJwk { get; } string Thumbprint { get; } byte[] SignEs256(ReadOnlySpan<byte> data); }` (64-byte P1363 signature)
  - `interface IMachineKeyStore { IMachineKey Create(); IMachineKey? Open(string name); void Delete(string name); }`, with `CngMachineKeyStore` as described in P1 (`[SupportedOSPlatform("windows")]`).
  - `sealed class PlatformClock(Func<DateTimeOffset> utcNow) { DateTimeOffset Now { get; } long OffsetS { get; } bool ObserveServerDate(DateTimeOffset serverDate); }`. `ObserveServerDate` sets the offset when it differs from local time by more than 30 s, returns true if it changed, and is used for DPoP `iat` only, never for lease checks.
  - `sealed class DpopProofs(PlatformClock clock) { string Create(IMachineKey key, string method, string htu, string? accessToken); }`
  - `sealed record AccountState(…)` mirroring P1 `account.json`; `sealed record RefreshInFlight(DateTimeOffset SentAt, bool RetryUsed)`.
  - `sealed class AccountStore(string directory, Func<string,string> protect, Func<string,string> unprotect)`, with these members:
    - `IDisposable AcquireLock()`, which throws `AccountLockedException`;
    - `AccountLoad Load()`, where `AccountLoad = { State?: AccountState, Unreadable?: string /*reason*/ }`;
    - `void Save(AccountState)`;
    - `string? ReadRefresh(AccountState)`, which returns null when the blob will not decrypt;
    - `AccountState WithRefresh(AccountState, string? refresh)`;
    - `void Clear()`;
    - `Jwks? LoadJwksCache()` and `void SaveJwksCache(Jwks)`.

- [ ] **Step 1: Write the failing tests**

```csharp
[Fact] void Cng_key_is_not_exportable_and_signs_verifiable_es256()     // Windows only (SkippableFact on others); ExportPolicy None; verify with the public point
[Fact] void Deleted_cng_key_opens_as_null()
[Fact] void Dpop_header_and_claims_exactly()     // header keys {typ,alg,jwk}, jwk keys {kty,crv,x,y}; claims {jti,htm,htu,iat} (+ath with token); jti 22 chars; htu has no query
[Fact] void Dpop_ath_is_sha256_of_token()
[Fact] void Dpop_iat_uses_server_offset_after_ObserveServerDate()      // Date 600 s ahead -> iat = local+600
[Fact] void Second_process_cannot_take_the_account_lock()               // two AccountStore instances, same dir
[Fact] void Refresh_is_stored_dpapi_prefixed_never_plain()             // file text contains "dpapi:" and not the credential
[Fact] void Unreadable_refresh_blob_reads_as_signed_out_with_reason()   // unprotect throws CryptographicException
[Fact] void Truncated_account_json_is_unreadable_not_a_crash()
[Fact] void Save_is_atomic_under_a_failing_replace()                   // fault seam: old file intact
[Fact] void Account_dir_override_blank_or_relative_refuses_startup()   // CoreVideoAppData.StartupRefusal text names COREVIDEO_ACCOUNT_DIR
```

- [ ] **Step 2: Run to verify they fail.** `dotnet test native-shell/CoreVideoPro.Licensing.Tests` and `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter CoreVideoAppData`. Expected: FAIL.
- [ ] **Step 3: Implement.** Protect and unprotect are injected. WinUI passes `DpapiSecretProtector.Protect` and `DpapiSecretProtector.Unprotect` (house rule, `docs/reference/secrets-and-oauth.md`). The file writes use a private `AtomicFile` helper (temp in the same folder, then `File.Replace`, then `File.Move` when the file is new).
- [ ] **Step 4: Run.** The same commands. Expected: PASS.
- [ ] **Step 5: Commit** `feat(licence): non-exportable CNG machine key, DPoP proofs, locked DPAPI account store`.

### Task 3: Platform client and refresh rotation

**Files:**
- Create: `native-shell/CoreVideoPro.Licensing/Platform/PlatformClient.cs`, `Platform/PlatformModels.cs`, `Platform/PlatformException.cs`, `Platform/RefreshRotation.cs`
- Create: tests `PlatformClientTests.cs`, `RefreshRotationTests.cs`, `FakePlatform.cs` (an `HttpMessageHandler` that checks every proof with a C# DPoP verifier written for the tests, issues leases with a test key, and can return `{status, body, date}`, drop the answer after the server acts (lost answer) or hang)

**Interfaces:**
- Consumes: Task 1 (`Jwks`, `LeaseVerifier`), Task 2 (`IMachineKey`, `DpopProofs`, `PlatformClock`, `AccountStore`).
- Produces:
  - `sealed record MachineInfo(string Name, string Os, string? KindHint)`. The name is `Environment.MachineName` (max 80). The OS is `"Windows " + Environment.OSVersion.Version.Build` (max 40).
  - `sealed record DeviceCodeAnswer(string DeviceCode, string UserCode, Uri VerificationUri, Uri VerificationUriComplete, int ExpiresIn, int Interval)`.
  - `abstract record DevicePoll` with the cases `Pending`, `SlowDown`, `Granted(MachineGrant)`, `Denied`, `Expired` and `Failed(PlatformException)`.
  - `sealed record MachineGrant(string MachineId, OrgRef Org, ShowRef? Show, string Kind, string AccessToken, int ExpiresIn, string RefreshToken, string Lease)`.
  - `sealed record LeaseAnswer(string Lease, DateTimeOffset RenewAfter, DateTimeOffset Expires, string Tier, string? Reason)`.
  - `sealed record MachineMe(...)`, the R43 shape.
  - `sealed class PlatformException(int Status, string Code, bool Transport) { bool MeansSignedOut => Code is "invalid_grant" or "machine-revoked" or "org-suspended"; }`
  - `sealed class PlatformClient(HttpMessageHandler handler, Uri origin, PlatformClock clock, DpopProofs dpop, TimeSpan timeout /*15 s*/)`, with these methods:
    - `RequestDeviceCodeAsync(key, product, info, ct)` (R37);
    - `PollDeviceTokenAsync(key, deviceCode, ct)` (R38);
    - `EnrolAsync(key, token, info, ct)` (R39);
    - `RefreshOnceAsync(key, refresh, ct)` (R40, raw);
    - `RenewLeaseAsync(key, access, ct)` (R41);
    - `SignOutAsync(key, access, ct)` (R42);
    - `GetMeAsync(key, access, ct)` (R43);
    - `FetchJwksAsync(ct)` (R1).

    Every DPoP-authenticated call that gets `401 invalid_dpop_proof` with a `Date` header passes it to `clock.ObserveServerDate`. When that returns true, the call is retried once with a new proof. The platform spends nothing on a refused proof (R38, R40), so this retry is not the R40 lost-answer retry. A `Bearer` scheme is never sent.
  - `sealed class RefreshRotation(AccountStore store, PlatformClient client, Func<DateTimeOffset> now)`, with these members:
    - `Task<string> GetAccessTokenAsync(AccountState, IMachineKey, CancellationToken)` returns the cached access token until 60 s before it expires, and refreshes otherwise.
    - `Task RecoverAfterLaunchAsync(AccountState, IMachineKey, CancellationToken)` runs before the first refresh.
    - It throws `SignedOutException(string reason)`.

  The algorithm below is fixed by the platform's reuse rule:

```
GetAccessToken: under one SemaphoreSlim (serialise R40)
  state.refresh_in_flight = {sent_at: now, retry_used: false}; Save          // before the send
  answer = RefreshOnce(refresh)
  success  -> Save(refresh = answer.refresh_token, in_flight = null); return access
  transport loss (timeout, reset, no status) ->
     if now - sent_at <= 110 s and !retry_used: Save(retry_used = true); answer = RefreshOnce(same refresh, new proof)
        success -> as above;  loss again -> drop: Save(refresh = null, in_flight = null); throw SignedOut("refresh-lost")
     else drop as above
  MeansSignedOut -> Save(refresh = null, in_flight = null); throw SignedOut(code)
  other HTTP error (429, 5xx) -> Save(in_flight = null); throw PlatformException  (the server did not rotate; safe to try later)
RecoverAfterLaunch: if in_flight is set: if now - sent_at <= 110 s and !retry_used -> one retry as above; else drop credential (SignedOut "refresh-interrupted"), never present it
Answers are matched to their request object; an answer that arrives after a newer request was sent is ignored (never saved).
```

  110 s, not 120 s, leaves margin for clock and transit.
- [ ] **Step 1: Write the failing tests**

```csharp
[Fact] void Device_flow_pending_slowdown_granted()            // slow_down adds 5 s to the interval; Granted carries the lease verbatim
[Fact] void Device_flow_denied_expired_are_terminal()
[Fact] void Enrol_sends_kind_hint_and_returns_grant()
[Fact] void Dpop_401_with_Date_600s_ahead_one_corrected_retry_nothing_spent()   // FakePlatform counts spends: 0 before, 1 after
[Fact] void Dpop_401_without_Date_is_not_retried()
[Fact] void Lost_answer_retried_once_with_same_credential_within_110s()
[Fact] void Second_retry_is_never_sent()                      // two losses -> SignedOut("refresh-lost"); FakePlatform saw exactly 2 presentations, no reuse
[Fact] void Crash_after_send_retry_within_110s_drop_after()   // RecoverAfterLaunch at +100 s retries; at +115 s drops without presenting
[Fact] void Late_answer_to_an_earlier_request_is_discarded()
[Fact] void Concurrent_GetAccessToken_calls_send_one_refresh()
[Fact] void Invalid_grant_and_403s_mean_signed_out_and_clear_the_credential()
[Fact] void Server_5xx_keeps_the_credential()
[Fact] void Expired_access_token_401_invalid_token_refreshes_then_retries_once()
[Fact] void No_secret_in_exception_messages()                 // ToString() of every thrown exception has no token, credential, code or proof
```

- [ ] **Step 2: Run to verify they fail.** `dotnet test native-shell/CoreVideoPro.Licensing.Tests --filter "PlatformClient|RefreshRotation"`. Expected: FAIL.
- [ ] **Step 3: Implement.** Use one `HttpClient` per `PlatformClient`, with a 15 s per-call `CancellationTokenSource` linked to the caller's token. When `COREVIDEO_PLATFORM_HTTP_PROXY` is set to an absolute `http://127.0.0.1:<port>` or `http://localhost:<port>`, the handler uses it as an explicit `WebProxy` (QA only, Task 12). Any other value is refused loudly and ignored. JSON is parsed strictly: missing fields become `PlatformException(status, "unexpected-answer")`.
- [ ] **Step 4: Run.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(licence): platform client with DPoP, Date-corrected skew and the refresh reuse rules`.

### Task 4: Cloud detection and LicenceService

**Files:**
- Create: `native-shell/CoreVideoPro.Licensing/CloudKindDetector.cs`, `LicenceService.cs`, `LicenceSnapshot.cs`
- Create: tests `CloudKindDetectorTests.cs`, `LicenceServiceTests.cs`

**Interfaces:**
- Consumes: Tasks 1 to 3.
- Produces:
  - `sealed class CloudKindDetector(HttpMessageHandler handler, TimeSpan timeout /*800 ms total*/) { Task<CloudDetection> DetectAsync(CancellationToken) }` with `record CloudDetection(bool Cloud, string? Provider /*"azure"|"aws"|"gcp"*/)`. It runs three probes in parallel, with no proxy:
    - Azure: `GET http://169.254.169.254/metadata/instance/compute?api-version=2021-02-01` with `Metadata: true` → 200 JSON with `vmId`.
    - AWS: `PUT http://169.254.169.254/latest/api/token` with `X-aws-ec2-metadata-token-ttl-seconds: 60` → 200, non-empty.
    - GCP: `GET http://metadata.google.internal/computeMetadata/v1/instance/id` with `Metadata-Flavor: Google` → 200 and the response header `Metadata-Flavor: Google`.

    The first positive wins, and a timeout counts as not cloud. The detector runs at sign-in only. Device sign-in sends `kind_hint = Cloud ? "cloud" : "venue"`. Enrolment sends `"cloud"` when detected and `null` otherwise (the server's default is cloud).
  - `enum LicenceTier { None, Trial, Licensed }`.
  - `sealed record LicenceSnapshot(bool SignedIn, OrgRef? Org, ShowRef? Show, string? Kind, LicenceTier LeaseTier, DateTimeOffset? LeaseExpires, DateTimeOffset? RenewAfter, RenewalOutcome? LastRenewal, string? SignedOutReason, string? TrialReason /*no-free-seats|seats-over-limit*/, bool NonProductionOrigin)`.
  - `sealed class LicenceService : IAsyncDisposable`, with these members:
    - the constructor takes `AccountStore`, `IMachineKeyStore`, `PlatformClient`, `CloudKindDetector`, `Func<DateTimeOffset> now` and `ITimerScheduler`;
    - `LicenceSnapshot Current` and `event Action<LicenceSnapshot> Changed`, raised off the UI thread;
    - `Task<DeviceSignIn> BeginDeviceSignInAsync(CancellationToken)`, where `DeviceSignIn` exposes `UserCode`, `VerificationUri`, `VerificationUriComplete`, `ExpiresAt`, `Task<SignInResult> Completion` and `Cancel()`;
    - `Task<SignInResult> EnrolAsync(string token, CancellationToken)`;
    - `Task<RenewalOutcome> RenewNowAsync(CancellationToken)`;
    - `Task<SignOutResult> SignOutAsync(bool force, CancellationToken)`;
    - `void StartBackground()`.
  - Sign-in creates a new key, runs R37 then R38, polling at `interval`, and saves the account. It refreshes the JWKS cache and deletes the old key and account first.
  - Background loop:
    - A tick every 5 min ± 30 s jitter, scheduled through `ITimerScheduler` (fake in tests).
    - It renews (R40 as needed, R41, then R43 best-effort for names, then R1 into the JWKS cache) when the lease tier is `Trial` (ruling: a granted seat should be noticed within 5 min) or when `now >= RenewAfter`.
    - Failures back off 1, 2, 4, 8, 16, 30 min; success resets the backoff.
    - The loop never throws out. Each renewal stores the new lease whatever its tier; what runs is decided in Task 11.
    - `SignedOutException` sets `SignedIn = false` with its reason and stops the loop. The lease file stays until the next launch decides.
  - `SignOutAsync(force:false)` runs R42. On success it deletes the CNG key and clears the account. On a transport failure it returns `SignOutResult.Unreachable` with the lease expiry, and the UI offers Retry or "Sign out anyway" (`force:true` clears locally; the seat stays taken until the lease ends or an admin releases it).
- [ ] **Step 1: Write the failing tests**

```csharp
[Fact] void Detector_azure_aws_gcp_positive_and_all_timeouts_negative()
[Fact] void Detector_gcp_without_response_flavor_header_is_negative()
[Fact] void Sign_in_device_flow_saves_account_and_jwks_cache()
[Fact] void Trial_renews_every_tick_licensed_only_after_renew_after()
[Fact] void Hanging_platform_renew_returns_within_timeout_and_loop_backs_off()   // handler never completes; RenewNowAsync completes <= 16 s (fake time); next attempt at +1 min, then +2
[Fact] void Expiry_while_running_changes_no_tier()          // clock jumps past Expires: Current.LeaseTier unchanged until a renewal answers; no event says Trial
[Fact] void Signed_out_reason_from_invalid_grant()
[Fact] void Sign_out_unreachable_offers_force_and_force_clears_locally()
[Fact] void Changed_is_raised_off_the_caller_thread()
```

- [ ] **Step 2: Run to verify they fail.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run.** `dotnet test native-shell/CoreVideoPro.Licensing.Tests`. Expected: PASS.
- [ ] **Step 5: Commit** `feat(licence): cloud kind detection and the background licence service`.

### Task 5: Settings → Account, control node, docs

Built by a subagent that loads the **impeccable** skill first. Design review is a fresh impeccable subagent given the page and spec 7.2, 8.6, 9.1.

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Controls/DeviceSignInPanel.xaml(.cs)`. The panel shows the user code large, selectable and copyable. It has an `Open manage.corevideo.io/activate` button that opens `VerificationUriComplete` through `ExternalUriLauncher`, the line `Or open manage.corevideo.io/activate on any device and enter the code.`, the status `Waiting for approval…`, and expired, denied and network states with `Get a new code`. Task 10 reuses it.
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/AccountViewModel.cs`. It owns `LicenceService` events, marshals them through `UiDispatch`, and is gated on a signature, never re-binding unchanged values.
- Create: `native-shell/CoreVideoPro.WinUI/Services/LicenceComposition.cs`. This is the one place that builds `LicenceService` for the app: `AccountStore` at `CoreVideoAppData.AccountDirectory()` with DPAPI delegates, `CngMachineKeyStore`, the production origin, or `COREVIDEO_PLATFORM_URL` when set (any build; `NonProductionOrigin` becomes true and is shown).
- Modify: `Views/ProductionSettingsWindow.xaml(.cs)` (an `Account` menu button and an `AccountPanel`), `ViewModels/ProductionSettingsSections.cs` (key `account`, aliases `licence`, `license`, `sign-in`), `ViewModels/StudioViewModel.cs` (one property `Account`, nothing else), `MainWindow.xaml.cs` (start the service and its background loop after the window is built)
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs`, `Services/StudioControlSurface.cs`, `contracts/control.manifest.json`, `contracts/control.fixtures.json`, `contracts/control.platforms.json` (P3; `account` windows-only until L4)
- Modify: `native-shell/CoreVideoPro.WinUI.Tests/…` (`AccountViewModelTests.cs`, `SupportBundleExportTests`-style `AccountSupportBundleTests.cs`)
- Create: `docs/reference/cvp-licence.md` (Contract P1-P4, how renewal behaves, what each reason means, two Windows users = two machines, uninstall leaves the seat taken until signed out or released)
- Modify: `CLAUDE.md` (one row in the reference table), `docs/reference/production-endpoints.md` (the platform row: "live; the shell bakes `https://manage.corevideo.io` (`LicenceComposition`); override `COREVIDEO_PLATFORM_URL`"), `docs/reference/secrets-and-oauth.md` (machine key and refresh credential), `docs/reference/platform-api.md` (Status line: live; link to `cvp-licence.md` for the client)

**Interfaces:**
- Consumes: Task 4 `LicenceService`, `LicenceSnapshot`.
- Produces:
  - `AccountViewModel` bindables: `SignedIn`, `OrgName`, `ShowName`, `ProductLine` ("CoreVideo Pro"), `TierLine` ("Licensed" / "Trial: no free Pro seats in <org>" / "Trial: seats over limit"), `LeaseLine` ("Licence valid until <local date, time>; renews automatically"), `KindLine` ("Venue" / "Cloud"), `LastRenewalLine`, `SignedOutReasonLine`, `NonProductionLine`.
  - Commands: `SignInCommand` (opens `DeviceSignInPanel` in a `ContentDialog`), `CheckNowCommand` (`RenewNowAsync`), `SignOutCommand` (a confirm that focuses Cancel, with the copy `Sign out frees this PC's seat. CoreVideo keeps running until you close it. The next launch asks you to sign in.`), `ManageCommand` (opens `https://manage.corevideo.io/org`).
  - In L1 this page never mentions watermarks. Nothing enforces anything yet (honest reporting).

- [ ] **Step 1: Write the failing tests**

```csharp
[Fact] void Account_section_key_and_aliases_normalise()
[Fact] void View_model_lines_for_licensed_trial_signed_out()
[Fact] void Changed_from_a_worker_thread_updates_on_the_ui_dispatcher_only()
[Fact] void Control_state_account_node_has_no_secret_fields()       // serialise node; assert key set == P3, no value matches a token/credential pattern
[Fact] void Support_bundle_never_contains_account_folder_or_credentials()
[Fact] void Account_renew_action_returns_started()
```

Also extend `contracts/control-manifest.test.mjs` fixtures for `account` and `account.renew`.

- [ ] **Step 2: Run to verify they fail.** `npm run test:native-shell` and `node --test contracts/control-manifest.test.mjs`. Expected: FAIL.
- [ ] **Step 3: Build the page** with impeccable, in the existing Settings visual language (`OperatorSectionTitle`, `OperatorReadoutBorder`). Keyboard and screen reader names are set on every control. Run the a11y scan the owner requires (Accessibility Insights FastPass, or UIA enumeration through `scripts/test-studio-layout.ps1`'s probe pattern).
- [ ] **Step 4: Run** the tests, then `npm run app`, sign in against production from Settings → Account (the owner approves at `/activate`), check now, and sign out. Expected: tests PASS. The page shows the founding org and a lease date 30 days out. Sign out frees the seat (visible in `/org` Machines).
- [ ] **Step 5: Commit** `feat(licence): Settings > Account, account control node, licence docs`.

### Task 6: Portable watermark image, core protocol, stub

**Files:**
- Use: `native/resources/watermark/trial-watermark.png`, the **owner-approved** mark (option B, the dark capsule, approved 2026-12-20; mockup canvas https://claude.ai/artifact/J4yhWtHdxoaZnwSVvh9A6D). It is already in the repo, landed with this plan, together with its source `docs/design-reference/trial-watermark/source.html` (rendered at 2x by headless Chrome with a transparent background, then cropped to the capsule plus 8 px for its shadow) and `frame-1080p.png` (the full 1920x1080 frame with the mark at its designed spot). There is no placeholder.
- Create: `scripts/generate-trial-watermark.mjs`, which uses Node `zlib`, has no dependencies, and accepts only 8-bit RGBA PNGs, non-interlaced, at most 1024×512, with at least one alpha < 255. It writes `native/src/compositor/TrialWatermarkImage.generated.h` with `kTrialWatermarkWidth`, `kTrialWatermarkHeight`, premultiplied BGRA bytes, and `kTrialWatermarkSha256` of the PNG.
- Create: `scripts/tests/trial-watermark.test.mjs` (regenerate, diff against the checked-in header, check the PNG rules)
- Create: `native/src/compositor/OutputWatermark.h`, `native/tests/OutputWatermarkTest.cpp`
- Modify: `native/src/modules/Interfaces.h`:
  - `ICompositor`: `virtual bool supportsOutputWatermark() const { return false; }`, `virtual void setOutputWatermark(std::shared_ptr<const WatermarkImage>) {}`, `virtual OutputWatermarkState outputWatermarkState() const`.
  - `IEncoder`: `virtual void setIsoWatermark(std::shared_ptr<const WatermarkImage>) {}`.
- Modify: `native/src/core/MediaCore.h/.cpp` (`setOutputWatermarkAtLaunch(bool)`, `clearOutputWatermark()`, snapshot fact), `native/src/rpc/JsonRpcServer.cpp` (P2), `native/CMakeLists.txt` (test file), `native/tests/JsonRpcServerTest.cpp`

**Interfaces:**
- Produces, in `compositor/OutputWatermark.h` (namespace `corevideo::compositor`):
  - `struct WatermarkImage { int width; int height; std::vector<uint8_t> bgraPremultiplied; }`; `std::shared_ptr<const WatermarkImage> trialWatermarkImage()` (built once from the generated header)
  - `inline constexpr double kWatermarkHeightFraction = 0.065, kWatermarkMarginFraction = 0.03;` `struct WatermarkRect { int x, y, width, height; }`; `WatermarkRect watermarkPlacement(int outW, int outH, int imgW, int imgH)` (bottom-right, even-aligned, clamped inside the frame, empty when the output is smaller than 64×64)
  - `void blendBgraPremultiplied(const WatermarkImage&, WatermarkRect, uint8_t* bgra, int stride)` (CPU reference)
  - `void blendI420(const WatermarkImage&, WatermarkRect, uint8_t* y, int yStride, uint8_t* u, int uStride, uint8_t* v, int vStride)`. It scales the image into the rect bilinearly, converts the premultiplied colour to BT.709 limited through `modules/Bt709Limited.h`, blends luma per pixel and chroma per 2×2 with the mean alpha, and rounds half up.
  - `enum class OutputWatermarkState { Off, On, Unavailable, Unsupported }`
- Core semantics (P2): `MediaCore::setOutputWatermarkAtLaunch(true)` hands `trialWatermarkImage()` to the compositor and the encoder. When the compositor does not support it, the state is `Unsupported`. `clearOutputWatermark()` hands `nullptr` to both, and nothing can set it again in that process.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(OutputWatermark, PlacementAt1080pIsBottomRightEven)        // 1920x1080, img 400x100 -> h 70, w 280, margin 32, x/y even, inside
TEST(OutputWatermark, PlacementScalesAt720pAnd2160p)
TEST(OutputWatermark, PlacementEmptyBelow64)
TEST(OutputWatermark, BlendI420MatchesBgraReferenceThroughBt709)  // blend BGRA ref, convert to I420 with Bt709Limited, compare to blendI420 within 1 code value
TEST(OutputWatermark, BlendLeavesPixelsOutsideRectUntouched)
TEST(OutputWatermark, GeneratedHeaderHashMatchesPng)
TEST(JsonRpcServer, HandshakeOutputWatermarkTrialEchoesState)    // stub core: echo "unsupported"
TEST(JsonRpcServer, SetOutputWatermarkEnabledTrueIsRefused)      // failure code watermark-only-at-launch
TEST(JsonRpcServer, SetOutputWatermarkFalseTurnsOffForGood)      // later handshake on same process cannot re-enable
```

Also add `node --test scripts/tests/trial-watermark.test.mjs`.

- [ ] **Step 2: Run to verify they fail.** `npm run test:native-media-core` (stub gate) and `node --test scripts/tests/trial-watermark.test.mjs`. Expected: FAIL.
- [ ] **Step 3: Implement.** `node scripts/generate-trial-watermark.mjs` checks the approved PNG against the rules and writes the header.
- [ ] **Step 4: Run.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(core): output watermark image, placement, CPU blends and the launch-only protocol`.

### Task 7: D3D11 output-watermark stage and program-buffer split

Read `docs/reference/shared-texture-export-cost.md`, `delivery-trace.md`, `output-colour.md` and `trustworthy-gates.md` first.

**Files:**
- Create: `native/src/modules/D3DOutputWatermark.h` and `native/tests/D3D11OutputWatermarkTest.cpp` (WARP, guarded like `D3D11BackdropBlurTest.cpp`)
- Modify: `native/src/modules/D3D11CompositorAdapter.cpp` (`renderImmediate`, ~lines 534-740: one `outputSource` decided after the composite and the graphics-key pass; `exportVcamSharedTexture`, `exportEncoderSharedTexture` and `buffer->submit` read it; `readProgramPixelSignature`, `readProgramFramePreview`, `exportSharedTexture` and the display branch keep `renderTarget_`)
- Modify: `native/src/modules/D3DProgramBuffer.h` (`submit(producer, displayTexture, outputTexture, frame, nv12, …)`)
  - When `outputTexture == displayTexture`, the slot behaves exactly as today: one copy, one texture.
  - Otherwise the slot also holds an `outputTexture` copy, allocated lazily on the first trial frame, and `submitNv12` reads it.
  - The display and multiview branches always read the display copy.
- Modify: `native/CMakeLists.txt`, `docs/reference/output-watermark.md` (new topic), `CLAUDE.md` (row)

**Interfaces:**
- Consumes: Task 6 `WatermarkImage`, `watermarkPlacement`, `OutputWatermarkState`.
- Produces:
  - `class D3DOutputWatermark { bool prepare(ID3D11Device*, const WatermarkImage&, std::string& error); ID3D11Texture2D* apply(ID3D11DeviceContext*, ID3D11Texture2D* program, int width, int height); void release(); }`. `apply` does a `CopyResource` into its own target of the same format and size, then draws one quad with the premultiplied blend state (`ONE`, `INV_SRC_ALPHA`) and a linear sampler. It returns `nullptr` on any failure.
  - D3D11 `ICompositor` overrides: `supportsOutputWatermark() → true`, `setOutputWatermark(img)` (stored atomically; the render thread adopts it at the start of the next `renderImmediate`), `outputWatermarkState()`.
  - The NDI graphics key: the key pass also draws the watermark onto the key target in straight alpha (owner, 2026-12-20: yes, every output).
  - The stage fails open (Global Constraints): `outputSource = renderTarget_`, `frame.warnings += "output-watermark-unavailable"`, state `Unavailable`, and one log line per transition.

- [ ] **Step 1: Capture the goldens on unmodified code.** Write `D3D11OutputWatermark.LicensedOutputsMatchPreStageGolden` first. It runs a fixed plan (bars, a still and a lower third, at 1920×1080, buffered and unbuffered) through WARP and records SHA-256 hashes of the vcam NV12, a CPU readback of the encoder shared texture, and the program-buffer slot NV12. Run it on the tree **before** any Task 7 change and paste the hashes into the test as constants.
- [ ] **Step 2: Write the remaining failing tests**

```cpp
TEST(D3D11OutputWatermark, LicensedOutputsMatchPreStageGolden)          // from step 1; must still pass after step 4
TEST(D3D11OutputWatermark, LicensedTakesNoExtraCopyOrAllocation)        // test seam counters: watermark copies 0, slot output textures 0
TEST(D3D11OutputWatermark, TrialMarksVcamEncoderAndSlotNv12)            // watermark rect pixels match blendBgraPremultiplied+Bt709 reference within 1
TEST(D3D11OutputWatermark, TrialLeavesDisplayTextureAndSignatureClean)  // exportSharedTexture readback, multiview, programPixelSignature == licensed values
TEST(D3D11OutputWatermark, ClearRemovesMarkOnNextFrame)
TEST(D3D11OutputWatermark, PlacementAt1280x720And3840x2160)
TEST(D3D11OutputWatermark, PrepareFailureFailsOpenWithWarning)          // fault seam: apply returns nullptr -> clean outputs, warning, state Unavailable
TEST(D3D11OutputWatermark, GraphicsKeyCarriesMarkOnTrial)               // owner question 2 default
```

- [ ] **Step 3: Run to verify they fail.** `cmake --build native/build-dev --config Release --target corevideo-native-tests`, then `native/build-dev/corevideo-native-tests.exe --gtest_filter=D3D11OutputWatermark*`. Check the binary's size and `--config` first (`CLAUDE.md`). Expected: FAIL, except the golden.
- [ ] **Step 4: Implement.**
- [ ] **Step 5: Run** the filter, the whole `D3D11*` suite and the stub gate. Expected: PASS. Then run the existing render-cost evidence (`[d3d-program]` timing lines) with the watermark off, then on, over 2 minutes of the bars workload on the owner's GPU. Record both in `docs/reference/output-watermark.md`. Expected: off equals `main` within noise. On adds one copy and one quad.
- [ ] **Step 6: Commit** `feat(core): D3D11 output watermark stage on a copy of Program feeding every output tap`.

### Task 8: ISO stage and shell supervisor plumbing

**Files:**
- Modify: `native/src/modules/MediaFoundationEncoderAdapter.cpp`. `writeIsoVideo` (~line 1433) calls `blendI420` on each ISO frame at the writer's destination size, after conform and before the encoder, when the ISO watermark is set. The image pointer is read once per frame through an atomic `shared_ptr`. Also `setIsoWatermark`.
- Modify: `native/src/modules/StubRecordingEncoder.cpp` (the same, so the stub gate covers the I420 path)
- Create: `native/tests/IsoOutputWatermarkTest.cpp`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MediaCoreSupervisor.cs`:
  - `MediaCoreSupervisorOptions.OutputWatermark` (bool, default false);
  - `HandshakeAsync` adds `["outputWatermark"] = "trial"` while the option is set and not cleared;
  - `Task ClearOutputWatermarkAsync(CancellationToken)` sends `set-output-watermark {enabled:false}` when running and sets `_outputWatermarkCleared` so every later respawn's handshake omits it.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MediaCoreBridgeService.cs` (pass-through), `native-shell/CoreVideoPro.WinUI/Services/EngineHostBootstrap.cs` (`CreateBridge(bool interactive, bool outputWatermark)`), the snapshot model (`compositor.outputWatermark` parsed to `OutputWatermarkFact`)
- Create: `native-shell/CoreVideoPro.MediaCore.Tests/OutputWatermarkHandshakeTests.cs`
- Modify: `docs/reference/output-watermark.md` (ISO, the protocol, respawn), `docs/reference/iso-recording.md` (one line and a link)

**Interfaces:**
- Consumes: Task 6 (P2, `blendI420`), Task 7.
- Produces: `MediaCoreSupervisorOptions.OutputWatermark`, `MediaCoreBridgeService.ClearOutputWatermarkAsync(CancellationToken)`, `NativeMediaCoreSnapshot.OutputWatermark` (`OutputWatermarkFact { string State; string? Reason; }`).

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(IsoOutputWatermark, EachIsoFeedMarkedAtItsOwnSize)     // two ISO feeds 1920x1080 and 1280x720 through the stub encoder: rect pixels match blendI420
TEST(IsoOutputWatermark, OffLeavesIsoBytesIdentical)        // hash with no watermark == hash before this task (golden captured first, as Task 7 step 1)
TEST(IsoOutputWatermark, ClearTakesEffectOnNextIsoFrame)
```

```csharp
[Fact] void Handshake_carries_trial_only_when_option_set()
[Fact] void Clear_sends_set_output_watermark_false_once()
[Fact] void Respawn_after_clear_handshakes_without_watermark()   // supervisor fake core process: crash -> respawn -> handshake JSON has no outputWatermark
[Fact] void Respawn_before_clear_handshakes_with_trial()
[Fact] void Snapshot_output_watermark_fact_parses_all_states()
```

- [ ] **Step 2: Run to verify they fail.** `npm run test:native-media-core` and `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter OutputWatermark`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the above, `npm run test:native-shell` and the real-core D3D11 suite (`--config Release`). Expected: PASS.
- [ ] **Step 5: Commit** `feat(core,shell): ISO output watermark per feed; launch-only watermark plumbing through the supervisor`.

### Task 9: Build policy and launch-gate decision

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj` (`<DefineConstants Condition="'$(CoreVideoDevBuild)' == 'true'">$(DefineConstants);COREVIDEO_DEV_BUILD</DefineConstants>`; an assembly attribute `[assembly: AssemblyMetadata("CoreVideoLicence", "enforced"|"dev")]` from the same condition)
- Modify: `scripts/launch-native.ps1` (`dotnet publish … -p:CoreVideoDevBuild=true`). It is the only script that sets the property.
- Create: `native-shell/CoreVideoPro.WinUI/Services/BuildLicencePolicy.cs` (`static bool Enforced` from `#if COREVIDEO_DEV_BUILD`), `native-shell/CoreVideoPro.Licensing/LaunchGate.cs`, `native-shell/CoreVideoPro.Licensing/LaunchLicence.cs`
- Create: `native-shell/CoreVideoPro.WinUI/Services/LicencePolicyProbe.cs` (`--verify-licence-policy <report.json>` writes `{enforcement, version, commit}` and exits 0; registered in `Program.cs` beside the other probes, with no window, no app data and no account access)
- Create: `scripts/tests/licence-build-flag.test.mjs`. It fails if `CoreVideoDevBuild` appears in any file under `scripts/`, `.github/workflows/` or `native-shell/` other than `scripts/launch-native.ps1` and the csproj condition. It also fails if `package-native.ps1`, `package-alpha.ps1` or `beta-candidate.yml` lack the probe step.
- Modify: `scripts/package-native.ps1`, `scripts/package-alpha.ps1`, `.github/workflows/beta-candidate.yml`: run the published exe with `--verify-licence-policy`, and fail unless `enforcement == "enforced"`. Also run `node scripts/check-platform-jwks.mjs`.
- Create: `scripts/check-platform-jwks.mjs`. It fails unless `https://manage.corevideo.io/healthz` answers 200 and every kid in the live JWKS is in the bundled `platform-jwks.json` (spec 10: no build ships a host until it answers; a rotated key must be bundled).
- Create: tests `LaunchGateTests.cs` (Licensing), `ProbeGateBypassTests.cs` (WinUI)
- Modify: `docs/reference/cvp-licence.md` (P4, build policy), `docs/reference/beta-release-runbook.md` (the probe and JWKS check)

**Interfaces:**
- Consumes: Tasks 1, 2 (`AccountStore`, `IMachineKeyStore`, `LeaseVerifier`, `Jwks`).
- Produces:
  - `enum LaunchTier { NotEnforced, Licensed, Trial }`. `sealed record LaunchLicence(LaunchTier Tier, LeaseClaims? Lease) { bool OutputWatermark => Tier == LaunchTier.Trial; static LaunchLicence NotEnforced { get; } }`
  - `abstract record LaunchDecision` with the cases `Start(LaunchLicence)`, `RenewThenDecide` and `SignIn(string Reason)`. `static class LaunchGate { LaunchDecision Decide(bool enforced, AccountLoad load, IMachineKeyStore keys, Jwks bundled, Jwks? cached, string issuer, long nowS) }` (reasons as P4: product must be `pro`, lease `machine`/`org` must match the account, the key must open)
  - `LaunchLicence` is decided once per process and is immutable.

- [ ] **Step 1: Write the failing tests**

```csharp
[Fact] void Dev_build_starts_not_enforced_without_reading_the_account()     // AccountLoad thunk asserts not called
[Fact] void Valid_licensed_lease_starts_licensed()
[Fact] void Valid_trial_lease_starts_trial_with_output_watermark()
[Fact] void Clock_shifted_30d_minus_1s_starts_30d_plus_1s_needs_sign_in()  // venue lease issued at T; nowS = T+2591999 -> Start; T+2592001 -> RenewThenDecide (credential present) / SignIn("lease-expired") (none)
[Fact] void Lease_with_unknown_kid_and_no_cached_jwks_needs_sign_in_reason_named()
[Fact] void Lease_for_edge_or_another_machine_is_refused()
[Fact] void Missing_cng_key_reads_key_missing()
[Fact] void Unreadable_account_reads_account_unreadable()
[Fact] void Every_verify_probe_bypasses_the_gate_and_never_opens_the_account()  // WinUI: enumerate the --verify-* switches in Program.cs; each constructs StudioViewModel with LaunchLicence.NotEnforced
```

Also add `node --test scripts/tests/licence-build-flag.test.mjs`.

- [ ] **Step 2: Run to verify they fail.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the tests, then `pwsh scripts/package-native.ps1`, and check that the probe prints `enforced`. Then `npm run app`, and check that `launch.log` says `licence: dev build, not enforced`. Expected: PASS, `enforced`, `dev`.
- [ ] **Step 5: Commit** `feat(licence): release builds enforce, dev builds skip; launch decision and packaging guards`.

**Review notes (L1 landing, ruling C1).** In an enforced build, `NonProductionOrigin` (the configured origin is not
`https://manage.corevideo.io`) means `None` at launch whatever the lease says: `Decide` must return no `Start(Licensed)` or
`Start(Trial)` for it, with a test. The cached JWKS comes from `AccountStore.LoadJwksCache(origin)` (bound to its origin), and the
gate reads the persisted `signed_out_reason`, `LeaseProblem` and lease tier as `docs/reference/cvp-licence.md` P4 lists them.
`RenewThenDecide` goes through the service's one `RefreshRotation`, which settles an interrupted R40 first.

### Task 10: Sign-in window, App wiring, enrolment at launch

Built with impeccable (UI). Attack review covers the gate wiring.

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Views/SignInWindow.xaml(.cs)` and `ViewModels/SignInViewModel.cs`. The window uses `Sign in to CoreVideo` as its title. It shows the reason line (for example `Your licence ended on <date>. Sign in to continue.`), `DeviceSignInPanel`, `Checking your licence…` during `RenewThenDecide`, and the result:
  - licensed: it closes and the app starts;
  - trial: `No free Pro seats in <org>. CoreVideo Pro will run as a trial with watermarked outputs. An admin can free a seat at manage.corevideo.io/org.` with `Start trial`;
  - error: the error and `Quit`.
- Modify: `native-shell/CoreVideoPro.WinUI/App.xaml.cs`, `OnLaunched` interactive branch. After `TryRedirectToPrimaryAsync`, it takes the account lock and decides. `Start` builds `new MainWindow(licence)`. `RenewThenDecide` and `SignIn` show `SignInWindow`, and its result builds `MainWindow`. Quit exits. No `MainWindow`, `StudioViewModel`, bridge or control server exists before the decision. `HandleActivationOnUiThread` logs and ignores activations while only `SignInWindow` is up.
- Modify: `MainWindow.xaml.cs` (`MainWindow(LaunchLicence licence)`), `ViewModels/StudioViewModel.cs` (constructor parameter carried into `StudioStartupBootstrap.Create(…, licence)`), `Services/StudioStartupBootstrap.cs` (`Licence` property; `EngineHostBootstrap.CreateBridge(interactive, licence.OutputWatermark)`)
- Modify: `Services/LicenceComposition.cs`. At launch, when the decision is not `Start` and `COREVIDEO_ENROLMENT_TOKEN` is set, it runs `EnrolAsync` without UI first. A failure shows `SignInWindow` with the reason. The token is read once, never logged or stored, and removed from the process environment after use.
- Modify: `Services/OutputShutdownCoordinator.cs` (after outputs finish on a clean close, an enrolment machine (`signed_in_by == "enrolment"`) runs `SignOutAsync(force:false)` within `ShutdownBudget`, 5 s at most, and a failure is logged only)
- Create: tests `AppLaunchGateTests.cs` (WinUI, with a seam `IAppLaunchHost` so the decision path runs without XAML) and `EnrolmentAtLaunchTests.cs`

**Interfaces:**
- Consumes: Task 9 `LaunchGate`, `LaunchLicence`; Task 4 `LicenceService`; Task 5 `DeviceSignInPanel`; Task 8 `CreateBridge(…, outputWatermark)`.
- Produces: `interface IAppLaunchHost { Task<LaunchLicence?> ResolveAsync(CancellationToken) }`, where null means quit. Its production implementation is `AppLaunchHost`, which owns the lock for the process lifetime.

- [ ] **Step 1: Write the failing tests**

```csharp
[Fact] void No_valid_lease_creates_no_main_window_and_no_bridge()   // fake host records construction order; engine start count 0
[Fact] void Renew_then_decide_starts_licensed_when_renewal_succeeds_within_10s()
[Fact] void Renew_then_decide_times_out_to_sign_in()
[Fact] void Trial_result_requires_start_trial_click()
[Fact] void Enrolment_token_signs_in_unattended_and_is_not_logged()  // launch.log text and environment checked after
[Fact] void Enrolment_machine_signs_out_on_clean_close_within_budget()
[Fact] void Second_instance_redirects_before_taking_the_account_lock()
```

- [ ] **Step 2: Run to verify they fail.** Expected: FAIL.
- [ ] **Step 3: Implement** with impeccable for `SignInWindow`. Run the a11y scan.
- [ ] **Step 4: Run** `npm run test:native-shell`. Then publish without the dev flag (`dotnet publish … -c Release -r win-x64 --self-contained false`), launch it with `COREVIDEO_APP_DATA_DIR` set to an empty temp folder, and check that the sign-in window appears, `corevideo-native` is not running (`Get-Process`), and approving at `/activate` opens Studio. Expected: PASS. No core process before approval.
- [ ] **Step 5: Commit** `feat(licence): launch gate, sign-in window, unattended enrolment, enrolment sign-out at close`.

### Task 11: Trial wiring: live removal and info bars

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/RunningLicence.cs`
- Modify: `Views/StudioWorkspace.xaml`, in the Grid.Row 4 `StackPanel` beside `PanelistTallyWarningBar`:
  - `TrialWatermarkBar` (Informational, not closable, title empty, message as Global Constraints, `HyperlinkButton` `Add a seat` → `/org`);
  - `LicenceWarningBar` (Warning, not closable, title `Licence`, message `Sign in again before your next launch.` plus the reason sentence).
- Modify: `ViewModels/AccountViewModel.cs` (`TrialBarVisible`, `LicenceWarningVisible`, `LicenceWarningText`; Settings → Account gains `This PC: Trial. Outputs are watermarked.` or `This PC: Licensed.` from the running tier, never from the stored lease alone)
- Modify: `Services/StudioControlSurface.cs` (the `account` node fills `runningTier`, `watermark` from the snapshot fact, `enforcement`)
- Create: tests `RunningLicenceTests.cs`, `TrialBarsTests.cs`
- Modify: `docs/reference/cvp-licence.md`, `docs/reference/honest-reporting.md` (one line: the watermark state shown is the core's fact, not the shell's intent)

**Interfaces:**
- Consumes: Task 9 `LaunchLicence`; Task 4 `LicenceService.Changed`; Task 8 `ClearOutputWatermarkAsync`, `OutputWatermarkFact`.
- Produces: `sealed class RunningLicence(LaunchLicence launch, LicenceService service, Func<CancellationToken, Task> clearWatermark) { LaunchTier Tier { get; } event Action TierImproved; string? Warning { get; } }`, with these rules:
  - Trial → Licensed when a renewal returns `licensed`. It calls `clearWatermark` once (fire and forget on the thread pool; a failure is logged and retried on the next snapshot that still says `on`).
  - Licensed never → Trial while running. A trial or expired lease, `SignedOut` or a revocation only sets `Warning` with the reason sentence:
    - `seats-over-limit`: `Your organisation has more machines than seats. This PC will start as a trial next time.`
    - `no-free-seats`: the same sentence.
    - `revoked`, `invalid_grant`: `This PC was signed out at manage.corevideo.io.`
    - `org-suspended`: `Your organisation is suspended.`
    - `refresh-lost`, `refresh-interrupted`: `CoreVideo could not confirm this PC's sign-in.`
    - `lease-expired`: `Your licence ended on <date>.`
  - `NotEnforced` (dev) never shows either bar and never clears anything.
  - A mismatch between intent and fact is logged loudly and named on the Account page: trial with the fact `off` or `unsupported`, or licensed with the fact `on`.

- [ ] **Step 1: Write the failing tests**

```csharp
[Fact] void Trial_to_licensed_clears_watermark_once_and_hides_trial_bar()
[Fact] void Licensed_never_returns_to_trial_while_running()          // renewal answers trial/seats-over-limit -> tier Licensed, warning text set, clear not called
[Fact] void Signed_out_while_running_keeps_tier_and_warns()
[Fact] void Dev_build_shows_no_bar_and_never_clears()
[Fact] void Fact_on_while_licensed_is_reported_as_mismatch()
[Fact] void Bars_update_only_on_ui_thread_and_only_on_change()         // 0xc000027b rules
```

- [ ] **Step 2: Run to verify they fail.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `npm run test:native-shell`. Then run the Task 10 step 4 release build signed in to a test org with no seats. It starts on trial: the bar shows, and the vcam (OBS or the camera receiver `scripts/qa/camera-pixel-receiver.mjs`) shows the trial mark while the Studio Program monitor is clean. Grant a seat with R49 (owner) and click `Check now`. The mark leaves the camera within one renewal, and the bar hides. Expected: as described.
- [ ] **Step 5: Commit** `feat(licence): trial info bar, licence warnings, live watermark removal on a licensed lease`.

### Task 12: Drill and QA tooling

**Files:**
- Modify: `scripts/qa/outputs-drill.ps1`, `scripts/qa/outputs-drill-lib.ps1`:
  - `-SignInCoreVideo` mirrors `-SignInZoom`. It opens the isolated app once, the owner approves the drill machine at `/activate`, and the app closes.
  - `-AccountFolder` (default `%LOCALAPPDATA%\CoreVideoPro-drill-account`, outside any evidence folder) sets `COREVIDEO_ACCOUNT_DIR`.
  - The drill refuses an account folder equal to or inside the owner's `%LOCALAPPDATA%\CoreVideoPro`.
  - A run without a usable drill account fails with the one-time step named.
  - `-PlatformOutage none|hang|reset|503` (default `none`) starts the outage proxy and sets `COREVIDEO_PLATFORM_HTTP_PROXY`. At minute 2 the proxy switches to the mode, and from then on the drill invokes `account.renew` every 60 s. Every renewal outcome is recorded in the evidence.
- Create: `scripts/qa/platform-outage-proxy.mjs`. This is an HTTP CONNECT proxy with no dependencies. It tunnels only to `manage.corevideo.io:443`, and TLS stays end to end, so the proxy never sees a token. Modes: `pass`, `hang` (accepts and never forwards), `reset` (destroys the socket) and `503` (answers CONNECT with 503). The mode is switched by `POST http://127.0.0.1:<port>/__mode`.
- Create: `scripts/qa/watermark-verdict.py`. Given a recording, ISO file, NDI capture or camera-receiver frames, it decodes frames with ffmpeg, crops the placement rect from `OutputWatermark.h`'s fractions, and compares against the expected blend of the PNG (`--png`). It reports `marked`, `clean` or `inconclusive` per frame, with counts, and exits non-zero unless every frame matches `--expect marked|clean`.
- Create: `scripts/tests/platform-outage-proxy.test.mjs`, `scripts/qa/test_watermark_verdict.py`
- Modify: `docs/qa/outputs-drill.md` ("Owner data": the drill's CoreVideo account, `-SignInCoreVideo`, `-PlatformOutage`), `docs/reference/cvp-licence.md` (QA tools)

**Interfaces:**
- Consumes: P3 (`account` node, `account.renew`), Task 2 (`COREVIDEO_ACCOUNT_DIR`), Task 3 (`COREVIDEO_PLATFORM_HTTP_PROXY`), Task 6 (placement constants, the PNG).
- Produces: the drill switches above; `platform-outage-proxy.mjs --port <n> --mode <m>`; `watermark-verdict.py --png <path> --expect marked|clean <files…>`.

- [ ] **Step 1: Write the failing tests**

```js
test('proxy tunnels only manage.corevideo.io:443', ...)      // CONNECT example.com:443 -> 403
test('hang mode accepts and never forwards; reset destroys; 503 answers 503', ...)
test('drill refuses the owner account folder', ...)          // PowerShell lib function via pwsh -Command in node test
```

```python
def test_marked_and_clean_frames_classified(): ...          # synthetic frames blended with blendI420-equivalent numpy code
def test_inconclusive_when_rect_is_black(): ...
```

- [ ] **Step 2: Run to verify they fail.** `node --test scripts/tests/platform-outage-proxy.test.mjs` and `python -m pytest scripts/qa/test_watermark_verdict.py`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the tests, then a short local drill (`-Minutes 3 -PlatformOutage hang`) on the Task 10 release build signed in with `-SignInCoreVideo`. Expected: PASS, and the evidence shows renewal timeouts with every output verdict passing.
- [ ] **Step 5: Commit** `feat(qa): drill CoreVideo account, platform outage proxy, watermark verdict`.

### Task 13: Watermark placement check on real show frames (native only, owner's eye)

The artwork is designed separately (impeccable, spec 8.6 "Look": small, corner-placed, fixed opacity, legible but not show-destroying).

- [ ] **Step 1:** The owner approved the design (option B) on 2026-12-20, and the PNG is in the repo since this plan landed. Check it again with `node scripts/generate-trial-watermark.mjs --check native/resources/watermark/trial-watermark.png`.
- [ ] **Step 2:** Show the owner a 1080p and a 720p still of a real show frame with the mark at the planned placement (`watermark-verdict.py --render-sample`). If the designer specifies other fractions, change `kWatermarkHeightFraction` and `kWatermarkMarginFraction` and the matching Task 6 and Task 7 placement tests in the same commit.
- [ ] **Step 3:** Only if Step 2 changes the fractions or the owner asks for a revised PNG: replace `native/resources/watermark/trial-watermark.png` (re-rendered from `source.html`) and regenerate the header (`node scripts/generate-trial-watermark.mjs`). Run `node --test scripts/tests/trial-watermark.test.mjs`, the `OutputWatermark*` and `D3D11OutputWatermark*` tests (`--config Release`) and `npm run test:native-media-core`. Expected: PASS. The golden test is unaffected, because licensed runs never read the image.
- [ ] **Step 4:** If anything changed, commit `feat(core): trial watermark placement (owner, <date>)` with the PNG's SHA-256 in the message. The L3 PR must not merge until the owner has seen the Step 2 stills.

### Task 14: Landing review (once per landing)

- [ ] **Step 1:** Confirm Fable is still the most capable model. Dispatch one fresh reviewer (`model: "fable"`). Give it the spec sections the landing's tasks name, the owner rulings above, this plan's Global Constraints, Contract and Review Focus, and `git diff origin/main...HEAD`. Use the attack brief from Execution. For L2 and L4, add: *show a frame path from the compositor to an output that skips the stage on a trial, or any byte a licensed output gets that differs from `main`.*
- [ ] **Step 2:** Fix every Critical and Important finding test-first in the task it belongs to, or answer it in the PR with a reason. Re-run that landing's test commands.
- [ ] **Step 3:** Open the PR (base `main`). The body lists the tasks, test counts, owner steps and what is not yet verified (memory "List gaps before owner tests"). It ends with `🤖 Generated with [Claude Code](https://claude.com/claude-code)`. Merge when the non-Mac checks are green. Do not start the next landing until it has merged and `main` is green.

### Task 15: Windows phase-2 acceptance (native only, owner)

This runs from merged `main` after L3, on a packaged release build (`scripts/package-alpha.ps1`), installed on the owner's PC. Each step records evidence in `docs/qa/platform-phase2-acceptance-<date>.md`.

- [ ] **Step 1: Fresh install cannot start without sign-in.** Run with an empty `COREVIDEO_APP_DATA_DIR`: the sign-in window shows and no `corevideo-native` process runs. Approve at `/activate` in a test org with **no seats**. The trial prompt appears and Studio opens with the trial bar.
- [ ] **Step 2: Every output is marked; monitors are clean.** On the trial, record Program with two ISO feeds, stream to a local SRT receiver, turn on NDI output and the virtual camera, and select the CoreVideo Pro Camera in a test Zoom meeting (memory "Test meeting link"). `watermark-verdict.py --expect marked` passes on the recording, each ISO, the SRT capture, an NDI capture (`scripts/qa/ndi-receive.py`), the camera receiver and a Zoom-side screenshot. The Studio Program and Preview monitors and the multiview pop-out are clean (screenshots). An incoming NDI source is clean.
- [ ] **Step 3: Gaining a seat removes the mark live.** The owner grants the test org one Pro seat (R49). Within 5 minutes, or at once with `Check now`, every output from step 2 goes `clean` mid-recording, with no restart and no dropped frame (`source-picture-verdict.py` on the recording around the switch). The trial bar hides.
- [ ] **Step 4: Licensed outputs pass the release gate, with a platform outage mid-show.** Run the full 30-minute outputs drill (`CLAUDE.md` "What the release gate is") on the licensed drill account (`-SignInCoreVideo` done once) with `-PlatformOutage hang`. All verdicts pass with zero tolerance, exactly as on `main` before phase 2. The evidence shows the renewals failing and the running tier staying `Licensed`. Repeat 5 minutes with `-PlatformOutage reset` and `503`.
- [ ] **Step 5: 30 days offline (clock-shifted).** Use a disposable Windows VM or Windows Sandbox (owner question 4), never the owner's PC clock. Sign in a venue machine, disconnect the network, and set the clock to `issued + 30 d − 1 h`: the app starts licensed. Set it to `issued + 30 d + 1 h`: the sign-in screen appears, no core starts, and the reason reads `Your licence ended on <date>.` Reconnect: the renewal at launch signs it straight back in (`RenewThenDecide`).
- [ ] **Step 6: Sign out and enrolment.** Settings → Account → Sign out frees the seat (`/org` Machines shows `signed_out`). On a cloud VM (Azure, AWS or GCP; whichever the owner has), set `COREVIDEO_ENROLMENT_TOKEN`: the machine enrols as `cloud` with no UI, holds a 6 h lease, and signs out when the app closes cleanly.
- [ ] **Step 7: Docs.** Update `docs/reference/cvp-licence.md` and `docs/reference/production-endpoints.md` with the verified state, and add `docs/BACKLOG.md` rows for anything found. Ship them in a small PR from fresh `main`. Tell the owner what passed, what is unverified (with the bounded window, memory "Stability claims bounded by window"), and that L4 (Mac) is next.

### Task 16: Mac licensing client (L4)

Start by measuring the Mac lane: build `mac-shell` from fresh `main` and list what fails before any change. Mac CI is advisory, but a broken build is not acceptable.

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/Licensing/`, containing `Base64URL.swift`, `PlatformJWS.swift`, `LeaseVerifier.swift`, `MachineKey.swift`, `DPoP.swift`, `AccountStore.swift`, `PlatformClient.swift`, `RefreshRotation.swift`, `CloudKindDetector.swift`, `LicenceService.swift`, `LaunchGate.swift`
- Create: `mac-shell/Sources/CoreVideoProShell/ShellTestsLicensing.swift` (the in-app harness, like `ShellTestsTelemetry.swift`), reading the same `Fixtures/lease-vectors.json` (copied by a build step from the .NET fixtures; one source of truth)
- Modify: `KeychainStore.swift` (the backend gains an accessibility parameter; machine items use `kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly`)

**Interfaces:**
- Behaviour, names and reasons mirror Tasks 1 to 4 and 9. The key is a CryptoKit `P256.Signing.PrivateKey`, whose `rawRepresentation` is stored as a Keychain generic password (service `CoreVideo Pro platform`, account `machine-key/<key_name>`). It does not use the Secure Enclave: an unsigned dev or CI build cannot use it, and the spec allows the Keychain. The refresh credential is a separate Keychain item. `account.json` holds no secret. The account folder is `~/Library/Application Support/CoreVideo Pro/account` or `COREVIDEO_ACCOUNT_DIR`. `machine.os` is `"macOS " + ProcessInfo.operatingSystemVersionString` (≤ 40).

- [ ] **Step 1: Write the failing tests:** the same vector theory, DPoP shape, refresh-rule cases and gate cases as Tasks 1, 2, 3 and 9 (names prefixed `mac_`), on the in-memory Keychain backend.
- [ ] **Step 2: Run to verify they fail** (`scripts/run-mac-shell.sh --run-tests` or the harness entry the Mac lane uses).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run.** Expected: PASS on the Mac. Record CI as advisory.
- [ ] **Step 5: Commit** `feat(mac): licensing client, Keychain machine key, lease verifier against shared vectors`.

### Task 17: Mac Metal stage and ISO (L4)

**Files:**
- Modify: `native/src/compositor/MetalCompositorAdapter.mm`, `MetalProgramBuffer.mm/.h`. The rule is the same as Task 7: the Program composite stays the monitor texture, and a watermarked copy feeds the encoder, the camera sink (`CmioVirtualCameraSink`, `HelperVirtualCameraPublisher`) and NDI out. Licensed runs take no copy.
- Modify: `native/src/modules/AVFoundationEncoderAdapter.mm` (ISO `blendI420`, or the NV12 equivalent added to `OutputWatermark.h` with a test)
- Create: `native/tests/MetalOutputWatermarkTest.cpp` (golden first, as Task 7 step 1), additions to `IsoOutputWatermarkTest.cpp` for NV12

- [ ] Steps as in Task 7: capture the goldens on unmodified code, write the tests (licensed equals the golden with no extra copy; the trial marks camera, encoder and NDI; the monitor stays clean; the placement holds at 720p and 4K; the stage fails open), run them to see the failures, implement, run on a Mac (`native-metal-macos` advisory), and commit `feat(core): Metal output watermark stage and ISO on the Mac`.

### Task 18: Mac gate, sign-in, Settings, info bars (L4)

Built with impeccable for the UI. The attack review covers the gate.

**Files:**
- Modify: `mac-shell/Sources/CoreVideoProShell/ShellApp.swift`. The gate runs before `AppModel.start()`, so no core process starts. A sign-in window shows the device code (the same copy as Windows), followed by `AppModel(licence:)`.
- Modify: `AppModel.swift`. The handshake (~line 1652, "every core generation") adds `outputWatermark` from `LaunchLicence` until it is cleared. `RunningLicence` follows the same rules as Task 11. `Unsupported` must not occur on Metal; if it does, the app shows it loudly.
- Modify: `SettingsPane.swift` (an Account section mirroring Task 5) and the Studio banner (both bars, exact copy)
- Modify: `scripts/run-mac-shell.sh` (`-Xswiftc -DCOREVIDEO_DEV_BUILD`), `scripts/release-macos.sh` (a `--verify-licence-policy` probe must print `enforced`, plus `check-platform-jwks.mjs`), `scripts/tests/licence-build-flag.test.mjs` (Mac paths)
- Modify: `contracts/control.platforms.json` (`account`, `account.renew` on mac), `docs/reference/cvp-licence.md` (Mac section)

- [ ] Steps: write the failing tests (gate order, trial→licensed clears once, licensed never → trial, probe enforcement, contract fixtures on mac), run them, implement, run the a11y check (VoiceOver labels), run them again, and commit `feat(mac): launch gate, sign-in, Settings Account, trial and licence banners`.

### Task 19: Mac acceptance (native only, owner)

- [ ] Repeat Task 15 steps 1, 2, 3, 5 and 6 on a release-signed Mac build (`scripts/release-macos.sh`), and step 4 with the Mac show drill (`mac-show-drill` lane, run locally) in place of the Windows outputs drill. Record what the Mac lane cannot yet run as unverified, with the reason. Update the docs and tell the owner.
