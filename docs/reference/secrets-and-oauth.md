# Secrets at rest + OAuth return URI (beta S4, 2026-07-18)

_Moved verbatim from `CLAUDE.md` (#737). Paths are relative to the repo root._

- **Credentials at rest use DPAPI** via `DpapiSecretProtector` (WinUI, CurrentUser
  scope, `"dpapi:"+base64` field-level format): Zoom OAuth tokens
  (`FileZoomTokenStore` encrypt/decrypt delegates) and the RTMP stream key / SRT
  passphrase in `production-output-preferences.json` (prefs schema **v4**; the panelist
  tally key `TallyKey` joined the same secret fields at **v20**, #1426). Legacy
  plaintext files load fine and re-save encrypted on first load (never lose a working
  token). Any NEW persisted credential must ride the same delegates — never write a
  secret plaintext, and give every new secret-bearing bundle field a redaction test
  (`SupportBundleExportTests` is the template).
- **The CVP Remote show secret follows the same rule** (Settings > Remote,
  [remote-gateway.md](remote-gateway.md)). It rides `DpapiSecretProtector` in its OWN file,
  `remote\gateway-secrets.json` under the app data root (`DpapiGatewaySecretStore`: a map of
  show id to `"dpapi:"+base64`, one entry per show). It is not in
  `production-output-preferences.json`, so it is not in `SecretFieldNames`. Windows Credential Manager was
  considered and rejected to stay consistent with this rule: the Windows shell keeps every secret
  in DPAPI JSON, a separate store would need its own isolation for probe and drill runs, and an
  overridden app data root already isolates this file. Its bundle redaction test is
  `RemoteGatewaySupportBundleTests`.
- **The platform account folder follows the same rule** (platform phase 2, contract P1;
  `CoreVideoPro.Licensing` `AccountStore`, folder `CoreVideoAppData.AccountDirectory()`, override
  `COREVIDEO_ACCOUNT_DIR`, absolute only). The refresh credential (`account.json` `refresh`) and the
  JWKS cache (`jwks-cache.json`, a trust anchor because it adds lease signing keys) are both written
  through injected `protect`/`unprotect` delegates, which WinUI binds to `DpapiSecretProtector`. The
  store requires the `"dpapi:"` prefix both ways: a plaintext value is refused on write and is
  unreadable on read, so the legacy plaintext pass-through never admits a planted credential or key.
  A refresh blob that will not decrypt reads as signed out with a reason; a JWKS cache that will not
  decrypt or parse reads as no cache (bundled keys only). Residual risk accepted (spec 8.6): other
  code running as the same Windows user can call DPAPI. The machine private key is a non-exportable,
  per-user CNG key (`CngMachineKeyStore`) and never touches a file. Only the process holding the folder's `.lock`
  may decrypt the refresh credential (`ReadRefresh`) or write; any other gets `AccountLockedException`. `AccountState.ToString` redacts
  the refresh blob. The app binds the real `DpapiSecretProtector.Protect`/`Unprotect` in one place,
  `native-shell/CoreVideoPro.WinUI/Services/LicenceComposition.cs`. Any exception from unprotect, of any type, reads as
  unreadable and never crashes `Load` (`AccountStoreProtectorFaultTests`). The account and the JWKS cache round-trip through real
  DPAPI in `AccountSupportBundleTests`, which is also this secret's bundle redaction test. No support bundle source reads the
  account folder. The log redactor also scrubs `cvr_`/`cvd_`/`cve_` platform credentials, `dpapi:` blobs and the code in an
  `/activate?code=` link. The device sign-in user code is shown on screen only (`DeviceSignInPanel`). The access token lives in
  memory only. The full client contract is [cvp-licence.md](cvp-licence.md).
- **The OAuth app-return URI is `corevideo://oauth/callback` and is broker-pinned**:
  the deployed broker (`corevideo.iamfatness.us`, `site-worker.js handleOauthStart` in
  the external CoreVideo repo) 400-rejects any other `return_uri`. `corevideopro` is a
  legacy protocol alias only. Don't change the scheme without updating the broker
  allowlist first; `ZoomOAuthManifestTests`/`ZoomOAuthProtocolTests` pin it.
- **macOS receives the callback on loopback, not the scheme (2026-11-15).** The broker
  also accepts `http://127.0.0.1:<port>/oauth/callback` / `http://localhost:<port>/oauth/callback`
  (path exactly `/oauth/callback`; `isAllowedOauthReturnUri`). The OBS plugin product registers
  `corevideo://` too (`CoreVideoOAuthCallback.app`), and on the owner's Mac LaunchServices made
  it the default handler, so the signed 1.0.0 Pro never finished signing in. The mac shell
  (`mac-shell/.../ZoomOAuthLoopback.swift`) starts a one-shot `NWListener` on 127.0.0.1 (ephemeral
  port, never the 8011 control server) at each Sign in with Zoom, answers exactly one
  `GET /oauth/callback` (anything else 404s without consuming it), stops after the callback /
  5 minutes / a new sign-in, and never logs the query. `corevideo://` stays as the fallback
  (`.onOpenURL`) when the listener cannot bind. The Windows shell still uses the scheme.
