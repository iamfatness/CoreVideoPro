# Mac C20: Install Lifecycle and First Run — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** On the Mac, an operator can remove CoreVideo Pro completely with a separate uninstaller that keeps their shows unless they tick a box, can see and fix every macOS permission from one checklist, cannot install an older version over a newer one, and gets a release whose every binary really runs on macOS 14.2.

**Architecture:** Four parts. (1) One minimum-OS number (14.2) with a gate that reads it back out of every built binary. (2) A pure library, `UninstallKit`, that owns a compiled-in install manifest, path validation, the uninstall plan and the executor; a small AppKit app, `CoreVideoProUninstaller`, drives it and re-runs itself once as root through one administrator prompt, with no arguments that name a path. (3) The shell gains a headless camera-removal mode (only the containing app may remove its system extension) and a permissions checklist built on injectable probes. (4) The package gains a third component, a must-close rule, a version check and no scripts at all.

**Tech Stack:** Swift 5.9 SwiftPM (`mac-shell`; tests run in the shell's own harness, `COREVIDEO_SHELL_TESTS=1` on the release binary, not XCTest); AppKit for the uninstaller; bash 3.2 packaging scripts with `pkgbuild` / `productbuild` / `vtool`; Node `node:test` for the Installer JavaScript; CMake for the native deployment target.

**Spec:** `docs/superpowers/specs/2026-12-02-mac-parity-C20-install-lifecycle.md`. Owner decisions: `docs/superpowers/parity-2026-12/DECISIONS.md` (decisions 1 and 10; "C20 install lifecycle spec: APPROVED"; "C19": upload key baked into the Mac release; Parity principle). Routing rubric: `docs/superpowers/parity-2026-12/ROUTING.md`. Windows guarantees to match: `docs/reference/installer.md:1,110-125`.

Verified read-only against `origin/main` 057f5a1d. `M/` = `mac-shell/Sources/CoreVideoProShell/`, `K/` = `mac-shell/Sources/UninstallKit/` (new), `U/` = `mac-shell/Sources/CoreVideoProUninstaller/` (new), `S/` = `scripts/`.

## Global Constraints

**Owner decisions that bind every task**
- Minimum macOS **14.2**, Apple Silicon only, for every release including 1.0.0.
- The uninstaller is a **separate app**, installed at `/Library/Application Support/CoreVideo Pro/Uninstall CoreVideo Pro.app`, reached from the app menu and Settings. **One** administrator password prompt; **no helper is left installed**.
- The uninstaller **keeps shows, settings, media and logs unless the box is ticked**. Ticking the box also resets privacy grants. Recordings are never removed.
- Permissions checklist: a one-time, skippable sheet, also in Settings. It never blocks the studio.
- An older installer over a newer app is **refused**. The camera extension version is **bumped now**.
- Parity principle: match the capability, use a Mac-native workflow.

**The Windows guarantees, reached by Mac means** (`docs/reference/installer.md`)
- *One entry point:* one `/Applications/CoreVideo Pro.app`, non-relocatable; the uninstaller is not in `/Applications` or Launchpad.
- *Uninstall removes what it caused:* a manifest of everything the package and the app write; the camera is removed before any file.
- *A refused uninstall says why:* every refusal is a sentence, shown per item, and nothing is deleted from a path that was not validated.
- *Manifests validated before deleting:* Task 5's `PathGuard` runs on every item, in the UI process and again in the root process.
- *Never run an interactive helper from a silent installer:* the package carries **no scripts** (gate in Task 11). Camera removal and anything that prompts happen only in the uninstaller app, which a person opened.

**Rules learned in execution**
- **Verify every claim about existing code against `origin/main` with file:line.** Each task cites what it relies on. Anything this plan could not verify is marked **UNVERIFIED** and has an owner step in Task 15. An implementer who finds a citation wrong stops and reports.
- **Fixtures have the shape the product really produces.** Temp trees mirror the real layout names (`CoreVideo Pro.app/Contents/Info.plist`, `corevideo-native`, `shell-preferences.json`, `shell-preferences.json.bak`, `show-files-state.json`, `show-files-restore.json`, `<name>.pre-1.0.0-20261203101500.n1.bak`). Temp roots are resolved first (`/var` is a symlink to `/private/var`; an unresolved temp root would trip the symlink rule for the wrong reason).
- **CI macOS capacity is scarce.** Two PRs only. **PR A** = Tasks 1-4. **PR B** = Tasks 5-14, built as four lanes in separate worktrees and combined into one integration branch `mac-c20-integration` and one PR. Lanes: **U** (Tasks 5, 6, 8, 9), **H** (Task 7, 10), **K** (Tasks 11, 12, 13), **C** (Task 14, split 14a/14b). Task 5 lands on the integration branch first because it adds both new SwiftPM targets; after it nobody else edits `mac-shell/Package.swift`.
- **Each lane has its own shell test file.** `M/ShellTestsC20Uninstall.swift` (lane U, `c20UninstallCases`), `M/ShellTestsC20CameraRemoval.swift` (lane H, `c20CameraRemovalCases`), `M/ShellTestsC20Permissions.swift` (lane C, `c20PermissionCases`). The **only** shared edit in the shell tests is one name appended to the case-list line at `M/ShellTests.swift:4109`.
- **Mac shell checks, before every commit:** `cd mac-shell && swift build -c release`, `COREVIDEO_SHELL_TESTS=1 .build/release/CoreVideoProShell`, `COREVIDEO_SHELL_SELFCHECK=1 .build/release/CoreVideoProShell`, `bash scripts/lint-mac-design.sh` (repo root), `node contracts/generate.mjs --check`, `node scripts/stamp-version.mjs --check`. A filtered run uses `COREVIDEO_SHELL_TESTS_FILTER=<prefix>`.
- **Agents never touch the owner's machine state.** No agent may read or write `~/Library`, the Keychain, `/Applications` or `/Library`, activate or remove a system extension, run an installer or the uninstaller, call `tccutil`, sign with a Developer ID, notarize, or publish. Every destructive behaviour is a **pure decision over a manifest**, tested against a temporary directory tree with injected file, identity, Keychain, defaults and process seams. Real seams are compiled in but never executed by a test: under `ShellHarness.isActive` (`M/ShellPrefs.swift:14-22`) the model uses fakes.
- **Anything that deletes validates each path** (absolute, inside an allowed root, no `..`, no symlink escape) **and refuses loudly**. No `rm -rf`, no shell string holding a path, no path read from a file, an argument or the environment in the root process.
- **Security-sensitive work is opus implementer / opus reviewer plus a fable pass before release:** Tasks 2, 3, 4, 5, 6, 8, 11, 12. The fable pass is Task 15.
- **Operator-facing text is plain sentences.** Every new sentence is listed in "Sentences for the owner to read" at the end; the owner reads them before PR B merges.
- **Nothing is released or published by this plan.** The owner live-tests first (Task 15).

**Facts the tasks rely on**
- The shell is not sandboxed and holds `com.apple.developer.system-extension.install` (`S/macos-shell-sysext.entitlements`). Only it can submit the deactivation request (`M/CameraExtensionActivation.swift:719-723`). **UNVERIFIED** that a separate app cannot (Apple's model; spec section 11).
- The package has two components and no scripts today: `us.iamfatness.corevideopro.pkg` to `/Applications`, `us.iamfatness.corevideopro.core.pkg` to `/Library/Application Support/CoreVideo Pro` (`S/make-macos-pkg.sh:31,82,88-98,116`). The core copy and its folder must stay root-owned and not group- or world-writable or the shell stops using them (`M/CoreLocation.swift:49-63`); the uninstaller component must keep that true.
- The camera extension's sandbox cannot use absolute-path read exceptions on macOS 26.3 (it crash-loops before `main`); that is why the core copy lives in `/Library` (`S/make-macos-pkg.sh:20-25`). **This plan changes no entitlement of the camera extension and adds no file it reads.**
- Per-user state, verified: `~/Library/Application Support/CoreVideoPro/` (`M/ShellPrefs.swift:512-513`, `M/SourceGrade.swift:124`, `M/MediaBin.swift:62`, `M/Diagnostics.swift:543`, `M/TelemetryConsent.swift:62`, `M/GraphicsDocument.swift:23`); `~/Library/Logs/CoreVideoPro-core.log` and `-shell.log` (`M/AppModel.swift:7827,7844`); one defaults key, `zoomPublicAppKey` (`M/AppModel.swift:1456`); Keychain services `us.iamfatness.corevideopro.social` (`M/SocialReviewModel.swift:13`), `.stream-key` (`M/StreamKeychain.swift:10`), `.zoom-oauth` (`M/ZoomOAuth.swift:274`). Recordings default to `~/Movies/CoreVideoPro` (`M/RecordingFolder.swift:17-20`). **UNVERIFIED:** files the Zoom SDK writes under the user's Library, and whether `Saved Application State` and `Caches` folders exist for our bundle id (Task 15 step 3 lists them from a real install).
- Settings file safety (main, C12a): `shell-preferences.json`, `source-grades.json` and the graphics document each have a `.bak`, pre-upgrade / before-import / before-restore sets, files set aside as `*.damaged-*`, `show-files-state.json` (last-run version) and `show-files-restore.json` (a restore in progress) (`M/BackupSets.swift:1-10,50-51`, `M/PreUpgradeBackup.swift:11-18`). **Box not ticked: the uninstaller does not open, stat, list or modify anything under `~/Library/Application Support/CoreVideoPro/`.** Box ticked: the whole folder goes, and the confirmation says backups and set-aside files are included. The downgrade refusal happens inside Installer before any file is written, so it touches none of them; a later launch of a different version already makes its own pre-upgrade copy, downgrade included (`M/PreUpgradeBackup.swift:1-2`).
- The shell already has a quit guard for recording and streaming (`M/QuitGuard.swift:18-49`, `M/ShellApp.swift:30-35`); the spec listed this as not read.
- C19's baked upload key is not on main yet (no ingest-key reference under `scripts/` or `mac-shell/`). It lives inside the app bundle, so removing the app removes it; if C19 adds a Keychain item or a queue folder, it must add a manifest item in `K/InstallManifest.swift` (Task 5 names the place).
- `S/lint-mac-design.sh` scans `mac-shell/Sources/*/*.swift`, so it scans the uninstaller too. The uninstaller is plain AppKit with standard controls and `NSFont.systemFont`; it uses no SwiftUI font or colour call the lint matches. That is deliberate: a system utility should look like macOS.

## Review Focus

1. **A symlink where a payload should be.** `/Applications/CoreVideo Pro.app` (admin-writable parent) is replaced by a link to another folder between the check and the delete. The root process re-validates immediately before each removal and removes only the link, never its target. Tests: Task 5 `c20-uninstall/guard-symlink-target`, Task 6 `c20-uninstall/executor-never-follows-a-link`.
2. **The administrator prompt is cancelled after the camera was removed.** Nothing has been deleted, the summary says the camera is gone and the app is still installed, and the operator's files are untouched even if the box was ticked. Test: Task 6 `c20-uninstall/plan-cancelled-prompt-deletes-nothing`.
3. **The recordings folder is inside the user-data folder.** With the box ticked, the user-data folder is refused with the reason and everything else proceeds. Test: Task 6 `c20-uninstall/plan-recordings-inside-support-folder`.
4. **A copy of the uninstaller run from the Desktop.** It must not ask for a password: its executable is user-writable, so running it as root would run whatever the user (or malware) put there. Test: Task 8 `c20-uninstall/elevation-refuses-a-copy`.
5. **An older shell that does not know `--remove-camera-extension`.** It would open the whole app. The uninstaller runs the shell only when the app's Info.plist carries `CVPHeadlessCameraRemoval = true`. Test: Task 6 `c20-uninstall/plan-camera-step-needs-the-capability-key`.
6. **A notarization that fails quietly.** A rejected, unauthorised (403) or unreadable notary answer stops the release with a non-zero exit and a sentence; no `.pkg` appears under `dist/`. Test: Task 4.
7. **The first-run sheet during a test or CI run.** No harness run may call a real permission API (it would raise a system prompt on the owner's Mac). Test: Task 14a `c20-perm/harness-uses-the-fake-probe`.

---

## PR A: one honest minimum (Tasks 1-4, one branch `mac-c20-min-os`, in order)

### Task 1: One source for the minimum macOS, and every mechanical place that states it

**Files:**
- Create: `S/macos-min-version.sh` (prints `14.2`, nothing else), `S/tests/test-macos-min-version.sh`
- Modify: `mac-shell/Package.swift:6` (`.macOS(.v13)` becomes `.macOS("14.2")`; this line is outside the hashed block at `:20-35`)
- Modify: `S/make-macos-shell-bundle.sh:129` (app Info.plist value becomes `$MIN_OS`, read once from the new script near `:88`)
- Modify: `S/make-macos-engine-bundle.sh:80` (`12.0` becomes `$MIN_OS`)
- Modify: `S/make-macos-pkg.sh:20` (comment) and `:58` (delete `|| echo 13.0`; a missing key is `die "app has no LSMinimumSystemVersion"`; add `[ "$MIN_OS" = "$(scripts/macos-min-version.sh)" ] || die`)
- Modify: `S/release-macos.sh:434-436` (`runtimeRequirements` becomes `"macOS $MIN_OS or later on Apple Silicon"`, plus a new key `"minimumMacOS": "$MIN_OS"`, both read from the built app's Info.plist)
- Modify: `S/macos-ffmpeg.lock:26` (`MACOS_MIN=14.2`; the lock is `KEY=VALUE` data, so it cannot call the script: the test pins equality)
- Modify: `CHANGELOG.md:10`, `docs/release-guide.md:28`, `docs/reference/virtual-camera.md:443`, `docs/virtual-camera-macos-spec.md:166` ("macOS 13" wording becomes 14.2; `docs/mac-port-phase4-swiftui-shell.md:67` is history, leave it)
- Modify: `.github/workflows/ci.yml` job `mac-shell-design-lint` (ubuntu, already lints the Mac scripts at `:145-154`): add `bash scripts/tests/test-macos-min-version.sh`
- **Not in this task:** `S/make-macos-shell-bundle.sh:206` and `S/check-macos-camera-extension.sh:142` (hashed block, Task 3); `native/CMakeLists.txt` (Task 2).

**Route:** implementer sonnet — a fixed list of one-line edits with a test that names each; reviewer sonnet — mechanical, no behaviour beyond a number.

**Interfaces:**
- Produces: `scripts/macos-min-version.sh` → stdout `14.2\n`, exit 0. Tasks 2, 3, 11, 12 read it.
- Produces: `scripts/tests/test-macos-min-version.sh` → prints `PASS` or one `FAIL: <file>: expected 14.2, found <x>` line per mismatch, exit 1 on any.

- [ ] **Step 1: Write the failing test.** It runs on Linux and macOS (grep and sed only). Assertions, each exact:
  - `scripts/macos-min-version.sh` prints exactly `14.2`.
  - `mac-shell/Package.swift` contains `platforms: [.macOS("14.2")]` and no `.macOS(.v13)`.
  - `scripts/macos-ffmpeg.lock` has the line `MACOS_MIN=14.2`.
  - `scripts/make-macos-shell-bundle.sh` and `scripts/make-macos-engine-bundle.sh`: no line matching `LSMinimumSystemVersion</key><string>1[0-9]\.[0-9]` outside the `camera-extension-hashed` markers (a literal there means the script is not reading the source).
  - Inside the markers of `make-macos-shell-bundle.sh`, the `LSMinimumSystemVersion` literal equals the script's output. **Expected to fail until Task 3**: Step 2 records that as the one remaining failure and Task 3 clears it. (The literal stays a literal on purpose: the block is hashed, and a variable would let the extension change under the same version.)
  - `scripts/make-macos-pkg.sh` contains no `echo 13.0`.
  - `scripts/release-macos.sh` contains no `macOS 13+`.
  - `native/CMakeLists.txt` sets `CMAKE_OSX_DEPLOYMENT_TARGET` to the same value. **Expected to fail until Task 2.**
- [ ] **Step 2: Run to fail.** `bash scripts/tests/test-macos-min-version.sh` → eight `FAIL` lines.
- [ ] **Step 3: Make the edits** in the Files list.
- [ ] **Step 4: Run.** Exactly two `FAIL` lines remain (hashed block, CMake). `cd mac-shell && swift build -c release` passes; note every new "unnecessary check for macOS 13/14" warning in the PR description and change nothing (the spec leaves `M/AudioInputs.swift:40`, `M/GradeCurveView.swift:3`, `M/StudioFooter.swift:97`, `Sources/VcamProbe/main.swift:103` as they are). Full shell suite, selfcheck, lint, `bash scripts/test-macos-version.sh`.
- [ ] **Step 5: Commit** `build(mac): one source for the minimum macOS (14.2) and the places that state it`.

### Task 2: Pin the native half to 14.2 and gate every Mach-O on it

**Files:**
- Modify: `native/CMakeLists.txt` (above `project(...)` at line 3; the file starts with a UTF-8 BOM, keep it)
- Create: `S/check-macos-minos.sh`, `S/tests/test-check-macos-minos.sh`
- Modify: `S/release-macos.sh` (after the Mach-O audit at `:253-280`: `scripts/check-macos-minos.sh "$APP" || die "minimum-OS gate failed"`)
- Modify: `.github/workflows/ci.yml`: job `mac-shell-tests` (macos-15, after "Assemble the ad-hoc app bundle" at `:175-176`) runs `scripts/tests/test-check-macos-minos.sh` and `scripts/check-macos-minos.sh "mac-shell/.build/CoreVideo Pro.app"`; job `native-metal-macos` runs `scripts/check-macos-minos.sh native/build-metal/corevideo-native` after its build. No new job.
- Possibly modify: Apple-only `.mm` files under `native/src/modules/` and `native/zoom-engine/` that use an API newer than 14.2 without a guard (Step 5).

**Route:** implementer opus — a shared build file, and it changes which availability checks compile; reviewer opus — shared `native/` change that also configures on Windows.

**Interfaces:**
- `native/CMakeLists.txt`, before `project()`:
  `if(CMAKE_HOST_APPLE) set(CMAKE_OSX_DEPLOYMENT_TARGET "14.2" CACHE STRING "Minimum macOS (scripts/macos-min-version.sh)") endif()`. A `-D` on the command line still wins (cache semantics). `CMAKE_HOST_APPLE` is used because `APPLE` is not set before `project()` (CMake documentation; **confirm in Step 3** with a `message(STATUS)` in a scratch configure, then remove it).
- `scripts/check-macos-minos.sh <path>... [--expect X.Y]` — each path is a Mach-O file or a directory searched recursively. Default expectation is `scripts/macos-min-version.sh`. For every Mach-O (magic-number test as `S/macos-sign-lib.sh:25-32`), reads `vtool -show-build` and takes the `minos` of the arm64 slice. Output: one line per file `ok 14.2 <path>` / `FAIL <found> <path>` / `vendor <found> <path>`. Files under `*/corevideo-zoom-engine.app/Contents/Frameworks/*` are **reported, never gated** (Zoom's binaries; spec section 4.4). Exit 1 on any `FAIL`, exit 1 with `checked 0 Mach-O files` when nothing was checked, exit 2 when `vtool` is missing.

- [ ] **Step 1: Write the failing gate test** `scripts/tests/test-check-macos-minos.sh` (macOS only; on Linux it prints `SKIP: needs clang and vtool` and exits 0). In a `mktemp -d`: compile `int main(void){return 0;}` three times with `clang -arch arm64 -mmacosx-version-min=14.2 -o ok`, `=13.0 -o old`, and `=15.0 -o new`; copy `old` to `v/corevideo-zoom-engine.app/Contents/Frameworks/libvendor`. Assert:
  - `check-macos-minos.sh ok` exits 0 and prints `ok 14.2`.
  - `... old` exits 1 and prints `FAIL 13.0`; `... new` exits 1 and prints `FAIL 15.0` (a binary that needs a newer OS than we claim is the bug this gate exists for; one that allows an older OS is refused too, so the number means one thing).
  - `... v` (only the vendor file) exits 1 with `checked 0 Mach-O files` (a vendor-only tree proves nothing).
  - `... ok v` exits 0 and prints one `vendor 13.0` line.
  - an empty directory exits 1 with `checked 0 Mach-O files`.
  - `--expect 13.0 old` exits 0.
- [ ] **Step 2: Run to fail** (no gate script).
- [ ] **Step 3: Write the gate; set the CMake target.** Configure a scratch build (`cmake -S native -B native/build-minos -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOREVIDEO_STUB=OFF -DCOREVIDEO_ENABLE_DEV_ADAPTERS=ON -DCOREVIDEO_WITH_METAL=ON -DCOREVIDEO_WITH_AVF_ENCODER=ON -DCOREVIDEO_WITH_AVF_MEDIA_DECODER=ON -DCOREVIDEO_WITH_COREAUDIO=ON -DCOREVIDEO_WITH_AVF_CAPTURE=ON -DCOREVIDEO_WITH_SCK=ON -DCOREVIDEO_WITH_RTMP_OUTPUT=ON -DCOREVIDEO_WITH_MAC_VIRTUALCAM=ON -DCOREVIDEO_WITH_NDI_OUTPUT=ON`, the release flag set at `S/release-macos.sh:181-191`) and confirm `CMAKE_OSX_DEPLOYMENT_TARGET:STRING=14.2` in `CMakeCache.txt`.
- [ ] **Step 4: Run to pass.** Build `corevideo-native corevideo-plugin-host corevideo-child-guard`; `scripts/check-macos-minos.sh native/build-minos/corevideo-native native/build-minos/corevideo-plugin-host native/build-minos/corevideo-child-guard` prints three `ok 14.2`. Record the before value (`minos` of an existing `native/build-metal/corevideo-native`) in the PR description; the spec measured 26.5 on the installed 1.0.0.
- [ ] **Step 5: Availability sweep.** Rebuild that tree with `-DCMAKE_CXX_FLAGS=-Werror=unguarded-availability-new -DCMAKE_OBJCXX_FLAGS=-Werror=unguarded-availability-new`. Every error is an API newer than 14.2 used without a guard: it would have crashed on 14.2. For each, add an `if (@available(macOS X, *))` guard with the existing fallback behaviour, as `native/src/modules/GpuWebcamFramerMetal.mm:53` already does. **If a call has no sensible fallback (the feature needs the newer OS), stop and report**: that is an owner decision (raise the minimum again, or dim the feature with a sentence), not an implementer's. List every guarded call in the PR description. Do not leave `-Werror` in the build files.
- [ ] **Step 6: Full native ctest on the scratch tree** (`ctest --test-dir native/build-minos -j 6 --output-on-failure`, quiet machine for the `realtime` label). Windows is proven unchanged by CI's `native-shell-windows` and `native-production-windows` jobs passing with no diff in their configure output (`CMAKE_HOST_APPLE` is false there).
- [ ] **Step 7: Commit** `build(native): pin the macOS deployment target to 14.2 and gate every Mach-O on it`.

**UNVERIFIED, reported not fixed:** the minimum OS of the Zoom SDK frameworks and of the operator's NDI runtime. The gate prints the Zoom values; Task 15 records them.

### Task 3: Camera extension states 14.2 and takes a new version

**Files:**
- Modify: `S/make-macos-shell-bundle.sh:206` (hashed block: `13.0` becomes the literal `14.2`)
- Modify: `S/check-macos-camera-extension.sh:142` (`want LSMinimumSystemVersion 14.2`)
- Modify: `mac-shell/Sources/CameraExtensionKit/CameraConstants.swift:25` (`extensionVersion = 3004`)
- Modify: `S/camera-extension-version.record` (only by running `scripts/camera-extension-version.sh update`, with **no** `--profile`: the script keeps the recorded UUID, `S/camera-extension-version.sh` `do_update`, "no profile given: keep the recorded one")

**Route:** implementer opus — a wrong bump strands installed cameras or replaces them needlessly; reviewer opus — signing-adjacent, per the spec's routing table.

**Interfaces:** none new. Consequence to state in the PR: every Mac replaces its camera extension once at the next launch of this build, waiting as "update ready" while any app holds the camera (`M/CameraExtensionActivation.swift:587-596`). Owner decision: bump now. Task 1's `Package.swift` change already alters the extension binary (new deployment target) without touching a hashed input, which is the second reason this bump must ship in the same PR as Task 1.

- [ ] **Step 1: Failing checks.** After editing only line 206: `bash scripts/camera-extension-version.sh check` exits 1 with `sources changed but CameraConstants.extensionVersion is still 3003`. That message is the test.
- [ ] **Step 2: Bump to 3004, run `bash scripts/camera-extension-version.sh update`**, expect `recorded extensionVersion=3004 sourceHash=<new> cameraProfileUUID=91026fd2-5024-4cbe-affb-0fb475641f6b` (the UUID is unchanged from the record on main).
- [ ] **Step 3: Run to pass.** `bash scripts/camera-extension-version.sh check` (ok, 3004), `... self-test` (PASS), `bash scripts/tests/test-macos-min-version.sh` (one `FAIL` left only if Task 2 is not yet committed; with Tasks 1-3 all in, `PASS`). `swift build -c release`, then `COREVIDEO_REQUIRE_HELPERS=0 scripts/make-macos-shell-bundle.sh`, `scripts/check-macos-camera-extension.sh "mac-shell/.build/CoreVideo Pro.app"` and `--negatives`. Full shell suite: `M/ShellTestsVcamUpdate.swift:633` uses the string `"3003"` as fixture data for a parser, not as the bundled version; it must pass unchanged. If any test compares against `CameraExtensionPolicy.bundledVersion` with a literal, stop and report rather than edit the literal.
- [ ] **Step 4: Commit** `build(mac-vcam): camera extension requires macOS 14.2; version 3004`.

### Task 4: A failed notarization always stops the release and says what to do

**Files:**
- Create: `S/macos-notarize-lib.sh`, `S/tests/test-macos-notarize-lib.sh`
- Modify: `S/release-macos.sh:325-343` (the inline `notarize()` is replaced by sourcing the lib), `:346-353`, `:367-374` (call sites), preflight `:130-134`
- Modify: `S/make-macos-shell-bundle.sh:269-276` (`--notarize` path calls the lib; today it runs `notarytool submit --wait` and never reads the status, relying on `stapler` to fail afterwards)
- Modify: `.github/workflows/ci.yml` job `mac-shell-design-lint`: add `bash scripts/tests/test-macos-notarize-lib.sh` (pure bash with a fake `xcrun`; runs on Linux)

**Route:** implementer opus — notarization is the release's trust gate; reviewer opus, plus the fable pass in Task 15.

What reading shows, and what it does not: in `S/release-macos.sh:328-343` every failure path calls `die` inside a command substitution, and the assignment at `:350` / `:370` runs under `set -e`, so by reading, a rejected submission stops the script. The reports of a release that "exited 0 with notarization failed" (2026-11-14 for the plugin's scripts, 2026-11-15 for this one with a locked screen) are **not explained by reading this file**. This task therefore pins the behaviour with a test instead of trusting the reading, and makes the two known causes say what to do.

**Interfaces** (`scripts/macos-notarize-lib.sh`, sourced; the caller sets `PROFILE` and `NOTARY_LOG_DIR`; `XCRUN` defaults to `xcrun` and exists so the test can substitute a fake):
- `notary_preflight` → returns 0, or prints one reason and returns 1.
- `notarize_submit <file> <label>` → prints the submission id on stdout and returns 0 **only** when the notary status is exactly `Accepted`; every other case prints a reason on stderr and returns 1. Never calls `exit` (the caller decides), so it is testable in-process.
- `notarize_staple <path>` → `stapler staple` then `stapler validate`; returns 1 if either fails.
- `notary_reason <captured output>` → the operator sentence for a known cause (exact text in the sentences list): agreement (output contains `agreement`, or `403`), locked keychain (`No Keychain password item found`), otherwise the first line of the output.

- [ ] **Step 1: Write the failing test.** A fake `xcrun` in a temp dir is driven by `FAKE_NOTARY_MODE`. Cases, each asserting the return code **and** stdout **and** a stderr substring:

| Mode | Fake behaviour | Expect `notarize_submit` |
|---|---|---|
| `accepted` | exit 0, `{"id":"11111111-2222-3333-4444-555555555555","status":"Accepted"}` | rc 0, stdout is exactly the id |
| `invalid` | exit 0, same id, `"status":"Invalid"` | rc 1, stdout empty, stderr has `notarization Invalid` |
| `in-progress` | exit 0, `"status":"In Progress"` (timeout) | rc 1 |
| `agreement` | exit 1, text `Error: HTTP status code: 403. A required agreement is missing or has expired.` | rc 1, stderr has the agreement sentence |
| `locked` | exit 1, text `No Keychain password item found for profile: CoreVideo Pro` | rc 1, stderr has the locked-screen sentence |
| `empty` | exit 0, no output | rc 1, stderr has `no answer from the notary` |
| `no-id` | exit 0, `{"status":"Accepted"}` | rc 1 (an accepted answer with no id cannot be audited) |
| `garbage` | exit 0, `not json` | rc 1 |

  Plus: `notarize_staple` with a fake `stapler` exiting 65 returns 1; `notary_preflight` in `agreement` mode returns 1 with the agreement sentence. Finally a whole-script case: a 12-line driver script with `set -euo pipefail` that does `ID="$(notarize_submit f app)" || exit 1; echo "published"` must, in `invalid` mode, exit 1 and **never print `published`**.
- [ ] **Step 2: Run to fail** (no lib).
- [ ] **Step 3: Implement the lib; switch both scripts to it.** In `release-macos.sh` the two call sites become `APP_SUBMISSION="$(notarize_submit "$WORK/CoreVideoPro.zip" app)" || die "app notarization failed; nothing was written to dist/"` and the same for the pkg. Add, after the final `spctl` checks at `:379-395` and before anything is moved into `dist/`: `[ "$NOTARIZE" != 1 ] || { [ "$APP_SUBMISSION" != skipped ] && [ "$PKG_SUBMISSION" != skipped ]; } || die "internal: a notarized release has a skipped submission"`.
- [ ] **Step 4: Run to pass**; `bash -n` on all three scripts (CI already does this for the listed scripts at `ci.yml:145-147`; add the new lib to that list).
- [ ] **Step 5: Commit** `fix(release-mac): a notarization that is not Accepted always stops the release, with the reason`.

---

## PR B: uninstaller, packaging, permissions (Tasks 5-14, integration branch `mac-c20-integration`)

Order: Task 5 first, merged to the integration branch. Then four lanes in parallel worktrees: **U** = 6, 8, 9; **H** = 7, 10; **K** = 11, 12, 13; **C** = 14a, 14b. Lane K's Task 12 needs lane U's uninstaller binary only as a file path, so it can start against the Task 5 stub.

### Task 5: `UninstallKit` — the install manifest, the path guard, the camera report

**Files:**
- Modify: `mac-shell/Package.swift` (after the `CameraExtensionKit` target at `:8-11`, outside the hashed block): add `.target(name: "UninstallKit", path: "Sources/UninstallKit")`; add `"UninstallKit"` to the `CoreVideoProShell` dependencies at `:14`; add `.executableTarget(name: "CoreVideoProUninstaller", dependencies: ["UninstallKit"], path: "Sources/CoreVideoProUninstaller", linkerSettings: [.linkedFramework("AppKit"), .linkedFramework("Security")])`
- Create: `K/InstallManifest.swift`, `K/PathGuard.swift`, `K/CameraRemovalReport.swift`, `U/main.swift` (stub: prints `CoreVideoProUninstaller: not built yet` and exits 64; Task 9 replaces it)
- Create: `M/ShellTestsC20Uninstall.swift` (`c20UninstallCases`); Modify: `M/ShellTests.swift:4109` (append `+ c20UninstallCases`)

**Route:** implementer opus — this is the list of what gets deleted and the rule that guards it; reviewer opus, plus the fable pass.

**Interfaces** (all `public`, Foundation only, no AppKit, no process or file writes in this task):

```swift
public enum InstallScope: Equatable { case system, userData }

public enum InstallItemKind: Equatable {
    case appBundle(bundleId: String)                    // a directory whose Info.plist names this bundle id
    case directory                                      // removed with its contents
    case filesMatching(prefix: String, suffix: String)  // regular files that are direct children of `path`
    case pkgReceipt                                     // `path` is the receipt id; no file is touched
    case defaultsDomain                                 // `path` is the domain
    case keychainService                                // `path` is the service; every account under it
    case privacyGrants                                  // `path` is the bundle id given to tccutil
}

public struct InstallItem: Equatable {
    public let id: String; public let label: String     // label is operator text
    public let scope: InstallScope; public let kind: InstallItemKind
    public let path: String; public let allowedRoot: String   // allowedRoot is "" for the non-file kinds
}

public struct InstallManifest: Equatable {
    public let items: [InstallItem]
    public static func shipped(home: String) -> InstallManifest
    public static func allowedRoots(home: String) -> [String]
    public func problems(home: String) -> [String]       // empty when the manifest itself is well formed
}

public enum PathRefusal: String, Equatable {
    case notAbsolute, hasDotComponent, unknownRoot, notDirectChild, rootIsNotARealDirectory,
         isSymlink, wrongType, wrongBundleId, notOurSignature
}
public enum PathVerdict: Equatable { case ok, absent, refused(PathRefusal) }

public struct FileFacts: Equatable { public var exists: Bool; public var isSymlink: Bool; public var isDirectory: Bool; public var ownerUid: UInt32; public var mode: UInt16 }
public protocol FileInspecting { func facts(_ path: String) -> FileFacts; func realPath(_ path: String) -> String?; func bundleId(ofAppAt path: String) -> String?; func children(of path: String) -> [String] }
public protocol IdentityChecking { func isSignedByUs(_ path: String) -> Bool }   // team 42394L3353

public enum PathGuard {
    public static func lexical(_ item: InstallItem, home: String) -> PathRefusal?
    public static func check(_ item: InstallItem, home: String, files: FileInspecting, identity: IdentityChecking) -> PathVerdict
    public static func matches(_ item: InstallItem, files: FileInspecting) -> [String]   // filesMatching only; full paths, sorted
}

public enum CameraRemovalOutcome: String, Equatable {
    case removed, nothingInstalled = "nothing-installed", finishesAtRestart = "finishes-at-restart",
         cancelled, refused, timedOut = "timed-out"
}
public struct CameraRemovalReport: Equatable {
    public let outcome: CameraRemovalOutcome; public let detail: String
    public var line: String                         // "camera-removal: <outcome>" or "camera-removal: <outcome> (<detail>)"
    public var exitCode: Int32                      // removed, nothing-installed, finishes-at-restart: 0; cancelled 10; refused 11; timed-out 12
    public static func parse(_ output: String) -> CameraRemovalReport?   // the LAST matching line; nil when none
}
```

`InstallManifest.shipped(home:)` is exactly this, in this order (C19, C12 and C04 add items here when they add per-user state):

| id | scope | kind | path | allowedRoot |
|---|---|---|---|---|
| `app` | system | appBundle `us.iamfatness.corevideopro.shell` | `/Applications/CoreVideo Pro.app` | `/Applications` |
| `receipt-app` | system | pkgReceipt | `us.iamfatness.corevideopro.pkg` | |
| `receipt-core` | system | pkgReceipt | `us.iamfatness.corevideopro.core.pkg` | |
| `receipt-uninstaller` | system | pkgReceipt | `us.iamfatness.corevideopro.uninstaller.pkg` | |
| `library-folder` | system | directory | `/Library/Application Support/CoreVideo Pro` | `/Library/Application Support` |
| `user-support` | userData | directory | `<home>/Library/Application Support/CoreVideoPro` | `<home>/Library/Application Support` |
| `user-logs` | userData | filesMatching `CoreVideoPro-` … `.log` | `<home>/Library/Logs` | `<home>/Library/Logs` |
| `user-saved-state` | userData | directory | `<home>/Library/Saved Application State/us.iamfatness.corevideopro.shell.savedState` | `<home>/Library/Saved Application State` |
| `user-caches` | userData | directory | `<home>/Library/Caches/us.iamfatness.corevideopro.shell` | `<home>/Library/Caches` |
| `user-defaults` | userData | defaultsDomain | `us.iamfatness.corevideopro.shell` | |
| `keychain-stream` | userData | keychainService | `us.iamfatness.corevideopro.stream-key` | |
| `keychain-zoom` | userData | keychainService | `us.iamfatness.corevideopro.zoom-oauth` | |
| `keychain-social` | userData | keychainService | `us.iamfatness.corevideopro.social` | |
| `privacy-shell` | userData | privacyGrants | `us.iamfatness.corevideopro.shell` | |
| `privacy-engine` | userData | privacyGrants | `us.iamfatness.corevideopro.zoom-engine` | |

Never in any manifest: the recordings folder, `~/Library/Audio/Plug-Ins/VST3` (`M/VstInserts.swift:204`), `~/Library/Logs/DiagnosticReports`, anything outside `allowedRoots`.

`PathGuard` rules, applied in this order; the first that fails is the verdict:
1. `notAbsolute`: path or root does not start with `/`, or contains a NUL.
2. `hasDotComponent`: any component is `.`, `..` or empty (a doubled slash).
3. `unknownRoot`: `allowedRoot` is not one of `allowedRoots(home:)`, the six roots in the table.
4. `notDirectChild`: the target is not exactly one component below its root (for `filesMatching`, `path` must equal the root). Every file the uninstaller removes is therefore a named child of a known folder; there is no depth to walk.
5. `rootIsNotARealDirectory`: the root is missing, is a symlink, or `realPath(root) != root` (a symlinked home or a redirected Library folder is refused, loudly, rather than followed).
6. target does not exist → `.absent`.
7. `isSymlink`: the target itself is a symlink.
8. `wrongType`: `appBundle` and `directory` must be directories; `filesMatching` matches must be regular files (a matching directory or link is skipped and reported, not followed).
9. `wrongBundleId` (appBundle only): `Contents/Info.plist` `CFBundleIdentifier` differs.
10. `notOurSignature` (appBundle only): `identity.isSignedByUs` is false.

- [ ] **Step 1: Failing tests** (`c20-uninstall/` prefix). The fixture helper `c20Tree()` builds, under a **resolved** temp root `R`, the product's real shape: `R/Applications/CoreVideo Pro.app/Contents/Info.plist` (bundle id `us.iamfatness.corevideopro.shell`, `CFBundleShortVersionString` `1.0.0`, `CVPHeadlessCameraRemoval` true) and `Contents/MacOS/CoreVideoProShell`; `R/Library/Application Support/CoreVideo Pro/corevideo-native` and `Uninstall CoreVideo Pro.app/Contents/MacOS/CoreVideoProUninstaller`; `R/home/Library/Application Support/CoreVideoPro/` with `shell-preferences.json`, `shell-preferences.json.bak`, `shell-preferences.pre-1.0.0-20261203101500.n1.bak`, `source-grades.json`, `show-files-state.json`, `graphics/default.json`, `media/audio-bed/bed.wav`, `support-bundles/b.zip`, `telemetry-consent.json`; `R/home/Library/Logs/CoreVideoPro-core.log`, `CoreVideoPro-shell.log`, `Other.log`, and a directory `CoreVideoPro-trap.log/`; `R/home/Movies/CoreVideoPro/show.mov`. `c20Manifest(R)` is `shipped(home: R + "/home")` with `/Applications` and `/Library` re-rooted under `R` by a **test-only** initialiser `InstallManifest(items:)`; `allowedRoots` for the test are passed explicitly through an internal overload. The shipped manifest's own strings are asserted separately so re-rooting cannot hide a wrong constant.

```swift
("c20-uninstall/manifest-shipped-is-exact", …)      // ids, in order, equal the table; app path == "/Applications/CoreVideo Pro.app";
                                                    // library-folder path == "/Library/Application Support/CoreVideo Pro"; user-support ends "/Library/Application Support/CoreVideoPro"
                                                    // (two different folder names: "CoreVideo Pro" system, "CoreVideoPro" user); problems(home:) == []
("c20-uninstall/manifest-never-names-recordings", …) // no item path has the prefix "<home>/Movies"; no item path contains "Audio/Plug-Ins" or "DiagnosticReports"
("c20-uninstall/guard-lexical", …)
("c20-uninstall/guard-on-disk", …)
("c20-uninstall/guard-symlink-target", …)
("c20-uninstall/guard-files-matching", …)
("c20-uninstall/camera-report-grammar", …)
```

  Assertions, one line each:
  - `guard-lexical`: an item with path `Applications/X` → `.notAbsolute`; `/Applications/../etc` → `.hasDotComponent`; `/Applications//X` → `.hasDotComponent`; root `/usr/local` → `.unknownRoot`; path `/Applications/Sub/CoreVideo Pro.app` with root `/Applications` → `.notDirectChild`; path equal to its root (`/Applications`) → `.notDirectChild`; path `/ApplicationsEvil/CoreVideo Pro.app` with root `/Applications` → `.notDirectChild` (prefix without the slash is not containment).
  - `guard-on-disk` (real temp tree, real `FileInspecting`): `app` → `.ok`; after deleting the app → `.absent`; app whose Info.plist says `com.example.other` → `.refused(.wrongBundleId)`; identity fake returning false → `.refused(.notOurSignature)`; `library-folder` replaced by a regular file → `.refused(.wrongType)`.
  - `guard-symlink-target`: `R/Applications/CoreVideo Pro.app` replaced by a symlink to `R/home/Movies` → `.refused(.isSymlink)`; root `R/home/Library/Logs` replaced by a symlink to `R/home/Movies` → `user-logs` is `.refused(.rootIsNotARealDirectory)`; an **unresolved** temp root (the `/var/...` spelling) → `.refused(.rootIsNotARealDirectory)` (this is the fixture rule in Global Constraints, asserted so nobody "fixes" it by resolving inside the guard).
  - `guard-files-matching`: `matches(user-logs)` == `[".../CoreVideoPro-core.log", ".../CoreVideoPro-shell.log"]`: not `Other.log`, not the directory `CoreVideoPro-trap.log`, not a symlink named `CoreVideoPro-link.log`.
  - `camera-report-grammar`: `CameraRemovalReport(outcome: .removed, detail: "").line == "camera-removal: removed"`; `.refused` with detail `OSSystemExtensionErrorDomain 10` → `"camera-removal: refused (OSSystemExtensionErrorDomain 10)"`; `parse("noise\ncamera-removal: finishes-at-restart\n")?.outcome == .finishesAtRestart`; `parse` of two lines returns the last; `parse("camera-removal: banana") == nil`; `parse("") == nil`; exit codes `0, 0, 0, 10, 11, 12` in enum order.
- [ ] **Step 2: Run to fail** (`COREVIDEO_SHELL_TESTS_FILTER=c20-uninstall`; compile failure).
- [ ] **Step 3: Implement** the three files and the stub `main.swift`. The real `FileInspecting` uses `lstat`, `realpath` and `PropertyListSerialization`; the real `IdentityChecking` (`SecStaticCodeCreateWithPath` + `SecStaticCodeCheckValidity` against the requirement `anchor apple generic and certificate leaf[subject.OU] = "42394L3353"`) is compiled here and **called by no test**.
- [ ] **Step 4: Run to pass**; full suite; selfcheck; lint (the new folders are scanned); `bash scripts/camera-extension-version.sh check` (must still say ok: the `Package.swift` edits are outside the markers).
- [ ] **Step 5: Commit** `feat(mac-uninstall): UninstallKit manifest, path guard and camera-removal report`. Merge to `mac-c20-integration`; lanes start.

### Task 6 (lane U): The uninstall plan and the executor

**Files:**
- Create: `K/UninstallPlan.swift`, `K/UninstallExecutor.swift`
- Test: `M/ShellTestsC20Uninstall.swift`

**Route:** implementer opus — it decides what is deleted, in what order, and what each failure means; reviewer opus, plus the fable pass.

**Interfaces:**

```swift
public enum ItemOutcome: Equatable {
    case removed, wasNotThere, kept(String), notRemoved(String), finishesAtRestart
}
public struct SummaryLine: Equatable { public let itemId: String; public let label: String; public let outcome: ItemOutcome }

public enum UninstallRefusal: Equatable {
    case running([String])                    // names of our processes that are alive
    case cameraNotRemoved(CameraRemovalReport)
    case elevationUnsafe(String)              // Task 8's reason sentence
    case passwordNotGiven
}

public enum CameraStep: Equatable {
    case runShell                             // run the installed shell headless
    case skipAppMissing                       // app already gone: cannot remove; say how
    case skipAppTooOld                        // app lacks CVPHeadlessCameraRemoval
    case skipAppNotOurs(PathRefusal)          // never execute a binary that failed the guard
}

public struct UninstallChoices: Equatable { public var removeUserData: Bool; public var recordingsFolder: String? }

public enum UninstallPlan {
    public static let order: [String]         // item ids in removal order (below)
    public static func canStart(running: [String]) -> UninstallRefusal?
    public static func cameraStep(appVerdict: PathVerdict, appSupportsHeadlessRemoval: Bool) -> CameraStep
    public static func afterCamera(_ report: CameraRemovalReport) -> UninstallRefusal?      // nil = go on
    public static func systemItems(_ manifest: InstallManifest) -> [InstallItem]            // scope .system, in `order`
    public static func userItems(_ manifest: InstallManifest, choices: UninstallChoices, home: String) -> [(InstallItem, ItemOutcome?)]
        // nil outcome = remove it; .kept("…") = the box is not ticked; .notRemoved("…") = refused before any attempt
    public static func summary(camera: CameraStep, cameraReport: CameraRemovalReport?,
                               system: [SummaryLine], user: [SummaryLine]) -> [SummaryLine]
    public static func needsRestart(_ lines: [SummaryLine]) -> Bool
}

public protocol Removing {                    // every side effect the executor has
    func removeTree(_ path: String) throws    // must not follow links: unlink a link, recurse a real directory
    func removeFile(_ path: String) throws
    func forgetReceipt(_ id: String) -> Bool
    func deleteDefaultsDomain(_ domain: String) -> Bool
    func deleteKeychainService(_ service: String) -> Bool
    func resetPrivacyGrants(_ bundleId: String) -> Bool
}

public enum UninstallExecutor {
    /// Re-validates each item immediately before acting on it. Never throws: every failure is a SummaryLine.
    public static func run(_ items: [InstallItem], home: String, files: FileInspecting,
                           identity: IdentityChecking, remover: Removing) -> [SummaryLine]
    public static func encode(_ lines: [SummaryLine]) -> String        // "item=<id> outcome=<word>[:<code>]" per line
    public static func decode(_ text: String, manifest: InstallManifest) -> [SummaryLine]?   // nil if any line is malformed or names an unknown id
}
```

Decisions the signatures do not determine:
- `order` = `["app", "receipt-app", "receipt-core", "receipt-uninstaller", "library-folder", "user-support", "user-logs", "user-saved-state", "user-caches", "user-defaults", "keychain-stream", "keychain-zoom", "keychain-social", "privacy-shell", "privacy-engine"]`. The camera comes before all of them and is not an item. `library-folder` is the last system item because it holds the running uninstaller. User items come after the system step so a cancelled password prompt has deleted nothing of the operator's.
- `afterCamera`: `removed`, `nothingInstalled`, `finishesAtRestart` → nil (go on). `cancelled`, `refused`, `timedOut` → `.cameraNotRemoved(report)`; the uninstall stops and nothing has been deleted (spec 4.1 step 2).
- `cameraStep`: verdict `.absent` → `.skipAppMissing`; `.refused(r)` → `.skipAppNotOurs(r)`; `.ok` and the key false → `.skipAppTooOld`; else `.runShell`. The three skips go on to the system step; the summary line for the camera says what the operator must do.
- `userItems` with `removeUserData == false`: every item is `.kept("You chose to keep your shows and settings.")` and **the function touches no file facts at all** (the file-safety rule). With it true: `user-support` is `.notRemoved("Your recordings folder is inside it.")` when `recordingsFolder`, after standardising, equals the item's path or lies under it; all other items are removed.
- The executor never widens: for `directory` and `appBundle` it calls `removeTree(item.path)` once; for `filesMatching` it calls `removeFile` on each `PathGuard.matches` result; it never builds a path from a directory listing below the first level.
- A failed removal is `.notRemoved("<the system error text>")` and the run continues with the next item (per-item reasons, the Windows rule). A refused verdict is `.notRemoved(<sentence for that PathRefusal>)` with no call to the remover.

- [ ] **Step 1: Failing tests.**

```swift
("c20-uninstall/plan-order", …)
("c20-uninstall/plan-refuses-while-running", …)
("c20-uninstall/plan-camera-gates", …)
("c20-uninstall/plan-camera-step-needs-the-capability-key", …)
("c20-uninstall/plan-keeps-user-data-untouched", …)
("c20-uninstall/plan-recordings-inside-support-folder", …)
("c20-uninstall/plan-cancelled-prompt-deletes-nothing", …)
("c20-uninstall/executor-removes-the-system-payload", …)
("c20-uninstall/executor-removes-user-data-when-ticked", …)
("c20-uninstall/executor-never-follows-a-link", …)
("c20-uninstall/executor-per-item-failure", …)
("c20-uninstall/executor-line-grammar", …)
```

  Assertions:
  - `plan-order`: `UninstallPlan.order` equals the list above; `systemItems(shipped).map(\.id) == ["app","receipt-app","receipt-core","receipt-uninstaller","library-folder"]`.
  - `plan-refuses-while-running`: `canStart(running: []) == nil`; `canStart(running: ["CoreVideo Pro"]) == .running(["CoreVideo Pro"])`; `["corevideo-native"]` alone also refuses (an orphaned core holds the files).
  - `plan-camera-gates`: for each outcome in enum order, `afterCamera` is `nil, nil, nil, refusal, refusal, refusal`; `needsRestart` is true only for a summary containing `.finishesAtRestart`.
  - `plan-camera-step-needs-the-capability-key`: `(.ok, true) → .runShell`; `(.ok, false) → .skipAppTooOld`; `(.absent, true) → .skipAppMissing`; `(.refused(.wrongBundleId), true) → .skipAppNotOurs(.wrongBundleId)`.
  - `plan-keeps-user-data-untouched`: with `removeUserData: false`, all ten user items are `.kept("You chose to keep your shows and settings.")`, and a `FileInspecting` spy passed alongside records **zero** calls.
  - `plan-recordings-inside-support-folder`: `recordingsFolder = "<home>/Library/Application Support/CoreVideoPro/recordings"` → `user-support` is `.notRemoved("Your recordings folder is inside it.")`, the other nine are nil; `recordingsFolder = "<home>/Movies/CoreVideoPro"` → all ten nil; `"<home>/Library/Application Support/CoreVideoPro/../CoreVideoPro/rec"` → refused as well (standardised first).
  - `plan-cancelled-prompt-deletes-nothing`: drive the same sequence the app will (Task 9's `UninstallFlow` is not built yet, so call the pieces): camera `removed`, elevation result `.passwordNotGiven`. Assert the temp tree is byte-for-byte unchanged (file list and sizes), the remover spy recorded zero calls, and `summary(...)` has the camera line `.removed`, `app` `.notRemoved("The administrator password was not given.")`, and every user item `.kept("Nothing was removed because CoreVideo Pro itself was not removed.")` **even with `removeUserData: true`**.
  - `executor-removes-the-system-payload` (real temp tree, real `Removing` rooted nowhere special: it acts on the full paths it is given): after `run(systemItems, …)`: `R/Applications/CoreVideo Pro.app` and `R/Library/Application Support/CoreVideo Pro` do not exist; `R/Applications` and `R/Library/Application Support` do; every file under `R/home` is unchanged; lines are `removed, removed, removed, removed, removed` (receipts go through a fake `forgetReceipt` returning true); the fake recorded ids `["us.iamfatness.corevideopro.pkg","us.iamfatness.corevideopro.core.pkg","us.iamfatness.corevideopro.uninstaller.pkg"]`.
  - `executor-removes-user-data-when-ticked`: after running the ten user items: `R/home/Library/Application Support/CoreVideoPro` is gone (including the `.bak`, the `pre-1.0.0` set and `show-files-state.json`); `CoreVideoPro-core.log` and `-shell.log` are gone; `Other.log` and the directory `CoreVideoPro-trap.log/` remain; `R/home/Movies/CoreVideoPro/show.mov` remains; `user-saved-state` and `user-caches` are `.wasNotThere`; fakes recorded one defaults domain, three Keychain services, two privacy resets.
  - `executor-never-follows-a-link`: replace `R/Applications/CoreVideo Pro.app` with a symlink to `R/home/Movies/CoreVideoPro` → line is `.notRemoved("It is a link to somewhere else, so it was left alone.")`, `show.mov` exists, the link still exists. Second case, a symlink **inside** a real tree (`R/Library/Application Support/CoreVideo Pro/link → R/home/Movies/CoreVideoPro`): the folder is removed, `show.mov` still exists. Third case, the swap race: a `FileInspecting` wrapper that swaps the app for a symlink after the **first** `facts` call; because the executor re-validates immediately before `removeTree` and `removeTree` unlinks links, `show.mov` still exists whichever way the race falls.
  - `executor-per-item-failure`: a remover that throws `EPERM` for `app` → `app` is `.notRemoved(...)` containing "Operation not permitted", and `library-folder` is still `.removed`.
  - `executor-line-grammar`: `encode` of `[app removed, receipt-app wasNotThere, library-folder notRemoved("x")]` == `"item=app outcome=removed\nitem=receipt-app outcome=absent\nitem=library-folder outcome=failed:x\n"`; `decode(encode(x)) == x`; `decode("item=evil outcome=removed\n", …) == nil`; `decode("rm -rf /\n", …) == nil`.
- [ ] **Step 2: Run to fail. Step 3: Implement.** The real `Removing.removeTree` uses `FileManager.removeItem(atPath:)` after an `lstat` that confirms the path is still not a link; `forgetReceipt` runs `/usr/sbin/pkgutil --forget <id>` with the id passed as its own argument (no shell); `resetPrivacyGrants` runs `/usr/bin/tccutil reset All <bundleId>`; `deleteKeychainService` is `SecItemDelete` with class generic-password, the service, and `kSecMatchLimitAll`, and never reads an item; `deleteDefaultsDomain` is `UserDefaults().removePersistentDomain(forName:)`. **No test calls the real `forgetReceipt`, `resetPrivacyGrants`, `deleteKeychainService` or `deleteDefaultsDomain`**: tests wrap the real file remover in a struct that fakes those four.
- [ ] **Step 4: Run to pass; full suite; selfcheck; lint.**
- [ ] **Step 5: Commit** `feat(mac-uninstall): uninstall plan and executor (per-item outcomes, never follows a link)`.

### Task 7 (lane H): Headless camera removal in the shell

**Files:**
- Create: `M/CameraRemovalHeadless.swift`
- Modify: `M/ShellApp.swift:58-71` (after the two harness checks, before `DesignFonts.register()`: `if CommandLine.arguments.contains(CameraRemovalHeadless.argument) { CameraRemovalHeadless.runAndExit() }`)
- Modify: `M/CameraExtensionActivation.swift` (`CameraExtensionRequestReducer.reduce`, the `.finished` case for `.deactivate`)
- Create: `M/ShellTestsC20CameraRemoval.swift` (`c20CameraRemovalCases`); Modify: `M/ShellTests.swift:4109` (append the name)

**Route:** implementer sonnet — reuses the existing activator and a pure reducer; reviewer opus — it runs on the entitlement-bearing path and changes what the Settings removal reports.

**Found while planning (the spec says the app "already models this"; it half does):** `CameraExtensionRequestReducer.reduce` returns `.notInstalled` for a finished deactivation whether or not macOS said a restart is required (`M/CameraExtensionActivation.swift`, the line `case .deactivate: return .notInstalled`), while `AppModel.removeVirtualCamera` has a branch for `.needsReboot` that can therefore never run (`M/AppModel.swift:1604-1614`, "Restart your Mac to finish removing the virtual camera."). This task makes the reducer return `.needsReboot` when `rebootRequired` is true, which brings that existing sentence to life in Settings and gives the uninstaller its "finishes at restart" outcome.

**Interfaces:**
- `enum CameraRemovalHeadless { static let argument = "--remove-camera-extension"; static let timeout: TimeInterval = 120; static func report(for state: CameraExtensionState, installsBefore: [CameraExtensionInstall]?) -> CameraRemovalReport?; static func report(forFailure domain: String, code: Int) -> CameraRemovalReport; @MainActor static func run(activator: CameraExtensionActivating, timeout: TimeInterval, finish: @escaping (CameraRemovalReport) -> Void); static func runAndExit() -> Never }`
- Mapping (pure, tested): installs known and empty → `nothingInstalled` **without submitting a request**; state `.notInstalled` → `removed`; `.needsReboot` → `finishesAtRestart`; failure `OSSystemExtensionErrorDomain` code 4 (extension not found) → `nothingInstalled`; codes 11 (request cancelled) and 13 (authorization required) → `cancelled`; any other failure → `refused` with detail `"<domain> <code>"`; no answer within `timeout` → `timedOut`. **UNVERIFIED:** which code macOS sends when the operator cancels the password sheet (Task 15 step 6 records it); both candidates map to `cancelled`.
- The deactivation failure must reach this mapping as a domain and code. Today a failed deactivation is folded into `CameraExtensionPolicy.state(forActivationError:)`, whose text says "Couldn't install the virtual camera" (`M/CameraExtensionActivation.swift:397-409`): wrong for a removal. Add `case removalFailed(domain: String, code: Int)`? **No**: `CameraExtensionState` is switched over across the shell. Instead the headless runner uses `SystemCameraExtensionActivator` through a new method `deactivate(reporting:)` on the concrete class (not the protocol) that hands the raw `(domain, code)` to the caller; the protocol and every existing caller are unchanged.
- `runAndExit()`: sets the activation policy to `.prohibited` (no Dock icon, no window), runs `run` on the main run loop with the real activator, prints **exactly one** `camera-removal:` line on stdout, and exits with `report.exitCode`. It does not touch prefs, does not start the core, does not register fonts. It leaves `cameraExtensionOptedIn` alone (the prefs file is the operator's; the box may not be ticked).

- [ ] **Step 1: Failing tests** (`c20-vcam-remove/`):
  - `reducer-deactivate-reports-restart`: `var r = CameraExtensionRequestReducer(kind: .deactivate)`; `r.reduce(.finished(rebootRequired: true)) == .needsReboot`; a fresh one with `false` → `.notInstalled`. First grep the existing suites for a case asserting the old value (`ShellTestsVcamUpdate.swift`, `ShellTests.swift`); if one exists, change it in this commit and say so in the PR.
  - `report-mapping`: the table above, one `expectEqual` per row, including `report(for: .notInstalled, installsBefore: [])?.outcome == .nothingInstalled` and `report(forFailure: "OSSystemExtensionErrorDomain", code: 10).line == "camera-removal: refused (OSSystemExtensionErrorDomain 10)"`.
  - `run-with-fake-activator`: `FakeCameraExtensionActivator` with `installed = [CameraExtensionInstall(version: "3004", enabled: true)]` → `run` finishes with `.removed` and `calls == ["deactivate"]`; with `installed = []` → `.nothingInstalled` and `calls` has no `"deactivate"`; with `installed = nil` (macOS refused the query) → a deactivation is still submitted (do not assume "nothing installed" from a failed query).
  - `run-times-out`: a fake that never answers, `timeout: 0.05` → `.timedOut`, reported once.
  - `settings-removal-says-restart`: on an `AppModel` wired to a fake activator whose deactivate yields `.needsReboot`, `removeVirtualCamera()` then `spin` → `virtualCameraRemovalStatus == "Restart your Mac to finish removing the virtual camera."` and `cameraExtensionOptedIn == false`. (If `FakeCameraExtensionActivator.deactivate` cannot be scripted today, add a `deactivateResult` property defaulting to `.notInstalled`.)
- [ ] **Step 2: Run to fail. Step 3: Implement.**
- [ ] **Step 4: Run to pass; full suite; selfcheck; lint.** The harness never executes `runAndExit()` (it would submit a real request): the argument check sits after the harness exits at `M/ShellApp.swift:63-68`, and a test asserts `CameraRemovalHeadless.argument == "--remove-camera-extension"` only.
- [ ] **Step 5: Commit** `feat(mac-vcam): headless camera removal for the uninstaller; a removal that needs a restart says so`.

### Task 8 (lane U): The administrator step

**Files:**
- Create: `K/ElevationGuard.swift`, `K/PrivilegedRemoval.swift`, `K/ProcessScan.swift`
- Test: `M/ShellTestsC20Uninstall.swift`

**Route:** implementer opus — it runs as root and deletes; reviewer opus, plus the fable pass.

How it works: the uninstaller asks macOS once for an administrator password by running **its own executable** as root with the single fixed argument `--privileged-remove` (`NSAppleScript`: `do shell script "<quoted fixed path> --privileged-remove" with administrator privileges`). No helper is installed, registered or left behind. The root process takes no path from its arguments, its environment or any file: it builds `InstallManifest.shipped(home: "")`, takes the system items, and runs Task 6's executor with the real guard. **UNVERIFIED:** that `do shell script … with administrator privileges` works from a hardened-runtime app with no entitlements (it sends no Apple Event to another app); Task 15 step 5 proves it. If it does not, stop and bring the owner the alternatives; do not add an entitlement or a helper on your own.

**Interfaces:**

```swift
public enum InstalledLayout {                 // constants only
    public static let uninstallerApp = "/Library/Application Support/CoreVideo Pro/Uninstall CoreVideo Pro.app"
    public static let uninstallerExecutable = uninstallerApp + "/Contents/MacOS/CoreVideoProUninstaller"
    public static let app = "/Applications/CoreVideo Pro.app"
    public static let shellExecutable = app + "/Contents/MacOS/CoreVideoProShell"
    public static let privilegedArgument = "--privileged-remove"
    public static let processPaths: [String]  // shellExecutable, app + "/Contents/Resources/corevideo-native",
                                              // "/Library/Application Support/CoreVideo Pro/corevideo-native",
                                              // app + "/Contents/Resources/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine"
}

public enum ElevationRefusal: String, Equatable { case notTheInstalledCopy, notRootOwned, writableByOthers, isSymlink }
public enum ElevationGuard {
    /// nil = safe to ask for the password. Checks the executable and EVERY folder above it up to "/Library".
    public static func check(executablePath: String, files: FileInspecting,
                             expected: String = InstalledLayout.uninstallerExecutable) -> ElevationRefusal?
    public static func command(expected: String = InstalledLayout.uninstallerExecutable) -> String   // the shell-quoted line for do shell script
}

public protocol ProcessListing { func executablePaths() -> [String] }   // real: proc_listallpids + proc_pidpath
public enum ProcessScan { public static func ours(_ list: ProcessListing, paths: [String] = InstalledLayout.processPaths) -> [String] }  // display names

public enum PrivilegedRemoval {
    /// The whole root-side program. Returns the text to print and the exit code. `euid` is injected for tests.
    public static func run(arguments: [String], euid: UInt32, files: FileInspecting, identity: IdentityChecking,
                           remover: Removing, processes: ProcessListing,
                           manifest: InstallManifest = .shipped(home: "")) -> (output: String, exitCode: Int32)
}
```

Rules:
- `ElevationGuard`: the running executable's path must equal the constant exactly (a copy on the Desktop → `notTheInstalledCopy`). The executable, `Contents/MacOS`, `Contents`, the `.app`, `/Library/Application Support/CoreVideo Pro`, `/Library/Application Support` and `/Library` must each be owned by uid 0 (`notRootOwned`), have neither group nor other write permission (`writableByOthers`), and not be a symlink (`isSymlink`). This is the same test the shell already applies before it runs the installed core (`M/CoreLocation.swift:49-54`); it is what makes "run my own executable as root" safe.
- `ElevationGuard.command()` returns the path wrapped in single quotes plus the argument. The constant contains no single quote; a test asserts that, so quoting can never be defeated by a future rename.
- `PrivilegedRemoval.run`: `arguments` must be exactly `[privilegedArgument]`, else `("usage", 64)`; `euid != 0` → `("not root", 77)`; any of our processes alive → every system item reported `failed:CoreVideo Pro is running` and exit 1, nothing removed (the app could have been reopened while the password sheet was up); otherwise `UninstallExecutor.run(systemItems)` and `encode`; exit 0 when no line is `notRemoved`, else 1. It ignores `HOME`, `PATH` (child tools are called by absolute path) and every other variable.

- [ ] **Step 1: Failing tests.**
  - `elevation-refuses-a-copy`: `check(executablePath: "/Users/x/Desktop/Uninstall CoreVideo Pro.app/Contents/MacOS/CoreVideoProUninstaller", …) == .notTheInstalledCopy` with a spy proving no file was inspected.
  - `elevation-ownership-chain`: a fake `FileInspecting` describing the seven paths as uid 0, mode `0755` → nil; then one at a time: the `.app` with uid 501 → `.notRootOwned`; `Contents/MacOS` with mode `0775` → `.writableByOthers`; the executable with mode `0757` → `.writableByOthers`; `/Library/Application Support/CoreVideo Pro` as a symlink → `.isSymlink`.
  - `elevation-command-is-fixed`: `command() == "'/Library/Application Support/CoreVideo Pro/Uninstall CoreVideo Pro.app/Contents/MacOS/CoreVideoProUninstaller' --privileged-remove"`; `!InstalledLayout.uninstallerExecutable.contains("'")`.
  - `privileged-usage-and-root`: `run(arguments: [], euid: 0, …).exitCode == 64`; `["--privileged-remove", "/tmp/x"]` → 64 (a second argument is refused, not ignored); `euid: 501` → 77; in all three the remover spy has zero calls.
  - `privileged-refuses-while-running`: a process list containing `InstalledLayout.shellExecutable` → exit 1, output has `item=app outcome=failed:CoreVideo Pro is running`, zero remover calls.
  - `privileged-removes-system-items-only`: with the Task 5 temp tree and a re-rooted manifest passed in: exit 0; output decodes to five `removed` lines; nothing under `R/home` changed; **the user items in the manifest were never inspected** (spy on `FileInspecting` paths: none starts with `R/home`).
  - `privileged-default-manifest-has-no-home`: `InstallManifest.shipped(home: "")` system items are exactly the five constants and contain no path starting with `/Users` or `/Library/Application Support/CoreVideoPro`.
  - `process-scan`: paths `["/usr/bin/true", InstalledLayout.shellExecutable]` → `["CoreVideo Pro"]`; the `/Library` core path → `["CoreVideo Pro media core"]`; the engine path → `["CoreVideo Pro Zoom engine"]`; a process at `/Users/x/dev/CoreVideoProShell` → `[]` (a developer's own build is not ours to block on).
- [ ] **Step 2: Run to fail. Step 3: Implement. Step 4: Run to pass; full suite; lint.**
- [ ] **Step 5: Commit** `feat(mac-uninstall): the administrator step (fixed command, ownership chain, root-side re-validation)`.

### Task 9 (lane U): The uninstaller app

**Files:**
- Create: `K/UninstallFlow.swift` (the testable state machine), `K/UninstallCopy.swift` (every sentence)
- Replace: `U/main.swift`; Create: `U/UninstallerWindow.swift` (AppKit view code only)
- Test: `M/ShellTestsC20Uninstall.swift`

**Route:** implementer sonnet — a window over a tested state machine, from a precise plan; reviewer opus — it sequences the deletion.

**Interfaces:**

```swift
public protocol UninstallEnvironment {       // everything the flow touches; the app supplies the real one, tests a fake
    func runningProcesses() -> [String]
    func askAppToQuit()                                        // NSRunningApplication.terminate(); never forceTerminate
    func appVerdict() -> PathVerdict
    func appSupportsHeadlessCameraRemoval() -> Bool            // Info.plist CVPHeadlessCameraRemoval == true
    func removeCamera(_ done: @escaping (CameraRemovalReport?) -> Void)   // runs InstalledLayout.shellExecutable with the one argument; nil = no parsable line
    func elevationRefusal() -> ElevationRefusal?
    func runPrivilegedStep(_ done: @escaping (PrivilegedResult) -> Void)
    func recordingsFolder() -> String?                         // read ONLY when the box is ticked
    func runUserItems(_ items: [InstallItem]) -> [SummaryLine]
    func openCameraExtensionSettings(); func restartMac()
}
public enum PrivilegedResult: Equatable { case lines([SummaryLine]), passwordNotGiven, failed(String) }

public final class UninstallFlow {
    public enum Phase: Equatable { case ready, blocked(UninstallRefusal), working(String), stopped(UninstallRefusal), done([SummaryLine]) }
    public private(set) var phase: Phase
    public var removeUserData = false
    public var onChange: (() -> Void)?
    public init(environment: UninstallEnvironment, manifest: InstallManifest, home: String)
    public func refresh()            // re-reads runningProcesses; ready <-> blocked(.running)
    public func uninstall()          // camera -> administrator step -> user items -> done
}
```

Flow rules (the order is the spec's 4.1, with the one change argued under Task 6: user data after the administrator step):
1. `refresh()` is called at launch and once a second while `blocked`. Uninstall is disabled while blocked.
2. `uninstall()`: `elevationRefusal()` first (a copy that cannot ask for a password must fail **before** the camera is removed) → `stopped(.elevationUnsafe(sentence))`.
3. Camera, per `UninstallPlan.cameraStep`. A nil report from the shell (it crashed, printed nothing) is treated as `refused` with detail `no answer`.
4. `runPrivilegedStep`. `.passwordNotGiven` → `done(summary)` built as in Task 6's cancelled-prompt case. `.failed(text)` → the same with that text as the reason.
5. Only if the app line is `removed` or `wasNotThere`, and the box is ticked: `recordingsFolder()` then `runUserItems`. If the box is not ticked, `recordingsFolder()` is never called and no user path is inspected.
6. `done(lines)`; Restart is offered when `needsRestart`.

Real environment notes (view layer, not unit-tested; owner-verified in Task 15):
- `recordingsFolder()` reads the top-level string key `recordingFolder` (`M/ShellPrefs.swift:245,351`) from `~/Library/Application Support/CoreVideoPro/shell-preferences.json` with `JSONSerialization` (one key, read-only, no decode of the whole file, no write; the file's `.bak` and restore record are not opened). A missing key, or an unreadable or damaged file, returns the default `~/Movies/CoreVideoPro` (`M/RecordingFolder.swift:17-20`), which is outside the folder.
- The window is built entirely in code (`NSWindow`, `NSStackView`, `NSTextField(labelWithString:)`, `NSButton(checkboxWithTitle:)`), using system fonts and colours. **It loads nothing from its bundle after launch**, because the administrator step deletes that bundle while the app is still showing the summary. No nib, no asset catalog, no localized-string lookup after `applicationDidFinishLaunching`.
- `main.swift`: if `CommandLine.arguments.dropFirst().first == InstalledLayout.privilegedArgument`, call `PrivilegedRemoval.run(...)` with the real seams, print, `exit(code)`, **before** `NSApplication` is created. Otherwise start the app.

- [ ] **Step 1: Failing tests** with a scripted fake environment (`c20-uninstall/flow-…`):
  - `flow-blocked-while-running`: fake reports `["CoreVideo Pro"]` → `phase == .blocked(.running(["CoreVideo Pro"]))`; `uninstall()` does nothing (no camera call); after the fake reports `[]` and `refresh()` → `.ready`.
  - `flow-happy-path-keeps-data`: camera `removed`, privileged `.lines(five removed)`, box not ticked → `done` with 1 + 5 + 10 lines; the ten user lines are `.kept(...)`; the fake recorded `calls == ["elevationRefusal","appVerdict","supportsHeadless","removeCamera","runPrivilegedStep"]`, i.e. **no `recordingsFolder`, no `runUserItems`**.
  - `flow-happy-path-removes-data`: box ticked → calls end with `"recordingsFolder","runUserItems"`; `runUserItems` received ten items.
  - `flow-camera-cancelled-stops`: camera `cancelled` → `stopped(.cameraNotRemoved(...))`; `runPrivilegedStep` never called.
  - `flow-password-not-given`: camera `removed`, privileged `.passwordNotGiven`, box ticked → `done`; `runUserItems` never called; app line reason "The administrator password was not given."
  - `flow-app-already-in-trash`: `appVerdict == .absent` → no `removeCamera` call; the camera line is `.notRemoved(UninstallCopy.cameraNeedsSettings)`; the privileged step still runs.
  - `flow-unsafe-copy-touches-nothing`: `elevationRefusal == .notTheInstalledCopy` → `stopped(.elevationUnsafe(...))`; `calls == ["elevationRefusal"]`.
  - `flow-finishes-at-restart`: camera `finishesAtRestart` → flow goes on; `UninstallPlan.needsRestart(lines) == true`.
  - `copy-is-exact`: one `expectEqual` per sentence in the sentences list (section "Uninstaller").
- [ ] **Step 2: Run to fail. Step 3: Implement the flow, the copy, then the window.**
- [ ] **Step 4: Run to pass; full suite; selfcheck; lint** (the uninstaller sources must pass the design lint with **no** `// design-lint: allow`).
- [ ] **Step 5: Commit** `feat(mac-uninstall): the uninstaller app (flow, sentences, window)`.

### Task 10 (lane H): Reach the uninstaller from the app

**Files:**
- Modify: `M/ShellApp.swift:113-116` (`.commands`: add `CommandGroup(after: .appInfo) { Button("Uninstall CoreVideo Pro…") { model.openUninstaller() } }`)
- Modify: `M/SettingsPane.swift` card "System" (`:376-408`), after the "Remove virtual camera" row at `:391`: a row with the button "Uninstall CoreVideo Pro…" and the status line
- Create: `M/UninstallEntry.swift`
- Test: `M/ShellTestsC20CameraRemoval.swift`

**Route:** implementer sonnet — one menu item, one row, a small pure decision; reviewer sonnet — no on-air state; the quit goes through the existing guard untouched.

**Interfaces:**
- `enum UninstallEntryPolicy { enum Action: Equatable { case openThenQuit(String), explain(String) }; static func action(uninstallerExists: Bool, isInstalledCopy: Bool) -> Action }` → `openThenQuit(InstalledLayout.uninstallerApp)` when both are true; `explain("The uninstaller is not on this Mac. Run the CoreVideo Pro installer again to add it.")` when the file is missing; `explain("This copy of CoreVideo Pro was not installed by the installer, so there is nothing to uninstall. Drag it to the Trash.")` when the app is not running from `/Applications`.
- `AppModel.openUninstaller()` and `@Published var uninstallEntryStatus: String?`. On `openThenQuit`: open the uninstaller with `NSWorkspace`, then `NSApp.terminate(nil)`. The quit therefore goes through `ShellAppDelegate.applicationShouldTerminate` and the quit guard (`M/ShellApp.swift:30-35`, `M/QuitGuard.swift`); if the operator answers "Keep running", the uninstaller simply stays on "CoreVideo Pro is running". Under `ShellHarness.isActive` the method records the action in `uninstallEntryActionForTesting` and opens and quits nothing.

- [ ] **Step 1: Failing tests** (`c20-vcam-remove/entry-…`): the three policy rows with exact strings; on a harness `AppModel`, `openUninstaller()` sets `uninstallEntryActionForTesting` and leaves the process running.
- [ ] **Step 2-4: fail, implement, pass; full suite; lint.** Attach `COREVIDEO_SHELL_TAB_SNAPSHOT` of the Settings tab to the PR.
- [ ] **Step 5: Commit** `feat(mac-shell): Uninstall CoreVideo Pro… in the app menu and Settings`.

### Task 11 (lane K): Bundle and sign the uninstaller; the app's new plist keys

**Files:**
- Create: `S/make-macos-uninstaller-bundle.sh`, `S/tests/test-macos-uninstaller-bundle.sh`
- Modify: `S/make-macos-shell-bundle.sh:130-134` (app Info.plist, **outside** the hashed block): add `CVPHeadlessCameraRemoval` `<true/>`, `NSLocalNetworkUsageDescription`, and `NSBonjourServices` `[_http._tcp]` (needed by Task 14a's local-network test; **UNVERIFIED** that macOS requires it on the Mac)
- Modify: `.github/workflows/ci.yml` job `mac-shell-tests`: after the app bundle step, `scripts/make-macos-uninstaller-bundle.sh` then `scripts/tests/test-macos-uninstaller-bundle.sh "mac-shell/.build/Uninstall CoreVideo Pro.app" "mac-shell/.build/CoreVideo Pro.app"`; add both new scripts to the `bash -n` list at `:145-147`

**Route:** implementer opus — signing and what the root-run binary is sealed with; reviewer opus, plus the fable pass.

**Interfaces:**
- `scripts/make-macos-uninstaller-bundle.sh` — env `COREVIDEO_UNINSTALLER_BIN` (default `mac-shell/.build/release/CoreVideoProUninstaller`), `COREVIDEO_UNINSTALLER_OUT` (default `mac-shell/.build/Uninstall CoreVideo Pro.app`), `COREVIDEO_SIGN_IDENTITY` (unset = ad-hoc), `COREVIDEO_BUILD_NUMBER`. Info.plist: `CFBundleExecutable CoreVideoProUninstaller`, `CFBundleIdentifier us.iamfatness.corevideopro.uninstaller`, `CFBundleName "Uninstall CoreVideo Pro"`, `CFBundlePackageType APPL`, version and build as the app's (`scripts/macos-version.sh`), `LSMinimumSystemVersion` from `scripts/macos-min-version.sh`, `NSHighResolutionCapable true`. No usage strings, no URL types, no provisioning profile. Signed with `sign_one "$APP"` (`S/macos-sign-lib.sh:17-21`: hardened runtime and timestamp with a real identity) and **no `--entitlements` at all**. Prints the bundle path on the last line.
- Sentence added to the app plist: `NSLocalNetworkUsageDescription` = "CoreVideo Pro uses your local network for NDI, for remote control from Companion and other controllers, and to stream to devices on your network."

- [ ] **Step 1: Failing test** `test-macos-uninstaller-bundle.sh <uninstaller.app> <app>` (macOS; `SKIP` on Linux). Asserts: the six plist values above exactly; `LSMinimumSystemVersion` equals `scripts/macos-min-version.sh`; `codesign --verify --strict` passes; `codesign -d --entitlements - --xml` prints no `<key>` (the pattern at `S/release-macos.sh:290-291`); the bundle contains exactly `Contents/Info.plist`, `Contents/MacOS/CoreVideoProUninstaller`, `Contents/_CodeSignature/*` and nothing else (no resource the app could try to load after deleting itself); `scripts/check-macos-minos.sh <uninstaller.app>` passes; and on the **app**: `CVPHeadlessCameraRemoval` is `true`, `NSLocalNetworkUsageDescription` is the sentence above, and `scripts/camera-extension-version.sh check` still says ok.
- [ ] **Step 2: Run to fail. Step 3: Write the script and the plist edits. Step 4: Run to pass** (`swift build -c release` first), then `scripts/check-macos-camera-extension.sh` and `--negatives` on the app.
- [ ] **Step 5: Commit** `build(mac): bundle and sign the uninstaller; local-network usage string`.

### Task 12 (lane K): The package — third component, must-close, version check, no scripts

**Files:**
- Create: `S/macos-pkg-installation-check.js`, `S/tests/macos-pkg-installation-check.test.mjs`, `S/tests/test-macos-pkg-structure.sh`
- Modify: `S/make-macos-pkg.sh` (new `--uninstaller PATH` (required), new `--unsigned`; third component; distribution XML; new assertions)
- Modify: `S/release-macos.sh` (build the uninstaller bundle after `:248`; run the Mach-O audit loop at `:253-280`, the minimum-OS gate and the notarization over **both** apps: one zip holding both, `notarize_staple` on each; pass `--uninstaller`; manifest additions)
- Modify: `.github/workflows/ci.yml`: `version-sync` (ubuntu) runs `node --test scripts/tests/macos-pkg-installation-check.test.mjs`; `mac-shell-tests` runs `scripts/tests/test-macos-pkg-structure.sh` on the two ad-hoc bundles

**Route:** implementer opus — installer behaviour, signing and what lands root-owned on every Mac; reviewer opus, plus the fable pass.

**Interfaces:**
- `scripts/macos-pkg-installation-check.js` defines, in plain ES5 (Installer's JavaScript is old): `cvpParse(v)` → `[x,y,z]` or null for anything that is not `X.Y.Z` digits; `cvpIsOlder(a, b)` (numeric, per component); `cvpDecide(installed, incoming)` → `{ok: true}` or `{ok: false, title, message}`; and `cvpInstallCheck()` which reads `system.files.plistAtPath('/Applications/CoreVideo Pro.app/Contents/Info.plist')`, takes `CFBundleShortVersionString`, calls `cvpDecide(installed, '@VERSION@')`, and on refusal sets `my.result.type = 'Fatal'`, `.title`, `.message` and returns false. `make-macos-pkg.sh` substitutes `@VERSION@` and embeds the file in `<script>`; the distribution gains `<installation-check script="cvpInstallCheck();"/>`.
- Rule: refuse only when the installed app's `X.Y.Z` is **newer** than the package's. Equal versions install (a repair, or a newer build of the same version). No app, or an unreadable version → install. Build numbers are not compared (open owner question 1).
- Distribution additions: `<pkg-ref id="us.iamfatness.corevideopro.pkg"><must-close><app id="us.iamfatness.corevideopro.shell"/></must-close></pkg-ref>`; a third `<line choice>`, `<choice>` and `<pkg-ref>` for `us.iamfatness.corevideopro.uninstaller.pkg`. `require-scripts="false"` stays (`S/make-macos-pkg.sh:116`). **UNVERIFIED:** `must-close` behaviour and the exact look of both refusals in Installer and in `installer -pkg` (Task 15 steps 7-9).
- Third component: staged with `ditto` into its own root holding only `Uninstall CoreVideo Pro.app`, built with a component plist (`BundleIsRelocatable` false, `BundleIsVersionChecked` false, `BundleOverwriteAction` upgrade, `BundleHasStrictIdentifier` true), `--install-location "/Library/Application Support/CoreVideo Pro"`, identifier `us.iamfatness.corevideopro.uninstaller.pkg`. Non-relocatable matters: a relocatable bundle that the operator had copied elsewhere would be "upgraded" there instead.
- `--unsigned`: builds with `productbuild` and no `--sign`, skips the two signature checks, **refuses unless `--out` ends in `-UNSIGNED.pkg`**, and prints `NOT distributable: unsigned rehearsal package`. It exists so an agent and CI can exercise every structural assertion without a Developer ID. `release-macos.sh` never passes it.
- New assertions in `make-macos-pkg.sh`, each a `die`: the uninstaller's `CFBundleShortVersionString` equals `--version`; its payload is exactly the bundle (`pkgutil --payload-files`); its BOM (`lsbom -p fMUG`, as at `:141-144`) shows **every** entry `root wheel` with no group or other write bit (Task 8's ownership chain depends on this); after `pkgutil --expand-full`, the payload uninstaller passes `codesign --verify --strict` and **no component contains a `Scripts` entry** ("the package runs nothing: no preinstall, no postinstall"); the expanded `Distribution` contains `must-close`, `cvpInstallCheck` and `allowed-os-versions` with `min` equal to `scripts/macos-min-version.sh`.
- `manifest.json` additions (`S/release-macos.sh:402-448`): `"uninstaller": {"bundleId": "us.iamfatness.corevideopro.uninstaller", "installedAt": "/Library/Application Support/CoreVideo Pro/Uninstall CoreVideo Pro.app", "pkgIdentifier": "us.iamfatness.corevideopro.uninstaller.pkg"}` and `"pkg": {…, "identifiers": [the three ids]}`.

- [ ] **Step 1: Failing Node test.** Load the `.js` with `node:vm` into a context holding fake `system` and `my`. Cases (installed, package → result):
  - none installed, `1.0.0` → ok
  - `1.0.0`, `1.0.0` → ok
  - `1.0.0`, `1.3.0` → ok (upgrade)
  - `1.3.0`, `1.0.0` → refused; `title == "A newer CoreVideo Pro is installed"`; `message ==` the downgrade sentence in the sentences list with both versions filled in
  - `1.0.10`, `1.0.9` → refused (numeric, not string, comparison)
  - `1.0.9`, `1.0.10` → ok
  - `garbage`, `1.0.0` → ok; `1.0`, `1.0.0` → ok; plist read throws → ok
  - with `@VERSION@` left unsubstituted → `cvpInstallCheck()` returns true and sets no message (a packaging slip must not brick installs; `make-macos-pkg.sh` separately dies if the expanded Distribution still contains `@VERSION@`)
- [ ] **Step 2: Failing structure test** `test-macos-pkg-structure.sh` (macOS): builds an unsigned package from the two ad-hoc bundles into a temp dir. **Fixture shape:** the ad-hoc CI bundle has no core (`COREVIDEO_REQUIRE_HELPERS=0`), and `make-macos-pkg.sh:90-91` requires one, so the test copies the bundle and adds a real Mach-O at `Contents/Resources/corevideo-native` (`/usr/bin/true` copied and ad-hoc signed, then the app re-signed ad-hoc), never an empty file. Asserts: exit 0 and the `NOT distributable` line; `pkgutil --expand-full` shows three component packages with the three identifiers; payload of the third is the uninstaller only; no `Scripts`; Distribution contains the three markers and `min="14.2"`; `--unsigned --out x.pkg` (wrong suffix) exits non-zero; omitting `--uninstaller` exits non-zero; an uninstaller whose version differs exits non-zero with `version mismatch`.
- [ ] **Step 3: Run both to fail. Step 4: Implement. Step 5: Run both to pass**; `bash -n` on the edited scripts. `release-macos.sh` itself cannot be run by an agent (it signs and notarizes): the reviewer reads the diff against Task 4's lib, and the owner's rehearsal in Task 15 step 1 is its first execution.
- [ ] **Step 6: Commit** `build(mac-pkg): uninstaller component, must-close, refuse a downgrade, no scripts`.

### Task 13 (lane K): The owner's install-lifecycle check, and the docs

**Files:**
- Create: `S/tests/test-macos-install-lifecycle.sh`, `docs/reference/installer-macos.md`
- Modify: `docs/release-guide.md` (Mac section: the uninstaller, the minimum OS, "1.0.x is not offered for macOS 13.0-14.1"), `CHANGELOG.md` (Mac entry)

**Route:** implementer sonnet — a read-only assertion script and documentation from this plan; reviewer sonnet — nothing in it deletes or signs.

**Interfaces:** `scripts/tests/test-macos-install-lifecycle.sh <phase>` where phase is `installed`, `uninstalled-kept` or `uninstalled-all`. **It only reads** (`test -e`, `pkgutil --pkg-info`, `stat`, `systemextensionsctl list`): it installs nothing and removes nothing; the person at the Mac does those steps by hand between phases. It refuses to run unless `COREVIDEO_LIFECYCLE_OWNER=1` is set and prints why, so no agent and no CI job runs it by accident. Each phase prints one `ok` / `FAIL` line per assertion:
- `installed`: the app, the `/Library` core, the uninstaller exist; all three receipts are known to `pkgutil`; the uninstaller's ownership chain is root and not group/other writable; the core copy is byte-identical to the app's (`cmp`).
- `uninstalled-kept`: the app and `/Library/Application Support/CoreVideo Pro` are gone; no receipt remains; `systemextensionsctl list` has no enabled `us.iamfatness.corevideopro.shell.camera`; `~/Library/Application Support/CoreVideoPro/shell-preferences.json` and its `.bak` still exist with the checksums the `installed` phase recorded to `$TMPDIR/cvp-lifecycle.sums`; the two log files still exist.
- `uninstalled-all`: as above, and the user folder, the two logs and `~/Library/Preferences/us.iamfatness.corevideopro.shell.plist` are gone; `~/Movies/CoreVideoPro` still exists if it did.

`docs/reference/installer-macos.md` states, briefly: the three components and where they land; why the core copy is in `/Library` (camera extension sandbox, macOS 26.3); the Mac form of each Windows guarantee (Global Constraints); the manifest table from Task 5 and the rule that a new per-user file means a new manifest item; the root step's rules (Task 8); how the downgrade and OS refusals work; that the package runs no scripts and why.

- [ ] **Step 1:** Write the script; prove its refusal (`bash scripts/tests/test-macos-install-lifecycle.sh installed` without the variable exits 2 with the sentence) and `bash -n`. **Do not run a phase.**
- [ ] **Step 2:** Write the docs. **Step 3: Commit** `docs(mac): installer reference and the owner's install-lifecycle check`.

### Task 14a (lane C): Permission model and probes

**Files:**
- Create: `M/Permissions.swift`
- Modify: `M/ShellPrefs.swift` (two lenient fields: `permissionsChecklistShownVersion: String = ""`, `screenRecordingAsked: Bool = false`; add both to the encode/decode beside `cameraExtensionOptedIn` at `:221`; a missing key takes the default, per the strict-decoding rules at `:532-560`)
- Modify: `M/AppModel.swift` (state, wiring, `permissionsHealthLine` beside `stalledFeedsLine` at `:2468`)
- Create: `M/ShellTestsC20Permissions.swift` (`c20PermissionCases`); Modify: `M/ShellTests.swift:4109` (append the name)

**Route:** implementer sonnet — a pure model with injected probes and the tests specified; reviewer sonnet — no on-air state; the two prefs fields are additive and lenient (no migration).

**Interfaces:**

```swift
enum PermissionKind: String, CaseIterable { case camera, microphone, screenRecording, localNetwork, virtualCamera, systemAudio }
enum MediaAuthorization: Equatable { case notAsked, allowed, denied, restricted }
enum LocalNetworkResult: Equatable { case notTested, reachable, denied, inconclusive }
enum PermissionAction: Equatable { case allow, openSettings(URL), test, reopen, checkAgain, none }

struct PermissionRow: Equatable {
    let kind: PermissionKind; let title: String; let status: String
    let isProblem: Bool                     // drives the health line and the row's amber colour
    let action: PermissionAction; let actionLabel: String?; let disabledReason: String?
}

struct PermissionInputs: Equatable {
    var camera: MediaAuthorization; var microphone: MediaAuthorization
    var screenGranted: Bool; var screenGrantedAtLaunch: Bool; var screenAsked: Bool
    var localNetwork: LocalNetworkResult; var osMajor: Int
    var cameraExtension: CameraExtensionState; var cameraExtensionOptedIn: Bool
    var busyReason: String?                 // non-nil while recording, streaming or in a meeting
    var isInstalledApp: Bool
}

protocol PermissionProbing: AnyObject {
    func media(_ kind: PermissionKind) -> MediaAuthorization                 // camera, microphone
    func requestMedia(_ kind: PermissionKind, _ done: @escaping (Bool) -> Void)
    func screenRecordingGranted() -> Bool                                    // CGPreflightScreenCaptureAccess
    func requestScreenRecording()                                            // CGRequestScreenCaptureAccess
    func testLocalNetwork(_ done: @escaping (LocalNetworkResult) -> Void)    // a 3 s NWBrowser for _http._tcp
}
final class FakePermissionProbe: PermissionProbing { /* scripted values; records calls */ }
final class SystemPermissionProbe: PermissionProbing { /* AVCaptureDevice, CoreGraphics, Network */ }

enum PermissionChecklist {
    static func rows(_ i: PermissionInputs) -> [PermissionRow]               // always six, in PermissionKind order
    static func healthLine(_ rows: [PermissionRow]) -> String?               // first problem row, or nil
    static func shouldShowSheet(shownVersion: String, runningVersion: String, rows: [PermissionRow]) -> Bool
    static func settingsURL(_ kind: PermissionKind, osMajor: Int) -> URL
}
```

Row rules (titles and statuses are in the sentences list; this is the logic):
- Camera / Microphone: `notAsked` → status "Not asked yet", action `.allow`, not a problem. `allowed` → "Allowed", no action. `denied` → "Denied", `.openSettings`, **problem**. `restricted` → "Blocked by this Mac's management", no action, problem.
- Screen recording: granted now and at launch → "Allowed". Granted now, not at launch → "Allowed after you reopen CoreVideo Pro", action `.reopen`, `disabledReason = busyReason` (or the not-installed sentence when `!isInstalledApp`), not a problem. Not granted and never asked → "Not asked yet", `.allow`. Not granted and asked → "Denied", `.openSettings`, **problem**. (`CGPreflightScreenCaptureAccess` cannot tell "never asked" from "denied"; `screenRecordingAsked` in prefs is what tells them apart.)
- Local network: `osMajor < 15` → "Not required on this macOS", no action. Else `notTested` / `inconclusive` → "Not confirmed", `.test`; `reachable` → "Allowed"; `denied` → "Denied", `.openSettings`, **problem**.
- Virtual camera: from `cameraExtension`: `.active` → "Installed"; `.needsApproval` → "Needs approval", `.openSettings(CameraExtensionPolicy.settingsURL(osMajor:))`, problem **only when `cameraExtensionOptedIn`**; `.needsReboot` → "Restart your Mac to finish"; `.updateReady` → "Update waiting until the camera is free"; `.notInstalled`, `.unknown` → "Not installed", no action, not a problem; `.unavailable(s)`, `.failed(s)` → `s`; `.notInApplications` → "Move CoreVideo Pro to Applications first"; `.activating` → "Installing…".
- System audio: always "Arrives with system audio capture", no action, not a problem (C16b fills it in).
- `settingsURL`: camera `x-apple.systempreferences:com.apple.preference.security?Privacy_Camera`, microphone `…?Privacy_Microphone`, screen recording `…?Privacy_ScreenCapture`, local network `…?Privacy_LocalNetwork`. **UNVERIFIED** on macOS 14, 15 and 26 (Task 15 step 11); a link that opens the wrong pane is a sentence fix, not a redesign.
- `healthLine`: "Camera is not allowed" / "Microphone is not allowed" / "Screen recording is not allowed" / "Local network is not allowed" / "The virtual camera needs approval": the first problem in row order.
- `shouldShowSheet`: `shownVersion == ""` → true (first launch ever, and the first launch after upgrading from a build without this). `shownVersion != runningVersion` → true only when the camera or microphone row is not "Allowed" (the spec's "only if a required permission is missing"; required = camera and microphone). Same version → false.
- **Harness rule:** `AppModel.permissionProbe` is a `FakePermissionProbe` whenever `ShellHarness.isActive` (`M/ShellPrefs.swift:22`), the sheet never opens, and no code path under the harness constructs `SystemPermissionProbe`. A real probe in a test run would raise a system prompt on the machine running it.

- [ ] **Step 1: Failing tests** (`c20-perm/`):
  - `rows-media`: for camera and microphone, the four authorizations give statuses `"Not asked yet"`, `"Allowed"`, `"Denied"`, `"Blocked by this Mac's management"`, actions `.allow`, `.none`, `.openSettings(url)`, `.none`, problems `false, false, true, true`.
  - `rows-screen-recording`: the four combinations above, including `(granted: true, atLaunch: false, busyReason: "Stop recording first.")` → action `.reopen`, `disabledReason == "Stop recording first."`.
  - `rows-local-network`: `osMajor 14` → `"Not required on this macOS"`; `osMajor 15` with each result → `"Not confirmed"`, `"Allowed"`, `"Denied"`, `"Not confirmed"`.
  - `rows-virtual-camera`: `.needsApproval` with `optedIn: false` → not a problem; with `true` → problem and `actionLabel == "Open System Settings"`; the other states' statuses as listed.
  - `rows-are-always-six-in-order`: kinds equal `PermissionKind.allCases`; the last row's status is `"Arrives with system audio capture"`.
  - `health-line`: all allowed → nil; camera denied and screen denied → `"Camera is not allowed"`; only virtual camera needing approval while opted in → `"The virtual camera needs approval"`.
  - `sheet-rule`: `("", "1.0.0", any) → true`; `("1.0.0", "1.0.0", camera denied) → false`; `("1.0.0", "1.3.0", all allowed) → false`; `("1.0.0", "1.3.0", microphone not asked) → true`.
  - `prefs-round-trip-and-older-file`: a `ShellPrefs` with both new fields set encodes and decodes equal; a JSON file produced by encoding `ShellPrefs()` with the two keys **removed** loads with status `.ok` and the defaults (an older file is not "damaged"); the same file with `"screenRecordingAsked": "yes"` loads with the default `false` and is **not** treated as damaged (lenient scalar).
  - `harness-uses-the-fake-probe`: on a harness `AppModel`, `model.permissionProbe is FakePermissionProbe`; `model.permissionsSheetOpen == false` after `start()`-equivalent setup; `model.requestPermission(.camera)` calls the fake once and records `screenRecordingAsked` only for the screen kind.
  - `model-refreshes-on-activate`: change the fake's camera value, post `NSApplication.didBecomeActiveNotification`, `spin` → the camera row's status follows.
- [ ] **Step 2: Run to fail. Step 3: Implement. Step 4: Run to pass; full suite; selfcheck** (the selfcheck exports a support bundle from prefs: confirm the two new keys carry nothing sensitive and it still passes) **; lint.**
- [ ] **Step 5: Commit** `feat(mac-shell): permission checklist model and probes`.

### Task 14b (lane C): Checklist view, first-run sheet, health line, links

**Files:**
- Create: `M/PermissionsView.swift` (`PermissionsCard`, `PermissionsSheet`)
- Modify: `M/SettingsPane.swift:25` (insert `card("Mac permissions") { PermissionsCard() }` above "Zoom account")
- Modify: `M/ShellApp.swift` (`RootView` at `:276`: `.sheet(isPresented: $model.permissionsSheetOpen)`; `.commands` at `:113`: `CommandGroup(replacing: .help) { Button("Permissions…") { model.permissionsSheetOpen = true } }`)
- Modify: `M/StudioFooter.swift:814-818` (the health text shows `model.stalledFeedsLine ?? model.permissionsHealthLine`; a stream problem outranks a permission one)
- Modify: `M/SourcesTable.swift:414` (a "Mac permissions…" button after the "allow Screen Recording" hint, opening the sheet)
- Test: `M/ShellTestsC20Permissions.swift`

**Route:** implementer sonnet — views over the tested model; reviewer sonnet — layout, copy and accessibility only.

Layout (spec 4.2): a list of six rows, each "title · status · one button"; a "Check again" button at the top right; the sheet adds a one-line introduction and **Continue**, always enabled. Fonts and colours are design tokens (`.grotesk()`, `Studio.*`); a problem row's status is amber. Every button has an accessibility label of the form "<action> for <title>"; a disabled button shows its reason as help text and in the label. Tab reaches every button; Return on the sheet is Continue; Esc closes it. Closing the sheet by any route records `permissionsChecklistShownVersion = runningVersion`.

- [ ] **Step 1: Failing tests:** `sheet-records-the-version-on-close` (open, close → pref equals the running version; the next `shouldShowSheet` is false); `footer-prefers-stream-health` (both lines present → the stream line shows; only the permission line → it shows); `row-accessibility-labels` (pure helper `PermissionsCopy.accessibilityLabel(row)` → `"Open System Settings for Screen recording"`, and with a reason `"Reopen CoreVideo Pro for Screen recording. Unavailable: Stop recording first."`); `copy-is-exact` for every sentence in the list.
- [ ] **Step 2-4: fail, implement, pass; full suite; selfcheck; lint.** Attach `COREVIDEO_SHELL_TAB_SNAPSHOT` of Settings (with the fake probe scripted to the spec's mockup: camera allowed, microphone not asked, screen denied, local network not confirmed, virtual camera needs approval) to the PR.
- [ ] **Step 5: Commit** `feat(mac-shell): Mac permissions checklist in Settings, on first launch and from Help`.

### Task 15: Integration, the fable pass, and what only the owner can do

**Files:** none (integration branch, PR, evidence).

**Route:** integration — opus (merges four lanes; conflicts expected only at `M/ShellTests.swift:4109`, `M/ShellApp.swift` `.commands`, `M/SettingsPane.swift`, `.github/workflows/ci.yml`); security pass — fable, independent, over Tasks 2-6, 8, 11, 12 with the Review Focus list; whole-branch review — fable (rubric rule). Live verification — the owner, with opus reading the results; no agent runs any step below.

- [ ] **Step A:** Merge lanes into `mac-c20-integration`; run every check in Global Constraints plus `bash scripts/tests/test-macos-min-version.sh`, `test-macos-notarize-lib.sh`, `node --test scripts/tests/macos-pkg-installation-check.test.mjs`, and on a Mac `test-check-macos-minos.sh`, `test-macos-uninstaller-bundle.sh`, `test-macos-pkg-structure.sh`. Open **one** PR.
- [ ] **Step B:** Fable security pass, then fable whole-branch review. Findings go back to the task's own route.
- [ ] **Step C:** The owner reads "Sentences for the owner to read" and answers the open questions.
- [ ] **Step D: Owner live verification.** Nothing merges to a release, and nothing is published, until these pass.

**What only the owner can do or verify** (exact steps; a second Mac or a fresh user account is best for 2-12):
1. **Rehearsal build.** Unlock the screen. `scripts/release-macos.sh --skip-notarize`, then the real `scripts/release-macos.sh`. Expect: the minimum-OS gate prints `ok 14.2` for every binary we build and `vendor <x>` for Zoom's (write those values down); the manifest shows three package identifiers. If Apple answers 403, accept the developer agreement at developer.apple.com and run again.
2. **Install.** Open the `.pkg` on a Mac that has 1.0.0 with a show saved. Expect Installer to ask you to quit CoreVideo Pro if it is open. Then `COREVIDEO_LIFECYCLE_OWNER=1 bash scripts/tests/test-macos-install-lifecycle.sh installed` → all `ok`.
3. **Inventory.** Before the first launch and after a session with Zoom joined, run `find ~/Library -newer /Applications/CoreVideo\ Pro.app -maxdepth 4 2>/dev/null | grep -i -E "corevideo|zoom"` and send the list: it tells us whether the manifest misses a folder (the Zoom SDK's, Saved Application State, Caches).
4. **First run.** Launch. Expect the Mac permissions sheet once; Continue always works; the camera extension is replaced once (version 3004). Launch again: no sheet.
5. **Uninstall, keeping data.** CoreVideo Pro menu → Uninstall CoreVideo Pro…. Expect the app to quit (or ask, if recording), the uninstaller to open, one password prompt for the camera from macOS and **one** administrator prompt from the uninstaller, then the summary. Then `… test-macos-install-lifecycle.sh uninstalled-kept` → all `ok`. Confirm the camera is gone from Zoom's camera list.
6. **Cancel paths.** Reinstall. Start the uninstall and cancel the camera password: expect "nothing was removed" and the app still launches; tell us the wording macOS showed. Again, allow the camera but cancel the administrator prompt: expect the app still installed, camera removed, files untouched.
7. **Downgrade.** With this build installed, open the 1.0.0 `.pkg`: expect the refusal sentence naming both versions. Also run `sudo installer -pkg <1.0.0.pkg> -target /` and send the output.
8. **Old macOS.** On 14.1 (or a VM): the package refuses with the OS requirement. On 14.2: it installs, the core starts, a camera source shows a picture.
9. **Install over a running show.** Start a recording, open the `.pkg`: confirm Installer makes you quit and the quit guard asks about the recording.
10. **Uninstall everything.** Reinstall, tick the box, uninstall: `… uninstalled-all` → all `ok`; recordings still in Movies; Keychain Access shows no `us.iamfatness.corevideopro.*` item; reinstalling asks for camera and microphone again.
11. **Checklist on a clean account.** Each row: Allow shows the macOS prompt named "CoreVideo Pro"; deny one and confirm the row says Denied and the button opens the right Privacy pane; grant Screen recording and confirm "Allowed after you reopen"; on macOS 15+, Test local network.
12. **Camera in use.** With Zoom showing the CoreVideo Pro camera, uninstall: expect "finishes when you restart" and the Restart button; after restart the camera is gone.
13. **A copy cannot elevate.** Copy the uninstaller to the Desktop and open it: expect the sentence telling you to open it from the CoreVideo Pro menu, and no password prompt.

---

## Sentences for the owner to read

**Uninstaller window**
- Title: "Uninstall CoreVideo Pro"
- "This removes from this Mac:" / "CoreVideo Pro (in Applications)" / "The CoreVideo Pro media core (in Library, Application Support)" / "The CoreVideo Pro virtual camera"
- Checkbox: "Also remove my shows, settings, media library and logs"
- Under it: "This includes backups of your show files and saved passwords for streaming and Zoom. Recordings in your Movies folder are never removed."
- "CoreVideo Pro is running. Quit it before uninstalling." Button: "Quit CoreVideo Pro"
- "The CoreVideo Pro media core is still running. Quit CoreVideo Pro, or restart your Mac, then try again."
- Buttons: "Cancel", "Uninstall…", "Close", "Restart Now", "Open System Settings"
- Working: "Removing the virtual camera. macOS may ask for your password." / "Removing CoreVideo Pro. macOS will ask for an administrator password." / "Removing your shows and settings."
- Stopped: "The virtual camera was not removed, so nothing else was removed. You can try again." / "macOS did not allow the virtual camera to be removed (<detail>). Nothing was removed." / "macOS did not answer about the virtual camera in two minutes. Nothing was removed."
- "Open the uninstaller from the CoreVideo Pro menu. This copy cannot ask for an administrator password."

**Uninstaller summary** (one line per item: "<label>: <outcome>")
- Outcomes: "Removed" / "Was not on this Mac" / "Kept" / "Not removed" / "Will finish when you restart this Mac"
- Reasons: "You chose to keep your shows and settings." / "The administrator password was not given." / "Nothing was removed because CoreVideo Pro itself was not removed." / "Your recordings folder is inside it." / "It is a link to somewhere else, so it was left alone." / "It is not the CoreVideo Pro app, so it was left alone. Drag it to the Trash yourself if you want it gone." / "CoreVideo Pro is running."
- Camera, app already gone: "CoreVideo Pro was already removed, so it could not remove its virtual camera. Open System Settings, General, Login Items & Extensions, Camera Extensions, and remove CoreVideo Pro there."
- Camera, app too old: "This version of CoreVideo Pro cannot remove its virtual camera for the uninstaller. Open CoreVideo Pro, Settings, and choose Remove virtual camera, then uninstall again."
- Labels: "CoreVideo Pro" / "Media core and uninstaller" / "Virtual camera" / "Installer records" / "Shows, settings and media library" / "Logs" / "Preferences" / "Saved passwords" / "Privacy permissions"

**In the app**
- Menu: "Uninstall CoreVideo Pro…" (CoreVideo Pro menu), "Permissions…" (Help menu)
- "The uninstaller is not on this Mac. Run the CoreVideo Pro installer again to add it."
- "This copy of CoreVideo Pro was not installed by the installer, so there is nothing to uninstall. Drag it to the Trash."
- Now reachable (existing text): "Restart your Mac to finish removing the virtual camera."

**Mac permissions**
- Card and sheet title: "Mac permissions". Sheet introduction: "CoreVideo Pro needs these to capture your cameras, microphones and screens. You can change any of them later in Settings."
- Row titles: "Camera", "Microphone", "Screen recording", "Local network", "Virtual camera", "System audio"
- Statuses: "Allowed" / "Not asked yet" / "Denied" / "Blocked by this Mac's management" / "Allowed after you reopen CoreVideo Pro" / "Not confirmed" / "Not required on this macOS" / "Installed" / "Not installed" / "Needs approval" / "Restart your Mac to finish" / "Update waiting until the camera is free" / "Move CoreVideo Pro to Applications first" / "Installing…" / "Arrives with system audio capture"
- Buttons: "Allow", "Open System Settings", "Test", "Reopen CoreVideo Pro", "Check again", "Continue", "Mac permissions…"
- Reopen unavailable: "Stop recording first." / "Stop streaming first." / "Leave the meeting first." / "Reopen is available in the installed app."
- Health line: "Camera is not allowed" / "Microphone is not allowed" / "Screen recording is not allowed" / "Local network is not allowed" / "The virtual camera needs approval"

**Installer**
- Downgrade title: "A newer CoreVideo Pro is installed"
- Downgrade message: "CoreVideo Pro <installed> is on this Mac, and this installer has the older version <package>. To go back to an older version, open CoreVideo Pro, choose Uninstall CoreVideo Pro from the CoreVideo Pro menu, then run this installer again."
- macOS local-network prompt text: "CoreVideo Pro uses your local network for NDI, for remote control from Companion and other controllers, and to stream to devices on your network."
- (The old-macOS refusal is Installer's own wording; step 8 records it.)

**Release script (the owner is the reader)**
- "Apple refused the notarization request (403). Sign in at developer.apple.com, accept the updated developer agreement, wait a few minutes, and run the release again."
- "The notary credentials could not be read. Unlock this Mac's screen and run the release again."
- "No answer from the notary. Nothing was written to dist/."

## Where the spec and the code disagree

1. **"The app already models" a removal that needs a restart** (spec section 3): the deactivation reducer discards `rebootRequired`, so the existing restart sentence in `AppModel.removeVirtualCamera` can never appear. Fixed in Task 7.
2. **"Whether the Mac shell has a quit guard … not read"** (spec section 11): it has one (`M/QuitGuard.swift`); Task 10 relies on it.
3. **"A fixed path list instead of a manifest"** (spec 4.1): kept as fixed constants, but shaped as a compiled-in manifest so each item is validated and tested one by one (the repo's installer rule). Nothing is read from disk to decide a deletion.
4. **Step order in spec 4.1** (privileged step, then user data, then "removes itself last"): the uninstaller lives inside the folder the privileged step deletes, so "itself last" means "last item of the privileged step", and the user-data step runs after its own bundle is gone. Task 9 forbids bundle loads after launch for that reason.
5. **Spec line numbers** cite 8c80791d; main is 057f5a1d (for example `removeVirtualCamera` is at `M/AppModel.swift:1595`, not `:1441`). This plan's citations are against 057f5a1d.
6. **The reported "release exits 0 when notarization fails"** is not reproducible by reading `S/release-macos.sh` on main; Task 4 pins the behaviour by test rather than assuming either way.

## Open questions for the owner (not answered by the spec or DECISIONS.md)

1. **Same version, older build.** Should Installer also refuse build 2930 over build 2942 of the same 1.0.0? The plan refuses only an older `X.Y.Z` so a repair reinstall and the owner's own test builds keep working.
2. **Other user accounts.** The uninstaller removes shows and settings only for the person running it. On a shared Mac other accounts keep their own CoreVideoPro folder. Acceptable, or should the summary say so in a sentence?
3. **A damaged or unsigned copy of the app.** The plan leaves it in place with the reason and asks the operator to drag it to the Trash. Would you rather the uninstaller remove any folder at that path named CoreVideo Pro.app?
4. **Going back to 1.0.0 with newer settings.** Uninstall-keeping-data followed by an older installer leaves a newer settings file for the older app to read. Should the downgrade sentence warn about that, or should the uninstaller offer "keep a copy, start the older version clean"?
