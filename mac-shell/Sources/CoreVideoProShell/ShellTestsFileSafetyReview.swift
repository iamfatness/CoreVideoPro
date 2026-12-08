// File-safety review round 1 (adversarial review of Tasks 1-7). Each case was written
// first and seen failing. Temp directories only, or the harness's per-process prefs path.

import Foundation

extension ShellTests {

    @MainActor
    static var fileSafetyReviewCases: [(String, () -> Void)] {
        [
            ("file-safety/review/restore-uses-the-backup-that-was-picked", testRestoreUsesTheBackupThatWasPicked),
            ("file-safety/review/damaged-bak-is-kept-aside", testDamagedBakIsKeptAside),
            ("file-safety/review/symlinked-bak-is-never-followed", testSymlinkedBakIsNeverFollowed),
            ("file-safety/review/prefs-shape-is-validated", testPrefsShapeIsValidated),
            ("file-safety/review/prefs-wrong-file-survives-two-autosaves", testPrefsWrongFileSurvivesTwoAutosaves),
            ("file-safety/review/prefs-older-scene-shapes-still-load", testPrefsOlderSceneShapesStillLoad),
            ("file-safety/review/downgrade-copies-before-anything-is-rewritten", testDowngradeCopiesFirst),
            ("file-safety/review/re-upgrade-copies-the-new-work", testReUpgradeCopiesTheNewWork),
            ("file-safety/review/half-written-pre-upgrade-copy-is-not-accepted", testHalfWrittenPreUpgradeCopyIsNotAccepted),
            ("file-safety/review/restore-refuses-an-unusable-backup", testRestoreRefusesAnUnusableBackup),
            ("file-safety/review/prune-ignores-a-wrong-clock", testPruneIgnoresAWrongClock),
            ("file-safety/review/prune-keeps-this-sessions-before-restore-sets", testPruneKeepsThisSessionsBeforeRestoreSets),
            ("file-safety/review/failed-save-is-not-marked-saved", testFailedSaveIsNotMarkedSaved),
            ("file-safety/review/failed-save-asks-at-quit", testFailedSaveAsksAtQuit),
            ("file-safety/review/failed-grade-save-is-reported", testFailedGradeSaveIsReported),
            ("file-safety/review/relaunch-waits-for-the-old-process", testRelaunchWaitsForTheOldProcess),
            ("file-safety/review/restore-without-quit-is-not-silent", testRestoreWithoutQuitIsNotSilent),
            ("file-safety/review/damaged-files-are-listed", testDamagedFilesAreListed),
            ("file-safety/review/leftover-temp-files-are-cleaned", testLeftoverTempFilesAreCleaned),
            ("file-safety/review/restore-refused-while-ndi-or-vcam-is-on", testRestoreRefusedWhileNdiOrVcamIsOn),
        ]
    }

    /// Removes every file beside the harness prefs file that belongs to it
    /// (primary, .bak, backup sets, damaged copies), so a case starts clean.
    static func fsClearHarnessPrefs() {
        let dir = ShowFilePaths.supportDirectory
        let names = (try? FileManager.default.contentsOfDirectory(atPath: dir)) ?? []
        for name in names where name.hasPrefix("shell-preferences") {
            try? FileManager.default.removeItem(atPath: dir + "/" + name)
        }
    }

    // C1: the 5 s autosave (or the flush before the swap) rotates the current file into
    // .bak while the confirm dialog is open. The restore must bring back the bytes the
    // operator picked, and the work done meanwhile must land in "Before restore".
    @MainActor static func testRestoreUsesTheBackupThatWasPicked() {
        let path = ShellPrefs.path
        fsClearHarnessPrefs()
        defer { SafeJSONFile.writesSuspended = false; fsClearHarnessPrefs() }
        var a = ShellPrefs(); a.joinMeetingId = "A"
        var b = a; b.joinMeetingId = "B"
        _ = a.save(to: path); _ = b.save(to: path)                  // .bak = A, primary = B
        let model = AppModel()
        model.applyRestoredPrefs(b)
        guard let set = BackupSets.list(tracked: [path]).first(where: { $0.kind == .lastGood }),
              let staged = model.prepareShowFileRestore(set)
        else { expect(false, "the last good save is offered and can be picked"); return }
        model.joinMeetingId = "C"                                     // work continues behind the dialog
        model.persistPrefsNow()                                       // the autosave fires: B rotates into .bak
        expect(model.restoreShowFiles(staged, relaunch: {}), "restore runs")
        expectEqual(ShellPrefs.loadWithResult(path: path).prefs.joinMeetingId, "A",
                    "the bytes the operator picked come back, not whatever .bak held at swap time")
        let undo = BackupSets.list(tracked: [path]).first { $0.kind == .beforeRestore }
        let undoPrefs = undo.flatMap { FileManager.default.contents(atPath: $0.files[0].backup) }
            .flatMap { try? JSONDecoder().decode(ShellPrefs.self, from: $0) }
        expectEqual(undoPrefs?.joinMeetingId, "C", "the work done while the dialog was open is in Before restore")
    }

    static func fsDamagedNames(_ dir: String, stem: String) -> [String] {
        ((try? FileManager.default.contentsOfDirectory(atPath: dir)) ?? []).filter { $0.hasPrefix(stem + ".damaged-") }.sorted()
    }

    // I1: a damaged .bak was deleted by the next rotation. It is evidence; keep it aside.
    static func testDamagedBakIsKeptAside() {
        let dir = graphicsTempDir(); let path = dir + "/f.json"
        graphicsWrite("{\"v\":1}", path); graphicsWrite("{\"v\":", path + ".bak")
        expect(SafeJSONFile.save(Data("{\"v\":2}".utf8), path: path, isUsable: fsUsable), "save")
        expectEqual(fsText(path + ".bak"), "{\"v\":1}", "the good primary becomes the backup")
        let aside = fsDamagedNames(dir, stem: "f")
        expectEqual(aside.count, 1, "the damaged backup is kept aside")
        expectEqual(aside.first.flatMap { fsText(dir + "/" + $0) }, "{\"v\":", "byte for byte")
        expect(SafeJSONFile.save(Data("{\"v\":3}".utf8), path: path, isUsable: fsUsable), "save again")
        expectEqual(fsDamagedNames(dir, stem: "f").count, 1, "a kept-aside file is never overwritten or removed")
    }

    // Minor: a symlinked .bak is never read, never written through, never deleted.
    static func testSymlinkedBakIsNeverFollowed() {
        let dir = graphicsTempDir(); let path = dir + "/f.json"
        let elsewhere = graphicsTempDir() + "/someone-elses.json"
        graphicsWrite("{\"theirs\":true}", elsewhere)
        try? FileManager.default.createSymbolicLink(atPath: path + ".bak", withDestinationPath: elsewhere)
        graphicsWrite("garbage", path)
        expect(SafeJSONFile.load(path: path, isUsable: fsUsable).status != .recovered, "a symlinked backup is not a recovery source")
        expect(!BackupSets.list(tracked: [path]).contains { $0.kind == .lastGood }, "and is not offered for restore")
        graphicsWrite("{\"v\":1}", path)
        _ = SafeJSONFile.save(Data("{\"v\":2}".utf8), path: path, isUsable: fsUsable)
        expectEqual(fsText(elsewhere), "{\"theirs\":true}", "the link target is untouched")
        expect(BackupSets.isRegularFile(path + ".bak"), "the backup is now a plain file")
        expectEqual(fsText(path + ".bak"), "{\"v\":1}", "holding the last good save")
    }

    // I2: any JSON object used to count as usable settings, and the field-by-field decoder
    // drops a bad field silently. A file whose key fields do not have their shape is damaged.
    static func testPrefsShapeIsValidated() {
        let rows: [(String, String)] = [
            ("{}", "an empty object"),
            (#"{"name":"some-package","dependencies":{"a":"1"}}"#, "someone else's JSON file"),
            (#"{"version":1,"joinMeetingId":"1","scenes":"oops"}"#, "scenes is not an array"),
            (#"{"version":1,"joinMeetingId":"1","scenes":[{"id":"s","name":"S","layout":"duo"},{"id":7}]}"#, "one malformed scene"),
            (#"{"version":"one","joinMeetingId":"1"}"#, "version is not a number"),
            (#"{"version":1,"showInputSlots":{"slotId":1}}"#, "slots is not an array"),
            (#"{"version":1,"streamDestinations":[1,2]}"#, "stream destinations is not an object"),
        ]
        for (text, what) in rows {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(text, path)
            expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "\(what) is damaged")
        }
    }

    static func testPrefsWrongFileSurvivesTwoAutosaves() {
        let dir = graphicsTempDir(); let path = dir + "/shell-preferences.json"
        let original = #"{"version":1,"joinMeetingId":"42","scenes":[{"id":"s","name":"Show","layout":"duo"},{"id":7}]}"#
        graphicsWrite(original, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .damaged, "the operator is told")
        var p = load.prefs; _ = p.save(to: path); p.joinMeetingId = "x"; _ = p.save(to: path)
        let kept = fsDamagedNames(dir, stem: "shell-preferences")
        expectEqual(kept.count, 1, "the original is kept aside")
        expectEqual(kept.first.flatMap { fsText(dir + "/" + $0) }, original, "byte for byte, after two autosaves")
    }

    static func testPrefsOlderSceneShapesStillLoad() {
        let path = graphicsTempDir() + "/shell-preferences.json"
        // A scene written before backgroundAssetId/layers existed, a layer and slot missing keys.
        graphicsWrite(#"{"version":1,"joinMeetingId":"9","scenes":[{"id":"s","name":"Old","layout":"duo"},{"id":"t","name":"T","layout":"single","layers":[{"id":"l","x":0.5}]}],"showInputSlots":[{"slotId":2,"kind":"capture"}]}"#, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "an older but well-formed file is not damage")
        expectEqual(load.prefs.scenes.map(\.name), ["Old", "T"], "every scene comes back")
        expectEqual(load.prefs.scenes.last?.layers.first?.x, 0.5, "layer values kept")
        expectEqual(load.prefs.showInputSlots?.first?.slotId, 2, "slot kept")
    }

    /// The newest pre-upgrade copy of `file` for `version` (by its sequence), as text.
    static func fsNewestPreCopy(_ file: String, _ version: String) -> String? {
        let set = BackupSets.list(tracked: [file]).filter { $0.kind == .preUpgrade && $0.label == "Before \(version)" }
            .max { ($0.sequence ?? -1) < ($1.sequence ?? -1) }
        return set.flatMap { $0.files.first }.flatMap { fsText($0.backup) }
    }

    // I2 (downgrade): an older version is about to rewrite files a newer one wrote.
    static func testDowngradeCopiesFirst() {
        let f = fsUpgradeFiles()
        _ = PreUpgradeBackup.run(runningVersion: "1.2.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 0))
        graphicsWrite(fsShowFile(0, "made in 1.2.0"), f.files[0])
        expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 60)),
                    .copied(version: "1.1.0", files: 3), "a downgrade takes a copy first")
        expectEqual(fsNewestPreCopy(f.files[0], "1.1.0"), fsShowFile(0, "made in 1.2.0"), "holding what the newer version wrote")
    }

    // I4: 1.2.0 -> 1.1.0 -> 1.2.0 found the first 1.2.0 copy and copied nothing, so the
    // work done under 1.1.0 had no copy before 1.2.0 migrated it.
    static func testReUpgradeCopiesTheNewWork() {
        let f = fsUpgradeFiles()
        _ = PreUpgradeBackup.run(runningVersion: "1.2.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 0))
        _ = PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 60))
        graphicsWrite(fsShowFile(0, "done in 1.1.0"), f.files[0])
        expectEqual(PreUpgradeBackup.run(runningVersion: "1.2.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 120)),
                    .copied(version: "1.2.0", files: 3), "returning to 1.2.0 copies again")
        expectEqual(fsNewestPreCopy(f.files[0], "1.2.0"), fsShowFile(0, "done in 1.1.0"), "the new work is in the newest copy")
        expectEqual(BackupSets.list(tracked: f.files).filter { $0.label == "Before 1.2.0" }.count, 2, "the first copy is kept too")
    }

    // I5: a copy that died half way was accepted forever (its name existed).
    static func testHalfWrittenPreUpgradeCopyIsNotAccepted() {
        let f = fsUpgradeFiles()
        let half: (String, String) throws -> Void = { from, to in
            let data = FileManager.default.contents(atPath: from) ?? Data()
            try data.prefix(data.count / 2).write(to: URL(fileURLWithPath: to))
        }
        guard case .blocked = PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state, copy: half)
        else { expect(false, "a copy that does not match its file blocks"); return }
        expect(BackupSets.list(tracked: f.files).isEmpty, "no half copy is left under a backup name")
        let leftovers = ((try? FileManager.default.contentsOfDirectory(atPath: f.dir)) ?? []).filter { $0.hasSuffix(".tmp") }
        expectEqual(leftovers, [], "and no temp file is left behind")
        expectEqual(PreUpgradeBackup.run(runningVersion: "1.1.0", files: f.files, statePath: f.state), .copied(version: "1.1.0", files: 3),
                    "the next launch makes every copy")
        for (i, file) in f.files.enumerated() { expectEqual(fsNewestPreCopy(file, "1.1.0"), fsShowFile(i, "n\(i)"), "copy \(i) is whole") }
    }

    // I5: restore swapped in whatever the backup held, damaged or not.
    @MainActor static func testRestoreRefusesAnUnusableBackup() {
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 0))
        let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        graphicsWrite("{\"trunc", set.files[0].backup)
        defer { SafeJSONFile.writesSuspended = false }
        expect((try? BackupSets.restore(set)) == nil, "restore refuses an unusable backup")
        expectEqual(fsText(f.files[0]), fsShowFile(0, "n0"), "nothing was swapped")
        expect(!SafeJSONFile.writesSuspended, "and saving goes on")
        let model = AppModel()
        expect(model.prepareShowFileRestore(set) == nil, "the card refuses it when picked")
        expectEqual(model.showFilesStatus, AppModel.restoreUnusable, "and says why")
    }

    // I7: pruning by wall-clock date deleted the set just made when the clock was wrong.
    static func testPruneIgnoresAWrongClock() {
        let f = fsUpgradeFiles()
        let today = Date(timeIntervalSince1970: 1_800_000_000)
        for i in 0..<10 { _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: today.addingTimeInterval(Double(i) * 60)) }
        graphicsWrite(fsShowFile(0, "the newest work"), f.files[0])
        guard let newest = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 0))   // clock reset to 1970
        else { expect(false, "set made"); return }
        let surplus = BackupSets.surplus(BackupSets.list(tracked: f.files))
        expect(!surplus.contains { $0.id == newest.id }, "the set just made is never surplus, whatever its date")
        expectEqual(surplus.count, 1, "one set beyond the last 10")
        expect(surplus.first?.date == today, "the first one made goes")
        BackupSets.pruneAutomatically(tracked: f.files)
        expect(BackupSets.list(tracked: f.files).contains { $0.id == newest.id }, "and it survives a prune")
    }

    // I7: three quick restores pruned the first "Before restore" set, which may be the only
    // copy of the work the first restore replaced.
    static func testPruneKeepsThisSessionsBeforeRestoreSets() {
        let f = fsUpgradeFiles()
        defer { SafeJSONFile.writesSuspended = false }
        // One from an earlier session (not made by this process).
        if let old = try? BackupSets.create(.beforeRestore, files: f.files, now: Date(timeIntervalSince1970: 0)) {
            BackupSets.madeThisSession.remove(old.id)
        }
        var made: [String] = []
        for i in 1...4 {
            graphicsWrite(fsShowFile(0, "work \(i)"), f.files[0])
            if let set = try? BackupSets.create(.beforeRestore, files: f.files, now: Date(timeIntervalSince1970: Double(i) * 60)) { made.append(set.id) }
        }
        BackupSets.pruneAutomatically(tracked: f.files)
        let left = BackupSets.list(tracked: f.files).filter { $0.kind == .beforeRestore }.map(\.id)
        for id in made { expect(left.contains(id), "\(id), made this session, is kept") }
        expectEqual(left.count, 4, "only the earlier session's set beyond the last 3 went")
    }

    // I3: a failed save (disk full) was recorded as saved, so it was never retried, the
    // operator was never told, and Save scenes said "Saved HH:mm:ss".
    @MainActor static func testFailedSaveIsNotMarkedSaved() {
        let model = AppModel()
        model.applyRestoredPrefs(ShellPrefs())
        var diskFull = true
        model.prefsSaver = { _ in !diskFull }
        model.joinMeetingId = "unsaved"
        model.persistPrefsNow()
        expect(model.lastSavedPrefs.joinMeetingId != "unsaved", "a failed save is not recorded as saved")
        expect(model.startupFileNotices.contains(AppModel.prefsSaveFailedNotice), "the operator is told")
        model.saveScenes()
        expectEqual(model.sceneSaveStatus, AppModel.sceneSaveFailed, "Save scenes says it did not save")
        model.persistPrefsNow()
        expectEqual(model.startupFileNotices.filter { $0 == AppModel.prefsSaveFailedNotice }.count, 1, "said once, not stacked")
        diskFull = false
        model.autosaveTick()
        expectEqual(model.lastSavedPrefs.joinMeetingId, "unsaved", "the next autosave retries and succeeds")
        expect(!model.startupFileNotices.contains(AppModel.prefsSaveFailedNotice), "and the notice goes")
        // A refusal while a restore holds writes is by design, not a failure to report.
        diskFull = true; SafeJSONFile.writesSuspended = true
        defer { SafeJSONFile.writesSuspended = false }
        model.joinMeetingId = "during restore"
        model.persistPrefsNow()
        expect(!model.startupFileNotices.contains(AppModel.prefsSaveFailedNotice), "no failure notice while a restore holds writes")
    }

    @MainActor static func testFailedSaveAsksAtQuit() {
        let model = AppModel()
        model.applyRestoredPrefs(ShellPrefs())
        model.prefsSaver = { _ in false }
        var asked = 0, answer = false
        model.quitUnsavedConfirmForTesting = { asked += 1; return answer }
        model.joinMeetingId = "unsaved at quit"
        expect(model.handleQuitRequest() == .terminateCancel, "quitting with unsaved settings asks, and Cancel keeps the app open")
        expectEqual(asked, 1, "asked once")
        answer = true
        expect(model.handleQuitRequest() == .terminateNow, "Quit Anyway quits")
        model.prefsSaver = { _ in true }; asked = 0
        expect(model.handleQuitRequest() == .terminateNow, "a quit that saves does not ask")
        expectEqual(asked, 0, "not asked")
    }

    @MainActor static func testFailedGradeSaveIsReported() {
        let blocker = graphicsTempDir() + "/not-a-folder"
        graphicsWrite("x", blocker)                                    // the grades folder cannot be made
        let store = SourceGradeStore(send: { _ in [:] }, filePath: blocker + "/source-grades.json", saveDelay: 0.01)
        var results: [Bool] = []
        store.onSaveResult = { results.append($0) }
        expect(!store.flush(), "a grades write that fails says so")
        expect(store.saveFailed, "and is remembered")
        expectEqual(results, [false], "the model is told (it shows the notice)")
        let model = AppModel()
        model.noteSaveResult(false, notice: AppModel.gradesSaveFailedNotice, file: "source-grades.json")
        expect(model.startupFileNotices.contains(AppModel.gradesSaveFailedNotice), "the grades notice reaches the bar")
    }

    // I6: `sleep 1; open` reopened the app while the old one could still be running (a slow
    // quit) and the new one then lost to the single-instance rule. It must wait for the pid.
    static func testRelaunchWaitsForTheOldProcess() {
        let marker = graphicsTempDir() + "/reopened"
        let old = Process()
        old.executableURL = URL(fileURLWithPath: "/bin/sleep"); old.arguments = ["2.5"]
        guard (try? old.run()) != nil else { expect(false, "stand-in process starts"); return }
        let waiter = Process()
        waiter.executableURL = URL(fileURLWithPath: "/bin/sh")
        waiter.arguments = RestoreRelaunch.arguments(bundlePath: marker, pid: old.processIdentifier, opener: "/usr/bin/touch")
        guard (try? waiter.run()) != nil else { expect(false, "waiter starts"); return }
        Thread.sleep(forTimeInterval: 1.6)
        expect(fsText(marker) == nil, "nothing is reopened while the old process still runs")
        old.waitUntilExit()
        waiter.waitUntilExit()
        expect(fsText(marker) != nil, "it is reopened once the old process has exited")
    }

    // I6: if the quit after a restore is cancelled, the app kept running with every save
    // refused and nothing on screen said so.
    @MainActor static func testRestoreWithoutQuitIsNotSilent() {
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 0))
        graphicsWrite(fsShowFile(0, "after"), f.files[0])
        let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        defer { SafeJSONFile.writesSuspended = false }
        let model = AppModel()
        expect(model.restoreShowFiles(set, relaunch: {}), "restore runs; the quit never comes")
        model.restoreRelaunchWatchdogFired()
        expect(model.startupFileNotices.contains(AppModel.restoreNotReopened), "the bar says the app must be reopened")
        expect(SafeJSONFile.writesSuspended, "saves stay held, so the restored files are not overwritten")
        expectEqual(fsText(f.files[0]), fsShowFile(0, "n0"), "the restored file is intact")
    }

    // Minor: kept-aside damaged files are shown on the Show files card.
    static func testDamagedFilesAreListed() {
        let f = fsUpgradeFiles()
        graphicsWrite("{\"v\":", f.files[0])
        _ = SafeJSONFile.save(Data(fsShowFile(0, "new").utf8), path: f.files[0], isUsable: ShellPrefs.isUsable)
        graphicsWrite("x", f.dir + "/graphics/default.damaged-19700101000000.json")
        graphicsWrite("x", f.dir + "/unrelated.damaged-19700101000000.json")
        let listed = BackupSets.damagedFiles(tracked: f.files).map { ($0 as NSString).lastPathComponent }
        expectEqual(listed.count, 2, "one per tracked file that was kept aside, nothing unrelated")
        expect(listed.contains { $0.hasPrefix("shell-preferences.damaged-") }, "the settings file kept aside")
        expect(listed.contains("default.damaged-19700101000000.json"), "the graphics file kept aside")
    }

    // Minor: a crash mid-save or mid-restore left .restore.tmp / .bak.tmp / copy temps forever.
    static func testLeftoverTempFilesAreCleaned() {
        let f = fsUpgradeFiles()
        let leftovers = [f.files[0] + ".restore.tmp", f.files[0] + ".bak.tmp", f.files[0] + ".save.tmp",
                         f.files[1] + ".pre-1.1.0-19700101000000.n3.bak.tmp"]
        for l in leftovers { graphicsWrite("partial", l) }
        graphicsWrite("{\"v\":", f.dir + "/shell-preferences.damaged-19700101000000.json")
        BackupSets.cleanLeftovers(tracked: f.files)
        for l in leftovers { expect(fsText(l) == nil, "\((l as NSString).lastPathComponent) is cleaned") }
        for (i, file) in f.files.enumerated() { expectEqual(fsText(file), fsShowFile(i, "n\(i)"), "live file \(i) untouched") }
        expect(fsText(f.dir + "/shell-preferences.damaged-19700101000000.json") != nil, "a damaged file is never cleaned")
    }

    // Minor: NDI output and the virtual camera carry Program too; a restore relaunches.
    @MainActor static func testRestoreRefusedWhileNdiOrVcamIsOn() {
        let model = AppModel()
        expect(model.showFileRestoreRefusal() == nil, "idle allows a restore")
        model.ndiOutput.enabled = true
        expectEqual(model.showFileRestoreRefusal(), AppModel.restoreRefusal, "NDI output on")
        model.ndiOutput.enabled = false
        model.virtualCamera.enabled = true
        expectEqual(model.showFileRestoreRefusal(), AppModel.restoreRefusal, "virtual camera on")
        model.virtualCamera.enabled = false
        expect(model.showFileRestoreRefusal() == nil, "idle again")
    }
}
