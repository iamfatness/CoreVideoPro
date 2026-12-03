// File-safety cases (docs/superpowers/plans/2026-12-03-mac-c12a-file-safety-show-file.md, Tasks 1-7).
// Every case works in temp directories (graphicsTempDir) or under the harness's isolated prefs path.

import Foundation

extension ShellTests {

    @MainActor
    static var fileSafetyCases: [(String, () -> Void)] {
        [
            ("file-safety/load-matrix", testSafeFileLoadMatrix),
            ("file-safety/save-keeps-last-good", testSafeFileSaveKeepsLastGood),
            ("file-safety/save-keeps-the-damaged-file", testSafeFileSaveKeepsTheDamagedFile),
            ("file-safety/save-never-rotates-a-damaged-primary", testSafeFileNeverRotatesADamagedPrimary),
            ("file-safety/suspended-save-writes-nothing", testSafeFileSuspendedSaveWritesNothing),
            ("file-safety/names", testSafeFileNames),
            ("file-safety/prefs-recovers-from-backup", testPrefsRecoverFromBackup),
            ("file-safety/prefs-damaged-loads-defaults-and-keeps-file", testPrefsDamagedLoadsDefaultsAndKeepsFile),
            ("file-safety/prefs-older-file-with-a-newer-field", testPrefsOlderFileWithANewerField),
            ("file-safety/grades-recover-from-backup", testGradesRecoverFromBackup),
            ("file-safety/grades-bad-entry-is-not-damage", testGradesBadEntryIsNotDamage),
            ("file-safety/notice-words-are-windows", testNoticeWordsAreWindows),
            ("file-safety/notice-reaches-the-model", testNoticeReachesTheModel),
            ("file-safety/pre-upgrade-copies-once", testPreUpgradeCopiesOnce),
            ("file-safety/pre-upgrade-failed-copy-blocks", testPreUpgradeFailedCopyBlocks),
            ("file-safety/pre-upgrade-version-rules", testPreUpgradeVersionRules),
            ("file-safety/show-file-paths-are-isolated", testShowFilePathsAreIsolated),
            ("file-safety/backup-sets-list", testBackupSetsList),
            ("file-safety/backup-sets-surplus", testBackupSetsSurplus),
            ("file-safety/restore-round-trip", testRestoreRoundTrip),
            ("file-safety/restore-suspends-writes", testRestoreSuspendsWrites),
            ("file-safety/backup-sets-prune-automatically", testBackupSetsPruneAutomatically),
            ("file-safety/restore-refused-while-live", testRestoreRefusedWhileLive),
            ("file-safety/restore-flow", testRestoreFlow),
        ] + fileSafetyReviewCases + fileSafetyReview2Cases + fileSafetyReview3Cases + fileSafetyReview4Cases + fileSafetyReview5Cases + fileSafetyReview6Cases
    }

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

    static func testSafeFileNames() {
        expectEqual(SafeJSONFile.stamp(Date(timeIntervalSince1970: 0)), "19700101000000", "stamp is UTC")
        expectEqual(SafeJSONFile.damagedPath(for: "/a/source-grades.json", at: Date(timeIntervalSince1970: 0)),
                    "/a/source-grades.damaged-19700101000000.json", "damaged name")
    }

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

    static func testNoticeWordsAreWindows() {
        expectEqual(ShowFileNotice.settings(.recovered), "Scenes and output settings were recovered from a backup. Recent changes may be missing. Review the studio settings before going live.", "recovered")
        expectEqual(ShowFileNotice.settings(.damaged), "Saved scenes and output settings are damaged, and no usable backup was found. Default settings were loaded. Review the studio settings before going live.", "damaged")
        expectEqual(ShowFileNotice.settings(.unreadable), "CoreVideo Pro could not access the saved scenes and output settings. Default settings were loaded. Check file access and review the studio settings before going live.", "unreadable")
        expectEqual(ShowFileNotice.settings(.loaded), "", "a normal launch is quiet")
        expectEqual(ShowFileNotice.settings(.missing), "", "a first launch is quiet")
        expectEqual(ShowFileNotice.logLine(file: "shell-preferences.json", status: .recovered, primaryFailure: .damaged), "prefs: shell-preferences.json status=recovered primary=damaged", "log line")
    }

    @MainActor static func testNoticeReachesTheModel() {
        let model = AppModel()
        model.noteStartupFileLoad(settings: ShellPrefsLoad(prefs: ShellPrefs(), status: .recovered, primaryFailure: .damaged), grades: .loaded)
        expectEqual(model.startupFileNotices, [ShowFileNotice.settings(.recovered)], "one line for the one file that failed")
        model.dismissStartupFileNotices()
        expect(model.startupFileNotices.isEmpty, "Dismiss clears it")
        model.noteStartupFileLoad(settings: ShellPrefsLoad(prefs: ShellPrefs(), status: .loaded, primaryFailure: nil), grades: .missing)
        expect(model.startupFileNotices.isEmpty, "a clean launch shows nothing")
    }

    static func fsUpgradeFiles() -> (dir: String, files: [String], state: String) {
        let dir = graphicsTempDir()
        let files = [dir + "/shell-preferences.json", dir + "/source-grades.json", dir + "/graphics/default.json"]
        for (i, f) in files.enumerated() { graphicsWrite(fsShowFile(i, "n\(i)"), f) }
        return (dir, files, dir + "/show-files-state.json")
    }

    /// Realistic contents for fsUpgradeFiles' three files (settings, grades, graphics), each
    /// passing its own usable check, tagged so a test can tell versions apart. (A bare
    /// `{"n":0}` in shell-preferences.json is not a settings file and is refused on restore.)
    static func fsShowFile(_ index: Int, _ tag: String) -> String {
        switch index {
        case 0: return "{\"joinMeetingId\":\"\(tag)\",\"version\":1}"
        case 1: return "{\"grades\":{},\"tag\":\"\(tag)\"}"
        default: return "{\"schemaVersion\":3,\"tag\":\"\(tag)\"}"
        }
    }

    /// The single backup of `file` whose name starts with `file.<prefix>`.
    static func fsCopy(_ file: String, _ prefix: String) -> String? {
        let dir = (file as NSString).deletingLastPathComponent, base = (file as NSString).lastPathComponent
        let names = ((try? FileManager.default.contentsOfDirectory(atPath: dir)) ?? []).filter { $0.hasPrefix(base + "." + prefix) && $0.hasSuffix(".bak") }
        return names.count == 1 ? fsText(dir + "/" + names[0]) : nil
    }

    static func testPreUpgradeCopiesOnce() {
        let f = fsUpgradeFiles(); let t0 = Date(timeIntervalSince1970: 0)
        expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: t0), .copied(version: "1.1.0", files: 3), "first launch of 1.1.0")
        for (i, file) in f.files.enumerated() {
            expectEqual(fsCopy(file, "pre-1.1.0-19700101000000."), fsShowFile(i, "n\(i)"), "copy beside file \(i)")
        }
        graphicsWrite("{\"changed\":true}", f.files[0])
        expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: t0.addingTimeInterval(60)), .notNeeded, "second launch copies nothing")
        expectEqual(fsCopy(f.files[0], "pre-1.1.0-19700101000000."), fsShowFile(0, "n0"), "the earlier copy is never replaced")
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
        expect(fsText(f.state)?.contains("lastRunVersion") != true, "the version is not recorded, so the next launch retries")
        expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 60)), .copied(version: "1.1.0", files: 2), "the retry copies only what is missing")
        expectEqual(fsCopy(f.files[0], "pre-1.1.0-19700101000100."), nil, "the file copied on the first try is not copied again")
    }

    static func testPreUpgradeVersionRules() {
        expect(PreUpgradeBackup.isNewer("1.10.0", than: "1.9.9"), "numeric, not text, compare")
        expect(!PreUpgradeBackup.isNewer("1.1.0", than: "1.1.0"), "same version")
        let f = fsUpgradeFiles()
        expectEqual(PreUpgradeBackup.run(runningVersion: nil, files: f.files, statePath: f.state), .skippedNoVersion, "a build with no version")
        expectEqual(PreUpgradeBackup.run(runningVersion: "dev", files: f.files, statePath: f.state), .skippedNoVersion, "not X.Y.Z")
        expect(fsText(f.state) == nil, "nothing recorded for a dev build")
        _ = PreUpgradeBackup.run(runningVersion: "1.2.0", files: f.files, statePath: f.state)
        // Review round 1 (I2, I4): a downgrade and a re-upgrade each copy first (this case
        // used to pin "copies nothing", which left the work done in between uncopied).
        // Round 2 (M-4): only when something changed; an identical set is not stored twice.
        graphicsWrite(fsShowFile(0, "made in 1.2.0"), f.files[0])
        expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state), .copied(version: "1.1.0", files: 3), "a downgrade copies first")
        expect(fsText(f.state)?.contains("1.1.0") == true, "and records the version now running")
        graphicsWrite(fsShowFile(0, "made in 1.1.0"), f.files[0])
        expectEqual(PreUpgradeBackup.run(runningVersion: "1.2.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 120)), .copied(version: "1.2.0", files: 3), "returning to 1.2.0 copies again")
        let empty = graphicsTempDir()
        expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: [empty + "/shell-preferences.json"], statePath: empty + "/s.json"), .notNeeded, "a first install has nothing to copy")
        expect(fsText(empty + "/s.json")?.contains("1.1.0") == true, "and records the version")
    }

    static func testShowFilePathsAreIsolated() {
        expect(ShellHarness.isActive, "the harness is active")
        for path in ShowFilePaths.tracked + [ShowFilePaths.statePath] {
            expect(!path.hasPrefix(ShowFilePaths.realDirectory), "\(path) is not in the operator's folder")
        }
        expect(ShowFilePaths.isolationFailure(paths: ShowFilePaths.tracked + [ShowFilePaths.statePath],
                                              realDirectory: ShowFilePaths.realDirectory) == nil, "isolated")
        expect(ShowFilePaths.isolationFailure(paths: [ShowFilePaths.realDirectory + "/shell-preferences.json"],
                                              realDirectory: ShowFilePaths.realDirectory) != nil,
               "a real path is refused")
        expect(ShowFilePaths.isolationFailure(paths: [ShowFilePaths.realDirectory + "/graphics/default.json"],
                                              realDirectory: ShowFilePaths.realDirectory) != nil,
               "a real graphics document is refused")
        expectEqual(ShowFilePaths.supportDirectory, (ShellPrefs.path as NSString).deletingLastPathComponent,
                    "state and copies sit beside the (temp) prefs file")
    }

    static func testBackupSetsList() {
        let f = fsUpgradeFiles()
        _ = PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 0))
        _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 3600))
        _ = SafeJSONFile.save(Data("{\"n\":9}".utf8), path: f.files[0], isUsable: fsUsable)     // makes .bak
        let sets = BackupSets.list(tracked: f.files)
        expectEqual(sets.map(\.label), ["Last good save (.bak)", "Before import", "Before 1.1.0"], "newest first")
        expectEqual(sets.map { $0.files.count }, [1, 1, 3], "files per set")
        expect(sets[1].id.hasPrefix("before-import-19700101010000-n"), "id carries the timestamp and the sequence")
    }

    static func testBackupSetsSurplus() {
        let f = fsUpgradeFiles()
        for i in 0..<12 { _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: Double(i) * 60)) }
        for (i, v) in ["1.0.1", "1.0.2", "1.0.3", "1.0.4"].enumerated() {
            graphicsWrite(fsShowFile(0, "work under \(v)"), f.files[0])     // identical sets are not stored twice
            _ = PreUpgradeBackup.run(runningVersion: v, files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: Double(i) * 60))
        }
        let before = BackupSets.list(tracked: f.files)
        expectEqual(before.count, 16, "nothing is removed automatically")
        let surplus = BackupSets.surplus(before)
        expectEqual(surplus.map { $0.id.replacingOccurrences(of: "-n[0-9]+$", with: "", options: .regularExpression) }.sorted(), ["before-import-19700101000000", "before-import-19700101000100", "pre-1.0.1"], "beyond the last 10 imports and the last 3 upgrades")
        BackupSets.remove(surplus)
        expectEqual(BackupSets.list(tracked: f.files).count, 13, "removed only when asked")
    }

    static func testRestoreRoundTrip() {
        let f = fsUpgradeFiles()
        _ = PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 0))
        for (i, file) in f.files.enumerated() { graphicsWrite(fsShowFile(i, "after"), file) }
        defer { SafeJSONFile.writesSuspended = false }
        guard let set = BackupSets.list(tracked: f.files).first(where: { $0.kind == .preUpgrade }),
              let undo = try? BackupSets.restore(set, now: Date(timeIntervalSince1970: 7200))
        else { expect(false, "restore runs"); return }
        for (i, file) in f.files.enumerated() { expectEqual(fsText(file), fsShowFile(i, "n\(i)"), "file \(i) is byte-identical to its copy") }
        expectEqual(undo.kind, .beforeRestore, "the files that were replaced are kept as a set")
        expectEqual(undo.files.count, 3, "all three")
        SafeJSONFile.writesSuspended = false
        _ = try? BackupSets.restore(undo, now: Date(timeIntervalSince1970: 7260))
        for (i, file) in f.files.enumerated() { expectEqual(fsText(file), fsShowFile(i, "after"), "restoring the Before restore set undoes it") }
    }

    static func testRestoreSuspendsWrites() {                    // Review Focus 2
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 0))
        graphicsWrite(fsShowFile(0, "after"), f.files[0])
        defer { SafeJSONFile.writesSuspended = false }
        let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        _ = try? BackupSets.restore(set)
        expect(SafeJSONFile.writesSuspended, "writes stay suspended until the relaunch")
        var late = ShellPrefs(); late.joinMeetingId = "autosave"
        expect(!late.save(to: f.files[0]), "the pending autosave is refused")
        expectEqual(fsText(f.files[0]), fsShowFile(0, "n0"), "the restored file is still the restored file")
    }

    static func testBackupSetsPruneAutomatically() {     // owner decision: 3 pre-upgrade, 10 before-import
        let f = fsUpgradeFiles()
        for i in 0..<12 { _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: Double(i) * 60)) }
        for (i, v) in ["1.0.1", "1.0.2", "1.0.3", "1.0.4"].enumerated() {
            graphicsWrite(fsShowFile(0, "work under \(v)"), f.files[0])     // identical sets are not stored twice
            _ = PreUpgradeBackup.run(runningVersion: v, files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: Double(i) * 60))
        }
        graphicsWrite("damaged bytes", f.dir + "/shell-preferences.damaged-19700101000000.json")
        BackupSets.pruneAutomatically(tracked: f.files)
        let after = BackupSets.list(tracked: f.files)
        expectEqual(after.filter { $0.kind == .beforeImport }.count, 10, "the last 10 imports stay")
        expectEqual(after.filter { $0.kind == .preUpgrade }.map(\.label).sorted(), ["Before 1.0.2", "Before 1.0.3", "Before 1.0.4"], "the last 3 upgrades stay")
        expect(!after.contains { $0.id.hasPrefix("before-import-19700101000000-") }, "the oldest import went")
        expect(fsText(f.dir + "/shell-preferences.damaged-19700101000000.json") == "damaged bytes", "a damaged file is never pruned")
        expect(fsText(f.files[0]) != nil, "the live file is untouched")
    }

    @MainActor static func testRestoreRefusedWhileLive() {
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

    @MainActor static func testRestoreFlow() {
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 0))
        graphicsWrite(fsShowFile(0, "after"), f.files[0])
        let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        defer { SafeJSONFile.writesSuspended = false }
        let model = AppModel(); var relaunched = 0
        model.streamingDesired = true
        expect(!model.restoreShowFiles(set, relaunch: { relaunched += 1 }), "refused while streaming")
        expectEqual(fsText(f.files[0]), fsShowFile(0, "after"), "nothing was swapped")
        expectEqual(model.showFilesStatus, AppModel.restoreRefusal, "and the operator is told why")
        model.streamingDesired = false
        expect(model.restoreShowFiles(set, relaunch: { relaunched += 1 }), "restore runs when idle")
        expectEqual(fsText(f.files[0]), fsShowFile(0, "n0"), "the file is restored")
        expectEqual(relaunched, 1, "then the app relaunches, once")
    }
}
