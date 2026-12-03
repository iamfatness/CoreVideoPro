# Mac C12a: File Safety and the `.cvpshow` Show File Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The Mac shell survives a damaged settings or source-grades file, keeps a rollback copy before every upgrade, and moves scenes, inputs and outputs between machines in one `.cvpshow` file, with an import that never changes Program.

**Architecture:** One small file primitive (`SafeJSONFile`) gives `shell-preferences.json` and `source-grades.json` a last-good `.bak`, a load status and damaged-file retention; `PreUpgradeBackup` and `BackupSets` build the rollback copies and the Show files card on top of plain file copies. The show file is a neutral JSON contract in `contracts/show-file/` (schema, shared sentences, vectors, fixtures); the Mac has a pure writer, reader, Windows-file translator and import planner, and one `AppModel` apply step that backs up first and stages any scene that is on Program until the next confirmed Take.

**Tech Stack:** Swift 5 / SwiftUI / AppKit in `mac-shell/Sources/CoreVideoProShell/` (SwiftPM, no XCTest: the in-binary harness, `COREVIDEO_SHELL_TESTS=1`); JSON contract files plus one `node --test` file in `contracts/show-file/`; `scripts/make-macos-shell-bundle.sh` for the document type.

**Spec:** `.superpowers/sdd/parity-inventory/specs/C12-show-portability.md`, part **C12a only** (sections C12a.1, C12a.2, C12a.3). Owner decisions: `.superpowers/sdd/parity-inventory/DECISIONS.md`, "C12 show portability spec: APPROVED". C12b (`.cvpgraphics`, zip, remote actions) is out of scope.

Verified read-only against `origin/main` 8c80791d on 2026-12-02. `M/` = `mac-shell/Sources/CoreVideoProShell/`.

## Global Constraints

- Import never changes Program or Preview: no Take, no change to `programSceneId` / `previewSceneId`, and the routes built for both buses are identical before and after. A scene on Program is replaced on disk only and applies at the next confirmed Take.
- The current show is backed up before any import writes; a failed backup means nothing is written.
- No save may overwrite a file that failed to load. A damaged file is moved aside as `<stem>.damaged-<yyyyMMddHHmmss>.<ext>` (for example `shell-preferences.damaged-20261202190200.json`) and is never deleted by the app.
- Last good copy: `<name>.bak` beside the file. Pre-upgrade copy: `<name>.pre-<version>-<yyyyMMddHHmmss>.bak` beside each of `shell-preferences.json`, `source-grades.json`, `graphics/default.json`. A copy is never replaced. Timestamps are UTC.
- Retention (owner decision, overrides the earlier text): backups are pruned automatically to the last 3 pre-upgrade sets, the last 10 before-import sets and the last 3 before-restore sets (`BackupSets.pruneAutomatically`, run after a pre-upgrade copy, after an import's backup and after a restore). A manual `Remove older backups` button may remain on the Show files card. The damaged file is always kept aside and never overwritten or pruned.
- Restore is refused while recording, streaming or in a meeting.
- Never in a show file: stream keys, the SRT passphrase, the SRT stream id (a secret on Windows, `ProductionOutputPreferencesSerializer.SecretFieldNames`), Zoom participant ids, the bound meeting id, the recording folder, capture device ids.
- Startup sentences are word-for-word `native-shell/CoreVideoPro.WinUI/Services/ProductionPreferencesNotice.cs` (quoted in Task 4).
- Every new path follows `ShellHarness` (`M/ShellPrefs.swift:14-41`): under the harness nothing reads or writes the operator's files. Tests use temp directories.
- Show-input slot writes run inside `ShowInputWriteScope.run("show-import") { }` (`M/ShowInputWriteScope.swift`).
- Tests are cases in the in-binary harness, in the existing style (`static var <name>Cases: [(String, () -> Void)]` in an `extension ShellTests`, `expect` / `expectEqual`, appended to the case list in `ShellTests.runAndExit`, `M/ShellTests.swift` near line 4136). No XCTest.
- No new menu shortcuts (cluster C18 owns the menu bar map). No change under `native/` or `native-shell/`.
- New fields on persisted structs are optional and are added to the hand-written `ShellPrefs.init(from:)` pattern and to `ShellPrefs.roundTripSelfCheck()`.

Commands used by every task:

- Build: `cd mac-shell && swift build -c release`
- Run a group: `COREVIDEO_SHELL_TESTS=1 COREVIDEO_SHELL_TESTS_FILTER=<prefix> mac-shell/.build/release/CoreVideoProShell` and expect the last line `<n> shell checks passed, 0 failed.`
- Full suite before each commit: the same without the filter, then `COREVIDEO_SHELL_SELFCHECK=1 mac-shell/.build/release/CoreVideoProShell`.
- "Fails first" means the build fails with `cannot find '<symbol>' in scope` (the tests compile into the app binary).

## Review Focus

1. The settings file is damaged on disk after a good load (disk fault, hand edit) and the next autosave runs: the damaged bytes must not replace the good `.bak`. Test in Task 1 (`file-safety/save-never-rotates-a-damaged-primary`).
2. Restore swaps the files while the 5 s autosave and the debounced grade save are pending: the restored files must still be byte-identical when the app exits. Test in Task 6 (`file-safety/restore-suspends-writes`).
3. A Take fails and rolls back while a staged scene replacement is waiting: Program must still show the old scene and the replacement must stay staged. Test in Task 13 (`show-file/failed-take-keeps-the-replacement-staged`).
4. A stream URL with credentials pasted into it (`rtmp://user:pass@host/app?token=x`): the exported file must not contain them. Test in Task 10 (`show-file/export-strips-url-credentials`).
5. Two connected capture devices have the same name as an imported input: the importer must not guess; the slot stays for the operator to choose. Test in Task 12 (`show-file/plan-never-guesses-between-same-named-devices`).

## Decisions this plan makes where the spec is silent

- **Container.** `.cvpshow` format version 1 is one UTF-8 JSON document. The spec gives the zip code to C12b, so C12a cannot put media in the file. The contract reserves a zip container (first bytes `PK`, the same document inside as `show.json`) for "Include media files" and the embedded `.cvpgraphics`; this plan's reader refuses it with a fixed sentence. The export panel therefore has no media checkbox yet; the file lists the media it references and the import lists what is missing. **Owner check needed** (see "Open items").
- **Inputs and outputs on air.** A slot used by the Program or Preview scene is not changed. Outputs are not changed while recording, streaming or NDI output is on. Canvas size and frame rate are never applied by an import (they change Program); a different canvas is listed for the operator.
- **Scene matching** is by name, case-insensitive (ids differ between platforms).
- **Staged replacement** applies in the success path of `AppModel.take()` only, never in a `programSceneId` observer (the Take is optimistic and can roll back, `M/AppModel.swift:4143-4210`).
- **Last-run version** lives in its own file, `show-files-state.json`, so it survives a damaged settings file. A build with no `X.Y.Z` version (`swift run`) skips the pre-upgrade copy.
- **New sentences** (grades notice, restore refusal, show-file refusals) are written in this plan and live in `contracts/show-file/words.json` where both shells need them. They need the owner's read.

## File structure

| File | Responsibility |
|---|---|
| Create `M/SafeJSONFile.swift` | Load with status and `.bak` fallback; save with last-good rotation and damaged-file retention; write suspension |
| Create `M/ShowFileNotice.swift` | Startup sentences and launch-log lines |
| Create `M/ShowFileNoticeBar.swift` | The amber bar under the title bar |
| Create `M/PreUpgradeBackup.swift` | Version compare, copy once, state file, `ShowFilePaths` |
| Create `M/BackupSets.swift` | List, create, surplus, remove, restore |
| Create `M/ShowFilesCard.swift` | Settings card and restore confirmation |
| Create `M/ShowFile.swift` | Neutral model, reader with limits, writer |
| Create `M/ShowFileExport.swift` | Build a `ShowFile` from Mac state |
| Create `M/WindowsShowTranslator.swift` | Windows preferences and roster JSON to `ShowFile` |
| Create `M/ShowImportPlanner.swift` | Pure review plan |
| Create `M/ShowImportApply.swift` | `AppModel` extension: context, apply, staged replacements, open and export |
| Create `M/ShowImportWindow.swift` | Review window and its model |
| Create `M/ShellTestsFileSafety.swift`, `M/ShellTestsShowFile.swift` | Harness cases |
| Create `contracts/show-file/` | `README.md`, `show-file.schema.json`, `words.json`, `vectors.json`, `files/`, `windows/`, `show-file.test.mjs` |
| Modify `M/ShellPrefs.swift`, `M/SourceGrade.swift`, `M/SourceGradeStore.swift`, `M/AppModel.swift`, `M/SettingsPane.swift`, `M/ShellApp.swift`, `M/ShellTests.swift`, `scripts/make-macos-shell-bundle.sh`, `package.json` | Wiring |

---

### Task 1: `SafeJSONFile`, the last-good backup primitive

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/SafeJSONFile.swift`
- Create: `mac-shell/Sources/CoreVideoProShell/ShellTestsFileSafety.swift`
- Modify: `mac-shell/Sources/CoreVideoProShell/ShellTests.swift` (append `+ fileSafetyCases` to the case list, near line 4136)

**Route:** implementer sonnet — a small pure file routine with every case specified; reviewer opus — a mistake here destroys the operator's saved show.

**Interfaces:**
- Consumes: `graphicsTempDir()`, `graphicsWrite(_:_:)` from `M/ShellTestsGraphicsDocument.swift`.
- Produces:

```swift
enum SafeFileLoadStatus: String { case loaded, missing, recovered, damaged, unreadable }
struct SafeFileLoad { var status: SafeFileLoadStatus; var data: Data?; var primaryFailure: SafeFileLoadStatus? }
enum SafeJSONFile {
    static var writesSuspended = false
    static func load(path: String, isUsable: (Data) -> Bool) -> SafeFileLoad
    @discardableResult
    static func save(_ data: Data, path: String, isUsable: (Data) -> Bool, now: Date = Date()) -> Bool
    static func stamp(_ date: Date) -> String                    // "yyyyMMddHHmmss", UTC, en_US_POSIX
    static func damagedPath(for path: String, at date: Date) -> String
}
```

- [ ] **Step 1: Write the failing tests** in `ShellTestsFileSafety.swift` (`static var fileSafetyCases`), names `file-safety/load-matrix`, `file-safety/save-keeps-last-good`, `file-safety/save-keeps-the-damaged-file`, `file-safety/save-never-rotates-a-damaged-primary`, `file-safety/suspended-save-writes-nothing`, `file-safety/names`:

```swift
static let fsUsable: (Data) -> Bool = { (try? JSONSerialization.jsonObject(with: $0)) is JSONObject }
static func fsText(_ path: String) -> String? { FileManager.default.contents(atPath: path).map { String(decoding: $0, as: UTF8.self) } }

static func testSafeFileLoadMatrix() {
    // (primary, backup, status, loaded text, primaryFailure)
    let rows: [(String?, String?, SafeFileLoadStatus, String?, SafeFileLoadStatus?)] = [
        ("{\"v\":1}", "{\"v\":0}", .loaded, "{\"v\":1}", nil),
        (nil, nil, .missing, nil, nil),
        ("{\"v\":", "{\"v\":0}", .recovered, "{\"v\":0}", .damaged),
        ("", "{\"v\":0}", .recovered, "{\"v\":0}", .damaged),
        (nil, "{\"v\":0}", .recovered, "{\"v\":0}", .missing),
        ("{\"v\":", "{\"v", .damaged, nil, .damaged),
        ("[1]", nil, .damaged, nil, .damaged),
    ]
    for (i, row) in rows.enumerated() {
        let path = graphicsTempDir() + "/f.json"
        if let p = row.0 { graphicsWrite(p, path) }
        if let b = row.1 { graphicsWrite(b, path + ".bak") }
        let load = SafeJSONFile.load(path: path, isUsable: fsUsable)
        expectEqual(load.status, row.2, "load row \(i): status")
        expectEqual(load.data.map { String(decoding: $0, as: UTF8.self) }, row.3, "load row \(i): data")
        expectEqual(load.primaryFailure, row.4, "load row \(i): primary failure")
    }
    if getuid() != 0 {   // a file the user cannot read
        let path = graphicsTempDir() + "/f.json"
        graphicsWrite("{\"v\":1}", path)
        try? FileManager.default.setAttributes([.posixPermissions: 0o000], ofItemAtPath: path)
        expectEqual(SafeJSONFile.load(path: path, isUsable: fsUsable).status, .unreadable, "no access is unreadable, not damaged")
        try? FileManager.default.setAttributes([.posixPermissions: 0o644], ofItemAtPath: path)
    }
}

static func testSafeFileSaveKeepsLastGood() {
    let path = graphicsTempDir() + "/f.json"
    expect(SafeJSONFile.save(Data("{\"v\":1}".utf8), path: path, isUsable: fsUsable), "first save")
    expect(fsText(path + ".bak") == nil, "no backup before a second save")
    expect(SafeJSONFile.save(Data("{\"v\":2}".utf8), path: path, isUsable: fsUsable), "second save")
    expectEqual(fsText(path), "{\"v\":2}", "primary is the new content")
    expectEqual(fsText(path + ".bak"), "{\"v\":1}", "backup is the last good content")
}

static func testSafeFileSaveKeepsTheDamagedFile() {
    let path = graphicsTempDir() + "/shell-preferences.json"
    graphicsWrite("{\"v\":", path); graphicsWrite("{\"v\":0}", path + ".bak")
    let now = Date(timeIntervalSince1970: 0)
    expect(SafeJSONFile.save(Data("{\"v\":3}".utf8), path: path, isUsable: fsUsable, now: now), "save after a failed load")
    let aside = (path as NSString).deletingLastPathComponent + "/shell-preferences.damaged-19700101000000.json"
    expectEqual(SafeJSONFile.damagedPath(for: path, at: now), aside, "damaged file name")
    expectEqual(fsText(aside), "{\"v\":", "the damaged bytes are kept unchanged")
    expectEqual(fsText(path + ".bak"), "{\"v\":0}", "the good backup is untouched")
    expectEqual(fsText(path), "{\"v\":3}", "the new file is written")
    // A second damaged file in the same second gets its own name; neither is replaced.
    graphicsWrite("{\"w\":", path)
    expect(SafeJSONFile.save(Data("{\"v\":4}".utf8), path: path, isUsable: fsUsable, now: now), "second save")
    expectEqual(fsText(aside), "{\"v\":", "the first damaged file is never replaced")
    expectEqual(fsText(aside.replacingOccurrences(of: ".json", with: "-2.json")), "{\"w\":", "the second one is kept beside it")
}

static func testSafeFileNeverRotatesADamagedPrimary() {     // Review Focus 1
    let path = graphicsTempDir() + "/f.json"
    _ = SafeJSONFile.save(Data("{\"v\":1}".utf8), path: path, isUsable: fsUsable)
    _ = SafeJSONFile.save(Data("{\"v\":2}".utf8), path: path, isUsable: fsUsable)
    graphicsWrite("garbage", path)                           // damaged AFTER a good load
    _ = SafeJSONFile.save(Data("{\"v\":3}".utf8), path: path, isUsable: fsUsable)
    expectEqual(fsText(path + ".bak"), "{\"v\":1}", "damaged bytes never become the backup")
}

static func testSafeFileSuspendedSaveWritesNothing() {
    let path = graphicsTempDir() + "/f.json"
    graphicsWrite("{\"v\":1}", path)
    SafeJSONFile.writesSuspended = true
    defer { SafeJSONFile.writesSuspended = false }
    expect(!SafeJSONFile.save(Data("{\"v\":2}".utf8), path: path, isUsable: fsUsable), "refused")
    expectEqual(fsText(path), "{\"v\":1}", "file unchanged")
    expect(fsText(path + ".bak") == nil, "no backup made")
}
```

`file-safety/names` asserts `SafeJSONFile.stamp(Date(timeIntervalSince1970: 0)) == "19700101000000"` and that `damagedPath(for: "/a/source-grades.json", at:)` is `/a/source-grades.damaged-19700101000000.json`.

- [ ] **Step 2: Build; it fails** with `cannot find 'SafeJSONFile' in scope`.

- [ ] **Step 3: Implement `SafeJSONFile`.** The rules the signature and tests do not fully fix:
  - `load`: primary readable and usable is `loaded`. Otherwise try `<path>.bak`; usable is `recovered`. Otherwise `missing` when neither file exists, `unreadable` when the primary exists but its bytes cannot be read, else `damaged`. `primaryFailure` is the primary's own state whenever the status is not `loaded` or `missing`.
  - `save`, in this order: return `false` when `writesSuspended`; create the directory; if the primary exists and is usable, copy it to `<path>.bak.tmp` and rename over `<path>.bak`; if it exists and is not usable, move it to `damagedPath` (append `-2`, `-3`, … before the extension while that name exists) and leave `.bak` alone; if that copy or move fails, return `false` and write nothing; write the new bytes with `.atomic`.

- [ ] **Step 4: Build and run** with `COREVIDEO_SHELL_TESTS_FILTER=file-safety/`. Expected: `… shell checks passed, 0 failed.`

- [ ] **Step 5: Commit**

```bash
git add mac-shell/Sources/CoreVideoProShell/SafeJSONFile.swift mac-shell/Sources/CoreVideoProShell/ShellTestsFileSafety.swift mac-shell/Sources/CoreVideoProShell/ShellTests.swift
git commit -m "feat(mac): last-good backup and damaged-file retention for JSON stores"
```

---

### Task 2: Settings file through the store

**Files:**
- Modify: `mac-shell/Sources/CoreVideoProShell/ShellPrefs.swift:405-420` (`load`, `save`)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsFileSafety.swift`

**Route:** implementer sonnet — a wrapper over Task 1 with the call sites unchanged; reviewer opus — persistence of the whole show.

**Interfaces:**
- Consumes: `SafeJSONFile.load/save`, `SafeFileLoadStatus` (Task 1).
- Produces:

```swift
struct ShellPrefsLoad { var prefs: ShellPrefs; var status: SafeFileLoadStatus; var primaryFailure: SafeFileLoadStatus? }
extension ShellPrefs {
    static func isUsable(_ data: Data) -> Bool               // a JSON object that decodes as ShellPrefs
    static func loadWithResult(path: String = ShellPrefs.path) -> ShellPrefsLoad
    static func load() -> ShellPrefs                         // unchanged signature: loadWithResult().prefs
    @discardableResult func save(to path: String = ShellPrefs.path) -> Bool
}
```

The six existing `save()` callers (`M/AppModel.swift:803, 1295, 1529, 3816` and `saveScenes`) and three `load()` callers stay as they are.

- [ ] **Step 1: Write the failing tests** `file-safety/prefs-recovers-from-backup`, `file-safety/prefs-damaged-loads-defaults-and-keeps-file`, `file-safety/prefs-older-file-with-a-newer-field`:

```swift
static func testPrefsRecoverFromBackup() {
    let path = graphicsTempDir() + "/shell-preferences.json"
    var first = ShellPrefs(); first.joinMeetingId = "111"; first.scenes = [PersistedScene(id: "s", name: "Yesterday", layout: "single")]
    var second = first; second.joinMeetingId = "222"
    expect(first.save(to: path), "save 1"); expect(second.save(to: path), "save 2")
    let data = FileManager.default.contents(atPath: path)!
    graphicsWrite(String(decoding: data.prefix(data.count / 2), as: UTF8.self), path)   // died mid-save
    let load = ShellPrefs.loadWithResult(path: path)
    expectEqual(load.status, .recovered, "truncated primary recovers")
    expectEqual(load.prefs.joinMeetingId, "111", "yesterday's values")
    expectEqual(load.prefs.scenes.map(\.name), ["Yesterday"], "yesterday's scenes")
}

static func testPrefsDamagedLoadsDefaultsAndKeepsFile() {
    let path = graphicsTempDir() + "/shell-preferences.json"
    graphicsWrite("not json", path)
    let load = ShellPrefs.loadWithResult(path: path)
    expectEqual(load.status, .damaged, "no usable backup")
    expect(load.prefs == ShellPrefs(), "defaults loaded")
    expect(load.prefs.save(to: path), "first save after the failed load")
    let dir = (path as NSString).deletingLastPathComponent
    let kept = (try? FileManager.default.contentsOfDirectory(atPath: dir))?.filter { $0.hasPrefix("shell-preferences.damaged-") } ?? []
    expectEqual(kept.count, 1, "the damaged file is kept aside")
    expectEqual(fsText(dir + "/" + (kept.first ?? "")), "not json", "byte for byte")
}

static func testPrefsOlderFileWithANewerField() {
    let path = graphicsTempDir() + "/shell-preferences.json"
    graphicsWrite(#"{"version":1,"joinMeetingId":"8675309","scenes":[{"id":"s","name":"S","layout":"duo"}],"fieldFromTheFuture":{"a":[1,2]}}"#, path)
    let load = ShellPrefs.loadWithResult(path: path)
    expectEqual(load.status, .loaded, "an older file with an unknown key is not damage")
    expectEqual(load.prefs.joinMeetingId, "8675309", "values kept")
    expectEqual(load.prefs.streamUrl, "rtmp://a.rtmp.youtube.com/live2", "missing keys take their defaults")
}
```

- [ ] **Step 2: Build; it fails** with `type 'ShellPrefs' has no member 'loadWithResult'`.
- [ ] **Step 3: Implement** the four members; `load()` and `save()` keep their encoder settings (`[.prettyPrinted, .sortedKeys]`). Update the comment block above `init(from:)` only where it says `load()` swallows with `try?`.
- [ ] **Step 4: Build; run** `file-safety/` and `scenes/harness-prefs-isolated`. Expected: 0 failed.
- [ ] **Step 5: Commit** `feat(mac): settings file recovers from its last good copy`.

---

### Task 3: Source grades through the store

**Files:**
- Modify: `mac-shell/Sources/CoreVideoProShell/SourceGrade.swift:137-190` (`load(from:)`, `save(to:)`)
- Modify: `mac-shell/Sources/CoreVideoProShell/SourceGradeStore.swift:110-117` (init)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsFileSafety.swift`

**Route:** implementer sonnet — same pattern as Task 2; reviewer opus — persistence, and the tolerant per-entry load must not start reporting damage.

**Interfaces:**
- Produces:

```swift
extension SourceGradeFile {
    static func isUsable(_ data: Data) -> Bool    // a JSON object whose "grades" is an object
    static func loadWithStatus(from path: String) -> (file: SourceGradeFile, notices: [String], status: SafeFileLoadStatus)
    // load(from:) keeps its signature and returns the first two members
    // save(to:) keeps `throws`; it goes through SafeJSONFile.save and throws CocoaError(.fileWriteUnknown) on false
}
// SourceGradeStore
private(set) var loadStatus: SafeFileLoadStatus
```

- [ ] **Step 1: Write the failing tests** `file-safety/grades-recover-from-backup`, `file-safety/grades-bad-entry-is-not-damage`:

```swift
static func testGradesRecoverFromBackup() {
    let path = graphicsTempDir() + "/source-grades.json"
    var file = SourceGradeFile(); _ = file.remember(SourceColorGrade(), key: "capture:cam")
    try? file.save(to: path); try? file.save(to: path)          // second save makes the .bak
    graphicsWrite("{\"grades\":", path)
    let load = SourceGradeFile.loadWithStatus(from: path)
    expectEqual(load.status, .recovered, "grades recover")
    expectEqual(load.file.order, ["capture:cam"], "saved grade is back")
    try? load.file.save(to: path)
    let dir = (path as NSString).deletingLastPathComponent
    expect(((try? FileManager.default.contentsOfDirectory(atPath: dir)) ?? []).contains { $0.hasPrefix("source-grades.damaged-") }, "damaged grades file kept")
}

static func testGradesBadEntryIsNotDamage() {
    let path = graphicsTempDir() + "/source-grades.json"
    graphicsWrite(#"{"version":1,"grades":{"capture:cam":"nonsense"},"order":["capture:cam"]}"#, path)
    let load = SourceGradeFile.loadWithStatus(from: path)
    expectEqual(load.status, .loaded, "one bad entry is a per-entry notice, not a damaged file")
    expectEqual(load.notices.count, 1, "the existing per-entry notice still appears")
}
```

- [ ] **Step 2: Build; it fails** on `loadWithStatus`.
- [ ] **Step 3: Implement.** `loadWithStatus` reads through `SafeJSONFile.load(path:isUsable:)` and runs the existing per-entry parse on the returned bytes. Replace the doc comment "An unreadable file is an empty file with no notice". `SourceGradeStore.init` stores the status in `loadStatus`.
- [ ] **Step 4: Build; run** `file-safety/` and `grade` (the existing grade cases). Expected: 0 failed.
- [ ] **Step 5: Commit** `feat(mac): source grades recover from their last good copy`.

---

### Task 4: Startup notice

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/ShowFileNotice.swift`
- Create: `mac-shell/Sources/CoreVideoProShell/ShowFileNoticeBar.swift`
- Modify: `mac-shell/Sources/CoreVideoProShell/AppModel.swift:1059-1063` (`restorePrefs`), and one `@Published` property beside `warnings` (line 574)
- Modify: `mac-shell/Sources/CoreVideoProShell/ShellApp.swift:280-282` (`RootView`: mount the bar between `HeaderBar()` and `ReadinessStrip()`)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsFileSafety.swift`

**Route:** implementer sonnet — fixed copy and a small view; reviewer sonnet — no on-air or stored state.

**Interfaces:**
- Consumes: `ShellPrefs.loadWithResult()` (Task 2), `sourceGrades.loadStatus` (Task 3; `AppModel.sourceGrades`, `M/AppModel.swift:861`).
- Produces:

```swift
enum ShowFileNotice {
    static func settings(_ status: SafeFileLoadStatus) -> String
    static func grades(_ status: SafeFileLoadStatus) -> String
    static func logLine(file: String, status: SafeFileLoadStatus, primaryFailure: SafeFileLoadStatus?) -> String
}
// AppModel
@Published var startupFileNotices: [String] = []
func noteStartupFileLoad(settings: ShellPrefsLoad, grades: SafeFileLoadStatus)   // fills the array, writes the log lines
func dismissStartupFileNotices()
func showFilesCard()                                                             // selects the Settings tab
```

Exact copy. `settings(_:)` returns the Windows sentences unchanged and `""` for `loaded` and `missing`:

| Status | Sentence |
|---|---|
| `recovered` | `Scenes and output settings were recovered from a backup. Recent changes may be missing. Review the studio settings before going live.` |
| `damaged` | `Saved scenes and output settings are damaged, and no usable backup was found. Default settings were loaded. Review the studio settings before going live.` |
| `unreadable` | `CoreVideo Pro could not access the saved scenes and output settings. Default settings were loaded. Check file access and review the studio settings before going live.` |

`grades(_:)` (new copy): `recovered` → `Saved source grades were recovered from a backup. Recent changes may be missing. Check each source's picture before going live.`; `damaged` → `Saved source grades are damaged, and no usable backup was found. Sources start ungraded. Check each source's picture before going live.`; `unreadable` → `CoreVideo Pro could not access the saved source grades. Sources start ungraded. Check file access before going live.`

`logLine` format: `prefs: shell-preferences.json status=recovered primary=damaged` (the `primary=` part is omitted when nil). It is written with `ShellLog.write`, which is what puts it in the support bundle (`shell-log-tail.txt`, `M/Diagnostics.swift:617`).

- [ ] **Step 1: Write the failing tests** `file-safety/notice-words-are-windows`, `file-safety/notice-reaches-the-model`:

```swift
static func testNoticeWordsAreWindows() {
    expectEqual(ShowFileNotice.settings(.recovered), "Scenes and output settings were recovered from a backup. Recent changes may be missing. Review the studio settings before going live.", "recovered")
    expectEqual(ShowFileNotice.settings(.damaged), "Saved scenes and output settings are damaged, and no usable backup was found. Default settings were loaded. Review the studio settings before going live.", "damaged")
    expectEqual(ShowFileNotice.settings(.unreadable), "CoreVideo Pro could not access the saved scenes and output settings. Default settings were loaded. Check file access and review the studio settings before going live.", "unreadable")
    expectEqual(ShowFileNotice.settings(.loaded), "", "a normal launch is quiet")
    expectEqual(ShowFileNotice.settings(.missing), "", "a first launch is quiet")
    expectEqual(ShowFileNotice.logLine(file: "shell-preferences.json", status: .recovered, primaryFailure: .damaged), "prefs: shell-preferences.json status=recovered primary=damaged", "log line")
}

static func testNoticeReachesTheModel() {
    let model = AppModel()
    model.noteStartupFileLoad(settings: ShellPrefsLoad(prefs: ShellPrefs(), status: .recovered, primaryFailure: .damaged), grades: .loaded)
    expectEqual(model.startupFileNotices, [ShowFileNotice.settings(.recovered)], "one line for the one file that failed")
    model.dismissStartupFileNotices()
    expect(model.startupFileNotices.isEmpty, "Dismiss clears it")
    model.noteStartupFileLoad(settings: ShellPrefsLoad(prefs: ShellPrefs(), status: .loaded, primaryFailure: nil), grades: .missing)
    expect(model.startupFileNotices.isEmpty, "a clean launch shows nothing")
}
```

- [ ] **Step 2: Build; it fails** on `ShowFileNotice`.
- [ ] **Step 3: Implement** the enum and the three model members. `restorePrefs()` becomes: `let load = ShellPrefs.loadWithResult(); applyRestoredPrefs(load.prefs); noteStartupFileLoad(settings: load, grades: sourceGrades.loadStatus)`, then the two Keychain reads as today.
- [ ] **Step 4: Implement `StartupFileNoticeBar`** in `ShowFileNoticeBar.swift`: hidden when the array is empty; otherwise an amber (`Studio` warning colour already used by `ReadinessStrip`) bar with a triangle glyph, the sentences one per line, and two buttons, `Show Files…` (`model.showFilesCard()`) and `Dismiss`. Mount it in `RootView`.
- [ ] **Step 5: Build; run** `file-safety/`. Expected: 0 failed. Then `COREVIDEO_SHELL_TAB_SNAPSHOT=<dir> mac-shell/.build/release/CoreVideoProShell` still exits 0 (the bar is hidden in a clean launch).
- [ ] **Step 6: Commit** `feat(mac): tell the operator at startup when settings were recovered`.

---

### Task 5: Pre-upgrade backup

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/PreUpgradeBackup.swift`
- Modify: `mac-shell/Sources/CoreVideoProShell/AppModel.swift:1059-1063` (`restorePrefs`, first line)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsFileSafety.swift`

**Route:** implementer sonnet — pure function with injected clock, version and copy; reviewer opus — it gates the first Mac migration (C8) and must not replace a copy.

**Interfaces:**
- Consumes: `SafeJSONFile.stamp` (Task 1), `ShellPrefs.path`, `SourceGradeFile.path`, `GraphicsDocumentStore.defaultPath` (`M/GraphicsDocument.swift:447`), `ShellHarness.isActive`.
- Produces:

```swift
enum ShowFilePaths {
    static var supportDirectory: String    // directory of ShellPrefs.path (the harness temp dir under the harness)
    static var statePath: String           // supportDirectory + "/show-files-state.json"
    static var graphicsDocument: String    // harness: supportDirectory + "/graphics/default.json"; else GraphicsDocumentStore.defaultPath
    static var tracked: [String]           // [ShellPrefs.path, SourceGradeFile.path, graphicsDocument]
}
enum PreUpgradeOutcome: Equatable { case notNeeded, copied(version: String, files: Int), blocked(String), skippedNoVersion }
enum PreUpgradeBackup {
    static func isNewer(_ a: String, than b: String) -> Bool           // numeric X.Y.Z compare
    static func backupName(for path: String, version: String, at date: Date) -> String   // "<path>.pre-1.1.0-20261202190200.bak"
    static func run(runningVersion: String?, files: [String], statePath: String, now: Date = Date(),
                    copy: (String, String) throws -> Void = { try FileManager.default.copyItem(atPath: $0, toPath: $1) }) -> PreUpgradeOutcome
    static let blockedNotice = "The copy of your show files that is made before an update could not be saved. Settings updates are waiting. Free some disk space or check file access, then restart CoreVideo Pro."
}
// AppModel
private(set) var preUpgradeOutcome: PreUpgradeOutcome = .notNeeded
var migrationsAllowed: Bool { get }    // false only for .blocked
```

State file: `{"lastRunVersion":"1.1.0"}`.

- [ ] **Step 1: Write the failing tests** `file-safety/pre-upgrade-copies-once`, `file-safety/pre-upgrade-failed-copy-blocks`, `file-safety/pre-upgrade-version-rules`:

```swift
static func fsUpgradeFiles() -> (dir: String, files: [String], state: String) {
    let dir = graphicsTempDir()
    let files = [dir + "/shell-preferences.json", dir + "/source-grades.json", dir + "/graphics/default.json"]
    for (i, f) in files.enumerated() { graphicsWrite("{\"n\":\(i)}", f) }
    return (dir, files, dir + "/show-files-state.json")
}

static func testPreUpgradeCopiesOnce() {
    let f = fsUpgradeFiles(); let t0 = Date(timeIntervalSince1970: 0)
    expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: t0), .copied(version: "1.1.0", files: 3), "first launch of 1.1.0")
    for (i, file) in f.files.enumerated() {
        expectEqual(fsText(file + ".pre-1.1.0-19700101000000.bak"), "{\"n\":\(i)}", "copy beside file \(i)")
    }
    graphicsWrite("{\"changed\":true}", f.files[0])
    expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: t0.addingTimeInterval(60)), .notNeeded, "second launch copies nothing")
    expectEqual(fsText(f.files[0] + ".pre-1.1.0-19700101000000.bak"), "{\"n\":0}", "the earlier copy is never replaced")
    let names = (try? FileManager.default.contentsOfDirectory(atPath: f.dir)) ?? []
    expectEqual(names.filter { $0.contains(".pre-") }.count, 2, "no second copy of the two files in this folder")
}

static func testPreUpgradeFailedCopyBlocks() {
    let f = fsUpgradeFiles(); var calls = 0
    let failing: (String, String) throws -> Void = { from, to in
        calls += 1
        if calls == 2 { throw CocoaError(.fileWriteOutOfSpace) }
        try FileManager.default.copyItem(atPath: from, toPath: to)
    }
    guard case .blocked = PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, copy: failing)
    else { expect(false, "a failed copy blocks"); return }
    expect(fsText(f.state) == nil, "the version is not recorded, so the next launch retries")
    expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 60)), .copied(version: "1.1.0", files: 2), "the retry copies only what is missing")
    expectEqual(fsText(f.files[0] + ".pre-1.1.0-19700101000100.bak"), nil, "the file copied on the first try is not copied again")
}

static func testPreUpgradeVersionRules() {
    expect(PreUpgradeBackup.isNewer("1.10.0", than: "1.9.9"), "numeric, not text, compare")
    expect(!PreUpgradeBackup.isNewer("1.1.0", than: "1.1.0"), "same version")
    let f = fsUpgradeFiles()
    expectEqual(PreUpgradeBackup.run(runningVersion: nil, files: f.files, statePath: f.state), .skippedNoVersion, "a build with no version")
    expectEqual(PreUpgradeBackup.run(runningVersion: "dev", files: f.files, statePath: f.state), .skippedNoVersion, "not X.Y.Z")
    expect(fsText(f.state) == nil, "nothing recorded for a dev build")
    _ = PreUpgradeBackup.run(runningVersion: "1.2.0", files: f.files, statePath: f.state)
    expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state), .notNeeded, "a downgrade copies nothing")
    expect(fsText(f.state)?.contains("1.1.0") == true, "but records the version now running")
    expectEqual(PreUpgradeBackup.run(runningVersion: "1.2.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 120)), .notNeeded, "returning to 1.2.0: its copies already exist and are kept")
    let empty = graphicsTempDir()
    expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: [empty + "/shell-preferences.json"], statePath: empty + "/s.json"), .notNeeded, "a first install has nothing to copy")
    expect(fsText(empty + "/s.json")?.contains("1.1.0") == true, "and records the version")
}
```

- [ ] **Step 2: Build; it fails** on `PreUpgradeBackup`.
- [ ] **Step 3: Implement.** Rules: no usable `X.Y.Z` running version → `.skippedNoVersion`, state untouched. A missing or unreadable state file counts as an older version. Running newer than recorded → for each file that exists and has no `<name>.pre-<running>-*.bak` yet, copy it; any failure → `.blocked(blockedNotice)` and the state is not written; all done → write the state and return `.copied` with the number copied this run (`.notNeeded` when that number is 0). Running older or equal → write the state when it differs, return `.notNeeded`.
- [ ] **Step 4: Wire it.** First statement of `AppModel.restorePrefs()`: `preUpgradeOutcome = PreUpgradeBackup.run(runningVersion: Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String, files: ShowFilePaths.tracked, statePath: ShowFilePaths.statePath)`; a `.blocked` outcome appends `PreUpgradeBackup.blockedNotice` to `startupFileNotices` and writes `prefs: pre-upgrade copy blocked` to `ShellLog`. Add `migrationsAllowed`. No migration exists on `origin/main`; C8's legacy-keyer migration is the first reader.
- [ ] **Step 5: Build; run** `file-safety/`. Expected: 0 failed.
- [ ] **Step 6: Commit** `feat(mac): copy show files before the first launch of a newer version`.

---

### Task 6: Backup sets (list, keep, restore)

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/BackupSets.swift`
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsFileSafety.swift`

**Route:** implementer sonnet — file listing and copying with the name grammar given; reviewer opus — restore replaces the operator's live files.

**Interfaces:**
- Consumes: `SafeJSONFile.stamp`, `SafeJSONFile.writesSuspended` (Task 1), the pre-upgrade name grammar (Task 5).
- Produces:

```swift
struct BackupSet: Equatable, Identifiable {
    enum Kind: String { case preUpgrade, beforeImport, beforeRestore, lastGood }
    var id: String                 // "pre-1.1.0", "before-import-20261202204000", "before-restore-…", "last-good"
    var kind: Kind
    var label: String              // "Before 1.1.0" | "Before import" | "Before restore" | "Last good save (.bak)"
    var date: Date                 // from the name (earliest file for a pre-upgrade set); file date for last-good
    var files: [BackupFile]
}
struct BackupFile: Equatable { var original: String; var backup: String }
enum BackupSets {
    static let keepPreUpgrade = 3, keepBeforeImport = 10, keepBeforeRestore = 3
    static func list(tracked: [String]) -> [BackupSet]                     // newest first
    static func create(_ kind: BackupSet.Kind, files: [String], now: Date = Date()) throws -> BackupSet   // beforeImport / beforeRestore
    static func surplus(_ sets: [BackupSet]) -> [BackupSet]                // sets beyond the keep counts, oldest
    static func remove(_ sets: [BackupSet])                                // never removes kind .lastGood
    static func restore(_ set: BackupSet, now: Date = Date()) throws -> BackupSet   // returns the before-restore set it made
}
```

Names: `<name>.before-import-<yyyyMMddHHmmss>.bak`, `<name>.before-restore-<yyyyMMddHHmmss>.bak`. A pre-upgrade set groups files by version (a retried copy can carry two timestamps).

- [ ] **Step 1: Write the failing tests** `file-safety/backup-sets-list`, `file-safety/backup-sets-surplus`, `file-safety/restore-round-trip`, `file-safety/restore-suspends-writes`:

```swift
static func testBackupSetsList() {
    let f = fsUpgradeFiles()
    _ = PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 0))
    _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 3600))
    _ = SafeJSONFile.save(Data("{\"n\":9}".utf8), path: f.files[0], isUsable: fsUsable)     // makes .bak
    let sets = BackupSets.list(tracked: f.files)
    expectEqual(sets.map(\.label), ["Last good save (.bak)", "Before import", "Before 1.1.0"], "newest first")
    expectEqual(sets.map { $0.files.count }, [1, 1, 3], "files per set")
    expectEqual(sets[1].id, "before-import-19700101010000", "id carries the timestamp")
}

static func testBackupSetsSurplus() {
    let f = fsUpgradeFiles()
    for i in 0..<12 { _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: Double(i) * 60)) }
    for (i, v) in ["1.0.1", "1.0.2", "1.0.3", "1.0.4"].enumerated() {
        _ = PreUpgradeBackup.run(runningVersion: v, files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: Double(i) * 60))
    }
    let before = BackupSets.list(tracked: f.files)
    expectEqual(before.count, 16, "nothing is removed automatically")
    let surplus = BackupSets.surplus(before)
    expectEqual(surplus.map(\.id).sorted(), ["before-import-19700101000000", "before-import-19700101000100", "pre-1.0.1"], "beyond the last 10 imports and the last 3 upgrades")
    BackupSets.remove(surplus)
    expectEqual(BackupSets.list(tracked: f.files).count, 13, "removed only when asked")
}

static func testRestoreRoundTrip() {
    let f = fsUpgradeFiles()
    _ = PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 0))
    for file in f.files { graphicsWrite("{\"after\":true}", file) }
    defer { SafeJSONFile.writesSuspended = false }
    guard let set = BackupSets.list(tracked: f.files).first(where: { $0.kind == .preUpgrade }),
          let undo = try? BackupSets.restore(set, now: Date(timeIntervalSince1970: 7200))
    else { expect(false, "restore runs"); return }
    for (i, file) in f.files.enumerated() { expectEqual(fsText(file), "{\"n\":\(i)}", "file \(i) is byte-identical to its copy") }
    expectEqual(undo.kind, .beforeRestore, "the files that were replaced are kept as a set")
    expectEqual(undo.files.count, 3, "all three")
    SafeJSONFile.writesSuspended = false
    _ = try? BackupSets.restore(undo, now: Date(timeIntervalSince1970: 7260))
    for file in f.files { expectEqual(fsText(file), "{\"after\":true}", "restoring the Before restore set undoes it") }
}

static func testRestoreSuspendsWrites() {                    // Review Focus 2
    let f = fsUpgradeFiles()
    _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 0))
    graphicsWrite("{\"after\":true}", f.files[0])
    defer { SafeJSONFile.writesSuspended = false }
    let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
    _ = try? BackupSets.restore(set)
    expect(SafeJSONFile.writesSuspended, "writes stay suspended until the relaunch")
    var late = ShellPrefs(); late.joinMeetingId = "autosave"
    expect(!late.save(to: f.files[0]), "the pending autosave is refused")
    expectEqual(fsText(f.files[0]), "{\"n\":0}", "the restored file is still the restored file")
}
```

- [ ] **Step 2: Build; it fails** on `BackupSets`.
- [ ] **Step 3: Implement.** `restore` order: set `SafeJSONFile.writesSuspended = true`; make the before-restore set from the originals named in `set.files` that exist; for each file copy the backup to `<original>.restore.tmp` and rename it over the original. On any thrown error set `writesSuspended = false` and rethrow (files already swapped stay swapped; the before-restore set names them). `list` reads only the directories of `tracked` and matches only the three name grammars plus `<name>.bak`.
- [ ] **Step 4: Build; run** `file-safety/`. Expected: 0 failed.
- [ ] **Step 5: Commit** `feat(mac): list, keep and restore show-file backup sets`.

---

### Task 7: Show files card and the restore flow

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/ShowFilesCard.swift`
- Modify: `mac-shell/Sources/CoreVideoProShell/SettingsPane.swift:310-345` (add `card("Show files") { ShowFilesCard() }` after the "System" card)
- Modify: `mac-shell/Sources/CoreVideoProShell/AppModel.swift` (three members below `persistPrefsNow`, line 1525)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsFileSafety.swift`

**Route:** implementer sonnet — a settings card over Task 6; reviewer opus — the refusal rule guards a live show.

**Interfaces:**
- Consumes: `BackupSets` (Task 6), `ShowFilePaths.tracked` (Task 5), `QuitGuardPolicy.shouldAsk`, `AppModel.quitOutputs` (`M/AppModel.swift:6355`), `AppModel.meetingState`, `AppModel.meetingHasEnded` (`:6239`), `sourceGrades.flush()`.
- Produces:

```swift
// AppModel
static let restoreRefusal = "Stop recording and streaming and leave the meeting before restoring show files."
static let restoreNeedsReopen = "Show files restored. Quit and reopen CoreVideo Pro to load them."
func showFileRestoreRefusal() -> String?
@Published var showFilesStatus = ""
func restoreShowFiles(_ set: BackupSet, relaunch: (() -> Void)? = nil) -> Bool   // nil = the default relaunch
```

Card layout (spec C12a.2): a `Current` row (`shell-preferences.json · saved HH:mm`, `Reveal in Finder`); one `Backups` row per `BackupSets.list` entry (`<label> · <d MMM yyyy HH:mm> · <n> files`, `Restore…`); a `Remove older backups (<n>)` button shown only when `BackupSets.surplus` is not empty; `Export Show…` and `Import Show…` buttons, wired in Task 14 (until then they are not added). `Restore…` opens a `confirmationDialog` titled `Restore <label>?` with message `The current files are kept as "Before restore". CoreVideo Pro reopens with the restored files.` and buttons `Restore` and `Cancel`. Move the existing "Preferences" reveal button (`SettingsPane.swift:340`) into this card's `Current` row.

- [ ] **Step 1: Write the failing tests** `file-safety/restore-refused-while-live`, `file-safety/restore-flow`:

```swift
static func testRestoreRefusedWhileLive() {
    let model = AppModel()
    expect(model.showFileRestoreRefusal() == nil, "idle allows a restore")
    model.recordingDesired = true
    expectEqual(model.showFileRestoreRefusal(), AppModel.restoreRefusal, "recording")
    model.recordingDesired = false; model.streamingDesired = true
    expectEqual(model.showFileRestoreRefusal(), AppModel.restoreRefusal, "streaming")
    model.streamingDesired = false; model.meetingState = "in_meeting"
    expectEqual(model.showFileRestoreRefusal(), AppModel.restoreRefusal, "in a meeting")
    model.meetingState = "idle"
    expect(model.showFileRestoreRefusal() == nil, "idle again")
}

static func testRestoreFlow() {
    let f = fsUpgradeFiles()
    _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 0))
    graphicsWrite("{\"after\":true}", f.files[0])
    let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
    defer { SafeJSONFile.writesSuspended = false }
    let model = AppModel(); var relaunched = 0
    model.streamingDesired = true
    expect(!model.restoreShowFiles(set, relaunch: { relaunched += 1 }), "refused while streaming")
    expectEqual(fsText(f.files[0]), "{\"after\":true}", "nothing was swapped")
    expectEqual(model.showFilesStatus, AppModel.restoreRefusal, "and the operator is told why")
    model.streamingDesired = false
    expect(model.restoreShowFiles(set, relaunch: { relaunched += 1 }), "restore runs when idle")
    expectEqual(fsText(f.files[0]), "{\"n\":0}", "the file is restored")
    expectEqual(relaunched, 1, "then the app relaunches, once")
}
```

- [ ] **Step 2: Build; it fails** on `showFileRestoreRefusal`.
- [ ] **Step 3: Implement** the model members. `showFileRestoreRefusal` is non-nil when `QuitGuardPolicy.shouldAsk(quitOutputs)` or `meetingState != "idle" && !Self.meetingHasEnded(meetingState)`. `restoreShowFiles`: refuse first; otherwise `sourceGrades.flush()`, `persistPrefsNow()`, `BackupSets.restore(set)`, then relaunch. The default relaunch: when `Bundle.main.bundlePath` ends in `.app`, run `/bin/sh -c 'sleep 1; open "$0"' <bundlePath>` and call `NSApp.terminate(nil)`; otherwise set `showFilesStatus = restoreNeedsReopen`. A thrown error sets `showFilesStatus` to `The restore did not finish: <error>. The files that were replaced are in "Before restore".` and returns false.
- [ ] **Step 4: Implement `ShowFilesCard`** and mount it. `showFilesCard()` from Task 4 now also sets a `settingsScrollTarget = "show-files"` that the pane scrolls to.
- [ ] **Step 5: Build; run** `file-safety/` then the full suite and the self-check. Expected: 0 failed.
- [ ] **Step 6: Commit** `feat(mac): Show files card with restore`.

---

### Task 8: The `.cvpshow` contract

**Files:**
- Create: `contracts/show-file/README.md`, `contracts/show-file/show-file.schema.json`, `contracts/show-file/words.json`, `contracts/show-file/vectors.json`
- Create: `contracts/show-file/files/mac-town-hall.cvpshow`, `files/newer-format.cvpshow`, `files/duplicate-key.cvpshow`, `files/not-a-show.cvpshow`, `files/zip-container.cvpshow`
- Create: `contracts/show-file/windows/production-output-preferences.json`, `windows/show-input-roster.json`, `windows/expected.cvpshow`
- Create: `contracts/show-file/show-file.test.mjs`
- Modify: `package.json:49` (append ` contracts/show-file/show-file.test.mjs` to `test:scripts`)

**Route:** implementer sonnet — fixtures and a schema written from the tables below; reviewer opus — these files are the cross-platform format and a wrong fixture steers both shells.

**Interfaces:**
- Produces: the format every later task reads. Document, format version 1 (all keys camelCase; unknown keys are ignored by a reader and never rewritten):

| Key | Type | Rule |
|---|---|---|
| `format` | string | exactly `cvpshow` |
| `formatVersion` | integer | `1`; a reader refuses a larger value |
| `name` | string | the show's name |
| `exportedAt` | string | ISO 8601 UTC, seconds, `Z` |
| `writer` | object | `platform` (`mac` or `windows`), `appVersion` |
| `scenes[]` | object | `id`, `name`, `layout` (`single`, `two-up`, `pip`, `dynamic-gallery`, or another string kept as written), `backgroundAssetId`, `layers[]`, optional `tiles`, optional `carried` |
| `scenes[].layers[]` | object | `id`, `source` (`slot`, `activeSpeaker`, `media`), `slot` (1 to 10, with `slot`), `assetId` (with `media`), `x`, `y`, `width`, `height` (0 to 1), `fitMode` (`fit`, `fill`, `stretch`), `opacity` (0 to 1), optional `carried`. Array order is back to front |
| `scenes[].tiles` | object | the keys of `PersistedTilesSettings` (`M/TilesSettings.swift:206-237`) except `overrides`, `manualSlots`, `excludedSourceIds`, `omittedSourceIds`, `boundMeetingId`; `backgroundSourceId` only when it starts with `media:` |
| `carried` | string | compact JSON text of whatever the writing platform had that this format does not model; kept and written back unchanged |
| `inputs[]` | object | `slot` (1 to 10), `kind` (`capture`, `zoom`, `media`, `unassigned`), `name`, `inShow`, `assetId` (with `media`). No device id, no participant id |
| `outputs` | object | optional `stream` (`rtmpEnabled`, `rtmpUrl`, `srtEnabled`, `srtMode`, `srtHost`, `srtPort`, `srtLatencyMs`, `srtKeyLength`, `hlsEnabled`, `hlsPlaylistUrl`), `streamBitrateMbps`, `streamEncoder` (`audioBitrateKbps`, `keyframeIntervalSeconds`, `rateControl`, `h264Profile`, `bFrames`), `recordFormat`, `recordPrefix`, `ndiProgramName`, `ndiGroupName`, `canvas` (`width`, `height`, `fps`) |
| `media[]` | object | `assetId`, `relativePath`, `kind`, `name` for every asset a scene or input references |
| `notCarried[]` | object | `section` (`scenes`, `inputs`, `outputs`), `item`, `what` (a `words.json` key) |

Limits a reader enforces before using anything: 8 MiB file, 32 levels of nesting, no repeated key in any object, at most 256 scenes, 64 layers per scene, 10 inputs with distinct slots, 512 media entries, 512 characters per string (`carried`: 65,536). Container rule: a file whose first two bytes are `PK` is the reserved zip form.

`words.json` (key → sentence; `{computer}` is `this Mac` or `this PC`):

| Key | Sentence |
|---|---|
| `refusal.notAShow` | `This is not a CoreVideo Pro show file.` |
| `refusal.newer` | `This show file was made by a newer version of CoreVideo Pro. Update CoreVideo Pro to open it.` |
| `refusal.tooLarge` | `This show file is too large to open.` |
| `refusal.damaged` | `This show file is damaged and cannot be opened.` |
| `refusal.container` | `This show file includes media or graphics. This version of CoreVideo Pro cannot open it yet.` |
| `refusal.changed` | `The show changed while this window was open. Review the import again.` |
| `refusal.backup` | `The backup of the current show could not be saved, so nothing was imported.` |
| `footer` | `A backup of the current show is saved first. Program does not change.` |
| `scene.new` / `scene.sameName` / `scene.sameContent` | `New` / `Same name` / `Same content` |
| `scene.onProgram` | `On Program. Replaced on disk; it applies at the next Take.` |
| `input.matched` | `Matches "{name}"` |
| `input.missing` | `"{name}" not on {computer}` |
| `input.onAir` | `In use on Program or Preview. Not changed.` |
| `outputs.title` | `Stream destinations ({count}), keys not included` |
| `outputs.live` | `Recording, streaming or NDI output is on. Outputs are not changed.` |
| `notCarried.recordingFolder` / `.streamKeys` / `.zoomGuests` / `.textItem` / `.sourceZoomPan` / `.routeMode` / `.hiddenLayer` / `.presetBinding` / `.tilesGuestChoices` / `.builtInScenes` / `.canvas` | `Recording folder` / `stream keys` / `Zoom guests` / `text item` / `source zoom/pan` / `route mode` / `hidden layer` / `source choice in a preset layout` / `Tiles guest choices` / `built-in Windows scenes` / `canvas size and frame rate (set them in Settings)` |

Fixtures:
- `files/mac-town-hall.cvpshow`: name `Town Hall`, `exportedAt` `2026-12-02T18:30:00Z`, writer `mac` `1.1.0`; scenes `Wide two-shot` (layout `two-up`, two `slot` layers on slots 1 and 2), `Panel` (layout `single`, one `activeSpeaker` layer and one `media` layer with asset `media-0123456789ab`), `Audience wall` (layout `dynamic-gallery`, a `tiles` object, no layers); inputs slot 1 `capture` `Sony FX3` in show, slot 2 `capture` `FaceTime HD Camera` in show, slot 3 `zoom` `Guest`, slot 4 `media` asset `media-0123456789ab`; outputs with RTMP enabled (`rtmp://a.rtmp.youtube.com/live2`) and SRT enabled (`srt.example.com`, port `9000`), canvas 1920×1080 at 60; one `media` entry; `notCarried` with `recordingFolder`, `streamKeys`, `zoomGuests`.
- `files/newer-format.cvpshow`: the same with `formatVersion` 2 and one unknown top-level key. `files/duplicate-key.cvpshow`: `name` written twice. `files/not-a-show.cvpshow`: `{"format":"something-else","formatVersion":1}`. `files/zip-container.cvpshow`: the four bytes `PK\x03\x04` followed by zeros to 64 bytes.
- `windows/production-output-preferences.json`: PascalCase, `Version` 18, written by hand from the property list of `ProductionOutputPreferences` at 8c80791d (`native-shell/CoreVideoPro.WinUI/Services/ProductionOutputPreferencesStore.cs:7-340`), `WriteIndented`. It must contain: `StreamRtmpServerUrl`, a non-empty `StreamRtmpStreamKey`, `StreamSrtPassphrase` and `StreamSrtStreamId` (opaque base64-looking text standing in for the DPAPI output), `StreamSrtEnabled` true with host and port, `CanvasResolution` `"3840x2160"`, `CanvasFps` `"30"`, `RecordingTargetFolder` `"D:\\Recordings"`, `RecordingFormat`, `RecordingFilenamePrefix`, `SceneNames` renaming custom scene `custom-1`, `SceneBackgroundAssetIds` for `custom-1`, `RemovedCatalogSceneIds` with one id, and three `CustomScenes`: `custom-1` (`two-up`; two `fixed` routes with `ShowInputSlotNumber` 1 and 2 and all four `Rect*` set, `ZIndex` 1 and 0; one route with `Graphic` non-null; one route with `SourceScale` 1.5 and `SourceOffsetX` 0.1 on slot 3), `custom-2` (`single`; one `active-speaker` route with a rect; one `fixed` route with `ParticipantId` set and no slot number; one route with `Visible` false; one route with `Rect*` null), `custom-3` (`dynamic-gallery` with a `DynamicGallery` object carrying `BoundMeetingId`, two `ManualSlots`, one `ExcludedSourceIds` entry, and no routes).
- `windows/show-input-roster.json`: `Version` 1 and five `Slots`: 1 `UvcWebcam` with a `CaptureDeviceId`, 2 `Blackmagic` with a `CaptureDeviceId`, 3 `ZoomParticipant` with a `ParticipantId`, 4 `Screen`, 5 `Unassigned`; kinds as strings (`JsonStringEnumConverter`, `ShowInputRosterStore.cs:37-41`).
- `windows/expected.cvpshow`: the translation Task 11 must produce (its rules are in Task 11), with `exportedAt` `1970-01-01T00:00:00Z`, writer `windows` `settings version 18`, name `Windows show`.
- `vectors.json`: `{"rows":[…]}` with `id`, `operation`, `input`, `expected`, in the style of `contracts/graphics-shell/*.vectors.json`. Rows: one `read` row per file in `files/` (expected `ok` or a `refusal.*` key); one `translate` row (inputs the two Windows files, expected `windows/expected.cvpshow`). Task 12 adds the `plan` rows.

- [ ] **Step 1: Write the failing test** `contracts/show-file/show-file.test.mjs` (`node:test`, no dependencies):

```js
import test from 'node:test'
import assert from 'node:assert/strict'
import { readFileSync, readdirSync } from 'node:fs'
const dir = new URL('./', import.meta.url)
const text = (p) => readFileSync(new URL(p, dir), 'utf8')
const json = (p) => JSON.parse(text(p))

test('fixtures carry the format header', () => {
  for (const p of ['files/mac-town-hall.cvpshow', 'windows/expected.cvpshow']) {
    const show = json(p)
    assert.equal(show.format, 'cvpshow'); assert.equal(show.formatVersion, 1)
    for (const key of ['name', 'exportedAt', 'writer', 'scenes', 'inputs', 'outputs', 'media', 'notCarried']) assert.ok(key in show, `${p}: ${key}`)
  }
})
test('no show file carries a secret or a machine id', () => {
  for (const p of ['files/mac-town-hall.cvpshow', 'windows/expected.cvpshow']) {
    const body = text(p)
    for (const banned of ['StreamKey', 'streamKey', 'Passphrase', 'passphrase', 'srtStreamId', 'StreamId', 'participantId', 'ParticipantId', 'captureDeviceId', 'CaptureDeviceId', 'boundMeetingId', 'recordingFolder', 'D:\\\\Recordings']) assert.ok(!body.includes(banned), `${p} contains ${banned}`)
  }
})
test('the Windows fixture really holds the secrets the translation must drop', () => {
  const prefs = json('windows/production-output-preferences.json')
  assert.equal(prefs.Version, 18)
  for (const key of ['StreamRtmpStreamKey', 'StreamSrtPassphrase', 'StreamSrtStreamId', 'RecordingTargetFolder']) assert.ok(prefs[key], key)
  assert.equal(prefs.CustomScenes.length, 3)
})
test('every sentence key the vectors name exists', () => {
  const words = json('words.json')
  const rows = json('vectors.json').rows
  assert.ok(rows.length >= 6)
  assert.equal(new Set(rows.map((r) => r.id)).size, rows.length, 'unique ids')
  for (const row of rows.filter((r) => r.operation === 'read' && r.expected !== 'ok')) assert.ok(words[row.expected], row.expected)
  for (const row of rows) for (const p of Object.values(row.input).filter((v) => typeof v === 'string' && /\.(cvpshow|json)$/.test(v))) text(p)
})
test('the schema names every top-level key', () => {
  const schema = json('show-file.schema.json')
  assert.deepEqual(Object.keys(schema.properties).sort(), ['exportedAt', 'format', 'formatVersion', 'inputs', 'media', 'name', 'notCarried', 'outputs', 'scenes', 'writer'])
  assert.deepEqual(readdirSync(new URL('files/', dir)).sort(), ['duplicate-key.cvpshow', 'mac-town-hall.cvpshow', 'newer-format.cvpshow', 'not-a-show.cvpshow', 'zip-container.cvpshow'])
})
```

- [ ] **Step 2: Run** `node --test contracts/show-file/show-file.test.mjs`. Expected: FAIL, `ENOENT … words.json`.
- [ ] **Step 3: Write** the README (the two tables above, the limits, the container rule, the "never in a show file" list), the schema (JSON Schema draft 2020-12, `additionalProperties: true` at every level), `words.json`, the fixtures and `vectors.json`.
- [ ] **Step 4: Run** the test again, then `node contracts/generate.mjs --check`. Expected: 5 tests pass; the generator check is unchanged.
- [ ] **Step 5: Commit** `feat(contracts): the neutral .cvpshow show file, version 1`.

---

### Task 9: Show file model, reader and writer, and the kept record

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/ShowFile.swift`
- Create: `mac-shell/Sources/CoreVideoProShell/ShellTestsShowFile.swift`
- Modify: `mac-shell/Sources/CoreVideoProShell/ShellPrefs.swift:44-67` (`PersistedScene.carried`, `PersistedLayer.carried`), `:288` (`roundTripSelfCheck`)
- Modify: `mac-shell/Sources/CoreVideoProShell/AppModel.swift:100-128` (`SceneDef.carried`, `SceneLayer.carried`), `:1024-1035` and `:1156-1167` (both mappings), `:3893` (`duplicateScene` copies it)
- Modify: `mac-shell/Sources/CoreVideoProShell/ShellTests.swift` (append `+ showFileCases`)

**Route:** implementer opus — it parses an untrusted file from another machine; reviewer opus — same reason, with a fable pass before release (routing rubric, import of untrusted files).

**Interfaces:**
- Consumes: `contracts/show-file/` (Task 8), `GraphicsDocumentStore.uniqueKeys(_:)` (`M/GraphicsDocument.swift:579`), `ShellTests.repoRoot` (`M/ShellTestsGraphicsGateway.swift:24`), `AppModel.isSoloScene`.
- Produces:

```swift
struct ShowFile: Codable, Equatable {
    var format = "cvpshow"; var formatVersion = 1
    var name = ""; var exportedAt = ""; var writer = Writer()
    var scenes: [Scene] = []; var inputs: [Input] = []; var outputs = Outputs()
    var media: [Media] = []; var notCarried: [NotCarried] = []
    struct Writer: Codable, Equatable { var platform = "mac"; var appVersion = "" }
    struct Scene: Codable, Equatable { var id = "", name = "", layout = "single", backgroundAssetId = ""; var layers: [Layer] = []; var tiles: PersistedTilesSettings?; var carried: String? }
    struct Layer: Codable, Equatable { var id = "", source = "slot"; var slot: Int?; var assetId: String?; var x = 0.0, y = 0.0, width = 1.0, height = 1.0; var fitMode = "fill"; var opacity = 1.0; var carried: String? }
    struct Input: Codable, Equatable { var slot = 0; var kind = "unassigned"; var name = ""; var inShow = false; var assetId: String? }
    struct Outputs: Codable, Equatable { var stream: StreamDestinationsConfig?; var streamBitrateMbps: Double?; var streamEncoder: StreamEncoderSettings?; var recordFormat: String?; var recordPrefix: String?; var ndiProgramName: String?; var ndiGroupName: String?; var canvas: Canvas? }
    struct Canvas: Codable, Equatable { var width = 0, height = 0, fps = 0 }
    struct Media: Codable, Equatable { var assetId = "", relativePath = "", kind = "", name = "" }
    struct NotCarried: Codable, Equatable { var section = "", item = "", what = "" }
}
enum ShowFileRefusal: String, Error { case notAShow, newer, tooLarge, damaged, container }   // rawValue = words key after "refusal."
enum ShowFileWords { static func text(_ key: String, _ values: [String: String] = [:]) -> String }   // the Task 8 table, compiled in; {computer} defaults to "this Mac"
enum ShowFileCodec {
    static let byteLimit = 8 * 1024 * 1024
    static func read(_ data: Data) -> Result<ShowFile, ShowFileRefusal>
    static func write(_ file: ShowFile) throws -> Data            // [.prettyPrinted, .sortedKeys]
}
```

`ShowFile.Outputs.stream` reuses `StreamDestinationsConfig`, whose `srtStreamId` must never be written: `ShowFile` encodes `stream` through a private coding type without that key and decodes it as `""`.

- [ ] **Step 1: Write the failing tests** `show-file/read-vectors`, `show-file/read-clamps-and-limits`, `show-file/words-match-the-contract`, `show-file/kept-record-survives-a-relaunch`:

```swift
static func showFixture(_ relative: String) -> Data {
    (try? Data(contentsOf: repoRoot.appendingPathComponent("contracts/show-file/" + relative))) ?? Data()
}
static func showVectors(_ operation: String) -> [JSONObject] {
    guard let doc = (try? JSONSerialization.jsonObject(with: showFixture("vectors.json"))) as? JSONObject,
          let rows = doc["rows"] as? [JSONObject] else { expect(false, "show-file vectors readable"); return [] }
    return rows.filter { $0["operation"] as? String == operation }
}

static func testShowFileReadVectors() {
    var checked = 0
    for row in showVectors("read") {
        let id = row["id"] as? String ?? "?"
        let result = ShowFileCodec.read(showFixture((row["input"] as? JSONObject)?["file"] as? String ?? ""))
        let expected = row["expected"] as? String ?? ""
        switch result {
        case .success: expectEqual("ok", expected, "read \(id)")
        case .failure(let refusal): expectEqual("refusal." + refusal.rawValue, expected, "read \(id)")
        }
        checked += 1
    }
    expectEqual(checked, 5, "every read vector replayed")
    guard case .success(let show) = ShowFileCodec.read(showFixture("files/mac-town-hall.cvpshow")) else { return }
    expectEqual(show.name, "Town Hall", "name"); expectEqual(show.scenes.map(\.name), ["Wide two-shot", "Panel", "Audience wall"], "scenes")
    expectEqual(show.inputs.map(\.kind), ["capture", "capture", "zoom", "media"], "inputs")
    expectEqual(try? ShowFileCodec.read(ShowFileCodec.write(show)).get(), show, "write then read is the same show")
}

static func testShowFileReadClampsAndLimits() {
    func read(_ text: String) -> Result<ShowFile, ShowFileRefusal> { ShowFileCodec.read(Data(text.utf8)) }
    let head = #""format":"cvpshow","formatVersion":1,"name":"n","exportedAt":"2026-12-02T18:30:00Z","writer":{"platform":"mac","appVersion":"1.1.0"},"inputs":[],"outputs":{},"media":[],"notCarried":[]"#
    if case .success(let show) = read("{\(head),\"scenes\":[{\"id\":\"a\",\"name\":\"\",\"layout\":\"single\",\"layers\":[{\"id\":\"l\",\"source\":\"slot\",\"slot\":3,\"x\":-4,\"y\":2,\"width\":0,\"height\":9,\"fitMode\":\"zoom\",\"opacity\":7}]}]}") {
        let layer = show.scenes[0].layers[0]
        expectEqual([layer.x, layer.y, layer.width, layer.height, layer.opacity], [0, 1, 0.01, 1, 1], "geometry is clamped")
        expectEqual(layer.fitMode, "fill", "an unknown fit mode is fill")
        expectEqual(show.scenes[0].name, "a", "an empty name takes the id")
    } else { expect(false, "a file with out-of-range numbers still opens") }
    expect({ if case .failure(.damaged) = read("{\(head),\"scenes\":[{\"id\":\"a\",\"layers\":[{\"id\":\"l\",\"source\":\"slot\",\"slot\":11}]}]}") { return true }; return false }(), "slot 11 is damage")
    expect({ if case .failure(.damaged) = read("{\(head),\"scenes\":[{\"id\":\"a\"},{\"id\":\"a\"}]}") { return true }; return false }(), "two scenes with one id")
    expect({ if case .failure(.damaged) = read("{\(head),\"scenes\":[{\"id\":\"mv-solo-a\"}]}") { return true }; return false }(), "a reserved scene id")
    expect({ if case .failure(.damaged) = read(String(repeating: "[", count: 40)) { return true }; return false }(), "too deep")
    expect({ if case .failure(.tooLarge) = ShowFileCodec.read(Data(count: ShowFileCodec.byteLimit + 1)) { return true }; return false }(), "over 8 MiB")
    expect({ if case .failure(.notAShow) = read("[1,2,3]") { return true }; return false }(), "valid JSON that is not a show")
    expect({ if case .failure(.damaged) = read("{\"format\":\"cvpshow\",\"formatVersion\":1,") { return true }; return false }(), "truncated")
}

static func testShowFileWordsMatchTheContract() {
    guard let words = (try? JSONSerialization.jsonObject(with: showFixture("words.json"))) as? [String: String] else { expect(false, "words.json readable"); return }
    expect(words.count >= 26, "the whole table (\(words.count))")
    for (key, sentence) in words {
        expectEqual(ShowFileWords.text(key, ["computer": "{computer}", "name": "{name}", "count": "{count}"]), sentence, "words \(key)")
    }
    expectEqual(ShowFileWords.text("input.missing", ["name": "Sony FX3"]), "\"Sony FX3\" not on this Mac", "this Mac wording")
}

static func testKeptRecordSurvivesARelaunch() {
    let model = AppModel()
    var prefs = ShellPrefs()
    prefs.scenes = [PersistedScene(id: "s", name: "S", layout: "single",
                                   layers: [PersistedLayer(id: "l", slotId: 1, carried: #"{"SourceScale":1.5}"#)],
                                   carried: #"{"Routes":[{"Graphic":{}}]}"#)]
    model.applyRestoredPrefs(prefs)
    expectEqual(model.currentPrefs().scenes, prefs.scenes, "the kept record round-trips through the live model")
    model.duplicateScene("s")
    expectEqual(model.currentPrefs().scenes.last?.carried, #"{"Routes":[{"Graphic":{}}]}"#, "a duplicate keeps it too")
    expect(ShellPrefs.roundTripSelfCheck() == nil, "the prefs round-trip guard still passes with the new field")
}
```

- [ ] **Step 2: Build; it fails** on `ShowFileCodec`.
- [ ] **Step 3: Add `carried: String?`** to `PersistedScene`, `PersistedLayer`, `SceneDef`, `SceneLayer`, both mappings, `duplicateScene`, and set it on the scene in `roundTripSelfCheck`.
- [ ] **Step 4: Implement `ShowFile`, `ShowFileWords`, `ShowFileCodec`.** `read` order: over `byteLimit` → `tooLarge`; first two bytes `PK` → `container`; not parseable, repeated key (`GraphicsDocumentStore.uniqueKeys`), or deeper than 32 → `damaged`; top level not an object or `format != "cvpshow"` → `notAShow`; `formatVersion` not an integer ≥ 1 → `damaged`; > 1 → `newer`; any limit in the Task 8 list broken, a duplicate or reserved scene id, an empty scene id, or a slot outside 1...10 → `damaged`; then decode, clamp (`x`, `y` to 0...1; `width`, `height` to 0.01...1; `opacity` to 0...1; unknown `fitMode` → `fill`; unknown `source` → the layer is dropped and its JSON text put in the scene's `notCarried` as `routeMode`), and give an empty scene name its id.
- [ ] **Step 5: Build; run** `show-file/`, `scenes/`, and the self-check. Expected: 0 failed.
- [ ] **Step 6: Commit** `feat(mac): read and write the .cvpshow show file`.

---

### Task 10: Export

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/ShowFileExport.swift`
- Create: `mac-shell/Sources/CoreVideoProShell/ShowImportApply.swift` (this task adds only `exportShow`)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsShowFile.swift`

**Route:** implementer opus — it decides what leaves the machine (credentials, ids); reviewer opus — redaction, with a fable pass before release.

**Interfaces:**
- Consumes: `ShowFile`, `ShowFileCodec.write` (Task 9), `AppModel.currentPrefs()`, `AppModel.slots`, `AppModel.mediaAssets`, `SlotNamePolicy.persisted(_:)` (`M/ShowInputPersistence.swift:44`).
- Produces:

```swift
enum ShowFileExport {
    static func build(prefs: ShellPrefs, slots: [ShowInputSlot], media: [MediaAsset], name: String, appVersion: String, now: Date) -> ShowFile
    static func cleanURL(_ text: String) -> String     // drops user:password@, the query and the fragment
}
extension AppModel {
    @Published var showExportStatus: String             // stored on AppModel; declared beside sceneSaveStatus
    func exportShow(to url: URL) -> Bool                // sets showExportStatus to "Exported <file name>" or the error
}
```

Mapping: a `PersistedLayer` with `mediaAssetId` → `source: media`; with `slotId` → `slot`; neither → `activeSpeaker`. A capture slot → `kind: capture`, `name: SlotNamePolicy.persisted(slot)`; a Zoom slot → `kind: zoom` with its name only; a media slot → `kind: media`, `assetId: slot.sourceId`. `outputs.stream` from `prefs.streamDestinations` with `rtmpUrl`, `hlsPlaylistUrl` and `srtHost` passed through `cleanURL`; `streamBitrateMbps`, `streamEncoder`, `recordFormat`, `recordPrefix`, `ndiOutput.programName` / `groupName`, canvas from `canvasWidth` / `canvasHeight` / `canvasFps`. Tiles are stripped per the Task 8 table, adding one `tilesGuestChoices` entry per scene that lost something. `notCarried` always gets `outputs` / `recordingFolder` and `outputs` / `streamKeys`, and `inputs` / `zoomGuests` when any slot is Zoom. `media` lists each referenced asset found in the bin.

- [ ] **Step 1: Write the failing tests** `show-file/export-carries-the-show`, `show-file/export-leaves-secrets-and-ids-out`, `show-file/export-strips-url-credentials`:

```swift
static func showSampleModel() -> AppModel {
    let model = AppModel()
    var prefs = ShellPrefs()
    var tiles = PersistedTilesSettings(); tiles.boundMeetingId = "8675309"; tiles.excludedSourceIds = ["zoom:16778240"]; tiles.maxTiles = 9
    prefs.scenes = [
        PersistedScene(id: "wide", name: "Wide two-shot", layout: "two-up", layers: [PersistedLayer(id: "a", slotId: 1), PersistedLayer(id: "b", slotId: 2, x: 0.5, width: 0.5)]),
        PersistedScene(id: "panel", name: "Panel", layout: "single", layers: [PersistedLayer(id: "c", slotId: nil), PersistedLayer(id: "d", slotId: nil, opacity: 0.8, mediaAssetId: "media-0123456789ab")]),
        PersistedScene(id: "wall", name: "Audience wall", layout: "dynamic-gallery", tiles: tiles),
    ]
    var stream = StreamDestinationsConfig(); stream.srtEnabled = true; stream.srtHost = "srt.example.com"; stream.srtStreamId = "publish/secret-id"
    prefs.streamDestinations = stream
    prefs.recordingFolder = "/Volumes/Show/Recordings"; prefs.canvasWidth = 1920; prefs.canvasHeight = 1080; prefs.canvasFps = 60
    model.applyRestoredPrefs(prefs)
    ShowInputWriteScope.run("test") {
        model.slots[0] = { var s = ShowInputSlot(id: 1); s.kind = "capture"; s.sourceId = "0x1420000005ac8600"; s.name = "Sony FX3"; s.sourceName = "Sony FX3"; s.inShow = true; return s }()
        model.slots[2] = { var s = ShowInputSlot(id: 3); s.kind = "zoom"; s.sourceId = "16778240"; s.name = "Guest"; s.inShow = true; return s }()
    }
    return model
}

static func testShowExportCarriesTheShow() {
    let model = showSampleModel()
    let show = ShowFileExport.build(prefs: model.currentPrefs(), slots: model.slots, media: [], name: "Town Hall", appVersion: "1.1.0", now: Date(timeIntervalSince1970: 0))
    expectEqual(show.exportedAt, "1970-01-01T00:00:00Z", "UTC timestamp")
    expectEqual(show.scenes.map(\.name), ["Wide two-shot", "Panel", "Audience wall"], "scenes in rail order")
    expectEqual(show.scenes[1].layers.map(\.source), ["activeSpeaker", "media"], "layer sources")
    expectEqual(show.scenes[0].layers.map(\.slot), [1, 2], "slot bindings")
    expectEqual(show.scenes[2].tiles?.maxTiles, 9, "Tiles look is carried")
    expectEqual(show.inputs.filter { $0.kind != "unassigned" }.map(\.name), ["Sony FX3", "Guest"], "inputs by name")
    expectEqual(show.outputs.canvas, ShowFile.Canvas(width: 1920, height: 1080, fps: 60), "canvas recorded")
    expectEqual(Set(show.notCarried.map(\.what)), ["recordingFolder", "streamKeys", "zoomGuests", "tilesGuestChoices"], "what was left out is named")
}

static func testShowExportLeavesSecretsAndIdsOut() {
    let model = showSampleModel()
    let show = ShowFileExport.build(prefs: model.currentPrefs(), slots: model.slots, media: [], name: "n", appVersion: "1.1.0", now: Date())
    let body = String(decoding: (try? ShowFileCodec.write(show)) ?? Data(), as: UTF8.self)
    for banned in ["publish/secret-id", "srtStreamId", "16778240", "8675309", "0x1420000005ac8600", "/Volumes/Show/Recordings", "boundMeetingId", "excludedSourceIds"] {
        expect(!body.contains(banned), "the file must not contain \(banned)")
    }
}

static func testShowExportStripsUrlCredentials() {              // Review Focus 4
    expectEqual(ShowFileExport.cleanURL("rtmp://user:pass@live.example.com/app?token=abc#x"), "rtmp://live.example.com/app", "user, password, query and fragment are dropped")
    expectEqual(ShowFileExport.cleanURL("rtmp://a.rtmp.youtube.com/live2"), "rtmp://a.rtmp.youtube.com/live2", "a plain URL is unchanged")
    expectEqual(ShowFileExport.cleanURL("srt.example.com"), "srt.example.com", "a bare host is unchanged")
    let model = showSampleModel(); var prefs = model.currentPrefs()
    prefs.streamDestinations?.rtmpUrl = "rtmp://user:pass@live.example.com/app?token=abc"
    let body = String(decoding: (try? ShowFileCodec.write(ShowFileExport.build(prefs: prefs, slots: model.slots, media: [], name: "n", appVersion: "1", now: Date()))) ?? Data(), as: UTF8.self)
    expect(!body.contains("pass") && !body.contains("token"), "credentials pasted into a URL never reach the file")
}
```

- [ ] **Step 2: Build; it fails** on `ShowFileExport`.
- [ ] **Step 3: Implement** `build`, `cleanURL` and `exportShow` (name = the file name without its extension; version from `CFBundleShortVersionString`, else `dev`; atomic write).
- [ ] **Step 4: Build; run** `show-file/`. Expected: 0 failed.
- [ ] **Step 5: Commit** `feat(mac): export a show to a .cvpshow file`.

---

### Task 11: One-way translation of Windows files

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/WindowsShowTranslator.swift`
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsShowFile.swift`

**Route:** implementer opus — an untrusted foreign file with secret fields in it; reviewer opus — same, and every dropped item must be named.

**Interfaces:**
- Consumes: `ShowFile`, `ShowFileRefusal`, `ShowFileCodec.byteLimit` (Task 9), `ShowFileExport.cleanURL` (Task 10), the `windows/` fixtures (Task 8).
- Produces:

```swift
enum WindowsShowTranslator {
    static func looksLikeWindowsPreferences(_ data: Data) -> Bool     // a JSON object with integer "Version" and array "CustomScenes"
    static func translate(preferences: Data, roster: Data?, now: Date = Date()) -> Result<ShowFile, ShowFileRefusal>
}
```

Rules (field names are the C# property names at 8c80791d):

| Windows | `.cvpshow` |
|---|---|
| header | `name` `Windows show`; writer `windows`, `appVersion` `settings version <Version>` |
| `CustomScenes[]` | one scene: `Id`, `Name` (or `SceneNames[Id]` when present), `Layout`, `backgroundAssetId` = `SceneBackgroundAssetIds[Id]` or `""` |
| `DynamicGallery` | `tiles`, key by key in camelCase, stripped per Task 8; `tilesGuestChoices` named when anything was stripped |
| route, `Visible` true, `Graphic` null, all four `Rect*` set, `Mode` `fixed`, `ShowInputSlotNumber` 1...10 | layer `source: slot` |
| same, `Mode` `active-speaker` | layer `source: activeSpeaker` |
| route with `Graphic` not null | no layer; `textItem` |
| route with `Visible` false | no layer; `hiddenLayer` |
| route with any `Rect*` null | no layer; `presetBinding` |
| any other `Mode`, or `fixed` with no slot number | no layer; `routeMode` |
| `SourceScale` ≠ 1 or an offset ≠ 0 | the layer is carried; `sourceZoomPan`; the route's JSON text goes in the layer's `carried` |
| layer order | routes sorted by `ZIndex` ascending, ties in file order |
| every route that produced no layer | its JSON text, in file order, as a JSON array in the scene's `carried` under `{"windowsRoutes":[…]}` |
| `FitMode`, `Opacity` | `fitMode`, `opacity`; borders are ignored (multiview-only on both platforms) |
| `RemovedCatalogSceneIds`, catalog scenes | one `scenes` / `Built-in scenes` / `builtInScenes` entry (the file does not hold them) |
| roster slot `Blackmagic`, `Aja`, `UvcWebcam`, `Screen`, `SrtIngest` | input `kind: capture`, `name` = `SourceDisplayNames["capture:" + CaptureDeviceId]`, else `SourceDisplayNames[CaptureDeviceId]`, else `Input <slot>` |
| roster slot `ZoomParticipant` | input `kind: zoom`, name `Input <slot>`; `zoomGuests` |
| roster missing | no inputs |
| `StreamRtmpEnabled`, `StreamRtmpServerUrl`, `StreamSrtEnabled`, `StreamSrtMode`, `StreamSrtHost`, `StreamSrtPort`, `StreamSrtLatencyMs`, `StreamSrtKeyLength`, `StreamHlsEnabled`, `StreamHlsPlaylistUrl` | `outputs.stream`, URLs and host through `cleanURL` |
| `StreamRtmpStreamKey`, `StreamSrtPassphrase`, `StreamSrtStreamId`, `RecordingTargetFolder` | never read; `streamKeys` and `recordingFolder` |
| `StreamTargetBitrateMbps`, `StreamAudioBitrateKbps`, `StreamKeyframeIntervalSeconds`, `StreamRateControl`, `StreamH264Profile`, `StreamBFrames` | `streamBitrateMbps`, `streamEncoder` |
| `RecordingFormat`, `RecordingFilenamePrefix`, `StreamNdiProgramName`, `StreamNdiGroupName` | `recordFormat`, `recordPrefix`, `ndiProgramName`, `ndiGroupName` |
| `CanvasResolution` (`"<w>x<h>"`), `CanvasFps` | `outputs.canvas`; absent when either does not parse |

The result passes through the same limit checks and clamps as `ShowFileCodec.read` (encode, then `read`).

- [ ] **Step 1: Write the failing tests** `show-file/windows-translate-vector`, `show-file/windows-names-everything-dropped`, `show-file/windows-refusals`:

```swift
static func testWindowsTranslateVector() {
    let result = WindowsShowTranslator.translate(preferences: showFixture("windows/production-output-preferences.json"),
                                                 roster: showFixture("windows/show-input-roster.json"), now: Date(timeIntervalSince1970: 0))
    guard case .success(let show) = result, case .success(let expected) = ShowFileCodec.read(showFixture("windows/expected.cvpshow"))
    else { expect(false, "the Windows fixture translates and the expected file reads"); return }
    expectEqual(show, expected, "translation equals contracts/show-file/windows/expected.cvpshow")
}

static func testWindowsNamesEverythingDropped() {
    guard case .success(let show) = WindowsShowTranslator.translate(preferences: showFixture("windows/production-output-preferences.json"),
                                                                    roster: showFixture("windows/show-input-roster.json")) else { return }
    expectEqual(Set(show.notCarried.map(\.what)), ["textItem", "sourceZoomPan", "routeMode", "hiddenLayer", "presetBinding", "tilesGuestChoices", "builtInScenes", "zoomGuests", "streamKeys", "recordingFolder"], "every kind of loss in the fixture is named")
    expectEqual(show.scenes.map { $0.layers.count }, [3, 1, 0], "layers that the Mac can show")
    expectEqual(show.scenes[0].layers.map(\.slot), [2, 1, 3], "back to front by ZIndex")
    expect(show.scenes[0].carried?.contains("Graphic") == true, "the text item is kept for a later version")
    expect(show.scenes[0].layers[2].carried?.contains("SourceScale") == true, "zoom and pan are kept on the layer")
    expectEqual(show.inputs.map(\.kind), ["capture", "capture", "zoom", "capture"], "roster kinds; the unassigned slot is absent")
    let body = String(decoding: (try? ShowFileCodec.write(show)) ?? Data(), as: UTF8.self)
    let prefs = (try? JSONSerialization.jsonObject(with: showFixture("windows/production-output-preferences.json"))) as? JSONObject ?? [:]
    for key in ["StreamRtmpStreamKey", "StreamSrtPassphrase", "StreamSrtStreamId", "RecordingTargetFolder"] {
        let secret = prefs[key] as? String ?? "missing-\(key)"
        expect(!body.contains(secret), "\(key) never reaches the show file")
    }
}

static func testWindowsRefusals() {
    func run(_ text: String) -> ShowFileRefusal? { if case .failure(let r) = WindowsShowTranslator.translate(preferences: Data(text.utf8), roster: nil) { return r }; return nil }
    expectEqual(run("{\"Version\":18,\"CustomScenes\":["), .damaged, "truncated")
    expectEqual(run("{\"hello\":1}"), .notAShow, "some other JSON file")
    expectEqual(run("{\"Version\":18,\"Version\":19,\"CustomScenes\":[]}"), .damaged, "repeated key")
    expect(run("{\"Version\":99,\"CustomScenes\":[]}") == nil, "a newer Windows settings version still translates what it knows")
    expect(!WindowsShowTranslator.looksLikeWindowsPreferences(showFixture("files/mac-town-hall.cvpshow")), "a .cvpshow is not mistaken for Windows settings")
    if case .success(let show) = WindowsShowTranslator.translate(preferences: Data("{\"Version\":18,\"CustomScenes\":[]}".utf8), roster: Data("garbage".utf8)) {
        expect(show.inputs.isEmpty, "an unreadable roster gives no inputs, not a failure")
    } else { expect(false, "a bad roster does not fail the translation") }
}
```

- [ ] **Step 2: Build; it fails** on `WindowsShowTranslator`.
- [ ] **Step 3: Implement** with `JSONSerialization` (PascalCase keys read by name; a missing key takes the C# default shown in `ProductionOutputPreferencesStore.cs`). If the result differs from `windows/expected.cvpshow`, the rules table above decides which of the two is wrong; fix that one.
- [ ] **Step 4: Build; run** `show-file/`. Expected: 0 failed.
- [ ] **Step 5: Commit** `feat(mac): import scenes, inputs and outputs from Windows settings files`.

---

### Task 12: Import planner

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/ShowImportPlanner.swift`
- Modify: `contracts/show-file/vectors.json` (the `plan` rows)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsShowFile.swift`

**Route:** implementer sonnet — a pure function with shared vectors; reviewer opus — its allowed choices are what keep an import off Program.

**Interfaces:**
- Consumes: `ShowFile`, `ShowFileWords` (Task 9).
- Produces:

```swift
struct ShowImportContext: Equatable {
    var scenes: [PersistedScene] = []
    var programSceneId = "", previewSceneId = ""
    var busSlotIds: Set<Int> = []              // slots the Program or Preview scene can show
    var assignedSlotIds: Set<Int> = []
    var captureDeviceNames: [String] = []      // connected devices, one entry per device
    var mediaAssetIds: Set<String> = []
    var outputsLive = false
    var canvas: ShowFile.Canvas?
}
enum ShowImportAction: String, Equatable { case add, replace, skip, keep }
struct ShowImportRow: Equatable, Identifiable {
    var id: String                             // "scene:<file scene id>", "input:<slot>", "outputs"
    var section: String                        // "scenes" | "inputs" | "outputs"
    var title: String; var status: String; var note: String
    var choices: [ShowImportAction]; var action: ShowImportAction
    var matchedSceneId: String?                // the existing scene a Replace targets
    var deviceName: String?                    // the connected device a capture input will use
}
struct ShowImportPlan: Equatable { var header: String; var rows: [ShowImportRow]; var notCarried: [String]; var missingMedia: [String]; var footer: String }
enum ShowImportPlanner {
    static func plan(_ file: ShowFile, context: ShowImportContext, locale: Locale = .current, timeZone: TimeZone = .current) -> ShowImportPlan
    static func sameContent(_ a: ShowFile.Scene, _ b: PersistedScene) -> Bool
}
```

Rules:
- Header: `Import Show — "<name>" · exported <d MMM yyyy HH:mm> · <Windows|Mac> <appVersion>`.
- Scene rows, in file order. Match an existing scene by name, case-insensitive. No match → status `New`, choices `[add, skip]`, default `add`. Match with `sameContent` → `Same content`, `[skip]`. Match otherwise → `Same name`, `[replace, add, skip]`, default `replace`; when the matched scene is `programSceneId` the note is `scene.onProgram`.
- Input rows for each file input whose kind is `capture` or `media`. A slot in `busSlotIds` → choices `[keep]`, note `input.onAir`. `capture` with exactly one connected device of that name (case-insensitive) → status `input.matched`, `deviceName` set, `[replace, keep]`, default `replace`. `capture` with none or more than one → status `input.missing`, `deviceName` nil, `[replace, keep]`, default `replace` (the slot arrives empty and named). `media` whose asset is in the bin → `[replace, keep]`, default `replace`; not in the bin → `[keep]` and the asset name joins `missingMedia`. Zoom inputs get no row.
- One outputs row when `outputs.stream` is present: title `outputs.title` with the number of enabled destinations; `[replace, keep]`, default `replace`; when `outputsLive`, `[keep]` with note `outputs.live`.
- `notCarried`: the file's entries as `<item> · <sentence>` de-duplicated by sentence with a count when more than one (`2 text items` form: `<n> × <sentence>`), plus `notCarried.canvas` when the file's canvas differs from `context.canvas`.
- `missingMedia` also lists every scene layer or background asset not in `mediaAssetIds`. Footer: `footer`.

- [ ] **Step 1: Add the plan vectors** to `contracts/show-file/vectors.json`: rows `plan-new-scenes`, `plan-same-name`, `plan-same-content`, `plan-scene-on-program`, `plan-input-on-air`, `plan-device-matched`, `plan-device-missing`, `plan-device-ambiguous`, `plan-media-missing`, `plan-outputs-live`, `plan-canvas-differs`. Each has `input.file` (`files/mac-town-hall.cvpshow`), `input.context` (the `ShowImportContext` fields as JSON; `scenes` in the `PersistedScene` coding), and `expected.rows` (`id`, `status`, `choices`, `action`, `note` as a `words.json` key or `""`), `expected.notCarriedKeys`, `expected.missingMedia`.

- [ ] **Step 2: Write the failing tests** `show-file/plan-vectors`, `show-file/plan-never-guesses-between-same-named-devices`, `show-file/plan-header`:

```swift
static func testShowImportPlanVectors() {
    var checked = 0
    for row in showVectors("plan") {
        let id = row["id"] as? String ?? "?"
        guard let input = row["input"] as? JSONObject, let expected = row["expected"] as? JSONObject,
              case .success(let show) = ShowFileCodec.read(showFixture(input["file"] as? String ?? "")),
              let contextData = try? JSONSerialization.data(withJSONObject: input["context"] ?? [:]),
              let context = try? JSONDecoder().decode(ShowImportContextWire.self, from: contextData)
        else { expect(false, "plan vector \(id) malformed"); continue }
        let plan = ShowImportPlanner.plan(show, context: context.value)
        let want = expected["rows"] as? [JSONObject] ?? []
        expectEqual(plan.rows.map(\.id), want.map { $0["id"] as? String ?? "" }, "plan \(id): rows")
        for (got, exp) in zip(plan.rows, want) {
            expectEqual(got.choices.map(\.rawValue), exp["choices"] as? [String] ?? [], "plan \(id) \(got.id): choices")
            expectEqual(got.action.rawValue, exp["action"] as? String ?? "", "plan \(id) \(got.id): default")
            let note = exp["note"] as? String ?? ""
            expectEqual(got.note, note.isEmpty ? "" : ShowFileWords.text(note), "plan \(id) \(got.id): note")
        }
        expectEqual(plan.missingMedia, expected["missingMedia"] as? [String] ?? [], "plan \(id): missing media")
        checked += 1
    }
    expectEqual(checked, 11, "every plan vector replayed")
}

static func testPlanNeverGuessesBetweenSameNamedDevices() {       // Review Focus 5
    guard case .success(let show) = ShowFileCodec.read(showFixture("files/mac-town-hall.cvpshow")) else { return }
    var context = ShowImportContext(); context.captureDeviceNames = ["Sony FX3", "sony fx3", "FaceTime HD Camera"]
    let plan = ShowImportPlanner.plan(show, context: context)
    let fx3 = plan.rows.first { $0.id == "input:1" }
    expect(fx3?.deviceName == nil, "two devices with the same name: no device is chosen")
    expectEqual(fx3?.status, "\"Sony FX3\" not on this Mac", "the operator is asked to choose")
    expectEqual(plan.rows.first { $0.id == "input:2" }?.deviceName, "FaceTime HD Camera", "a single match is used")
    expect(!plan.rows.contains { $0.id == "input:3" }, "a Zoom input has no row")
    expect(plan.notCarried.contains { $0.contains("Zoom guests") }, "and is named under Not carried")
}

static func testShowImportPlanHeader() {
    guard case .success(let show) = ShowFileCodec.read(showFixture("files/mac-town-hall.cvpshow")) else { return }
    let plan = ShowImportPlanner.plan(show, context: ShowImportContext(), locale: Locale(identifier: "en_GB"), timeZone: TimeZone(identifier: "UTC")!)
    expectEqual(plan.header, "Import Show — \"Town Hall\" · exported 2 Dec 2026 18:30 · Mac 1.1.0", "header")
    expectEqual(plan.footer, "A backup of the current show is saved first. Program does not change.", "footer")
}
```

`ShowImportContextWire` is a test-only `Decodable` wrapper declared in the test file that decodes the vector's context JSON into a `ShowImportContext` (`value`).

- [ ] **Step 3: Build; it fails** on `ShowImportPlanner`.
- [ ] **Step 4: Implement** the planner. `sameContent` compares name (case-insensitive), layout, background asset, layers (source, slot, asset, geometry to 4 decimal places, fit, opacity) and `tiles`.
- [ ] **Step 5: Build; run** `show-file/` and `node --test contracts/show-file/show-file.test.mjs`. Expected: 0 failed; 5 pass.
- [ ] **Step 6: Commit** `feat(mac): plan a show import for review`.

---

### Task 13: Apply the import without touching Program

**Files:**
- Modify: `mac-shell/Sources/CoreVideoProShell/ShowImportApply.swift`
- Modify: `mac-shell/Sources/CoreVideoProShell/AppModel.swift:1024-1035` (`currentPrefs` writes a staged replacement in place of its scene), `:4143-4215` (`take()` success path)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsShowFile.swift`

**Route:** implementer opus — it edits the Take path and the state Program is built from; reviewer opus, adversarial — the one place this feature could change what is on air.

**Interfaces:**
- Consumes: `ShowImportPlanner`, `ShowImportPlan`, `ShowImportContext` (Task 12), `BackupSets.create(.beforeImport, …)` (Task 6), `ShowFileWords` (Task 9), `AppModel.buildRoutes(for:isProgram:)` (`M/AppModel.swift:3651`), `isTilesScene`, `syncScenes()`, `persistPrefsNow()`, `streamDestinationsLocked` (`:715`), `ndiOutput` (`:2835`), `captureDevices`, `ShowInputWriteScope.run`.
- Produces:

```swift
extension AppModel {
    var stagedSceneReplacements: [String: SceneDef] { get }     // stored on AppModel, keyed by scene id
    func showImportContext() -> ShowImportContext
    func applyShowImport(_ file: ShowFile, plan: ShowImportPlan) -> String?    // nil = imported; text = refused, nothing written
    func applyStagedSceneReplacements()                          // called only from take()'s success path
}
```

`busSlotIds`: for each of the Program and Preview scenes, the `slotId`s of its layers; when that scene has no layers, is a Tiles scene, or is a solo scene, every assigned in-show slot. `outputsLive`: `QuitGuardPolicy.shouldAsk(quitOutputs) || streamDestinationsLocked || ndiOutput.enabled`.

- [ ] **Step 1: Write the failing tests** `show-file/import-never-touches-program`, `show-file/scene-on-program-waits-for-the-take`, `show-file/failed-take-keeps-the-replacement-staged`, `show-file/import-backs-up-first`, `show-file/import-refuses-a-stale-plan`, `show-file/mac-to-mac-round-trip`:

```swift
static func showBusRoutes(_ model: AppModel) -> NSArray {
    [model.buildRoutes(for: model.programSceneId, isProgram: true), model.buildRoutes(for: model.previewSceneId)] as NSArray
}
static func showImport(_ model: AppModel, _ show: ShowFile, _ edit: (inout ShowImportPlan) -> Void = { _ in }) -> String? {
    var plan = ShowImportPlanner.plan(show, context: model.showImportContext()); edit(&plan)
    return model.applyShowImport(show, plan: plan)
}

static func testImportNeverTouchesProgram() {
    let model = showSampleModel(); model.programSceneId = "wide"; model.previewSceneId = "panel"
    var sent: [JSONObject] = []; model.coreCommandCaptureForTesting = { sent.append($0) }
    let before = showBusRoutes(model)
    var show = ShowFileExport.build(prefs: model.currentPrefs(), slots: model.slots, media: [], name: "n", appVersion: "1", now: Date())
    show.scenes[0].layers[0].slot = 5; show.scenes[1].layers[0].opacity = 0.2          // both bus scenes differ in the file
    show.scenes.append(ShowFile.Scene(id: "new", name: "Brand new", layout: "single"))
    show.inputs = [ShowFile.Input(slot: 1, kind: "capture", name: "Other camera", inShow: true)]
    expect(showImport(model, show) == nil, "the import is accepted")
    expectEqual(model.programSceneId, "wide", "Program scene id unchanged"); expectEqual(model.previewSceneId, "panel", "Preview scene id unchanged")
    expect(showBusRoutes(model).isEqual(before), "the routes built for Program and Preview are identical")
    expect(model.railScenes.contains { $0.name == "Brand new" }, "the new scene is in the list")
    expectEqual(model.slots[0].name, "Sony FX3", "a slot Program shows is not changed")
    expect(!sent.contains { String(describing: $0).contains("take") }, "no Take was sent")
}

static func testSceneOnProgramWaitsForTheTake() {
    let model = showSampleModel(); model.programSceneId = "wide"; model.previewSceneId = "panel"
    var show = ShowFileExport.build(prefs: model.currentPrefs(), slots: model.slots, media: [], name: "n", appVersion: "1", now: Date())
    show.scenes[0].layers[0].slot = 5
    _ = showImport(model, show)
    expectEqual(model.scenes.first { $0.id == "wide" }?.layers.first?.slotId, 1, "the live scene on Program is the old one")
    expectEqual(model.stagedSceneReplacements["wide"]?.layers.first?.slotId, 5, "the replacement is staged")
    expectEqual(model.currentPrefs().scenes.first { $0.id == "wide" }?.layers.first?.slotId, 5, "and it is what is written to disk")
    model.programSceneId = "panel"; model.previewSceneId = "wide"       // what a successful Take leaves
    model.applyStagedSceneReplacements()
    expectEqual(model.scenes.first { $0.id == "wide" }?.layers.first?.slotId, 5, "after the Take the replacement is live")
    expect(model.stagedSceneReplacements.isEmpty, "nothing left staged")
}

static func testFailedTakeKeepsTheReplacementStaged() {           // Review Focus 3
    let model = showSampleModel(); model.programSceneId = "wide"; model.previewSceneId = "panel"
    var show = ShowFileExport.build(prefs: model.currentPrefs(), slots: model.slots, media: [], name: "n", appVersion: "1", now: Date())
    show.scenes[0].layers[0].slot = 5
    _ = showImport(model, show)
    let before = showBusRoutes(model)
    let done = DispatchSemaphore(value: 0); var result: TakeResult?
    Task { @MainActor in result = await model.take(); done.signal() }   // no core in the harness: the Take fails and rolls back
    while done.wait(timeout: .now()) == .timedOut { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
    if case .failed = result {} else { expect(false, "the Take fails without a core") }
    expectEqual(model.programSceneId, "wide", "the rollback put the old scene back on Program")
    expect(showBusRoutes(model).isEqual(before), "and Program is still built from the old scene")
    expectEqual(model.stagedSceneReplacements["wide"]?.layers.first?.slotId, 5, "the replacement is still staged")
}

static func testImportBacksUpFirst() {
    let model = showSampleModel()
    var show = ShowFileExport.build(prefs: model.currentPrefs(), slots: model.slots, media: [], name: "n", appVersion: "1", now: Date())
    show.scenes.append(ShowFile.Scene(id: "new", name: "Brand new", layout: "single"))
    model.persistPrefsNow()
    let onDisk = fsText(ShellPrefs.path)
    expect(showImport(model, show) == nil, "imported")
    let set = BackupSets.list(tracked: ShowFilePaths.tracked).first { $0.kind == .beforeImport }
    expectEqual(set.flatMap { fsText($0.files[0].backup) }, onDisk, "the before-import copy is the file as it was")
    // A backup that cannot be made means nothing is imported.
    let scenesBefore = model.currentPrefs().scenes
    show.scenes.append(ShowFile.Scene(id: "new2", name: "Another", layout: "single"))
    try? FileManager.default.setAttributes([.posixPermissions: 0o555], ofItemAtPath: ShowFilePaths.supportDirectory)
    defer { try? FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: ShowFilePaths.supportDirectory) }
    if getuid() != 0 {
        expectEqual(showImport(model, show), ShowFileWords.text("refusal.backup"), "refused with the backup sentence")
        expectEqual(model.currentPrefs().scenes, scenesBefore, "and nothing changed")
    }
}

static func testImportRefusesAStalePlan() {
    let model = showSampleModel(); model.programSceneId = "panel"; model.previewSceneId = "panel"   // neither bus shows slot 1
    var show = ShowFileExport.build(prefs: model.currentPrefs(), slots: model.slots, media: [], name: "n", appVersion: "1", now: Date())
    show.inputs = [ShowFile.Input(slot: 1, kind: "capture", name: "Other camera", inShow: true)]
    let plan = ShowImportPlanner.plan(show, context: model.showImportContext())      // slot 1 is free to replace now
    model.programSceneId = "wide"                                                    // the operator took a scene that shows slot 1
    expectEqual(model.applyShowImport(show, plan: plan), ShowFileWords.text("refusal.changed"), "a plan made before the Take is refused")
    expectEqual(model.slots[0].name, "Sony FX3", "nothing was written")
}

static func testMacToMacRoundTrip() {
    let source = showSampleModel()
    let show = ShowFileExport.build(prefs: source.currentPrefs(), slots: source.slots, media: [], name: "n", appVersion: "1", now: Date())
    guard let data = try? ShowFileCodec.write(show), case .success(let read) = ShowFileCodec.read(data) else { expect(false, "file round trip"); return }
    let target = AppModel(); target.applyRestoredPrefs(ShellPrefs())
    target.captureDevices = [CaptureDeviceRow(id: "other-machine-id", name: "Sony FX3", kind: "uvc", vendor: "", connectionState: "connected")]
    expect(showImport(target, read) == nil, "imported on the second Mac")
    func look(_ scenes: [PersistedScene]) -> [PersistedScene] { scenes.map { var s = $0; s.id = ""; s.tiles?.boundMeetingId = nil; s.tiles?.excludedSourceIds = []; return s } }
    let imported = target.currentPrefs().scenes.filter { ["Wide two-shot", "Panel", "Audience wall"].contains($0.name) }
    expectEqual(look(imported), look(source.currentPrefs().scenes), "every carried scene field is identical")
    expectEqual(target.slots[0].kind, "capture", "the capture input arrived"); expectEqual(target.slots[0].sourceId, "other-machine-id", "bound to this Mac's device of the same name")
    expectEqual(target.slots[2].kind, "unassigned", "the Zoom guest is not carried")
    expectEqual(target.streamDestinations.srtHost, "srt.example.com", "outputs arrived"); expectEqual(target.streamDestinations.srtStreamId, "", "without the stream id")
}
```

If `CaptureDeviceRow`'s memberwise initialiser differs from the call above (`M/AppModel.swift:130-140`), use its real labels; the values stay.

- [ ] **Step 2: Build; it fails** on `showImportContext`.
- [ ] **Step 3: Implement `showImportContext()` and `applyShowImport`.** Order: (1) plan again from the current context; if any row's `choices` no longer contain the action chosen in the passed plan, return `refusal.changed`; (2) `persistPrefsNow()`, then `BackupSets.create(.beforeImport, files: [ShellPrefs.path])`; on a throw return `refusal.backup`; (3) scenes: `add` appends a `SceneDef` (a new UUID id when the file's id already exists; a name that clashes gets ` 2`, ` 3`, …); `replace` keeps the matched scene's id and, when that id is `programSceneId` or `previewSceneId`, stores the new definition in `stagedSceneReplacements` instead of `scenes`; (4) inputs with action `replace`, inside `ShowInputWriteScope.run("show-import")`: `capture` with a `deviceName` binds the connected device of that name (the path the Sources menu uses); `capture` without one leaves the slot `unassigned` with the imported `name`; `media` binds the asset; (5) outputs with action `replace`: `streamDestinations` (keeping this Mac's `srtStreamId`), bitrate, encoder, record format and prefix, NDI names; never the canvas, never `ndiOutput.enabled`; (6) `syncScenes()`, `persistPrefsNow()`, and `ShellLog.write("show-import: scenes added=… replaced=… staged=… inputs=… outputs=…")`.
- [ ] **Step 4: Stage on disk, apply on Take.** `currentPrefs()` writes `stagedSceneReplacements[id]` in place of the live scene with that id. In `take()`, call `applyStagedSceneReplacements()` only on the path that returns success after the core accepted the Take (after the point where `rollback` can no longer run); it moves every staged scene whose id is no longer `programSceneId` into `scenes` and calls `syncScenes()`. Do not add it to a `programSceneId` observer.
- [ ] **Step 5: Build; run** `show-file/`, `take/`, `scenes/`. Expected: 0 failed.
- [ ] **Step 6: Commit** `feat(mac): import a show with a backup first and Program untouched`.

---

### Task 14: Review window, File menu, open and drop, document type

**Files:**
- Create: `mac-shell/Sources/CoreVideoProShell/ShowImportWindow.swift`
- Modify: `mac-shell/Sources/CoreVideoProShell/ShowImportApply.swift` (`openShowFile`, panels)
- Modify: `mac-shell/Sources/CoreVideoProShell/ShellApp.swift:98-116` (`onOpenURL`, `.commands`), `:216-221` (`PopoutWindow.showImport`), a new `Window` scene, and `RootView` (`.onDrop`)
- Modify: `mac-shell/Sources/CoreVideoProShell/ShowFilesCard.swift` (the two buttons)
- Modify: `scripts/make-macos-shell-bundle.sh:109-136` (Info.plist)
- Test: `mac-shell/Sources/CoreVideoProShell/ShellTestsShowFile.swift`

**Route:** implementer sonnet — views and wiring over tested model code; reviewer sonnet — no new on-air or stored state (the URL branch gets a careful read: it shares `onOpenURL` with OAuth).

**Interfaces:**
- Consumes: `ShowFileCodec.read`, `WindowsShowTranslator` (Tasks 9, 11), `ShowImportPlanner` (12), `applyShowImport`, `showImportContext` (13), `exportShow` (10).
- Produces:

```swift
final class ShowImportModel: ObservableObject {
    @Published private(set) var file: ShowFile?
    @Published private(set) var plan: ShowImportPlan?
    @Published private(set) var error = ""             // a refusal sentence; shown in the window
    @Published private(set) var finished = false
    func load(_ url: URL, context: ShowImportContext)
    func setAction(_ action: ShowImportAction, rowId: String)     // ignored when the row does not offer it
    func chooseDevice(_ name: String?, rowId: String)
    func refresh(context: ShowImportContext)                      // re-plans, keeping choices that are still allowed
}
extension AppModel {
    @Published var showImport: ShowImportModel?        // stored on AppModel
    @Published var showImportRequests: Int             // bumped to ask a view to open the window
    func openShowFile(_ url: URL)
    func importReviewedShow() -> Bool
    func chooseShowToImport()                          // NSOpenPanel: .cvpshow and .json
    func chooseShowExportDestination()                 // NSSavePanel in ~/Documents, "<name>.cvpshow", then Reveal in Finder
}
enum PopoutWindow { static let showImport = "popout-show-import" }
```

`load`: a file whose name ends `.cvpshow` goes to `ShowFileCodec.read`; any other file goes to `WindowsShowTranslator` when `looksLikeWindowsPreferences` is true, with `show-input-roster.json` from the same folder when it exists; anything else is `refusal.notAShow`.

- [ ] **Step 1: Write the failing tests** `show-file/open-mac-and-windows-files`, `show-file/open-error-writes-nothing`, `show-file/review-choices`, `show-file/oauth-url-is-not-a-file`:

```swift
static func showFixtureURL(_ relative: String) -> URL { repoRoot.appendingPathComponent("contracts/show-file/" + relative) }

static func testOpenMacAndWindowsFiles() {
    let model = showSampleModel()
    model.openShowFile(showFixtureURL("files/mac-town-hall.cvpshow"))
    expectEqual(model.showImport?.plan?.rows.filter { $0.section == "scenes" }.count, 3, "a .cvpshow opens to a plan")
    expectEqual(model.showImportRequests, 1, "and asks for the window")
    model.openShowFile(showFixtureURL("windows/production-output-preferences.json"))
    expect(model.showImport?.plan?.header.contains("Windows") == true, "Windows settings open through the translator")
    expect(model.showImport?.plan?.rows.contains { $0.section == "inputs" } == true, "with the roster found beside them")
}

static func testOpenErrorWritesNothing() {
    let model = showSampleModel(); model.persistPrefsNow()
    let before = fsText(ShellPrefs.path)
    for (file, key) in [("files/newer-format.cvpshow", "refusal.newer"), ("files/duplicate-key.cvpshow", "refusal.damaged"),
                        ("files/not-a-show.cvpshow", "refusal.notAShow"), ("files/zip-container.cvpshow", "refusal.container")] {
        model.openShowFile(showFixtureURL(file))
        expectEqual(model.showImport?.error, ShowFileWords.text(key), "\(file): the sentence is shown in the window")
        expect(model.showImport?.plan == nil, "\(file): there is nothing to import")
        expect(!model.importReviewedShow(), "\(file): Import does nothing")
    }
    expectEqual(fsText(ShellPrefs.path), before, "nothing was written")
    expect(!BackupSets.list(tracked: ShowFilePaths.tracked).contains { $0.kind == .beforeImport }, "not even a backup")
}

static func testReviewChoices() {
    let model = showSampleModel(); model.programSceneId = "wide"
    model.openShowFile(showFixtureURL("files/mac-town-hall.cvpshow"))
    guard let review = model.showImport, let row = review.plan?.rows.first(where: { $0.section == "inputs" && $0.choices == [.keep] }) else {
        expect(false, "an input on Program is offered Keep only"); return
    }
    review.setAction(.replace, rowId: row.id)
    expectEqual(review.plan?.rows.first { $0.id == row.id }?.action, .keep, "a choice the row does not offer is ignored")
    review.setAction(.skip, rowId: "scene:panel-does-not-exist")
    expect(review.error.isEmpty, "an unknown row is ignored quietly")
}

static func testOAuthUrlIsNotAFile() {
    expect(!AppModel.isShowFileURL(URL(string: "corevideopro://oauth/callback?code=abc")!), "an OAuth callback is not a show file")
    expect(AppModel.isShowFileURL(URL(fileURLWithPath: "/tmp/Town Hall.cvpshow")), "a file URL is")
}
```

- [ ] **Step 2: Build; it fails** on `openShowFile`.
- [ ] **Step 3: Implement `ShowImportModel`, `openShowFile`, `importReviewedShow`, `static func isShowFileURL(_:) -> Bool` (`url.isFileURL`), and the two panels.** `importReviewedShow` calls `applyShowImport`; a returned sentence becomes the window's `error` and the plan is refreshed.
- [ ] **Step 4: Implement the window** per the spec's C12a.3 layout: header line; `Scenes (<n>)`, `Inputs (<n> slots)`, `Outputs` sections with one row each (title, status, a menu of the row's `choices`; a `Choose device` menu of connected devices on a capture row with no `deviceName`); `Not carried` and, when not empty, `Missing media` lines; the footer sentence; `Cancel` and `Import`. Errors appear above the buttons. Register `Window("Import Show", id: PopoutWindow.showImport)` with `.environmentObject(model)`, `.modifier(MainWindowOpenerRegistration())`, `.studioChrome()`, minimum 640×480. It is an ordinary window: no sheet, no `runModal`. A small view modifier on `RootView` opens it with `openWindow(id:)` when `showImportRequests` changes, and re-plans (`refresh`) when `programSceneId`, `previewSceneId` or `slots` change.
- [ ] **Step 5: Wire the entry points.** `.commands`: keep New Window removed and put `Button("Export Show…") { model.chooseShowExportDestination() }` and `Button("Import Show…") { model.chooseShowToImport() }` in `CommandGroup(replacing: .newItem)`. `onOpenURL`: `AppModel.isShowFileURL(url) ? model.openShowFile(url) : model.handleOAuthCallback(url)`. `RootView`: `.onDrop(of: [.fileURL], isTargeted: nil)` that calls `openShowFile` for the first `.cvpshow` or `.json` URL and returns false for anything else. Add `Export Show…` and `Import Show…` to `ShowFilesCard`.
- [ ] **Step 6: Declare the document type** in the Info.plist heredoc of `scripts/make-macos-shell-bundle.sh`: `CFBundleDocumentTypes` with one entry (`CFBundleTypeName` `CoreVideo Pro Show`, `CFBundleTypeRole` `Editor`, `LSHandlerRank` `Owner`, `LSItemContentTypes` `us.iamfatness.corevideopro.show`) and `UTExportedTypeDeclarations` with one entry (`UTTypeIdentifier` `us.iamfatness.corevideopro.show`, `UTTypeDescription` `CoreVideo Pro Show`, `UTTypeConformsTo` `public.json` and `public.data`, `UTTypeTagSpecification` → `public.filename-extension` → `cvpshow`).
- [ ] **Step 7: Verify.** Build; run `show-file/`, the full suite and the self-check: 0 failed. Then `bash -n scripts/make-macos-shell-bundle.sh` exits 0 and `grep -c "us.iamfatness.corevideopro.show" scripts/make-macos-shell-bundle.sh` prints `2`. Then `npm run test:scripts` on a machine with Node: all pass.
- [ ] **Step 8: Commit** `feat(mac): Import Show review window, File menu items and the .cvpshow document type`.

---

## Checks that need a person or hardware (not tasks)

- Build the app bundle, double-click a `.cvpshow` in Finder and drop one on the window: the review window opens and the console stays usable (Take, transport, multiview) while it is open.
- With a scene on Program in a real session, import a file that replaces that scene and a slot it shows: record Program around the import and confirm the picture does not change until the next Take (the spec's frame-hash check; the harness proves only that the routes are identical).
- Install the previous Mac build over this one after a pre-upgrade copy exists, then use Restore from this build's card and confirm the older build reads the restored files.
- Move one real show from a Windows 1.2 PC by copying `production-output-preferences.json` and `show-input-roster.json` and importing them.

## Windows follow-up (separate work, not part of this plan)

Owner decision 1: both apps share `.cvpshow`; Windows gains it later. Nothing below is built here.

1. `ShowFile` model, reader and writer in `CoreVideoPro.MediaCore`, passing the `read` rows of `contracts/show-file/vectors.json` and reading `files/mac-town-hall.cvpshow`.
2. Export from Windows state: `CustomScenes`, catalog scenes (which the Mac's interim translator cannot see), the roster with device **names** (the roster file stores only ids), outputs; never the three `SecretFieldNames`, the recording folder, participant ids or the bound meeting id.
3. The import planner in C#, passing the `plan` rows, with `{computer}` = `this PC`; sentences from `contracts/show-file/words.json`.
4. Import on Windows: backup first, Program untouched, a scene on Program applied at the next Take; a review surface (Windows may use its dialog).
5. Replace the hand-written `contracts/show-file/windows/production-output-preferences.json` and `show-input-roster.json` with files written by the real `ProductionOutputPreferencesSerializer` and `ShowInputRosterSerializer` (including real DPAPI-protected secret fields), regenerate `windows/expected.cvpshow`, and add a WinUI test that the serializers still produce those key names.
6. A Windows-written `.cvpshow` fixture added to `contracts/show-file/files/` with a Mac `read` and `plan` vector for it.
7. Keep a route's Mac-only `carried` text when Windows re-exports a show it imported, and the reverse.
8. The zip container (media and the embedded `.cvpgraphics`) on both platforms, with C12b.
9. Decide whether Windows also keeps the damaged settings file aside and offers a rollback card; today it does neither.

## Open items for the owner

1. **Media in the file.** The decision says media is optional and off by default. Off is what this plan ships; the opt-in needs the zip code the spec places in C12b. Confirm that the "Include media files" checkbox arrives with C12b, or say that a store-only zip writer should be pulled into C12a.
2. **New sentences** in Tasks 4, 5, 7 and 8 (grades notices, the blocked-copy notice, the restore refusal, the show-file refusals) were written for this plan.
3. **Retention.** The spec says older sets are "removed only from the Show files card"; the decision says "keep last 3 … last 10". This plan never deletes on its own and offers one `Remove older backups` button. Before-restore sets keep 3 (not stated anywhere).
4. **Canvas size and frame rate** are recorded in the file and never applied by an import, because applying them changes Program.

## Self-review

- **Spec coverage.** C12a.1: Tasks 1–4 (last-good `.bak`, load order, damaged file kept, both files, the amber line, launch log and support bundle). C12a.2: Tasks 5–7 (copy before any save or migration, per-version tag, failed copy blocks and retries, card, restore with confirmation, before-restore set, refusal while live, relaunch). C12a.3: Tasks 8–14 (contract, export with Reveal in Finder, import from menu, Finder and drop, non-modal review, backup first, Program and Preview unchanged, on-Program scene at the next Take, devices by name, never-carried list, kept record, errors in the window with nothing written). Section 6 packaging: Task 14. Section 7 verification: recovery matrix (Tasks 1–3), older file with a new field (Task 2), pre-upgrade rules and byte-identical restore (Tasks 5–6), Mac-to-Mac round trip (Task 13), Windows fixture with every loss named (Task 11); the Program frame hash and the two hardware checks are listed above.
- **Gaps left on purpose:** the media checkbox (open item 1); menu shortcuts (C18).
- **Types.** `SafeFileLoadStatus`, `ShellPrefsLoad`, `BackupSet`, `ShowFile`, `ShowFileRefusal`, `ShowImportContext`, `ShowImportRow`, `ShowImportPlan` are defined once (Tasks 1, 2, 6, 9, 12) and used under those names in later tasks.
