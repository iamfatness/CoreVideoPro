# Release validation and hardware evidence

> Distinguish the release workflow below from actual distribution. The [Windows 1.5.0 release](https://github.com/iamfatness/CoreVideoPro/releases/tag/v1.5.0) has an unsigned EXE and portable ZIP. Its release notes record no hosted clean-machine check or outputs soak. Confirm the actual artifact and run logs for each release.

Tag releases now call the complete reusable CI workflow at the tag's commit.
The Windows job runs native C++ tests, MediaCore, Control, WinUI, the bridge
smoke test and a WinUI publish build. The three .NET suites emit TRX under
`artifacts/test-results`; CI uploads them even when a suite fails. Missing CMake
or Visual Studio is a failed native gate. Run the same suites locally with
`npm run test:native-shell`, or the complete local gate with `npm run test:gate`.

Publication follows this dependency chain:

1. Required CI and version validation.
2. Build, package and sign the Windows MSIX. Generate `candidate.json` from the
   source SHA, actual CMake boolean flags, hashes of packaged DLL/EXE/JSON
   runtime files, and the signed package SHA-256. Upload this immutable candidate.
3. A controlled Windows rig downloads that candidate and exercises its bytes.
4. Validate hardware evidence and archive sanitized evidence/logs.
5. The publish job downloads the same candidate and evidence, rechecks both,
   and publishes the existing package with `candidate.json` and `verification.json`.

This avoids a hash cycle: evidence is collected **after** signing, and publication
does not rebuild or re-sign. An unsigned workflow-dispatch dry run cannot publish.
The private Zoom SDK and signing configuration remain required for the build.
Update-host publication still requires the existing manual upload step.

## Controlled rig provisioning

The workflow is fail-closed until these external prerequisites exist; this change
does not establish that a real Zoom or hardware session passed.

- Register a dedicated runner with labels `self-hosted`, `Windows`, `X64`, and
  `corevideo-release-rig`. Never use it to execute untrusted pull requests.
- Configure `production-hardware-validation` and `production-release` GitHub
  environments with the intended release/tag restrictions and reviewers.
- Set `COREVIDEO_HARDWARE_HARNESS` in the hardware environment to an absolute
  path to the rig-owned executable or PowerShell script. Restrict who can change
  this harness, variable, runner, and release workflow.
- Provision cameras, GPU/driver, Zoom test meeting participants, stream receivers,
  disposable disk/fault-injection storage and a clean Windows install/update target.
  The harness needs access to a clean target; an already-configured development
  machine alone does not prove installation behavior.
- Establish and retain a dated baseline with maximum memory slope, frame drop
  percentage, queue depth, and absolute A/V drift. Do not invent passing limits
  after seeing the candidate's results. Record the baseline ID in evidence.

The workflow calls the harness with named arguments:

```powershell
& $harness -CandidateManifest $manifest -PackagePath $signedMsix -EvidenceDirectory $freshDirectory
```

The harness installs and tests the package, exits nonzero on failure, and writes
`evidence.json` plus sanitized attachments to the fresh evidence directory.
The workflow allows four hours for the lane, including a mandatory two-hour
simultaneous recording/streaming soak. It never turns a missing harness, skipped
check, missing attachment, or stale report into success. No skip waivers exist in
schema version 1. If a packaged feature cannot pass a required test, publication
stops; changing a release's capability policy requires a reviewed workflow change.

## Evidence contract (schema version 1)

`evidence.json` is a JSON object with:

| Field | Requirement |
| --- | --- |
| `schemaVersion` | `1` |
| `sourceSha` | Full 40-character commit SHA from candidate |
| `configurationSha256` | Exact digest from candidate |
| `artifactSha256` | SHA-256 of the tested signed MSIX |
| `startedAt`, `completedAt` | ISO timestamps after candidate creation, in order, no future completion, completed within seven days |
| `environment` | Nonempty strings: `rigId`, `os`, `gpu`, `driver`, `zoomSdkVersion`, `runtimeVersions`, `baselineId` |
| `checks` | Unique check objects described below |

Each check has `id`, `status: "passed"`, and a nonempty `attachments` array of
`{ "path": "relative/sanitized-report.json", "sha256": "<64 lowercase hex characters>" }`.
The validator reads and hashes attachments; a link or claimed checksum alone is
insufficient. Attachments must be inside the evidence directory. Keep meeting
credentials, personal participant content and confidential SDK files out of
uploaded artifacts. Prefer sanitized measurements, logs and decoded media metadata;
retain sensitive source recordings on access-controlled rig storage.

Required check IDs:

- `zoom-multiparticipant-ingest`
- `program-iso-record-stream`
- `simultaneous-soak`
- `network-interruption-per-destination`
- `camera-unplug-replug`
- `core-process-termination`
- `zoom-process-termination`
- `disk-exhaustion`
- `shutdown-during-finalization`
- `decode-and-av-alignment`
- `clean-machine-install-update-launch`

`simultaneous-soak` additionally has `durationSeconds >= 7200` and `metrics` with
`memorySlopeMbPerHour`, `frameDropPercent`, `queueDepth`, `commandP95Ms`,
`commandMaxMs`, and `avDriftMs`. Each metric is `{ "value": number, "maximum": number }`;
both must be finite and nonnegative, with value at most maximum. Latency maximums
cannot exceed 250 ms p95 / 1000 ms maximum; use the approved baseline's numeric
limits for other metrics. The reported test interval must span the soak duration.
Reports should distinguish request acceptance latency from actual media effects.

Decode checks must inspect program and ISO streams, duration, timestamp order,
A/V alignment and intelligible content. A file-size check alone is not this check.
Fault reports should identify affected destinations, recovery behavior, finalization
outcome and the actual simulated or physical fault. Clean-install reports should
identify the clean target and prior version used for upgrade validation.

Validate a collected report locally:

```powershell
node scripts/release-evidence.mjs validate candidate.json evidence/evidence.json CoreVideoPro.msix verdict.json
npm run test:release-evidence
```

The validator verifies provenance consistency, completeness and thresholds; it
cannot independently prove that a human-controlled rig performed the reported
experiment. Trust rests on the protected harness/rig and retained reports.
There is currently no macOS publication workflow in `release.yml`; any future
macOS artifact must add an equivalent exact-artifact hardware gate before shipping.

## Package size: CEF browser host (OGraf lane 1 Task 7, 2026-12-26)

The Windows browser host moved to CEF (`docs/reference/cef-updates.md`), so the package carries
Chromium: CEF `150.0.26+g3457369+chromium-150.0.7871.323`, en-US locale only (owner ruling
2026-12-25; the owner accepted about +117 MB of installer growth). Same pipeline both times
(`package-alpha.ps1`, `package-alpha-installer.ps1`, `Test-AlphaPackage.ps1`, RTX 4090 dev box).
The "after" build is an unpublished test package (`beta-2026-12-26-testcef2`, branch
`feat/1571-ship-cef` at 0cd62318c, on `main` with Task 5), never installed.

| | Before: `beta-2026-12-25-260543d` | After: test package with CEF | Growth |
|---|---|---|---|
| Installer (`CoreVideoPro-Setup-*.exe`, NSIS solid LZMA) | 218,152,199 B | 342,581,303 B | +124,429,104 B (+118.7 MiB) |
| Portable ZIP | 269,247,303 B | 438,103,207 B | +168,855,904 B |
| Installed (sum of `build-manifest.json` files) | 642,789,960 B, 1,116 files | 1,028,101,433 B, 1,136 files | +385,311,473 B |
| of which the CEF set (runtime, bootstrap exe, host DLL, manifest, CEF and Chromium notices) | | 379,296,360 B | |

The spike estimated 116.8 MB LZMA and 355.5 MB installed for the en-US runtime alone
(`docs/qa/2026-12-cef-osr-spike.md`). The rest of the measured growth is the host DLL, the
bootstrap and `chromium-credits.html` (20 MB of licence text). Unexplained growth beyond this
baseline fails review.

**64 MB LZMA dictionary (2026-12-26, #1626).** Owner asked to check and apply installer
compression. Solid LZMA was already on, so the remaining lever was the dictionary size, raised
from the 8 MB default with `SetCompressorDictSize 64`. Rebuilding the same payload
(`beta-2026-12-26-b5bdb3d`):

| Installer | Bytes |
|---|---|
| 8 MB dictionary | 340,237,994 |
| 64 MB dictionary | 330,352,310 (-9,885,684) |

Growth over the pre-CEF baseline is now **+112,200,111 B**, under the accepted ~117 MB. The
cost is a slower installer build, about 10 minutes at below-normal priority. Install time
barely changes.

The packaged host was proven from the unpacked ZIP, in a folder with the same permissions as
`%LOCALAPPDATA%\Programs` (SYSTEM, Administrators, the user; no application-package grant):
`--version` printed the pin, and `scripts/qa/browser-host-selftest.ps1 -HostPath <unpacked>` passed in
its default, `-DeviceRemoved`, `-StaticPage` and `-LatePaint` modes with the Chromium sandbox on (no
subprocess with `--no-sandbox`; doorbell run fresh=1199 held=1 late=0 of 1200). `https://example.com/`
loaded (http 200) from the same layout.

## v1.6.0 evidence (2026-12-29)

Build under test: `beta-2026-12-29-a50656a` (`a50656a5c`). The portable ZIP (SHA-256 `e27c52c6...6367`, matches its
`.sha256`) was unpacked into a fresh folder, `D:\CoreVideo-QA\staged-v160ev-a50656a`. It is self-contained and nothing
was copied over it. Two additions: the pinned FFmpeg runtime, installed by the package's own `Install-MediaRuntime.ps1`
(hash-checked), and `corevideo-zoom-engine-fake.exe`, a test helper that is not in the package. That helper came from the
beta's `native\build-dev` (built from `ccdc1f5`; `native/zoom-engine` has no changes between `ccdc1f5` and
`a50656a`). `corevideo-native.exe` SHA-256 is `E52B6DA5...9E24`. The box is the RTX 4090 dev PC. Each run held the build
lock, with no Overwatch, at least 24 GB of commit free, and the owner's app not running. The owner's crash folder was
unchanged after both runs.

| Gate | Result | Evidence |
|---|---|---|
| §2.1 #1609: browser acceptance B3 rerun (4 browser sources + 8 fake Zoom feeds, Program buffer 3, 1080p60, 1800 s) | **PASS**. Every source has 108,644 recorded frames with 0 repeats, skips, missing, reorders or invalid frames. Program recorded 108,644 frames and the mux has 108,644. Per source: painted 108,009, held 0, late 0, missed 0, dropped 0, restarts 0. The Program buffer produced and delivered 108,009 with 0 underruns, overflows, deadline misses or sequence gaps. Render slots: 0 skipped and 0 deadline misses, p99 1.60 ms. All 8 Zoom feeds were `producing` with 0 dropped. Machine activity is **TAINTED**, so under the 2026-12-26 ruling the PASS stands and the load is listed. The listed load: Defender `MsMpEng` up to 106 % of a core; all foreign processes together at a mean of about 3.2 cores and a peak of 5.4 (mostly `OneDrive.Sync.Service` at about 93 %); `System` up to 172 %; a foreign `rustc` up to 245 % for 11 s at 16:17. No other CVP build, test or drill ran. No Windows maintenance event (VSS, scan, hive reorganisation, update, Restart Manager) overlapped the window | `D:\CoreVideo-QA\cef-acceptance\20261229-154735-B3-idle-a50656a\` (`summary.json`, `verdict.json`, `machine-activity.txt`) |
| §1 Studio warnings (#1561, #1564, #1567): forced low-commit-memory run, with the QA switch | **PASS.** Run on the coordinator's ruling: a QA-only `COREVIDEO_QA_FORCE_COMMIT_FREE_MB` switch, PR #1717 (`f32615086`, `main` `a50656a5c` plus the switch). Local build rc 0; `SystemMemoryPolicy.*` and `OperatorAlerts.*` 11/0. The staged app is the beta ZIP with only `corevideo-native.exe` replaced by that build (`6CC78E44...EA43`), in `D:\CoreVideo-QA\staged-v160ev-qacommit-f326150`, with the isolated drill profile. **3000 MB run:** the core logged `[qa] COREVIDEO_QA_FORCE_COMMIT_FREE_MB=3000` and `[system-memory] low: 3000 MB of 65536 MB`. `operatorAlerts.memoryLevel` and `/state` `alerts.memoryLevel` were `low` (3000 MB), and `performance.memory.level` was `warning`. Before Take, the Studio footer showed amber **MEMORY LOW, 2.9 GB free**, on screen by UIA and in a screenshot. Interview was cued and `transport.take` answered `ok`; Program moved to Interview and the warning stayed `low`. **900 MB run:** `critical`, performance level `error`, and the cell read MEMORY LOW, 0.9 GB free. No real memory was consumed | `D:\CoreVideo-QA\memory-warning\20261229-165701-forced-3000\` (`studio-before-take.png`, `observe-*.json`), `...\20261229-165846-forced-900\` |
| §1 Studio warnings: first attempt, no switch | **Not run: no forcing path in a release build.** The core's forced reading (`setSystemMemoryCommitAvailableForTest`) is armed only from inside `native/tests` (no env var, command or wire field). A job-object commit cap (`scripts/qa/run-with-memory-limit.py --process-mb 4096`) does not move `GlobalMemoryStatusEx`: the shell and core were in the job (`IsProcessInJob` true), and the core still read 25,426 of 63,171 MB, level `ok`. A separate per-process and per-job test gave the same result. The only remaining way is to consume real system commit down to under 4 GB, which breaks the 20 GB commit-free rule on a shared box. Coverage today is `OperatorAlerts.*` (native) and `OperatorAlertsPresenterTests` / `PerformanceStripPresenterTests` (WinUI). Decision needed: a QA-only forcing seam in the shipped core, or an owner-approved run that consumes commit | `D:\CoreVideo-QA\memory-warning\20261229-154644-low-commit\` (`launch.json`, `observe-not-forced.json`) |
| #1679 (#1682): no false "no Program picture" alert at a fade to black | **PASS (existing drills, cited).** Three forced-stall outputs drills with `-GraphicsFtb` ran on cores that contain #1682 (`ed5b24c8b`): `20261229-075504` (`c8d723d1a`/`7561b463e`), `085639` (`7561b463e`) and `094107` (`0e179128e`). Each held the fade to black about 30 s with an SRT stream running. The drill checks every 1 s sample in the measured interval for a sender `videoPicture.state` of `blank` or any `operatorAlerts.outputsWithoutPicture` row: 0 problems in 152, 150 and 151 samples, and no `[stream-picture] ... BLANK` line in any core log. Before the fix, the #1674 drill on beta `bd37589` (`20261227-195549-1674-live-canvas`) raised "operator alert: no Program picture in srt" 2.3 s after FTB on, at 130-135 bytes a frame. Those three drills used a staged dev core with the `bd37589` shell; the alert verdict is the core's, so they were not rerun on the beta | `D:\CoreVideo-QA\drills\20261229-{075504,085639,094107}-1705-forced-stall\render-sizes.json` |

### Final candidate: `beta-2026-12-29-6270f1e`

`beta-2026-12-29-6270f1e` (pre-release, tagged on `main` at `6270f1e7a`) is the v1.6.0 candidate. It adds the four
scope-freeze fixes to the build above (owner ruling 2026-12-29 19:00): #1724 (#1707), #1721 and #1726 (#1718), #1723
(#1720) and #1728 (#1716). It also carries #1717, the QA switch the Studio run above used. The rows above still stand
for it: none of the four fixes touches the browser host or the system memory reading. Frame loss during a canvas change is accepted (owner ruling 2026-12-29 23:05; the judge change is #1730).

| Owner check (release goals §6.3) | Result |
|---|---|
| The AV1 clip at its native rate on Program (#1590) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
| A canvas change mid-stream (#1612, #1674, #1684) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
| Audio returns and the Zoom feed (#1538) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
| The latency live run (#1572) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
| Live 4K render time (#1669) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
| Convert-on-import prompt (#1670) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
| The NDI graphics key in a receiver (#1683, #1720) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
| Stream Stop from the Stream button (#1707) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
| Graphics Show from the rail (#1716) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
| The 30-minute outputs drill, including the virtual camera (§4 item 4) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
| 10 Zoom feeds with a screen share, and the Remote TD rehearsal (§1) | Owner check on beta-2026-12-29-6270f1e, result recorded at release |
