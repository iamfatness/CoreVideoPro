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
}
