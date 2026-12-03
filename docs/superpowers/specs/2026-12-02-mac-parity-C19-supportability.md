# C19 Supportability (crash report, logs, readouts, triage, telemetry, update check): design spec

Status: for owner approval. Evidence read from `origin/main` at `8c80791d`, `origin/feat/graphics-operate`
and `origin/mac-control-phase4-crash` at `a7431a02` (draft PR #1254). Paths: `M/` =
`mac-shell/Sources/CoreVideoProShell/`, `MC/` = `native-shell/CoreVideoPro.MediaCore/Services/`, `W/` =
`native-shell/CoreVideoPro.WinUI/`. Owner decision 9: crash offer and log retention now; update check when a
feed exists.

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today |
|---|---|---|---|
| OPS-51 | After a crash, be offered once to send a report; nothing sent without a click; zip kept locally | `W/Services/CrashReportCoordinator.cs`, `MC/CrashReportUploader.cs`, `CrashDumpScanner.cs`, `CrashReportWatermarkStore.cs` | Missing on main. Draft PR #1254 has scanner, watermark, `.ips` allow-list sanitizer, redacted archive, uploader, crash bar (93 tests). 5 commits ahead, **180 behind main** |
| OPS-47 | Logs survive a restart and stay bounded | `MC/BoundedLogFile.cs` (8 MiB, in-place tail rollover, appends across launches) | `CoreLog` empties the core log at every launch (`M/AppModel.swift:7229-7235`); `ShellLog` appends with no cap (`:7246-7262`) |
| OPS-49 | See CPU, memory, disk | `W/Services/SystemResourceMonitorService.cs` (system CPU %, memory %, system-drive fullness), shown in the transport row (`W/MainWindow.xaml.cs:695-697`) | Missing. `FooterTelemetry` (`M/StudioFooter.swift:782`) shows Program, Dropped, Feeds, Record only |
| OPS-46 | Export a support bundle with a triage summary | `MC/SupportBundleBuilder.cs:126-139,475` (`TriageLines`, `SummaryText`) | Bundle exists (`M/Diagnostics.swift`); no triage lines |
| OPS-50 | Opt-in anonymous telemetry with crash count | `MC/TelemetryConsentStore.cs`, `TelemetryEventClient.cs` | Ported, but `crashReports: { [] }` (`M/AppModel.swift:6578`), so count is always 0; key is read only from the environment (`M/TelemetryPayload.swift:18`), so a Finder launch sends nothing |
| OPS-52 | Hear about a newer version, once per launch, dismissible | `MC/UpdateCheckService.cs`, `W/Services/UpdateNotificationService.cs`; feed `COREVIDEO_UPDATE_FEED_URL`, empty = off | Missing. No feed for Mac packages |

Windows 1.3 (`feat/graphics-operate`) changes these files by a few lines each only; no new capability.

## 2. Operator jobs

1. The app died mid-show. The operator relaunches in a hurry, gets back on air, and later sends us what we need
   without reading a log.
2. Support asks "what happened last night": the previous session's core log still exists, and the bundle opens
   with ten lines that say what was wrong.
3. During a long show the operator glances down and sees the Mac is running hot or the recording disk is nearly
   full, before frames drop.
4. A fix has shipped; the operator learns that between shows, never during one.

## 3. macOS constraints and opportunities

- **Crash reports are written by the OS**, as `.ips` JSON in `~/Library/Logs/DiagnosticReports`, a moment after
  the process dies (not at relaunch). No admin step is needed, unlike Windows LocalDumps (CLAUDE.md, T2.1). An
  `.ips` has symbolicated frames only for system libraries; our frames need dSYMs kept at release time.
- An `.ips` carries identifiers Windows dumps do not expose as text: `crashReporterKey`, `bootSessionUUID`,
  `userID`, image paths under `/Users/<name>`. PR #1254 drops these by allow-list.
- **A Finder or Dock launch inherits no shell environment.** Every env-only setting (telemetry key, endpoint
  override, update feed) is absent for a real operator. The same is true on Windows for a Start-menu launch
  (`MC/CrashReportUploader.cs:31-34` reads only the environment).
- **Memory percent misleads on macOS** (file cache and compression fill RAM by design). The native signal is
  memory pressure (`DISPATCH_SOURCE_TYPE_MEMORYPRESSURE`, `host_statistics64`). Apple Silicon also throttles
  silently: `ProcessInfo.thermalState` is the cheapest early warning and has no Windows twin.
- Disk: the system volume matters less than the **recording volume**;
  `URLResourceKey.volumeAvailableCapacityForImportantUsageKey` gives the honest free figure.
- HIG: update checks live in the app menu ("Check for Updates…"); crash follow-up belongs in Help. The app
  installs from a notarized pkg with a camera system extension, so an in-place self-updater (Sparkle) is not a
  fit; the check only links to the download.

## 4. Proposed Mac workflow

**Crash offer.** At launch, and again 20 s later (the OS may still be writing the report), the shell scans for
new reports from our processes. If any exist, a non-modal bar appears above the content area, as in the draft:

```
┌───────────────────────────────────────────────────────────────────────────────┐
│ ⚠ CoreVideo Pro crashed last session                                        ✕ │
│   A crash report from corevideo-native was found (1 report). Send it to help  │
│   fix it? Saved on this Mac either way; nothing is sent unless you click Send.│
│   [ Send report ]  [ Show what's sent ]  [ After the show ]                   │
└───────────────────────────────────────────────────────────────────────────────┘
```

- **Show what's sent** reveals the built zip in Finder. Windows has no equivalent; a Mac operator expects to
  inspect a file before it leaves.
- **After the show** (and closing the bar) keeps the report under **Help > Send Crash Report…**, which lists
  unsent reports. Windows offers only at launch.
- While any stream is live, Send does not upload: the bar says "Will send when streaming stops" and uploads
  then. A 24 MiB upload must not compete with the show's uplink. Windows uploads immediately.
- Keyboard: the bar never takes focus; Take and every transport key work with it open. Esc does not close it
  (Esc belongs to the studio).
- Errors: "Crash report not sent" with the reason and Try again; the zip stays in
  `~/Library/Application Support/CoreVideoPro/support-bundles`. With no ingest key, the bar offers
  **Show in Finder** only, so the operator can email it (draft shows nothing without a key; that drops the
  capability silently).

**Logs.** At launch the core log is rotated, not emptied: `CoreVideoPro-core.log` becomes
`CoreVideoPro-core.previous.log`. Both logs are capped at 8 MiB with Windows' tail rollover. The crash report
and bundle take the *previous* file when the report predates this launch. Diagnose gets "Reveal logs in Finder".

**Readouts.** A "System" stat joins the footer telemetry row:

```
Program      Dropped   Feeds            System                Record
1920×1080    0         6 of 8 live      CPU 41% · Mem OK      00:42:17
Live                                    Disk 212 GB free      Recording
```

CPU is whole-machine percent. Memory shows pressure (OK / Warning / Critical), not percent. Disk is free space
on the recording volume, amber under 10 minutes of recording at the current bitrate. Thermal state appears
only when not nominal ("Thermal: serious", amber). Hover gives exact numbers; Diagnose shows all four always.
This differs from Windows' three percentages because those would mislead on a Mac.

**Triage.** Diagnose opens with a "Summary" block: the same lines the bundle carries, with Copy. The bundle
gains `summary.txt` and `triageLines` in its JSON.

**Telemetry.** No new screen. The card's "API key is missing in this build" state becomes rare (section 9, D1).

**Update check (built when a feed exists).** One check 5 s after launch, off the main thread. A newer version
shows a dismissible bar ("CoreVideo Pro 1.3.1 is available. [Download] [Skip this version]") **only while
nothing is recording or streaming**; otherwise it waits. **CoreVideo Pro > Check for Updates…** runs it on
demand and does report "up to date" or a failure.

## 5. Behaviour that must be identical to Windows

- Consent: per offer, never remembered as "always send"; each report offered once (watermark JSON and 3-day
  first-run lookback as `CrashReportWatermarkStore`).
- Wire: `POST /v1/crashes` and `/v1/events` on the same ingest, `X-CoreVideo-*` headers, redirects refused,
  120 s timeout; telemetry payload held to `contracts/telemetry.fixtures.json`.
- Limits: 24 MiB zip, 2 MiB log tails, 8 MiB log cap.
- Telemetry card copy and the crash bar's title and state wording (Mac says "crash report" for "crash dump").
- Update: `AppUpdateVersion` comparison rules, at most one automatic check per launch, a skipped version never
  re-shown, automatic-check failures silent.
- Triage line vocabulary: the same sentence for the same fact; Windows-only facts (SHM capture preparation,
  D3D monitor isolation) are omitted on Mac, never faked.
- Deliberately stricter on Mac: sanitized reports and redacted tails (Windows uploads raw dumps and raw tails).

## 6. Secret-handling privacy review (gate before the crash report ships)

The review is a work package with a written sign-off, not a code-review comment. Scope: every byte that can
leave the Mac (crash zip, telemetry event, update request) and the local support bundle.

**Finding already made by this spec:** the draft's secret list is narrower than main's. PR #1254
`liveSecretLiterals()` is `[streamKey, srtPassphrase, joinPasscode] + social`. Main's
`SupportBundleSecrets.literals` (`M/SupportBundleSecrets.swift`) has since added per-destination secrets, HLS
ingest URLs, SRT Stream IDs, `?pwd=` passcodes in meeting links, Zoom OAuth tokens and environment secrets, and
matches escaped forms with a linear `LiteralScrubber`. The rebase must delete the draft's list and its own
escaping code, and call main's.

Three layers apply to every text entry: secret-named keys dropped, value patterns (`Redactor`,
`M/Diagnostics.swift:31`), known-literal identity. Then a final check withholds any entry still containing a
literal.

| Secret | Where it lives | How it is kept out | Gap to close |
|---|---|---|---|
| RTMP stream key (each destination, and each copy frozen at Start) | Keychain `stream-key/rtmp`; model | Literal list; rtmp URL-path rule; `streamKey` name rule | none known |
| SRT passphrase (output) | Keychain `stream-key/srt-passphrase` | Literal list; `?passphrase=` rule | none known |
| SRT Stream ID, HLS ingest URL/path | prefs | Literal list (length floor 6, ordinary words excluded) | A short Stream ID is not scrubbed by identity; review decides if acceptable |
| Zoom meeting passcode, `?pwd=` in links | model, prefs (recent meetings) | Literal list incl. three cuts of each link value | none known |
| Zoom OAuth access/refresh tokens | Keychain `zoom-oauth/tokens` | Literal list; Bearer and JWT rules | none known |
| **Per-join ZAK from the broker** | memory only, sent to the core in `userZak` (`M/AppModel.swift:3135-3138`) | Name rule, JWT-shape rule only | **Not in the literal list.** Hold the last-sent ZAK for the session and add it; prove the core never logs the join payload |
| Zoom SDK JWT, on-behalf and app-privilege tokens, control token | environment | Literal list (`environmentNames`) | A broker-issued SDK JWT, if one is ever sent in the payload, has the ZAK gap |
| YouTube API key, Twitch access/refresh tokens | Keychain `social/*` | `SocialRedaction.secretLiterals()`; social instances reduced by allow-list | none known |
| **Telemetry ingest key** | environment today | Name rule only | **Add to the literal list** (it appears in no log by design; make it provable) |
| Network-ingest passphrases (C04, not built) | Keychain (C04 decision) | — | C04 must register them in `SupportBundleSecrets`; C19 adds a test that fails when a Keychain account exists that the list does not read |
| Graphics feed bearer credentials (C09/Designer; Windows `MC/GraphicsFeedCredentials.cs`; no Mac store yet) | Keychain (`KeychainStore.swift` header names this use) | — | Same registration rule |

Not secrets but personal: `.ips` identifiers and home paths (allow-list plus `/Users/USER`), guest names and
meeting IDs in log lines. The review must rule on names and meeting IDs in log tails; today the redactor does
not remove them, and the telemetry card promises "no names, meeting IDs" for telemetry only.

Review method: plant a distinct sentinel for every row above in a live session with real joins and streams,
crash each process, build the zip, and search it raw, percent-encoded, JSON-escaped and base64. The local
support bundle keeps file paths; the crash zip excludes the bundle for that reason (draft behaviour, keep).

## 7. What must be built, by layer

- **Shared core, Metal, Zoom engine, remote control:** nothing. No Windows-affecting change. (Candidate
  Windows issues, raw tails and local paths in skip lines, are listed for the owner, not filed.)
- **Mac shell:** rebase #1254 onto main and re-point it at `SupportBundleSecrets`; add the session ZAK and
  telemetry key literals; wire `crashReports:` to the scanner (fixes the telemetry crash count); add the
  camera-extension process to `CrashReportScanner.monitoredProcesses` if its reports are readable; deferred
  send, Help menu item, no-key path. `CoreLog`/`ShellLog` rotation and cap. `SystemResources` sampler (2 s, off
  main) plus the footer stat and Diagnose rows. `TriageSummary` in `M/Diagnostics.swift`. Later:
  `UpdateCheck.swift` and the menu item.
- **Packaging (`scripts/release-macos.sh`):** write the ingest key (and later the feed URL) into `Info.plist`
  from the release machine's environment; fail the release loudly when absent (the script currently exits 0 on
  some failures, per the release notes in memory); archive dSYMs per release (draft Task 13, deferred).
- **Contracts:** extend `contracts/telemetry.fixtures.json` only if the config-resolution order gains vectors;
  later a `macPkgUrl` field in `latest.json`.

## 8. How it is verified

- Crash: the draft's 93 `crash/*` cases re-run after rebase, each named mutation still red. A real crash of
  each process on a signed build (`kill -SEGV`), relaunch, bar appears once, zip inspected, upload received by
  a staging ingest. Needs a signed build and the ingest key.
- Privacy: the sentinel run in section 6, result recorded in the sign-off.
- Logs: test that a second launch leaves the first session's lines in `.previous.log`; a 9 MiB write leaves a
  file of at most 8 MiB ending with the newest line.
- Readouts: sampler unit-tested through a seam; on a quiet Mac, compare CPU against Activity Monitor within 5
  points and disk against Finder. Sampler cost measured: it must not appear in the show drill's numbers.
- Triage: shared vectors (snapshot in, lines out) run by both shells for the common lines.
- Telemetry: launch the packaged app from Finder with consent on; staging ingest receives the heartbeat.
- Update: local `latest.json` over file/HTTP; newer, same, malformed, unreachable; bar suppressed while recording.

## 9. Size, dependencies, order

**M** overall. Order: (1) logs, S, no dependency, do first because the crash report needs the previous log;
(2) rebase #1254, S-M, mostly conflict work in `AppModel.swift`; (3) privacy review and fixes, M, gates
shipping; (4) key delivery, S, needs D1; (5) readouts, S; (6) triage, S; (7) update check, S, waits for a feed.
Unblocks: real crash data from testers, and the C20 uninstaller's "remove logs and reports" list.

## 10. Decisions for the owner

- **D1 Telemetry/crash key delivery.** (a) Bake the ingest key into `Info.plist` at release; environment still
  overrides. The ingest exposes only POST routes behind that key (`services/telemetry-ingest/worker.mjs`), so
  an extracted key can write junk but read nothing. This reverses D-T1 ("nothing baked in"). (b) Keep env-only
  and accept that telemetry and crash upload are dead for real operators. (c) Keyless ingest with rate limits
  (service work). **Recommend (a)**, with rate limiting added to the ingest, and the same fix offered to Windows.
- **D2 Who performs the privacy review.** Recommend an independent fable pass after an opus implementation of
  the fixes, with the owner reading the sentinel results.
- **D3 Guest names and meeting IDs in crash-report log tails.** Keep (most useful for support), hash, or
  strip. **Recommend strip meeting IDs, keep names out by replacing roster names known this session** via the
  literal list; they stay in the local bundle.
- **D4 Sending while live.** Defer upload until streaming stops (recommended), or send immediately as Windows.
- **D5 Log retention depth.** One previous session (recommended, 16 MiB per log worst case) or three.
- **D6 Readout form.** Memory pressure, recording-volume free space and thermal state (recommended), or
  Windows' three percentages.
- **D7 dSYMs.** Archive per release now so reports can be symbolicated (recommended), or stay deferred.
- **D8 Update check.** Confirm link-to-download, no in-place updater, and that it waits for a published feed.

## Routing

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| Log rotation and cap | Mac shell | sonnet | sonnet | Small port of `BoundedLogFile` with tests named |
| Rebase #1254 onto main, adopt `SupportBundleSecrets` | Mac shell | opus | opus | Redaction code; a wrong merge silently narrows the secret list |
| Secret inventory fixes (session ZAK, telemetry key, Keychain-coverage test) | Mac shell | opus | opus, then fable before release | Credentials and redaction |
| Privacy review with sentinel run and sign-off | Review | fable | owner reads results | Independent pass the owner asked for |
| Crash bar additions (deferred send, Help item, no-key path) | Mac shell | sonnet | opus | Shell feature, but reads on-air state |
| Ingest key and feed URL in `Info.plist`; release fails loudly | Packaging | opus | opus | Signing and credentials in the release path |
| System readouts sampler and footer stat | Mac shell | sonnet | sonnet | Precise plan; measurement of sampler cost by opus on a quiet Mac |
| Triage summary with shared vectors | Mac shell, contracts | sonnet | sonnet | Port of Windows logic with vectors |
| dSYM archiving | Packaging | sonnet | sonnet | Mechanical script change |
| Update check and menu item (later) | Mac shell | sonnet | sonnet | Port with existing Windows tests as vectors |
| Whole-branch review | All | — | fable | Rule in ROUTING.md |

## 11. Not verified

- That the core or engine never writes the join payload (ZAK) to stderr, which `CoreLog` mirrors. Only
  `ZoomEngineRuntime.cpp` assignment sites were read.
- Whether camera-extension crash reports land in the user's `DiagnosticReports` or the system one, and whether
  the shell can read them.
- Timing of `.ips` creation after a crash (the 20 s rescan is a guess to be measured), and the `.ips` field set
  on macOS 14.2 versus the fixture's version.
- The draft's tests were not run; "93/93" is the PR's own claim. Conflict size of the rebase is estimated from
  the commit count only.
- The ingest worker was read for routes only; its size limits, retention and rate limiting were not.
- How the Windows installed app receives the telemetry key in practice (code reads environment only).
- Windows' triage output file name and which lines are common to both platforms line by line.
- macOS API claims in section 3 (memory pressure source, volume capacity key, thermal state) are from
  knowledge of the SDK, not checked against this repo or current Apple documentation.
- No Mac update feed exists; the `macPkgUrl` field is a proposal.
