# Mac C19: Supportability (logs, crash offer, readouts, triage, gated upload) — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** After a crash the Mac operator is offered, once and without being interrupted on air, a report that is safe to hand to a stranger; logs survive a restart and stay bounded; the footer shows whether the Mac is under strain; a support bundle opens with a summary. Sending anything off the Mac is a separate slice that stays off until the privacy review signs it.

**Architecture:** Shell-only. Three layers, each pure and tested through the shell harness: (1) one registry of log files, every export reads logs only through it; (2) two redaction profiles over the existing `Redactor` + `LiteralScrubber`: `local` (secrets out, paths and people kept) and `share` (secrets, guest names, meeting IDs, e-mail addresses and the home-folder user name out); (3) a crash offer that builds a `share`-profile zip locally. Upload is a fourth layer in its own PR behind a merge gate (written sign-off) and a release gate (key and flag injected by the release script).

**Tech Stack:** SwiftUI + AppKit + Foundation + Network.framework (`mac-shell`, harness `COREVIDEO_SHELL_TESTS=1` on the release binary, not XCTest); bash (`scripts/release-macos.sh`, `scripts/make-macos-shell-bundle.sh`); one .NET test that exports shared triage vectors.

**Spec:** `docs/superpowers/specs/2026-12-02-mac-parity-C19-supportability.md`. Owner decisions: `docs/superpowers/parity-2026-12/DECISIONS.md` (decision 9; "C19 supportability spec: APPROVED"; "Parity principle"; macOS minimum 14.2). Routing rubric: `docs/superpowers/parity-2026-12/ROUTING.md`. Privacy gate: issue/draft PR #1254.

Verified read-only against `origin/main` 057f5a1d and `origin/mac-control-phase4-crash` a7431a02 (the draft). `M/` = `mac-shell/Sources/CoreVideoProShell/`, `MC/` = `native-shell/CoreVideoPro.MediaCore/Services/`, `D/` = the same `M/` path on the draft branch. A claim marked **[unverified]** was not read; the task that depends on it starts by checking it.

## What exists today (verified, file:line)

- `Redactor` (`M/Diagnostics.swift:31`): key-name layer by suffix (`:39-56`), value-pattern rules (`:76-110`), `redact` walks decoded JSON (`:288`), `redactLines` (`:337`). `LiteralScrubber` (`M/SupportBundleSecrets.swift:137`, minimum length 4 at `:138`) matches held secrets raw, percent-encoded and JSON-escaped. `SupportBundleSecrets.literals` (`:82-109`) is the one list of held secrets; `environmentNames` (`:31-35`) has six names and **not** `COREVIDEO_TELEMETRY_API_KEY`.
- `SupportBundle.write` (`M/Diagnostics.swift:549`) writes `core-snapshot.json`, `zoom-snapshot.json`, `shell-state.json`, `warnings.txt`, `shell-log-tail.txt`, `core-log-tail.txt`, `crash-reports.txt` (a listing), `manifest.txt`, re-reads every file against the literals (`:627-641`), then zips with `ditto` (`:743`). Tail limit 2 MiB (`:514`). It reads logs by two hard-coded paths (`:509-510`).
- `shell-state.json` carries `displayName`, `joinMeetingId` and every slot `name` (`M/AppModel.swift:7548-7557`): the local bundle keeps people and meeting IDs today.
- `CoreLog` (`M/AppModel.swift:7826-7839`) truncates the core log at first use and has no harness guard. `ShellLog` (`:7843-7860`) opens, seeks and closes the file on the caller's thread for every line, with no cap; it is skipped under `ShellHarness.isActive` (`M/ShellPrefs.swift:14-22`).
- Shell log lines that carry a person or a meeting on main: `joining meeting <id>` (`M/AppModel.swift:3472`); `multiview cue → input <n> (<slot name>)` (`:4444`); `zoom-snapshot keys: … participants=<first 400 characters of the roster>` (`:2462`). The role lines (`role: Host 7 -> 8 by=operator`, participant ids only) are **not on main**; they are on `origin/feat/mac-role-route-targets`.
- The join ZAK is fetched per join and put in the payload (`M/AppModel.swift:3484-3487`); it is in no literal list.
- Telemetry: key from the environment only (`M/TelemetryPayload.swift:18,57-59`); `description` prints presence, never the value (`:38-40`); `crashReports: { [] }` (`M/AppModel.swift:7135`); `CrashReportRecord` already exists (`M/TelemetryPayload.swift:127`).
- On-air predicates: `QuitGuardPolicy.recordingLive` / `streamLive` over `QuitOutputs` (`M/QuitGuard.swift:12-40`); `AppModel.isInMeeting` (`M/AppModel.swift:2740`). Meeting states seen in the shell and its tests: `idle`, `in_meeting`, `in-meeting`, `ended`, `error`.
- Footer row: fixed-width stats Program 110, Dropped 80, Feeds 130, Record 100, Stream 100 (`M/StudioFooter.swift:787-838`); window minimum width 1360 (`M/ShellApp.swift:110`). Menus: one `.commands` block (`M/ShellApp.swift:113-116`).
- Keychain items: `youtube-api-key`, `twitch-credentials` (`M/SocialReviewModel.swift:14,16`), `rtmp`, `srt-passphrase` (`M/StreamKeychain.swift:11,14`), `tokens` (`M/ZoomOAuth.swift:276`).
- Windows: `BoundedLogFile` (8 MiB, keep newest half, 1 MiB entry cap, marker line: `MC/BoundedLogFile.cs:13,14,47,89`); crash zip 24 MiB / 2 MiB tails (`MC/CrashReportArchiveBuilder.cs:26,29`); `POST /v1/crashes`, `X-CoreVideo-*`, 120 s (`MC/CrashReportUploader.cs:84,117-121`); 3-day lookback (`MC/CrashReportWatermarkStore.cs:44`); triage lines (`MC/SupportBundleBuilder.cs:472-490`).
- The draft: `D/CrashReports.swift` (scanner, watermark store, `IpsSanitizer`, `CrashReportOffer`), `D/CrashReportArchive.swift` (builder, uploader, coordinator), `D/CrashBar.swift`, `D/ShellTestsCrash.swift` (27 named cases), fixture `mac-shell/Tests/Fixtures/crash/CoreVideoProShell-fixture.ips`. It is 317 commits behind main and uses its own `Redactor.literalForms`, which main does not have.
- Packaging: `Info.plist` is a heredoc in `scripts/make-macos-shell-bundle.sh:109-134` (`LSMinimumSystemVersion` 13.0); no dSYM handling in either script; `scripts/release-macos.sh` runs under `set -euo pipefail` (`:69`).
- Ingest: 25 MiB crash cap (`services/telemetry-ingest/lib/handlers.mjs:20`), a per-IP rate limiter already present (`services/telemetry-ingest/worker.mjs:13`).

## Global Constraints

- **No `native/src`, Metal, Zoom-engine or remote-control change.** `contracts/control.manifest.json` is unchanged. If a task finds a core or engine log line that prints a display name, a meeting ID or a join payload, stop and report: that is a shared change (Windows CI, `opus` route), not something to patch around here.
- **Every claim about existing code is checked against `origin/main` with file:line before it is used.** Line numbers above are from 057f5a1d; re-find by symbol if main has moved. Anything not checked is labelled.
- **Fixtures have the shape the product produces.** A log-line fixture is produced by running the real emitter expression, or copied from a cited test or emitter (the list above, `M/ShellTestsC15StatusFixtures.swift:170` for a core `lastError`, `native/zoom-engine/engine/main-macos.mm:2870` for an engine line). A hand-typed line that no emitter writes is not evidence.
- **Redaction is security-sensitive:** `opus` implementer, `opus` reviewer, and a `fable` pass before release (Task 14). Never run a redactor over a JSON document as text (walk it: `Redactor.redact`); names match by suffix so `keyPhase`, `keyer`, `keyPosition` survive; the `local` profile keeps file paths verbatim (CLAUDE.md, `docs/reference/observing-a-running-core.md:24-33`). `GET /snapshot` and `ControlSnapshotRedactor` (`M/ControlApi.swift:485`) are not touched.
- **The personal pass runs after the secret pass and only removes more.** It never runs first and nothing feeds one layer's output to another as the only copy (`M/Diagnostics.swift:123-137` explains why).
- **What is stripped and what is kept** is the table in Task 2. It is the owner's rule (names and meeting IDs stripped from anything built to leave the Mac) plus CLAUDE.md (paths kept in the local bundle).
- **Nothing is uploaded by a test or an agent.** Upload code runs only against a listener the test starts on `127.0.0.1`. Under `ShellHarness.isActive` the real transport refuses any host that is not loopback before it creates a session (Task 12). No task contacts `telemetry.corevideo.io` or any staging host.
- **The baked ingest key never appears** in a log, a bundle, a crash zip, test output, `manifest.json` or the repository. Tests use the literal `c19-test-ingest-key-0000-not-a-real-key`. The release script takes the real key from the release machine's environment, never echoes it, and proves it absent (Task 11).
- **Agents do not touch `~/Library`, the Keychain, the owner's real crash reports, or a meeting.** Every test uses a directory under `FileManager.default.temporaryDirectory`, synthetic `.ips` files and injected stores. Code that would read the real folders is unreachable under `ShellHarness.isActive`. What needs a real install is in "Owner verification".
- **On-air rule (owner: "hold upload while live", widened by the controller):** nothing this plan starts by itself that is network- or disk-heavy runs while recording, streaming, sending NDI or in a meeting. That is one pure decision, `OnAirHold` (Task 6); archive assembly and upload both ask it. Light work that may run on air: a directory listing, a 2 s resource sample, appending a log line.
- **A claim is bounded by what was watched.** A measurement reports hardware, macOS version and run length. "The crash offer works" means "on synthetic reports" until the owner runs the real-crash steps.
- Deployment target is macOS 13 in `mac-shell/Package.swift:6` today; the owner's 14.2 minimum is raised by C20. Use only API available on 13 (no `onKeyPress`); keys go through the `NSEvent` monitor in `M/TransportKeys.swift`.
- Shell tests: a `[(String, () -> Void)]` case list in an `extension ShellTests`, `expect` / `expectEqual` / `spin(until:limit:)`, repository files through `ShellTests.repoFile` (`M/ControlApiTests.swift:76`). **Each lane has its own test file; the only shared edit is one name appended to the case-list line in `M/ShellTests.swift` `runAndExit()` (line 4109).**
- Checks before every commit: `cd mac-shell && swift build -c release`, `COREVIDEO_SHELL_TESTS=1 .build/release/CoreVideoProShell`, `COREVIDEO_SHELL_SELFCHECK=1 .build/release/CoreVideoProShell`, then from the repo root `bash scripts/lint-mac-design.sh`, `node contracts/generate.mjs --check`, `node scripts/stamp-version.mjs --check`. While iterating: `COREVIDEO_SHELL_TESTS_FILTER=<prefix>`.
- **PRs (macOS CI is scarce): two.**
  - **PR 1 "local supportability"** = Tasks 1-10, built as five lanes on one integration branch `feat/mac-c19-supportability` and opened as one PR: Lane A logs (Task 1) → Lane B redaction (Tasks 2-3) → Lane C crash offer (Tasks 4-7); Lane D readouts (Task 8), Lane E triage (Task 9) and Task 10 start at once. Lanes merge into the integration branch in the order A, B, C, D, E; `M/Diagnostics.swift` is edited by A (log reading), B (profiles), D (Diagnose rows) and E (summary block), in separate regions.
  - **PR 2 "report upload"** = Tasks 11-13, a draft PR on top of PR 1. It does not merge until Task 14's sign-off file says `Status: APPROVED`. PR 1 ships without it and loses nothing.
- Final whole-branch review of each PR: `fable` (ROUTING.md).
- Operator text is plain sentences. Every new sentence is in "New operator sentences"; the owner reads that list before PR 1 merges.
- **Not built by this plan:** the update check (owner: when a feed exists; there is none). `Check for Updates…` is not added as a dead menu item.

## Review Focus

1. **The report is built in the session after the crash, so the new process never saw last session's guests.** Names must still be removed from the previous log. Tests: Task 2 `c19-redaction/ledger-carries-last-session`, Task 5 `c19-crash/archive-strips-last-sessions-people`.
2. **A new log file is added later and exported raw.** A `.log` path outside `M/LogSources.swift` fails the suite, and both exporters take logs only from the registry. Tests: Task 3 `c19-redaction/log-paths-only-in-registry`, `c19-redaction/exporters-read-logs-through-registry`.
3. **The operator clicks Send, then goes live before the zip is built.** Nothing is read, zipped or sent until the show has been over for 10 s; the bar says so. Tests: Task 6 `c19-hold/*`, Task 13 `c19-upload/send-waits-for-the-show`.
4. **A relaunch after a crash rotates the log the report needs.** Rotation happens once per process, only when the current core log is non-empty, and the archive picks `core-previous` when the report predates this launch. Tests: Task 1 `c19-logs/rotate-*`, Task 5 `c19-crash/archive-picks-previous-log`.
5. **The meeting-ID backstop eats a number support needs.** It removes standalone 9-11 digit runs from the `share` profile only. Test: Task 2 `c19-redaction/share-keeps-diagnostics` pins what survives.
6. **The baked key leaks through a log line someone adds later.** It is a known literal and the packaged app proves it on itself. Tests: Task 11 `c19-upload/ingest-key-never-in-any-export`; release step in Task 11.
7. **A harness run touches the operator's real files.** Tests: Task 1 `c19-logs/harness-writes-nothing-real`, Task 7 `c19-crash/harness-never-scans-real-folders`.

---

## PR 1: local supportability

### Task 1 (Lane A): Bounded logs, one previous session, one registry

**Files:**
- Create: `M/LogSources.swift` (`BoundedLog`, `LogSource`, `LogSources`, `LogExport`; `CoreLog` and `ShellLog` move here from `M/AppModel.swift:7824-7860`)
- Modify: `M/AppModel.swift` (delete the two enums; call `CoreLog.startSession()` once, immediately before `bridge.start()` at `:1473`), `M/Diagnostics.swift` (`SupportBundleInput`: replace `shellLogPath` / `coreLogPath` with `logSources: [LogSource] = LogSources.all()`; `write` loops over them; `logItems` and the two Reveal buttons read `LogSources`), `M/SettingsPane.swift:400-440` (reveal through `LogSources`)
- Create: `M/ShellTestsC19Logs.swift` (`c19LogCases`); Modify: `M/ShellTests.swift` (append `+ c19LogCases`)

**Route:** implementer sonnet — a port of `MC/BoundedLogFile.cs` with its numbers given; reviewer sonnet — file I/O off the main thread, no on-air state.

**Interfaces:**
- `enum BoundedLog { static let defaultMaxBytes = 8 * 1024 * 1024; static let maxEntryBytes = 1024 * 1024; static func append(path: String, text: String, maxBytes: Int = defaultMaxBytes); static func rotate(path: String, previousPath: String) -> Bool }`
  - `append`: creates the file if missing; an entry over `maxEntryBytes` keeps its last `maxEntryBytes`; when `size + entry > maxBytes`, keeps the newest `maxBytes / 2` bytes from the first line boundary and writes first the marker `[log-rollover] older entries removed; retained newest <n> bytes, starting at: <first 48 bytes of the first kept line>` (Windows text, `MC/BoundedLogFile.cs:89`). Never throws.
  - `rotate`: when the file at `path` exists and is non-empty, replaces `previousPath` with it and returns true; an empty or missing current file leaves `previousPath` alone and returns false.
- `struct LogSource: Equatable { let id: String; let path: String; let bundleEntry: String }`
- `enum LogSources { static let defaultDirectory: String /* NSHomeDirectory() + "/Library/Logs" */; static func all(directory: String = defaultDirectory) -> [LogSource]; static func source(_ id: String, directory: String = defaultDirectory) -> LogSource }` returning, in order: `shell` (`CoreVideoPro-shell.log`, `shell-log-tail.txt`), `core` (`CoreVideoPro-core.log`, `core-log-tail.txt`), `core-previous` (`CoreVideoPro-core.previous.log`, `core-previous-log-tail.txt`).
- `enum LogExport { static func tail(_ source: LogSource, maxBytes: Int) -> LogTail.Tail? }` — the only function in the shell that opens a log for export (Task 3 pins this).
- `CoreLog.startSession(directory: String = LogSources.defaultDirectory) -> Bool` (rotates once per process; false and no file access under `ShellHarness.isActive` unless `directory` is not the default); `CoreLog.write` and `ShellLog.write` append through `BoundedLog` on one serial utility queue each. `ShellLog.write` keeps `print("shell: …")` and still writes no file under the harness.

Decisions: only the core log rotates (the shell log is continuous and capped, as Windows' `launch.log`). Rotation is skipped for an empty current log so a relaunch that never started the core cannot replace the crash session's log with nothing. The rollover rewrites at most 4 MiB on the log queue, never on the main thread; it is the one disk write this plan allows on air, as on Windows.

- [ ] **Step 1: Failing tests** (every path under a fresh temporary directory `d`)

```swift
("c19-logs/cap-keeps-the-newest", testLogCapKeepsNewest),
("c19-logs/oversized-entry", testLogOversizedEntry),
("c19-logs/rotate-keeps-one-previous", testLogRotateKeepsPrevious),
("c19-logs/rotate-skips-an-empty-log", testLogRotateSkipsEmpty),
("c19-logs/registry", testLogRegistry),
("c19-logs/bundle-reads-every-source", testBundleReadsEverySource),
("c19-logs/harness-writes-nothing-real", testHarnessWritesNothingReal),
```

  - `cap-keeps-the-newest`: append 9 entries of exactly 1 048 576 bytes each (65 536 lines of `"e<k> line-<5 digits>\n"` padded to 16 bytes, k = 1…9). File size `<= 8 388 608`; the last line is `e9 line-65535`; the first line starts with `[log-rollover] older entries removed; retained newest `; the second line matches `^e\d line-\d{5}$` (a whole line, not a fragment); no line starts with `e1 `.
  - `oversized-entry`: one 2 097 152-byte entry into an empty file leaves a file of exactly 1 048 576 bytes that ends with the entry's last byte.
  - `rotate-keeps-one-previous`: write `session-1\n` to `core`; `rotate` returns true; write `session-2\n`; rotate; write `session-3\n`. Previous contains `session-2` only, current `session-3` only, and `session-1` is in neither.
  - `rotate-skips-an-empty-log`: previous holds `crash-session\n`, current is empty; `rotate` returns false and previous still reads `crash-session\n`.
  - `registry`: `LogSources.all(directory: "/d").map(\.id) == ["shell", "core", "core-previous"]`; paths `"/d/CoreVideoPro-shell.log"`, `"/d/CoreVideoPro-core.log"`, `"/d/CoreVideoPro-core.previous.log"`; entries as listed above.
  - `bundle-reads-every-source`: three logs each holding one distinct line; `SupportBundle.write` (destination under `d`) has all three entries in `includedFiles`, each containing its line. Delete the previous log and export again: `manifest.txt` contains `[skipped] core-previous-log-tail.txt: not found at ` and the export does not throw.
  - `harness-writes-nothing-real`: `CoreLog.startSession()` returns false; `CoreLog.startSession(directory: d)` returns true and creates nothing outside `d`.
- [ ] **Step 2: Run red** (filter `c19-logs`; compile failure). **Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; selfcheck** (`DiagnosticsSelfCheck` seeds two logs at `M/Diagnostics.swift:822-823`; it must pass with the new input field).
- [ ] **Step 5: Commit** `feat(mac-logs): 8 MiB cap, one previous core session, one registry of log files (OPS-47)`.

### Task 2 (Lane B): The `share` profile and the corpus

**Files:**
- Create: `M/PersonalRedaction.swift` (`RedactionProfile`, `PersonalFacts`, `PersonalScrubber`, `PeopleLedger`, `ExportRedaction`)
- Modify: `M/AppModel.swift` (three emitters at `:2462`, `:3472`, `:4444`; feed the ledger from `applyZoom` where the roster is rebuilt), `M/Diagnostics.swift` (the bundle calls `ExportRedaction` with `.local`, output unchanged; the note under the Export button at `:1642-1646` becomes sentence S14; the manifest's REDACTION block gains the line `  Guest names, meeting IDs and file paths are KEPT in this bundle. Read it before sending it on.`)
- Create: `M/ShellTestsC19Redaction.swift` (`c19RedactionCases`); Modify: `M/ShellTests.swift` (append `+ c19RedactionCases`)

**Route:** implementer opus — redaction, and regexes that must stay linear on hostile input; reviewer opus, adversarial — plus the fable pass in Task 14.

**What is stripped, what is kept, and why**

| Field | `local` (support bundle) | `share` (crash zip, anything uploaded) | Why |
|---|---|---|---|
| RTMP stream key (field, URL path, each frozen copy) | stripped | stripped | Credential. Existing three layers |
| SRT passphrase; SRT Stream ID of 6+ characters; HLS ingest URL path | stripped | stripped | Credential or can be one (`M/SupportBundleSecrets.swift:21-28,65-78`) |
| URL user:password; secret query parameters | credential stripped, scheme and host kept | same | The host names the service, which is diagnostic |
| Zoom OAuth access and refresh tokens, per-join ZAK, SDK JWT, Bearer headers, control token, ingest key | stripped | stripped | Credential |
| Meeting passcode, `?pwd=` in a link | stripped | stripped | Credential |
| Meeting ID | kept | **stripped** → `[meeting]` | Owner: stripped from uploads. Kept locally: `shell-state.json` already carries it and support uses it |
| Guest and operator display names | kept | **stripped** → `[name]` | Owner: stripped from uploads. Kept locally for the same reason |
| E-mail-shaped text | kept | **stripped** → `[email]` | Zoom display names are often e-mail addresses; same class as a name |
| File paths | kept verbatim | home-folder user name → `/Users/USER`; the rest of the path kept | CLAUDE.md: paths are not secrets and carry the diagnostic value. The user name is personal, so it does not leave |
| Participant ids, slot numbers, scene ids, source ids | kept | kept | Not personal by themselves; the lines are useless without them |

**Interfaces:**
- `enum RedactionProfile { case local, share }`
- `struct PersonalFacts: Equatable { var names: [String] = []; var meetingIds: [String] = []; var homeDirectory = NSHomeDirectory(); var accountNames: [String] = [] }`
- `enum PersonalScrubber { static let namePlaceholder = "[name]"; static let meetingPlaceholder = "[meeting]"; static let emailPlaceholder = "[email]"; static func scrub(_ text: String, facts: PersonalFacts) -> String; static func redact(_ value: Any, facts: PersonalFacts) -> Any; static func isPersonalKey(_ key: String) -> Bool; static func carries(_ text: String, facts: PersonalFacts) -> Bool }`
- `enum ExportRedaction { static func lines(_ text: String, profile: RedactionProfile, literals: [String], floor: [String]?, facts: PersonalFacts) -> String; static func json(_ value: Any, profile: RedactionProfile, literals: [String], floor: [String]?, facts: PersonalFacts) -> Any }` — `Redactor` first, then (for `.share`) `PersonalScrubber`.
- `struct PeopleLedger { static func defaultPath() -> String /* beside telemetry-consent.json: …/CoreVideoPro/people-ledger.json */; init(path: String); func load() -> [[String]] /* newest session first, at most 2 */; func noteSession(start: Date); func add(names: [String]); func facts(meetingIds: [String]) -> PersonalFacts }` — file mode 0600, at most 2 sessions and 500 names a session, written off the main thread, never read or written under the harness unless a path is injected. It is used only to remove those names; no export ever includes it.
- `AppModel.personalFacts() -> PersonalFacts`: names = ledger (this session and the last) + current roster + slot names + `displayName` + `NSFullUserName()`; meetingIds = `joinMeetingId` + `recentMeetings` (the same fields `SupportBundleSecrets.storedHeld` reads, `M/SupportBundleSecrets.swift:113-119`); accountNames = `[NSUserName()]`.

`PersonalScrubber.scrub` rules, in this order:
1. **Home folder:** `/Users/<segment>` → `/Users/USER` unless the segment is `USER` or `Shared` (the draft's `IpsSanitizer.scrubPath`, `D/CrashReports.swift`), also inside `file://` URLs and with `%20`-style encoding in the segment.
2. **E-mail:** `[A-Za-z0-9._%+-]{1,64}@[A-Za-z0-9.-]{1,253}\.[A-Za-z]{2,24}` → `[email]`, anchored with a lookbehind so a long run costs one pass.
3. **Meeting IDs:** (a) each known id, digits only, with one optional space or hyphen between any two digits; (b) the digits after `zoom.us/j/`, `/w/`, `/s/`, `/wc/join/` and `zoommtg://…confno=`; (c) the value after `meetingId`, `meetingNumber`, `joinMeetingId`, `confno` followed by `:` or `=`; (d) the token after the literal `joining meeting `; (e) backstop: any standalone run of 9, 10 or 11 digits, and the grouped forms `ddd ddd dddd`, `ddd dddd dddd`, `ddd-ddd-dddd`, `ddd-dddd-dddd`, where standalone means not next to another digit, letter, `.`, `/`, `-` or `_`.
4. **Names:** each known name of 4+ characters through `LiteralScrubber` (so escaped and URL-encoded copies match); each whitespace-separated part of 3+ characters as a whole word, case-insensitive. A name part under 3 characters cannot be removed by identity; the sign-off records that limit.
5. `redact` (JSON walk) also replaces the value of a key that `isPersonalKey`: after lower-casing and dropping `_` and `-`, exactly one of `displayname`, `username`, `participantname`, `screenname`, `email`, `meetingid`, `meetingnumber`, `joinmeetingid`, `recentmeetings`, `meetingtopic`, `topic`. A bare `name` is not personal by name (scene and device names are diagnostic); a guest's name under `name` is caught by rule 4.

Emitter changes (the logs should not carry people in the first place):
- `:4444` becomes `multiview cue → input <slotId> (<slot.kind>/<slot.sourceId>)`, the form the swap line already uses (`M/StudioSceneEditing.swift:210-214`).
- `:2462` becomes `zoom-snapshot keys: <sorted keys> participants=<count>`.
- `:3472` keeps the meeting ID (local value) and is removed from `share` output by rules 3a and 3d.

- [ ] **Step 0: Audit the core and engine for people in logs.** Run `git grep -n -E "GetUserName|userName|displayName|meetingNumber|meeting_number" origin/main -- native/src native/zoom-engine/engine | grep -E "cerr|fprintf|nativeLogf|NSLog|printf"` and read each hit. **[unverified]** today: the planner's narrower search found none. Record the result in the PR. Any hit is a stop-and-report (Global Constraints).
- [ ] **Step 1: Failing tests**

```swift
("c19-redaction/corpus-local", testCorpusLocalProfile),
("c19-redaction/corpus-share", testCorpusShareProfile),
("c19-redaction/share-keeps-diagnostics", testShareKeepsDiagnostics),
("c19-redaction/ledger-carries-last-session", testLedgerCarriesLastSession),
("c19-redaction/personal-pass-is-linear", testPersonalPassIsLinear),
("c19-redaction/json-walk-personal-keys", testJsonWalkPersonalKeys),
("c19-redaction/emitters-carry-ids-not-names", testEmittersCarryIdsNotNames),

enum C19Corpus {
    static let streamKey = "live_839201_Xy7SECRETkeyQ2"
    static let srtPassphrase = "srt-passphrase-SECRET"
    static let urlPassword = "hunter2SECRETpw"
    static let accessToken = "AccessTokenSECRET0123456789abcdefGHIJ"                       // Diagnostics.swift:780
    static let zak = "eyJhbGciOiJIUzI1NiJ9.eyJ1c2VySWQiOiJTRUNSRVQtWkFLIn0.k9dQsecretSIG"  // :776
    static let sdkJwt = "eyJ0eXAiOiJKV1QifQ.eyJhcHBLZXkiOiJTRUNSRVQifQ.abcSECRETsig"       // :777
    static let passcode = "Zoom-Passcode-SECRET-9911"                                      // :779
    static let ingestKey = "c19-test-ingest-key-0000-not-a-real-key"
    static let meetingId = "98765432101"
    static let guest = "Dana Reyes"
    static let email = "dana.reyes@example.org"
    static let home = "/Users/danareyes"
    static let secrets = [streamKey, srtPassphrase, urlPassword, accessToken, zak, sdkJwt, passcode, ingestKey]
    static let personal = [meetingId, "987 6543 2101", guest, "Reyes", email, "danareyes"]
    static let facts = PersonalFacts(names: [guest], meetingIds: [meetingId], homeDirectory: home, accountNames: ["danareyes"])
    /// One line per real emitter or field (source cited); the test builds the three shell lines
    /// by calling the same string expression the emitter uses, not by typing them.
    static let lines: [String] = [
        "2026-12-03 19:02:11 +0000 joining meeting \(meetingId)",                                    // AppModel.swift:3472
        "2026-12-03 19:02:12 +0000 joining meeting https://zoom.us/j/\(meetingId)?pwd=\(passcode)",   // same emitter, a pasted link
        "2026-12-03 19:02:30 +0000 multiview cue → input 3 (\(guest))",                               // :4444 before this task
        "2026-12-03 19:02:31 +0000 role: Host 7 -> 8 by=operator",                                   // feat/mac-role-route-targets
        "2026-12-03 19:02:40 +0000 telemetry: TelemetryConfig(endpointHost: telemetry.corevideo.io, apiKey: set, enabled: true)", // :7130
        "2026-12-03 19:03:00 +0000 support bundle exported to \(home)/Library/Application Support/CoreVideoPro/support-bundles/corevideo-support-20261203-190300.zip", // Diagnostics.swift:1689
        "[rtmp] connect rtmp://a.rtmp.youtube.com/live2/\(streamKey)",
        "[srt] open srt://ingest.example:9000?streamid=publish/show1&passphrase=\(srtPassphrase)",
        "[hls] PUT https://user:\(urlPassword)@origin.example/live/program.m3u8",
        "[zoom] Authorization: Bearer \(accessToken)",
        "{\"type\":\"zoom-join\",\"payload\":{\"meetingNumber\":\"\(meetingId)\",\"displayName\":\"\(guest)\",\"userZak\":\"\(zak)\",\"sdkJwt\":\"\(sdkJwt)\"}}", // AppModel.swift:3457-3461,3487
        "[zoom-engine] ignoring unknown command 'x'",                                                // main-macos.mm:2870
        "user \(email) joined as \(guest); meeting 987 6543 2101",
        "X-Ingest: \(ingestKey)",
        "recording \(home)/Movies/CoreVideo/show-2026-12-03.mov frames 123456789012 dropped 0",
    ]
}
```

  - `corpus-local`: `ExportRedaction.lines(joined, profile: .local, literals: C19Corpus.secrets, floor: nil, facts: C19Corpus.facts)` contains none of `C19Corpus.secrets`; contains every entry of `C19Corpus.personal` (the local bundle keeps people and meeting IDs); contains `a.rtmp.youtube.com`, `ingest.example`, `origin.example`, and the path `/Users/danareyes/Movies/CoreVideo/show-2026-12-03.mov` verbatim. Then the same text placed in a JSON tree under keys `lastError`, `streamKey`, `keyPhase` and run through `ExportRedaction.json(.local)`: `streamKey` reads `present-[redacted]`, `keyPhase` is unchanged, no secret anywhere.
  - `corpus-share`: the same call with `.share` contains none of `C19Corpus.secrets` and none of `C19Corpus.personal`; contains `joining meeting [meeting]`, `[name]`, `[email]`, `/Users/USER/Movies/CoreVideo/show-2026-12-03.mov`, `/Users/USER/Library/Application Support/CoreVideoPro/support-bundles/`. `PersonalScrubber.carries(output, facts:)` is false. Repeat with each personal value JSON-escaped (`Dana \"D\" Reyes` as the name) and percent-encoded (`Dana%20Reyes`): still absent.
  - `share-keeps-diagnostics`: these survive `.share` unchanged: `role: Host 7 -> 8 by=operator`; `2026-12-03 19:02:11 +0000`; `frames 123456789012` (12 digits); `dropped 0`; `subscribed 6; live frames 12345678` (8 digits); `slot3=zoom/16778240`; `apiKey: set`; `0x887A0006`; `corevideo-support-20261203-190300.zip`; `a1b2c3d4-0000-4000-8000-123456789012` (a UUID); `/Volumes/ShowDrive/rec/1234567890.mov` (digits inside a path).
  - `ledger-carries-last-session`: ledger at a temp path; `noteSession`, `add(["Dana Reyes"])`; a second `PeopleLedger(path:)` (the next launch) `noteSession`, `add(["Lee Okafor"])`; `facts(meetingIds: []).names` contains both; after a third `noteSession` it contains `Lee Okafor` and not `Dana Reyes`; the file's POSIX permissions are `0o600`; `add` with 600 names keeps 500.
  - `personal-pass-is-linear`: `scrub` on 1 048 576 `a` characters, on 262 144 repetitions of `1 2 3 `, and on 100 000 repetitions of `a@` each finish inside 2 s (the bound `bundle-secrets/large-input` uses for the same reason).
  - `json-walk-personal-keys`: `redact(["displayName": "Zed", "user_name": "Q", "name": "Wide shot", "meetingNumber": 98765432101, "keyPhase": "x"], facts: PersonalFacts())` gives `[name]`, `[name]`, `Wide shot`, `[meeting]`, `x`.
  - `emitters-carry-ids-not-names`: drive `cueModel()` through the multiview cue with a slot named `Dana Reyes` and capture `ShellLog` lines through the existing harness line box (`M/ShellTestsTelemetry.swift:317-318`); no captured line contains `Dana` and one equals `multiview cue → input 3 (zoom/16778240)` for a slot of that kind and source id. Apply a Zoom snapshot with two participants: the logged line ends `participants=2`.
- [ ] **Step 2: Run red** (compile failure, then `corpus-share` fails on the meeting ID). **Step 3: Implement.**
- [ ] **Step 4: Run green; full suite.** Every `bundle-secrets/*` case (`M/ShellTestsBundleSecrets.swift:10-28`) stays green unchanged: the `.local` profile is today's output.
- [ ] **Step 5: Mutation checks, recorded in the PR.** Each makes a named test red: skip rule 3e → `corpus-share`; run the personal pass before `Redactor` → `corpus-share` (the `?pwd=` line); make rule 3e ignore the "not next to" guard → `share-keeps-diagnostics`.
- [ ] **Step 6: Commit** `feat(mac-redaction): share profile strips guest names, meeting IDs, e-mail and the home-folder user name`.

### Task 3 (Lane B): Nothing reaches an export without the redactor; every held secret is registered

**Files:**
- Modify: `M/SupportBundleSecrets.swift` (`environmentNames` becomes internal and gains `"COREVIDEO_TELEMETRY_API_KEY"`; `Held` gains `sessionTokens: [String]`; add `coveredKeychainAccounts`), `M/AppModel.swift` (`sessionJoinTokens: [String]`, appended at `:3486` with every token-typed field of the join credentials; passed in `liveSecretLiterals()` at `:7509`)
- Test: `M/ShellTestsC19Redaction.swift`

**Route:** implementer opus — credentials and the tests that guard them; reviewer opus — a wrong allow-list here silently narrows the secret list.

**Interfaces:**
- `SupportBundleSecrets.Held.sessionTokens: [String]` — every per-join token the shell sent this session (memory only, never persisted, cleared only at quit).
- `SupportBundleSecrets.coveredKeychainAccounts: Set<String> = ["rtmp", "srt-passphrase", "tokens", "youtube-api-key", "twitch-credentials"]`.
- `enum ExportAudit { static func logPathLiterals(inSources root: URL) -> [(file: String, line: Int, text: String)]; static func keychainAccounts(inSources root: URL) -> Set<String>; static func exportReaders(inSources root: URL) -> [(file: String, line: Int)] }` — test-only scanners over `M/*.swift` located from `#filePath` (the pattern at `M/ShellTests.swift:314`), skipping files named `ShellTests*`, `ControlApiTests*` and `*Tests.swift`.

- [ ] **Step 0: Read `ZoomOAuth.ensureJoinCredentials` and its result type** (`M/ZoomOAuth.swift`) and list every field that is a token. **[unverified]**: only `userZak` was read by the planner (`M/AppModel.swift:3486`). Register each field found.
- [ ] **Step 1: Failing tests**

```swift
("c19-redaction/log-paths-only-in-registry", testLogPathsOnlyInRegistry),
("c19-redaction/exporters-read-logs-through-registry", testExportersReadThroughRegistry),
("c19-redaction/a-new-source-is-redacted-by-construction", testNewSourceIsRedacted),
("c19-redaction/keychain-accounts-are-covered", testKeychainAccountsCovered),
("c19-redaction/session-zak-and-ingest-key-are-literals", testSessionTokensAreLiterals),
```

  - `log-paths-only-in-registry`: `ExportAudit.logPathLiterals` reports every string literal that contains `Library/Logs` or ends in `.log`. Expected: every hit is in `LogSources.swift`. The failure message is the sentence `A log file path was added outside LogSources.swift at <file>:<line>. Add it to LogSources.all so exports redact it.` Self-test in the same case: the scanner run over a temporary file containing `let p = "/x/Library/Logs/New.log"` returns one hit.
  - `exporters-read-logs-through-registry`: `ExportAudit.exportReaders` reports every call of `LogTail.read(`, `FileHandle(forReadingAtPath:`, `FileHandle(forReadingFrom:` and `String(contentsOfFile:` in `Diagnostics.swift`, `CrashReports.swift`, `CrashReportArchive.swift`. Allowed set, exactly: `LogTail.read` inside `LogExport.tail` (in `LogSources.swift`, so zero hits in the three files), the crash-report read in `CrashReportArchiveBuilder.readReport`, and the verification re-read of the writer's own output in `SupportBundle.write`. Any other hit fails naming the file and line. (Lane C's files do not exist when Lane B lands; the scanner skips a missing file and Task 5 re-runs this case.)
  - `a-new-source-is-redacted-by-construction`: a fourth `LogSource(id: "new-source", path: d + "/new.log", bundleEntry: "new-source-log-tail.txt")` whose file holds every line of `C19Corpus.lines`; `SupportBundle.write` with `logSources: LogSources.all(directory: d) + [new]`, `knownSecretLiterals: C19Corpus.secrets`. The entry is included; no file in the bundle folder contains any of `C19Corpus.secrets`; `literalHits == 0`.
  - `keychain-accounts-are-covered`: `ExportAudit.keychainAccounts` (every string literal passed as `account:` and every `static let …Account = "…"`) is a subset of `coveredKeychainAccounts`; equal to it today. Failure message: `Keychain account "<name>" is not registered in SupportBundleSecrets. Add its value to literals(_:) and its name to coveredKeychainAccounts.` Self-test over a temporary file with `KeychainStore(service: "s", account: "ndi-passphrase")`: one uncovered account.
  - `session-zak-and-ingest-key-are-literals`: `SupportBundleSecrets.literals(Held(sessionTokens: [C19Corpus.zak]), environment: ["COREVIDEO_TELEMETRY_API_KEY": C19Corpus.ingestKey])` contains both. On a model with `quitRequestForTesting` set, append `C19Corpus.zak` to `sessionJoinTokens`; `liveSecretLiterals()` contains it. A bundle whose shell log holds the line `engine: join payload userZak=\(C19Corpus.zak)` and `X-Ingest: \(C19Corpus.ingestKey)` contains neither value.
- [ ] **Step 2: Run red.** `log-paths-only-in-registry` must be red before Task 1's refactor is on the branch and green after; if Lane A has not merged into the lane's base, rebase first.
- [ ] **Step 3: Implement.** **Step 4: Run green; full suite.**
- [ ] **Step 5: Mutation checks.** Add `static let path2 = NSHomeDirectory() + "/Library/Logs/x.log"` to `AppModel.swift` → `log-paths-only-in-registry` red. Remove `"tokens"` from `coveredKeychainAccounts` → `keychain-accounts-are-covered` red. Revert both.
- [ ] **Step 6: Commit** `test(mac-redaction): a new log file or Keychain item fails the suite until it is registered; join tokens and the ingest key are known literals`.

### Task 4 (Lane C): Crash-report scanner, offer-once store and `.ips` sanitizer on main

**Files:**
- Create: `M/CrashReports.swift` (start from `git show origin/mac-control-phase4-crash:mac-shell/Sources/CoreVideoProShell/CrashReports.swift`), `mac-shell/Tests/Fixtures/crash/CoreVideoProShell-fixture.ips` (from the draft, unchanged)
- Create: `M/ShellTestsC19Crash.swift` (`c19CrashCases`, starting from the draft's first seven cases and `crash/sanitize-redacts-kept-free-text`, `crash/sanitize-redacts-keys-without-collisions`, `crash/long-text-omitted-not-scanned`, renamed `c19-crash/…`); Modify: `M/ShellTests.swift` (append `+ c19CrashCases`)

**Route:** implementer opus — the draft's redaction code is re-pointed at main's matcher, where a wrong merge narrows the list silently; reviewer opus.

Do not rebase the draft branch (317 commits behind; its edits to `AppModel.swift` and `Diagnostics.swift` no longer apply and must not be kept). Take the new files and change them as below.

**Interfaces** (as the draft unless marked):
- `struct CrashReportFile: Equatable { var path: String; var processName: String; var lastWrite: Date; var length: Int64 }`
- `struct CrashFS { var list: (String) throws -> [String]; var attributes: (String) -> (Date, Int64)?; static let real: CrashFS }`
- `enum CrashReportScanner { static let monitoredProcesses = ["CoreVideoProShell", "corevideo-native", "corevideo-zoom-engine", "corevideo-plugin-host", "corevideo-browser-host"]; static func processName(forFile:) -> String?; static func scan(directories: [String], after: Date, fs: CrashFS = .real) -> [CrashReportFile]; static func defaultDirectories() -> [String] }` — `defaultDirectories` becomes the only place that names `Library/Logs/DiagnosticReports`; `M/Diagnostics.swift:512,1614` read it.
- `final class CrashReportWatermarkStore` (`firstRunLookback` 3 days, same JSON as Windows) and `enum CrashReportOffer { static func scanAndAdvance(directories:store:now:fs:) -> [CrashReportFile] }`.
- **Changed:** `enum IpsSanitizer { static func sanitizeChecked(_ ips: Data, literals: [String], floor: [String]? = nil, facts: PersonalFacts) -> Outcome; enum Outcome: Equatable { case clean(Data), unreadable, literalSurvived, personalSurvived } }`. `scrub` calls `ExportRedaction.json(.share, …)` on the allow-listed tree; `carriesLiteral` becomes `!LiteralScrubber(literals).spans(text).isEmpty` over every key and string (delete every use of the draft's `Redactor.literalForms`, which main does not have); the final check also calls `PersonalScrubber.carries`. `scrubPath` moves to `PersonalScrubber` rule 1.
- The camera extension is not added to `monitoredProcesses`: whether its reports reach the user's folder is **[unverified]** (owner step 6).

- [ ] **Step 1: Port the ten tests first and add three**

```swift
("c19-crash/sanitize-strips-people", testSanitizeStripsPeople),
("c19-crash/sanitize-uses-mains-matcher", testSanitizeUsesMainsMatcher),
("c19-crash/harness-never-scans-real-folders", testHarnessNeverScansRealFolders),
```

  - `sanitize-strips-people`: the fixture with `asi` free text replaced by `"joining meeting 98765432101 for Dana Reyes"` and one `usedImages[].path`-less image `name` of `/Users/danareyes/x.dylib`; outcome `.clean`, and the clean text contains none of `98765432101`, `Dana`, `Reyes`, `danareyes`, and contains `/Users/USER/x.dylib`.
  - `sanitize-uses-mains-matcher`: literal `a/b"c d` placed in `exception.message` as JSON writes it (`a\/b\"c d`) and percent-encoded (`a%2Fb%22c%20d`): outcome `.clean` with neither spelling present (the draft's two-form list misses the second).
  - `harness-never-scans-real-folders`: under the harness `CrashFS.real.list(CrashReportScanner.defaultDirectories()[0])` is not reachable: `AppModel.startCrashOffer()` (Task 7) with no injected directories returns without scanning; asserted here by a counter on an injected `CrashFS` that stays 0.
  - Kept from the draft, values unchanged: `name-match` (`corevideo-native-tests-2026-11-20-101500.ips` is not `corevideo-native`), `scan-order-and-watermark`, `offer-once`, `watermark-first-run` (3 days), `sanitize-drops-identity` (no `crashReporterKey`, `bootSessionUUID`, `userID`, `incident`), `sanitize-keeps-symbolication`, `sanitize-garbage-is-nil`.
- [ ] **Step 2: Run red** (compile failure on `facts:` and `literalForms`). **Step 3: Implement the changes above.**
- [ ] **Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-crash): crash-report scanner, offer-once store and allow-list sanitizer, on main's secret matcher and the share profile`.

### Task 5 (Lane C): The crash archive (local zip, `share` profile)

**Files:**
- Create: `M/CrashReportArchive.swift` (builder only; start from the draft's `CrashArchiveRequest`, `CrashArchiveResult`, `CrashReportArchiveBuilder`; the uploader and coordinator are Tasks 12-13)
- Test: `M/ShellTestsC19Crash.swift`

**Route:** implementer opus — this is the byte stream that may later leave the Mac; reviewer opus, adversarial.

**Interfaces:**
- `struct CrashArchiveRequest { var reports: [CrashReportFile]; var logSources: [LogSource]; var launchTime: Date; var maxTotalBytes: Int64 = 24 << 20; var logTailBytes: Int64 = 2 << 20; var appVersion: String; var knownSecretLiterals: [String] = []; var floorSecretLiterals: [String]? = nil; var personal = PersonalFacts() }`
- `struct CrashArchiveResult: Equatable { var zipPath: String; var zipLength: Int64; var included: [String]; var skipped: [String]; var manifestText: String }`
- `enum CrashReportArchiveBuilder { static func selectLogSources(_ all: [LogSource], newestReport: Date, launchTime: Date) -> [LogSource]; static func readReport(_ path: String) -> Data?; static func build(zipPath: String, request: CrashArchiveRequest, now: Date) throws -> CrashArchiveResult }`

Behaviour: `selectLogSources` returns `shell` always, plus `core-previous` when `newestReport < launchTime` (the crash was in an earlier run), else `core`. Entries: `manifest.txt`, `dumps/<report name>` (sanitized), `logs/<source id>.txt` (tail through `LogExport.tail`, the partial first line dropped, lines over 8192 bytes replaced by `[line omitted: <n> characters]`, then `ExportRedaction.lines(.share)`). The support bundle is not included (it keeps paths and people): the manifest says `Skipped: support-bundle.json — not included (it keeps local file paths and names, which never leave this Mac)`. Final check per entry: an entry that still matches a secret literal or `PersonalScrubber.carries` is withheld and the manifest says `withheld: redaction check failed` without quoting the value. The manifest names files, never directories. Budget and largest-first selection as Windows (`MC/CrashReportArchiveBuilder.cs:117-135`). Zipped with `/usr/bin/ditto -c -k` from a staging folder under the temporary directory, removed afterwards.

- [ ] **Step 1: Failing tests** (ported from the draft with `c19-crash/` names: `archive-log-tail-redacted`, `archive-log-tail-cut-mid-secret`, `archive-entries-and-manifest`, `archive-budget-largest-first`, `archive-single-oversized`, `archive-known-literal-scrubbed`, `archive-withholds-entry-with-literal`, `escaped-literal-inside-a-text-line`), plus:

```swift
("c19-crash/archive-picks-previous-log", testArchivePicksPreviousLog),
("c19-crash/archive-strips-last-sessions-people", testArchiveStripsLastSessionsPeople),
("c19-crash/archive-corpus-end-to-end", testArchiveCorpusEndToEnd),
```

  - `archive-picks-previous-log`: `selectLogSources(all, newestReport: t0 - 60, launchTime: t0).map(\.id) == ["shell", "core-previous"]`; with `newestReport: t0 + 60` it is `["shell", "core"]`. Built zip (unpacked with `ditto -x -k` into a temp folder) holds `logs/core-previous.txt` containing the line `session-1 marker` and no `logs/core.txt`.
  - `archive-strips-last-sessions-people`: a ledger that learned `Dana Reyes` in a previous `PeopleLedger` instance; a new instance supplies `facts`; `core-previous` holds `[zoom] roster add 16778240 Dana Reyes` (a line of the shape Step 0 of Task 2 audits for). No unpacked file contains `Dana` or `Reyes`; `logs/core-previous.txt` contains `[zoom] roster add 16778240 [name]`.
  - `archive-corpus-end-to-end`: shell log = `C19Corpus.lines`; one synthetic report built from the fixture. For every unpacked file and for the raw zip bytes: no entry of `C19Corpus.secrets` or `C19Corpus.personal`, searched raw, percent-encoded, JSON-escaped and base64-encoded (of the UTF-8 value). `result.zipLength <= 24 << 20`. `manifestText` contains no `/Users/` and no `/var/folders/`.
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; re-run `c19-redaction/exporters-read-logs-through-registry`** (it now sees this file).
- [ ] **Step 5: Mutation checks.** Build with `.local` instead of `.share` → `archive-corpus-end-to-end` red. Remove the final check → `archive-withholds-entry-with-literal` red. Always select `core` → `archive-picks-previous-log` red.
- [ ] **Step 6: Commit** `feat(mac-crash): local crash-report zip in the share profile, with the previous session's core log`.

### Task 6 (Lane C): The on-air hold

**Files:**
- Create: `M/OnAirHold.swift`
- Modify: `M/AppModel.swift` (add `func onAirFacts() -> OnAirFacts` beside `quitOutputs`)
- Test: `M/ShellTestsC19Crash.swift`

**Route:** implementer sonnet — one pure function with every row listed; reviewer opus — it is the rule that keeps heavy work off a live show.

**Interfaces:**
- `struct OnAirFacts: Equatable { var outputs = QuitOutputs(); var meetingState = "idle"; var ndiOutputActive = false }`
- `enum OnAirHold { enum Decision: Equatable { case clear, hold(String) }; static let settleSeconds: TimeInterval = 10; static let quietMeetingStates: Set<String> = ["", "idle", "ended", "error"]; static func decide(_ facts: OnAirFacts) -> Decision; static func mayRun(_ facts: OnAirFacts, clearSince: Date?, now: Date) -> Bool }`

Rules, first match wins: `QuitGuardPolicy.recordingLive(outputs)` → `.hold("recording")`; `QuitGuardPolicy.streamLive(outputs)` → `.hold("streaming")`; `ndiOutputActive` → `.hold("sending NDI")`; `meetingState` not in `quietMeetingStates` → `.hold("in a meeting")`; else `.clear`. An unknown meeting state holds (fail closed). `mayRun` is true only when `decide` is `.clear` and `clearSince` is at least `settleSeconds` before `now`; a nil `clearSince` is false.

- [ ] **Step 1: Failing tests** (`c19-hold/*`)
  - `c19-hold/table`: default facts → `.clear`; `recordingDesired true` → `.hold("recording")`; `recordingStatus "finalizing"` → `.hold("recording")`; `recordingStatus "unknown"` → `.hold("recording")`; `streamingDesired true` → `.hold("streaming")`; `streamStatus "stopping"` → `.hold("streaming")`; `ndiOutputActive true` → `.hold("sending NDI")`; `meetingState` `"in_meeting"`, `"in-meeting"`, `"joining"`, `"reconnecting"`, `"some-new-state"` → `.hold("in a meeting")`; `"ended"`, `"error"`, `"idle"`, `""` → `.clear`; recording and in a meeting together → `.hold("recording")`.
  - `c19-hold/settle`: clear facts, `clearSince: now - 9.9` → false; `now - 10` → true; `clearSince: nil` → false; held facts with `clearSince: now - 60` → false.
  - `c19-hold/model-facts`: on `takeModel(FakeTakeCore())`, `applyZoomForTesting(["meetingState": "in_meeting"])` → `OnAirHold.decide(model.onAirFacts()) == .hold("in a meeting")`; then `["meetingState": "ended"]` → `.clear`.
- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-crash): on-air hold decision (recording, streaming, NDI, meeting; 10 s settle)`.

### Task 7 (Lane C): The crash offer: bar, Help menu, local actions

**Files:**
- Create: `M/CrashOffer.swift` (`CrashPendingStore`, `CrashOfferState`, `CrashOfferCopy`, the `AppModel` extension, `CrashBarView`, `CrashReportsWindow`)
- Modify: `M/AppModel.swift` (`@Published var crashOffer: CrashOfferState?`, `var crashPending: [CrashReportFile]`, `launchTime`; call `startCrashOffer()` where `startTelemetry()` is called), `M/ShellApp.swift` (bar as a top overlay on the content area; `CommandGroup(replacing: .help)` with `Crash Reports…`; a single-instance `Window("Crash Reports", id: "crash-reports")`)
- Test: `M/ShellTestsC19Crash.swift`

**Route:** implementer sonnet — a view and a small state machine over tested parts; reviewer opus — it reads on-air state and must never take a key from the studio.

**Interfaces:**
- `final class CrashPendingStore { init(path: String); static func defaultPath() -> String /* …/CoreVideoPro/crash-pending.json */; static let keepDays = 30; func load(now: Date, exists: (String) -> Bool) -> [CrashReportFile]; func add(_ reports: [CrashReportFile]); func remove(paths: [String]) }` — `load` drops an entry whose file is gone or whose `lastWrite` is more than 30 days old. The watermark file stays byte-compatible with Windows.
- `struct CrashOfferState: Equatable { enum Phase: Equatable { case offered, waitingForShow, building, ready(zipPath: String), failed(String) }; var phase: Phase; var reportCount: Int; var newestProcess: String; var uploadAvailable: Bool }`
- `enum CrashOfferCopy` — the sentences in "New operator sentences", one static per sentence; `static func message(_ state: CrashOfferState) -> String`; `static func buttons(_ state: CrashOfferState) -> [String]`.
- `extension AppModel { func startCrashOffer(directories: [String]? = nil, watermark: CrashReportWatermarkStore? = nil, pending: CrashPendingStore? = nil, fs: CrashFS = .real, now: @escaping () -> Date = Date.init, rescanAfter: TimeInterval = 20); func saveCrashReport(); func deferCrashOffer(); func dismissCrashBar(); func crashHoldTick() }`

Behaviour:
- `startCrashOffer` runs once per process, off the main thread, after first paint. Under the harness with `directories == nil` it does nothing. It scans (`CrashReportOffer.scanAndAdvance`), adds what it finds to the pending store, and sets `crashOffer` to `.offered` when the pending list is non-empty and something new was found this launch. It scans once more after `rescanAfter` seconds (the OS may still be writing the report) and merges; a directory listing is allowed on air.
- `saveCrashReport` ("Save report"): if `OnAirHold.mayRun` is false the phase becomes `.waitingForShow` and nothing is read; `crashHoldTick()` (called from the existing 1 s model tick) starts the build once `mayRun` is true. The build runs at `.utility` priority off the main thread and ends in `.ready(zipPath:)` (zip under `SupportBundle.defaultRoot`, name `crash-report-<yyyyMMddHHmmss>.zip`) or `.failed(reason)` with the reason through `ExportRedaction.lines(.share)`.
- `deferCrashOffer` ("After the show") and closing the bar hide the bar; the reports stay in the pending store and under **Help > Crash Reports…**, which lists each pending report (process, date) with `Save report` and `Remove from list`.
- In PR 1 `uploadAvailable` is always false. No button says Send.
- The bar is not focusable, declares no keyboard shortcut and no default button; Esc is not handled by it.

- [ ] **Step 1: Failing tests** (`c19-crash/offer-*`)
  - `offer-appears-once`: temp DiagnosticReports folder with one synthetic `corevideo-native-2026-12-03-190000.ips` newer than the watermark; `startCrashOffer(directories: [d], …, rescanAfter: 0.05)`; `spin` until `crashOffer?.phase == .offered`, `reportCount == 1`, `newestProcess == "corevideo-native"`. A second model on the same stores: `crashOffer == nil` (offered once) and `crashPending.count == 1` (still under Help).
  - `offer-rescan-finds-a-late-report`: the folder is empty at the first scan; the file is created before the rescan; the offer appears with `reportCount == 1`.
  - `offer-copy`: for `.offered` with 1 report from `corevideo-native` and `uploadAvailable false`, `message` equals sentence S2 exactly and `buttons == ["Save report", "After the show"]`; for 3 reports the count reads `3 reports`; `.waitingForShow` → S4, buttons `[]`; `.ready` → S5 with the file name, buttons `["Show in Finder"]`; `.failed("disk full")` → S6, buttons `["Try again"]`.
  - `offer-save-waits-for-the-show`: model in a meeting (`applyZoomForTesting(["meetingState": "in_meeting"])`); `saveCrashReport()` → phase `.waitingForShow`; an injected build counter is 0 after `crashHoldTick()` ×20; set `ended`; with the clock advanced 9 s, `crashHoldTick()` → counter 0; advanced 10 s → counter 1 and `spin` until `.ready`; the zip exists under the injected bundle folder.
  - `offer-pending-store`: add two reports; `load` with `exists` false for one returns one; an entry 31 days old is dropped, 29 days kept; `remove(paths:)` empties it.
  - `offer-bar-takes-no-keys`: `CrashOfferCopy` declares no shortcut (source scan of `CrashOffer.swift` for `.keyboardShortcut` and `.defaultAction` finds none), and with the bar shown `TransportKeys` still maps Space to Take on `takeModel` (drive the existing key path used by `M/ShellTests.swift` transport-key cases).
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; lint; snapshots.** `COREVIDEO_SHELL_TAB_SNAPSHOT` of Studio with the bar in `.offered` and in `.waitingForShow`, at 1360 wide. Attach both.
- [ ] **Step 5: Commit** `feat(mac-crash): crash offer bar and Help > Crash Reports…, local only, never while on air (OPS-51 without upload)`.

### Task 8 (Lane D): System readouts (OPS-49)

**Files:**
- Create: `M/SystemResources.swift` (`SystemSample`, `SystemReadout`, `SystemResourceSampler`)
- Modify: `M/AppModel.swift` (`@Published var systemSample: SystemSample?`; start the sampler with the model, never under the harness), `M/StudioFooter.swift` (`FooterTelemetry`: a "System" stat between Feeds and Record), `M/Diagnostics.swift` (a "System" section in `DiagnosePane`)
- Create: `M/ShellTestsC19System.swift` (`c19SystemCases`); Modify: `M/ShellTests.swift` (append `+ c19SystemCases`)

**Route:** implementer sonnet — pure formatting plus three system calls behind a seam; reviewer sonnet — display only. Cost measurement (Step 5): opus on a quiet Mac, results reviewed by the controller.

**Interfaces:**
- `struct SystemSample: Equatable { enum Pressure: String { case ok, warning, critical }; enum Thermal: String { case nominal, fair, serious, critical }; var cpuPercent: Int?; var pressure: Pressure?; var diskFreeBytes: Int64?; var diskVolumeName: String?; var thermal: Thermal? }` — nil means not measured and renders "—" (house law 1, `M/Diagnostics.swift:7-11`).
- `enum SystemReadout { static let lowDiskMinutes = 10.0; static let lowDiskFallbackBytes: Int64 = 5_000_000_000; static func cpuPercent(previous: (busy: UInt64, total: UInt64), current: (busy: UInt64, total: UInt64)) -> Int?; static func line1(_ s: SystemSample) -> String; static func line2(_ s: SystemSample) -> String; static func minutesLeft(freeBytes: Int64, megabitsPerSecond: Double) -> Double; static func isAmber(_ s: SystemSample, recording: Bool, megabitsPerSecond: Double?) -> Bool; static func diagnoseItems(_ s: SystemSample?) -> [DiagItem] }`
- `final class SystemResourceSampler { init(interval: TimeInterval = 2, probe: SystemProbe = .real, recordingFolder: @escaping () -> String?, publish: @escaping (SystemSample) -> Void); func start(); func stop() }` with `struct SystemProbe { var cpuTicks: () -> (busy: UInt64, total: UInt64)?; var pressure: () -> SystemSample.Pressure?; var volume: (String) -> (free: Int64, name: String)?; var thermal: () -> SystemSample.Thermal? }`. `.real` uses `host_statistics(HOST_CPU_LOAD_INFO)`, a `DispatchSource.makeMemoryPressureSource` latch, `URLResourceKey.volumeAvailableCapacityForImportantUsageKey` and `ProcessInfo.thermalState`, all on one utility queue. **[unverified]** against Apple documentation (spec section 11); Step 0 checks each compiles for macOS 13 and returns a value on this Mac.

Format: `line1` = `CPU 41% · Mem OK` (`Mem Warning`, `Mem Critical`; an unmeasured part is `—`); `line2` = `Thermal: serious` when thermal is not nominal, else `Disk 212 GB free` (whole GB, 1 GB = 1 000 000 000 bytes; under 10 GB one decimal). Amber when pressure is not ok, thermal is not nominal, or while recording the free space is under 10 minutes at the recording bitrate (under 5 GB when the bitrate is unknown). Hover text gives exact numbers. The recording bitrate property is **[unverified]**: Step 0 finds the model field the Record card uses and passes it; if none exists the fallback applies and the PR says so. Footer stat width 150; `FooterMasterCard` keeps its 280 minimum at a 1360-wide window (Step 4 proves it by snapshot).

- [ ] **Step 0:** check the four system calls and find the recording folder and bitrate fields (`M/RecordingFolder.swift`, the Recording card in `M/SettingsPane.swift`). Record what was found.
- [ ] **Step 1: Failing tests** (`c19-system/*`)
  - `cpu-from-ticks`: previous `(1000, 4000)`, current `(1410, 5000)` → 41; equal totals → nil; a counter that went backwards → nil.
  - `lines`: sample `(41, .ok, 212_400_000_000, "Macintosh HD", .nominal)` → `"CPU 41% · Mem OK"`, `"Disk 212 GB free"`; thermal `.serious` → line2 `"Thermal: serious"`; free `9_400_000_000` → `"Disk 9.4 GB free"`; all nil → `"CPU — · Mem —"`, `"Disk —"`.
  - `amber`: recording at 50 Mbps with 3_700_000_000 bytes free (`minutesLeft` = 9.87) → amber; 3_800_000_000 (10.13) → not; not recording → not; bitrate nil and 4_900_000_000 while recording → amber; pressure `.warning` → amber; thermal `.fair` → amber.
  - `sampler-publishes-through-the-seam`: a fake probe returning ticks `(1000,4000)` then `(1410,5000)`, interval 0.02; `spin` until a published sample has `cpuPercent == 41`; after `stop()` no further publish in 0.2 s.
  - `diagnose-rows`: `diagnoseItems(nil)` has four rows each with a nil value; with the sample above the values are `"41%"`, `"OK"`, `"212 GB free on Macintosh HD"`, `"nominal"`.
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; lint; `COREVIDEO_SHELL_TAB_SNAPSHOT`** of Studio at 1360 wide (the footer row must not clip) and of Diagnose. Attach both.
- [ ] **Step 5: Measure the cost** on a quiet Mac: the show drill (`python scripts/mac-show-drill.py --seconds 40 --load 8`) with the sampler off and on, two runs each. Pass: sustained fps, dropped frames and delivery identical, render hold within 0.2 ms. Compare the CPU figure with Activity Monitor for 60 s (within 5 points) and the disk figure with Finder. Record hardware, macOS version and run length.
- [ ] **Step 6: Commit** `feat(mac-footer): system readout (CPU, memory pressure, recording-disk space, thermal state) (OPS-49)`.

### Task 9 (Lane E): Triage summary (OPS-46)

**Files:**
- Create: `M/TriageSummary.swift`
- Create: `native-shell/CoreVideoPro.MediaCore.Tests/TriageFixtureExportTests.cs` (writes `contracts/triage.fixtures.json`, the pattern of `TelemetryFixtureExportTests.cs`), `contracts/triage.fixtures.json`
- Modify: `M/Diagnostics.swift` (`SupportBundleInput.triageLines: [String]`; the writer adds `summary.txt` and a top-level `triageLines` array in `shell-state.json`; `DiagnosePane` opens with a "Summary" section with Copy), `M/AppModel.swift` (`supportBundleInput()` fills the lines)
- Create: `M/ShellTestsC19Triage.swift` (`c19TriageCases`); Modify: `M/ShellTests.swift` (append `+ c19TriageCases`)

**Route:** implementer sonnet — a port of `BuildTriageLines` with shared vectors; reviewer sonnet — text only; the bundle writer change is three lines and is re-checked by the Lane B reviewer at integration.

**Interfaces:**
- `struct TriageShellFacts: Equatable { var runtimeLabel: String; var runtimeStatus: String; var coreRestarts: Int; var pendingCrashReports: Int; var system: SystemSample? }`
- `enum TriageSummary { static func commonLines(snapshot: Snap, shell: TriageShellFacts) -> [String]; static func macLines(shell: TriageShellFacts) -> [String]; static func lines(snapshot: Snap, shell: TriageShellFacts) -> [String] }`

Common lines, the Windows sentences verbatim (`MC/SupportBundleBuilder.cs:472-490` and the audio block after it): `Runtime: <label> (<status>)`; `Media core restarts: <n>` only when above 0; `Program scene: <id or none>; render plan: <id or none>`; `Video source: <backing>; subscribed <n>; live frames <n>; stale <n>`; `Output warnings: <n>`; the audio lines under the same conditions. Omitted on the Mac, never faked: `Monitor isolation`, `Monitor inputs`, `Program monitor reader`, `SHM capture preparation`. Mac lines: `Crash reports waiting: <n>` when above 0; `System: <line1>; <line2>` when a sample exists. The snapshot paths each line reads are **[unverified]** on the Mac wire: Windows reads a mapped typed snapshot. Step 0 maps each field to a raw path using a real snapshot.

Every line passes `Redactor.redactLines` with the bundle's literals before it is written (a `lastError` can quote a URL).

- [ ] **Step 0:** capture a real core snapshot (`COREVIDEO_SHELL_SELFCHECK=1` seeds one; or the stub core over stdio) and write the field-to-path table into the PR. A field with no raw path makes its line read `unknown` for that value, as Windows does.
- [ ] **Step 1: Export the vectors on the Mac with the repo's .NET** (`~/.dotnet/dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter TriageFixtureExport`): three vectors, each `{ name, snapshotJson (raw core JSON), runtime {label, status, restartCount}, commonLines[] }`: `idle-no-snapshot`, `program-live-two-sources`, `audio-warning-limiter`. The test builds the bundle through `SupportBundleBuilder` and writes only the lines that are not in the Windows-only set.
- [ ] **Step 2: Failing tests** (`c19-triage/*`)
  - `shared-vectors`: for each vector in `contracts/triage.fixtures.json`, `TriageSummary.commonLines` equals `commonLines` exactly.
  - `windows-only-lines-are-absent`: no produced line starts with `Monitor isolation`, `Monitor inputs`, `Program monitor reader` or `SHM capture preparation`.
  - `mac-lines`: `pendingCrashReports 2` → contains `Crash reports waiting: 2`; 0 → no such line; a sample gives `System: CPU 41% · Mem OK; Disk 212 GB free`.
  - `bundle-carries-summary`: an export has `summary.txt` whose text is the lines joined by `\n`, and `shell-state.json` has `triageLines` equal to the same array; a line containing `rtmp://a.rtmp.youtube.com/live2/\(C19Corpus.streamKey)` is written as `rtmp://a.rtmp.youtube.com/[redacted]`.
- [ ] **Step 3: Run red. Step 4: Implement. Step 5: Run green; full suite; lint; `node contracts/generate.mjs --check`.** Snapshot of Diagnose with the Summary block.
- [ ] **Step 6: Commit** `feat(mac-diagnose): triage summary in Diagnose and the support bundle, held to shared vectors with Windows (OPS-46)`.

### Task 10: Archive dSYMs per release

**Files:**
- Modify: `scripts/release-macos.sh` (after the shell and core builds, before `dist/` is written), `scripts/make-macos-shell-bundle.sh` only if the shell build flags live there
- Create: `scripts/tests/test-release-macos-dsyms.sh`

**Route:** implementer sonnet — a mechanical script change with a dry-run test; reviewer sonnet — the reviewer confirms no signed binary changes (the spec routes this sonnet/sonnet).

**Interfaces:** `dist/macos/<version>/CoreVideoPro-<version>-arm64-dSYMs.zip` holding `CoreVideoProShell.dSYM`, `corevideo-native.dSYM`, `corevideo-zoom-engine.dSYM`, `CoreVideoProCamera.dSYM`; `manifest.json` gains `dsyms: { file, sha256, uuids: { <binary>: <uuid> } }`. The script runs `dsymutil` on the unstripped build products and fails the release (`die`) when a binary's `dwarfdump --uuid` does not match its dSYM's, or a dSYM is missing. The dSYM zip is never placed inside the `.pkg`. Whether the current builds carry debug information is **[unverified]** (no `-g` or dSYM handling was found in either script); Step 0 checks.

- [ ] **Step 0:** on a rehearsal tree, check each of the four binaries for DWARF (`dwarfdump --debug-info <binary> | head`). Record which need `-g` (`swift build -c release -Xswiftc -g`; `-DCMAKE_BUILD_TYPE=RelWithDebInfo` or `-g` in the release flags) and confirm the shipped binaries' sizes and code signatures are checked by the existing audit after the change.
- [ ] **Step 1: Failing test** `scripts/tests/test-release-macos-dsyms.sh`: sources the new function `archive_dsyms <work-dir> <out-zip>` with a fake work dir holding two tiny Mach-O files built by `clang -g` in a temp dir; asserts the zip lists both `.dSYM` folders, the printed UUID map has two entries, and removing one dSYM makes the function exit non-zero with `error: missing dSYM for <name>`.
- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green.**
- [ ] **Step 5: Rehearsal** `scripts/release-macos.sh --skip-notarize` on the release Mac is an owner step (it needs the signing identities); the PR states it was not run by an agent.
- [ ] **Step 6: Commit** `build(mac-release): archive dSYMs per release with a UUID check`.

**PR 1 closes with:** the full check list, the two mutation lists (Tasks 2, 3, 5), the snapshots, the Task 8 measurement, the owner's read of "New operator sentences", and the `fable` whole-branch review.

---

## PR 2: report upload (draft until Task 14 signs)

### Task 11: Key delivery and the upload gate

**Files:**
- Modify: `M/TelemetryPayload.swift` (resolution order; flag), `M/SupportBundleSecrets.swift` (`literals` gains `ingestKey: String? = TelemetryConfig.current.apiKey`), `M/AppModel.swift:7129` (`TelemetryConfig.current`), `M/Diagnostics.swift` (`DiagnosticsSelfCheck` gains the key check)
- Modify: `scripts/make-macos-shell-bundle.sh` (two optional lines in the `Info.plist` heredoc at `:109-134`), `scripts/release-macos.sh` (preflight, proof, manifest field)
- Modify: `CLAUDE.md:105` and `docs/reference/production-endpoints.md` (the sentence "The telemetry API key is never baked" becomes true for Windows only; the owner approves the wording)
- Create: `M/ShellTestsC19Upload.swift` (`c19UploadCases`), `scripts/tests/test-release-macos-ingest-key.sh`; Modify: `M/ShellTests.swift` (append `+ c19UploadCases`)

**Route:** implementer opus — a credential in the signing and release path; reviewer opus — plus the fable pass (Task 14).

**Interfaces:**
- `extension TelemetryConfig { static let infoKeyName = "CVPTelemetryIngestKey"; static let crashUploadFlagName = "CVPCrashUploadEnabled"; static let crashUploadEnvVar = "COREVIDEO_CRASH_UPLOAD"; static func resolve(environment: [String: String], info: [String: Any]) -> TelemetryConfig; static var current: TelemetryConfig { get } }` — a non-blank environment key wins, else the `Info.plist` key; the endpoint rule is unchanged (`:50-55`).
- `enum CrashUploadGate { static func enabled(config: TelemetryConfig, environment: [String: String], info: [String: Any]) -> Bool }` — true only when `config.enabled` and (`info[crashUploadFlagName] as? Bool == true` or `environment[crashUploadEnvVar] == "1"`).
- Release environment: `COREVIDEO_TELEMETRY_API_KEY` (required; must match `^[A-Za-z0-9._-]{16,200}$`), `COREVIDEO_RELEASE_NO_INGEST_KEY=1` (the only way to release without it; `manifest.json` then says `"ingestKeyBaked": false`), `COREVIDEO_CRASH_UPLOAD=1` (bakes the flag; the script dies unless `docs/reference/mac-crash-upload-privacy-signoff.md` contains the line `Status: APPROVED`).

Release script rules: no `set -x` anywhere the key is in scope; the key goes into the heredoc as a shell variable expansion (never on a command line, so it is not in `ps`); it is never echoed; `manifest.json` records only `ingestKeyBaked` and `crashUploadEnabled`. After the app is assembled and signed the script proves, without printing the value: (1) the app's `Info.plist` value equals the environment value; (2) `git grep -F -q -- "$KEY"` over the tree finds nothing, else `die "the ingest key is in the repository"`; (3) `grep -F -q -- "$KEY" manifest.json` finds nothing; (4) `COREVIDEO_SHELL_SELFCHECK=1 "<app>/Contents/MacOS/CoreVideoProShell"` passes, which now includes the check below against the real baked key.

Self-check addition: `DiagnosticsSelfCheck` seeds its shell log with `X-Ingest: <TelemetryConfig.current.apiKey ?? C19Corpus-style fake>`, exports a bundle and a crash zip into its temp folder, and fails with `ingest key present in <entry>` (the entry name only) if the value is found raw, percent-encoded, JSON-escaped or base64-encoded.

- [ ] **Step 1: Failing tests** (`c19-upload/*`)
  - `key-resolution-order`: `resolve(environment: [:], info: [infoKeyName: K])` has `apiKey == K` and `enabled`; environment key `E` with the same info → `E`; a blank environment key (`"  "`) → `K`; neither → `apiKey == nil`, `enabled == false`; `"\(config)"` equals `TelemetryConfig(endpointHost: telemetry.corevideo.io, apiKey: set, enabled: true)` and contains neither `K` nor `E` (`K = C19Corpus.ingestKey`, `E = "c19-test-env-key-1111-not-a-real-key"`).
  - `crash-upload-gate`: key and flag true → true; key, no flag → false; flag, no key → false; key and environment `COREVIDEO_CRASH_UPLOAD=1` → true; flag given as the string `"true"` → false.
  - `ingest-key-never-in-any-export`: config resolved from `info` with `K`; shell log holds `X-Ingest: \(K)`, `Authorization: Bearer \(K)` and `key=\(K)`; build a support bundle and a crash zip; for every file of both and the raw zip bytes: `K` absent raw, percent-encoded, JSON-escaped and base64-encoded; `SupportBundleSecrets.literals(Held(), environment: [:], ingestKey: K)` contains `K`; every harness `ShellLog` line captured during the test lacks `K`.
  - `no-key-in-the-tree`: a scan of `scripts/*.sh` and `mac-shell/**/*.plist` finds no `<key>CVPTelemetryIngestKey</key>` followed by a `<string>` whose content is not a shell variable.
- [ ] **Step 2: Script test** `scripts/tests/test-release-macos-ingest-key.sh` (no build; it runs the preflight and the plist heredoc functions against a temp app folder with the fake key): no key and no opt-out → exit non-zero with `error: COREVIDEO_TELEMETRY_API_KEY is not set`; opt-out → plist has no key and the manifest fragment says `"ingestKeyBaked": false`; key set → `PlistBuddy -c 'Print :CVPTelemetryIngestKey'` equals it and the script's whole stdout and stderr, captured to a file, do not contain it; `COREVIDEO_CRASH_UPLOAD=1` without the sign-off line → exit non-zero with `error: crash upload is not approved`; a key with a `<` in it → exit non-zero with `error: COREVIDEO_TELEMETRY_API_KEY has characters that are not allowed`.
- [ ] **Step 3: Run both red. Step 4: Implement. Step 5: Run green; full suite; selfcheck.**
- [ ] **Step 6: Commit** `feat(mac-release): upload-only ingest key and crash-upload flag injected at release, proven absent from every export`.

### Task 12: The uploader, against a listener the test starts

**Files:**
- Modify: `M/CrashReportArchive.swift` (add `CrashTransport`, `CrashReportUploader` from the draft)
- Test: `M/ShellTestsC19Upload.swift` (with a private `LoopbackServer` built on `NWListener`, bound to `127.0.0.1` port 0)

**Route:** implementer opus — the only code in this plan that opens a connection off the Mac; reviewer opus.

**Interfaces:**
- `typealias CrashTransport = (_ url: URL, _ apiKey: String, _ headers: [String: String], _ body: Data, _ timeout: TimeInterval) async -> TelemetrySendResult`
- `enum CrashReportUploader { static let timeout: TimeInterval = 120; static func crashesURL(_ endpoint: URL) -> URL; static func isLoopback(_ url: URL) -> Bool; static func upload(endpoint: URL, apiKey: String, version: String?, machineClass: String?, reason: String?, zipPath: String, transport: CrashTransport) async -> TelemetrySendResult; static func urlSessionTransport(base: URLSessionConfiguration = .ephemeral, harness: Bool = ShellHarness.isActive, now: @escaping () -> Date = Date.init) -> CrashTransport }`

Wire, identical to Windows (`MC/CrashReportUploader.cs:77-121`): `POST <endpoint>/v1/crashes`, `Authorization: Bearer <key>`, `Content-Type: application/zip`, `X-CoreVideo-Version`, `X-CoreVideo-Machine-Class`, `X-CoreVideo-Reason` (`ips: <process names>`), redirects refused (the telemetry session delegate, `M/TelemetryService.swift:73-81`), 120 s. `urlSessionTransport` with `harness == true` returns `.rejected` with the message `Upload refused: tests may only send to this Mac.` for any URL where `isLoopback` is false, before a session exists. `isLoopback`: host is exactly `127.0.0.1`, `::1` or `localhost`. The response body shape for a report id is read from `services/telemetry-ingest/lib/handlers.mjs` (crash handler near `:32`) in Step 0 — **[unverified]** here.

- [ ] **Step 0:** read the ingest crash handler and `TelemetryEventClient.classify` (`M/TelemetryService.swift:39`); write down the success body and the status classes.
- [ ] **Step 1: Failing tests**
  - `c19-upload/local-server-roundtrip`: the server records one request and answers 200 with the success body carrying report id `r-123`. Upload a real zip from Task 5 with key `C19Corpus.ingestKey`, version `1.2.3`, machine class `mac-arm64-cpu12-ram36gb`, reason `ips: corevideo-native`. Recorded: method `POST`, path `/v1/crashes`, the five headers with those exact values, body byte-equal to the zip file. Result: `.accepted`, `reportId == "r-123"`.
  - `c19-upload/redirect-is-refused`: the server answers 302 with `Location: http://127.0.0.1:<port>/elsewhere`; exactly one request is recorded and the result is not `.accepted`.
  - `c19-upload/outcomes`: 413 → rejected, not retryable; 429 with `Retry-After: 30` → retry later; 500 → retry later; the server closes without answering → retry later; messages say `report`, not `event`.
  - `c19-upload/harness-refuses-a-real-host`: `urlSessionTransport(harness: true)` called with `https://telemetry.corevideo.io/v1/crashes` returns the refusal sentence; a `URLProtocol` stub registered on the passed configuration records zero loads.
  - `c19-upload/is-loopback`: true for `http://127.0.0.1:9/`, `http://[::1]:9/`, `http://localhost:9/`; false for `http://127.0.0.1.example.com/`, `http://localhost.example.com/`, `https://telemetry.corevideo.io/`, `http://0.0.0.0/`, `http://192.168.1.10/`.
- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-crash): crash-report uploader (Windows wire), exercised only against a loopback listener`.

### Task 13: Send, held for the show; telemetry crash count

**Files:**
- Modify: `M/CrashOffer.swift` (`uploadAvailable` from `CrashUploadGate`; `sendCrashReport()`; sent records), `M/CrashReportArchive.swift` (`CrashReportCoordinator.send` from the draft, taking the archive from Task 5), `M/AppModel.swift:7135` (`crashReports: { watermarkStore.load(now: Date()).reports }`)
- Test: `M/ShellTestsC19Upload.swift`

**Route:** implementer sonnet — wiring tested parts into a tested state machine; reviewer opus — it decides when bytes leave during a show.

**Interfaces:**
- `CrashOfferState.Phase` gains `.sending`, `.sent(reportId: String?, zipPath: String)`, `.notSent(String, canRetry: Bool, zipPath: String?)`.
- `extension AppModel { func sendCrashReport(); func showWhatIsSent() }` — `showWhatIsSent` builds the zip (under the same hold) and reveals it in Finder without sending.
- `final class CrashReportCoordinator { init(config: TelemetryConfig, uploadEnabled: Bool, store: CrashReportWatermarkStore, bundleDirectory: String, version: String, machineClass: String, transport: @escaping CrashTransport, now: @escaping () -> Date, log: @escaping (String) -> Void); static func reason(_ reports: [CrashReportFile]) -> String; func send(zip: CrashArchiveResult, reports: [CrashReportFile]) async -> CrashSendOutcome }`

Behaviour: with `uploadAvailable` the offered buttons are `["Send report", "Show what's sent", "After the show"]`. `sendCrashReport` sets `.waitingForShow` and does nothing else until `OnAirHold.mayRun`; then build, then upload. If the show starts between build and upload, the upload waits again (the hold is asked immediately before each of the two steps). One click is one consent for those reports only; nothing is remembered as "always send". A sent report is appended to the watermark file's `reports` (Windows shape) and removed from the pending store. Log lines: `crash-report: accepted, reportId=<id>` and `crash-report: upload deferred|rejected (http=<code>)`, never the key, the endpoint path or a file path outside the bundle folder.

- [ ] **Step 1: Failing tests**
  - `c19-upload/send-waits-for-the-show`: streaming model (`streamingDesired = true`), loopback server, `sendCrashReport()`; after 20 hold ticks the build counter is 0 and the server has 0 requests; phase `.waitingForShow`. Stop streaming; 9 s later still 0; at 10 s the build runs; set `recordingDesired = true` before the upload step → the server still has 0 requests; clear it and advance 10 s → exactly 1 request and phase `.sent(reportId: "r-123", …)`.
  - `c19-upload/no-key-no-send-button`: gate false → `buttons == ["Save report", "After the show"]` and `sendCrashReport()` leaves the phase `.offered` and the server at 0 requests.
  - `c19-upload/consent-is-per-offer`: after a successful send, a new report found by a later scan is offered again and nothing is sent until clicked (server stays at 1 request).
  - `c19-upload/copy`: `.sending` → S8; `.sent("r-123", zip)` → S9 with the id and file name; `.notSent("…", canRetry: true, …)` → S10 and buttons `["Try again", "Show in Finder"]`.
  - `c19-upload/telemetry-counts-sent-reports`: after one accepted send at time `t`, a `TelemetryService` built as `startTelemetry` builds it reports `crashCountSinceLastSend == 1` when `lastSentUtc < t` and 0 after a telemetry send later than `t` (Windows `TelemetryCrashCount`, `M/TelemetryPayload.swift:133`).
  - `c19-upload/log-lines-carry-no-key-or-path`: every harness log line from the cases above lacks `C19Corpus.ingestKey`, `/v1/crashes` and `/Users/`.
- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green; full suite; lint; snapshot** of the bar with the three buttons.
- [ ] **Step 5: Commit** `feat(mac-crash): Send report, held until the show is over; telemetry counts sent reports (OPS-51, OPS-50)`.

### Task 14: Privacy review and sign-off (the gate)

**Files:**
- Create: `docs/reference/mac-crash-upload-privacy-signoff.md` (written with `Status: PENDING`; only the owner changes it to `Status: APPROVED`)
- Create: `scripts/qa/mac-crash-privacy-sentinels.sh` (builds the release binary, runs the sentinel run below against temp folders and a loopback listener, prints a table; touches nothing under `~/Library`)

**Route:** implementer fable — the independent pass the owner asked for, not anchored on the opus implementation; reviewer: the owner reads the results (spec section 10, D2).

Scope: every byte that can leave the Mac (crash zip, telemetry event) and the local support bundle. Method:
- [ ] **Step 1: Independent read** of `M/PersonalRedaction.swift`, `M/CrashReports.swift`, `M/CrashReportArchive.swift`, `M/SupportBundleSecrets.swift` and the `Redactor`, without the implementers' reports. List every way a row of the Task 2 table could survive; each becomes a test or a recorded limit.
- [ ] **Step 2: Sentinel run.** One distinct sentinel per row of spec section 6's table and per row of the Task 2 table, planted through the real emitters in the harness (stream fields, join fields, a ZAK, the ingest key, roster names, a meeting ID in three groupings, an e-mail, a home path) and in a synthetic `.ips` for each monitored process name. Build the bundle and the zip; send the zip to the loopback listener; search what the listener received and both folders for every sentinel raw, percent-encoded, JSON-escaped and base64-encoded.
- [ ] **Step 3: Write the sign-off:** the table of sentinels and results; the known limits (name parts under 3 characters; names the app never saw in a roster; Stream IDs under 6 characters; what the core or engine may print, with the Task 2 Step 0 audit result; the ingest retention and access, read from `services/telemetry-ingest/README.md`); what was not tested and why (no real meeting, no real crash, no real ingest).
- [ ] **Step 4: Owner steps 3-5** of "Owner verification" add the live half. The owner sets `Status: APPROVED` or lists what must change.
- [ ] **Step 5: Commit** `docs(mac-crash): privacy review of crash-report upload, sentinel results and limits`.

PR 2 merges only after the sign-off is approved and the `fable` whole-branch review passes. Until then the release script cannot bake the upload flag, and a release without it has the full local crash offer.

---

## New operator sentences (the owner reads these before PR 1 merges)

| # | Where | Sentence |
|---|---|---|
| S1 | Crash bar title | `CoreVideo Pro crashed last session` |
| S2 | Bar, no upload | `A crash report from corevideo-native was found (1 report). You can save a copy to send to support. Guest names, meeting IDs and passwords are removed from it.` |
| S3 | Bar, upload on (PR 2) | `A crash report from corevideo-native was found (1 report). Send it to help fix the problem? Guest names, meeting IDs and passwords are removed first. Nothing is sent unless you click Send report.` |
| S4 | Bar, held | `Waiting until the show is over.` |
| S5 | Bar, saved | `The report was saved as crash-report-20261203190000.zip.` |
| S6 | Bar, failed | `The report could not be saved: disk full.` |
| S7 | Buttons and menu | `Save report` · `After the show` · `Show in Finder` · `Try again` · `Remove from list` · menu `Crash Reports…` · window title `Crash Reports` · empty list `There are no crash reports waiting.` |
| S8 | Bar, sending (PR 2) | `Sending the crash report…` |
| S9 | Bar, sent (PR 2) | `The report was sent. Reference r-123. A copy is in crash-report-20261203190000.zip.` |
| S10 | Bar, not sent (PR 2) | `The report was not sent: <reason>. It is saved on this Mac.` (title `Crash report not sent`; title when sent `Crash report sent`) |
| S11 | Buttons (PR 2) | `Send report` · `Show what's sent` |
| S12 | Footer and Diagnose | `System` · `CPU 41% · Mem OK` · `Mem Warning` · `Mem Critical` · `Disk 212 GB free` · `Thermal: fair` · `Thermal: serious` · `Thermal: critical`; hover `CPU 41% of this Mac. Memory pressure is normal. 212 GB free on Macintosh HD.` |
| S13 | Diagnose | section `Summary`, button `Copy`; mac lines `Crash reports waiting: 2` and `System: CPU 41% · Mem OK; Disk 212 GB free` |
| S14 | Diagnose, bundle note (replaces the last sentence at `M/Diagnostics.swift:1642-1646`) | `The support bundle stays on this Mac. It keeps file paths, guest names and meeting IDs, so read it before you send it to anyone. Passwords, stream keys and sign-in tokens are removed.` |
| S15 | Test harness only | `Upload refused: tests may only send to this Mac.` |

S1 and the titles in S10 are the Windows strings with "crash report" for "crash dump" (spec section 5). S2-S6, S9 and S14 are new wording, shorter than the draft's.

## Owner verification (needs a real install; agents may not do these)

1. **Logs.** Install the PR 1 build. Launch, join the test meeting, quit, launch again. In Finder open `~/Library/Logs`: `CoreVideoPro-core.previous.log` exists and holds the first session; `CoreVideoPro-core.log` holds only the second. After a long show neither log is over 8 MB.
2. **Real crash, local offer.** With the app running and idle, in Terminal: `pkill -SEGV corevideo-native`, wait for the core to come back, quit, relaunch. Expect the bar once (S1, S2). Click `Save report`, then `Show in Finder`, unzip, and read `manifest.txt` and the logs: no guest name, no meeting ID, no `/Users/<you>`. Repeat with `pkill -SEGV CoreVideoProShell` and with `corevideo-zoom-engine`. Note how many seconds after the crash the `.ips` file appears in `~/Library/Logs/DiagnosticReports` (the 20 s rescan is a guess until this is measured, on macOS 14.2 and on the current macOS).
3. **Hold.** Relaunch after a crash, start a recording, click `Save report`: the bar reads S4 and no zip appears. Stop the recording: the zip appears about 10 s later. Repeat while streaming and while in a meeting. Press Space and the transport keys with the bar showing: they still work.
4. **Live sentinel session (privacy gate).** Join the test meeting with a guest named with a made-up name, stream to a test destination with a made-up key, then crash each process as in step 2. Save each report and search the unzipped files for the made-up name, the meeting ID, the passcode and the key.
5. **Upload (only after reading the sign-off).** Build a release with the staging key and `COREVIDEO_CRASH_UPLOAD=1` pointed at staging (`COREVIDEO_TELEMETRY_ENDPOINT`), launch from Finder, crash, relaunch, click `Send report` while idle: the staging ingest holds one zip with the reference shown in S9. Click it again during a stream: nothing arrives until 10 s after the stream stops. With consent on, the Finder-launched app's heartbeat reaches staging.
6. **Camera extension.** After a camera-extension crash, check whether its report is in `~/Library/Logs/DiagnosticReports` or `/Library/Logs/DiagnosticReports` and whether the app can read it. Tell the controller; it is not collected today.
7. **Release.** Run `scripts/release-macos.sh --skip-notarize` once without the key (expect the loud failure), once with `COREVIDEO_RELEASE_NO_INGEST_KEY=1`, once with the key. Confirm the dSYM zip is beside the pkg and not inside it, and that the terminal output does not show the key.
8. **Readouts.** Compare the footer's CPU with Activity Monitor and the disk figure with Finder during a recording to an external drive; pull the drive's free space under ten minutes and confirm the stat turns amber.

## Where the spec and the code disagree

- **Names cannot be removed "by the roster known this session"** (spec D3). The report is built in the launch after the crash, and that process never saw last session's guests. This plan adds the people ledger (Task 2); see owner question 1.
- **The draft is 317 commits behind main, not 180, and has 27 named test cases.** The "93 tests" figure is the draft PR's own count and was not reproduced. The plan ports files instead of rebasing.
- **"Diagnose gets Reveal logs in Finder" already exists** (`M/Diagnostics.swift:1622-1626`, `M/SettingsPane.swift:400-405`). Nothing to build; Task 1 re-points the buttons.
- **"Add rate limiting to the ingest" is already present** (`services/telemetry-ingest/worker.mjs:13`, 60 requests a minute per address per isolate).
- **Spec line numbers are stale** (`CoreLog` is at `M/AppModel.swift:7826`, `crashReports` at `:7135`, the ZAK at `:3486`); the facts they cite still hold.
- **The role-change log lines named in the brief are not on main**; they are on `origin/feat/mac-role-route-targets`. The corpus carries one so the `share` profile is proven to leave it alone when that branch lands.
- **The local bundle keeps guest names and meeting IDs** (`M/AppModel.swift:7548-7557`) while the file's own header says "assume it gets emailed to a stranger" (`M/Diagnostics.swift:13-15`). The owner's ruling covers uploads; the plan keeps the local bundle as it is and says so to the operator (S14).
- **CLAUDE.md:105 says the telemetry key is never baked.** The C19 approval reverses that for the Mac; Task 11 edits the sentence.
- **`mac-shell/Package.swift:6` and the bundle's `LSMinimumSystemVersion` are still 13.0** against the owner's 14.2. C20 owns the change; this plan stays within macOS 13 API.

## Open owner questions

1. **People ledger.** To take guest names out of a report about last session, the app must remember last session's names. The plan keeps the names from the current and previous session in one private file (`people-ledger.json`, readable only by the user, never exported). The alternative is to leave log excerpts out of reports until every log line is proven name-free. Which?
2. **"Check Now".** DECISIONS.md uses that phrase only for C11 data feeds. For C19 the approval says the update check waits for a feed, so this plan adds no update menu item. Confirm, or say that a `Check for Updates…` item should exist now and report that no feed is configured.
3. **Exporting a support bundle during a show.** The hold covers everything the app starts by itself. The operator's own `Export support bundle` click still runs while live, as today and as on Windows. Keep, or hold that too?

## Deferred, with the reason

- **Update check and `Check for Updates…`:** owner decision 9 and the C19 approval: built when a Mac feed exists. No feed exists (spec section 11).
- **Camera-extension crash reports:** owner step 6 decides.
- **Symbolication tooling for received reports:** the dSYMs are archived now; the tool that applies them is support-side work.
- **Windows:** unchanged. Candidate Windows issues from the spec (raw tails and local paths in uploaded crash zips) are listed for the owner, not filed.
- **C20 uninstaller:** it must remove `people-ledger.json`, `crash-pending.json`, `crash-watermark.json`, the two core logs, the shell log and `support-bundles/`. This plan adds the first two files to that list.

