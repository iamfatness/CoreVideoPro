// File-safety review round 1 (adversarial review of Tasks 1-7). Each case was written
// first and seen failing. Temp directories only, or the harness's per-process prefs path.

import Foundation

extension ShellTests {

    @MainActor
    static var fileSafetyReviewCases: [(String, () -> Void)] {
        [
            ("file-safety/review/restore-uses-the-backup-that-was-picked", testRestoreUsesTheBackupThatWasPicked),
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
}
