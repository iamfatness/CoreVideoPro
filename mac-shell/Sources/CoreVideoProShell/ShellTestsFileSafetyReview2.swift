// File-safety review round 2. Each case was written first and seen failing.
// Temp directories only, or the harness's per-process prefs path.

import Foundation

extension ShellTests {

    @MainActor
    static var fileSafetyReview2Cases: [(String, () -> Void)] {
        [
            ("file-safety/review2/nested-missing-key-is-not-damage", testNestedMissingKeyIsNotDamage),
            ("file-safety/review2/newer-file-unknown-keys-survive-a-save", testNewerFileUnknownKeysSurviveASave),
            ("file-safety/review2/lists-are-validated-element-wise", testListsAreValidatedElementWise),
            ("file-safety/review2/unsaved-question-comes-after-the-quit-gate", testUnsavedQuestionComesAfterTheQuitGate),
            ("file-safety/review2/restore-refused-when-the-flush-fails", testRestoreRefusedWhenTheFlushFails),
            ("file-safety/review2/partial-restore-rolls-back", testPartialRestoreRollsBack),
            ("file-safety/review2/identical-pre-upgrade-sets-are-not-stored-again", testIdenticalPreUpgradeSetsAreNotStoredAgain),
            ("file-safety/review2/first-copy-of-a-version-survives-switching", testFirstCopyOfAVersionSurvivesSwitching),
            ("file-safety/review2/stale-staging-folders-are-swept", testStaleStagingFoldersAreSwept),
        ]
    }

    // I-1: nested objects used synthesized decoders that throw on a missing key, and the
    // shape check made that whole-file damage: one field added in a later version (or a
    // downgrade) would reset the show. A missing or unknown nested key is never damage.
    static func testNestedMissingKeyIsNotDamage() {
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"""
        {"version":1,"joinMeetingId":"7",
         "streamDestinations":{"rtmpEnabled":false,"srtHost":"10.0.0.2","keyFromLater":1},
         "overlays":{"brandName":"Gala"},
         "automation":{},
         "capturePairings":[{"slotId":1,"sourceKey":"capture:cam"}],
         "chromaKeys":[{"slotId":2}],
         "slotDropoutPolicies":[{"slotId":3}],
         "masteringUserPresets":[{"id":"u1","name":"Sunday"}],
         "recordingProfile":{"width":1280},
         "streamEncoder":{"bFrames":0}}
        """#, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "nested objects with missing (or unknown) keys are not damage")
        let p = load.prefs
        expectEqual(p.streamDestinations?.rtmpEnabled, false, "destination value kept")
        expectEqual(p.streamDestinations?.srtHost, "10.0.0.2", "destination value kept")
        expectEqual(p.streamDestinations?.srtPort, "9000", "missing destination key takes its default")
        expectEqual(p.overlays?.brandName, "Gala", "overlay value kept")
        expectEqual(p.overlays?.buildInMs, 220, "missing overlay key takes its default")
        expect(p.automation == AutomationExtrasState(), "empty automation object is defaults")
        expectEqual(p.capturePairings?.first?.sourceKey, "capture:cam", "pairing kept")
        expectEqual(p.chromaKeys?.first?.colorHex, "#00ff00", "chroma key default filled")
        expectEqual(p.slotDropoutPolicies?.first?.slotId, 3, "dropout policy kept")
        expectEqual(p.masteringUserPresets?.first?.name, "Sunday", "user preset kept")
        expectEqual(p.recordingProfile?.width, 1280, "recording profile kept")
        expectEqual(p.recordingProfile?.audioBitrateKbps, 192, "recording profile default filled")
        expectEqual(p.streamEncoder?.bFrames, 0, "encoder kept")
    }

    // I-1: a file a newer version wrote must survive this version's saves. Top-level keys
    // this version does not know are carried forward on save. (Unknown keys INSIDE a nested
    // object are not: the nested object is rebuilt from this version's fields.)
    static func testNewerFileUnknownKeysSurviveASave() {
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"{"version":1,"joinMeetingId":"7","fieldFromTheFuture":{"a":[1,2]},"anotherNewField":"x"}"#, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "a newer file loads")
        var p = load.prefs; p.joinMeetingId = "8"
        expect(p.save(to: path), "saved")
        let raw = FileManager.default.contents(atPath: path).flatMap { try? JSONSerialization.jsonObject(with: $0) as? JSONObject }
        expectEqual(raw?["joinMeetingId"] as? String, "8", "this version's change is written")
        expectEqual((raw?["fieldFromTheFuture"] as? JSONObject)?["a"] as? [Int], [1, 2], "an unknown key from the newer version is kept")
        expectEqual(raw?["anotherNewField"] as? String, "x", "every unknown key is kept")
        var cleared = ShellPrefs.loadWithResult(path: path).prefs
        cleared.streamDestinations = nil
        _ = cleared.save(to: path)
        let again = FileManager.default.contents(atPath: path).flatMap { try? JSONSerialization.jsonObject(with: $0) as? JSONObject }
        expect(again?["streamDestinations"] == nil, "a known field this version clears is not resurrected")
    }

    // M-3: one bad element silently dropped the whole list.
    static func testListsAreValidatedElementWise() {
        let rows: [(String, String)] = [
            (#"{"version":1,"masteringUserPresets":[{"id":"u","name":"A"},7]}"#, "a bad user preset"),
            (#"{"version":1,"slotDropoutPolicies":[{"slotId":1},"x"]}"#, "a bad dropout policy"),
            (#"{"version":1,"vstChannelSelections":{"ch1":"vst:A","ch2":5}}"#, "a bad VST selection"),
            (#"{"version":1,"removedStarterSceneIds":["pip",3]}"#, "a bad removed-scene id"),
        ]
        for (text, what) in rows {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(text, path)
            expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "\(what) is damage, not a silent drop")
        }
    }

    // I-2: the modal "not saved" alert ran before the quit gate: while recording/streaming
    // it blocked the main thread ahead of the existing quit protection, and a repeat quit
    // during a finishing quit showed it again. Ask only where the app would quit now.
    @MainActor static func testUnsavedQuestionComesAfterTheQuitGate() {
        let model = AppModel()
        model.applyRestoredPrefs(ShellPrefs())
        model.prefsSaver = { _ in false }
        var asked = 0
        model.quitUnsavedConfirmForTesting = { asked += 1; return false }
        var presented = 0
        model.quitPresentForTesting = { _ in presented += 1 }
        model.quitReplyForTesting = { _ in }
        model.joinMeetingId = "unsaved"
        model.streamingDesired = true
        expect(model.handleQuitRequest() == .terminateLater, "live outputs: the quit gate asks first")
        expectEqual(asked, 0, "no unsaved-settings alert ahead of the quit protection")
        expect(model.handleQuitRequest() == .terminateCancel, "a repeat quit while asking is cancelled")
        expectEqual(asked, 0, "and does not raise the alert either")
        model.cancelQuit()
        model.streamingDesired = false
        expect(model.handleQuitRequest() == .terminateCancel, "idle: the unsaved question is asked, Cancel keeps the app")
        expectEqual(asked, 1, "asked once, on the path that would really quit")
    }

    // M-1: the restore went on after a failed flush, so the unsaved work was in neither the
    // live files nor "Before restore".
    @MainActor static func testRestoreRefusedWhenTheFlushFails() {
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 0))
        graphicsWrite(fsShowFile(0, "after"), f.files[0])
        let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        defer { SafeJSONFile.writesSuspended = false }
        let model = AppModel()
        model.applyRestoredPrefs(ShellPrefs())
        model.prefsSaver = { _ in false }
        model.joinMeetingId = "unsaved work"
        var relaunched = 0
        expect(!model.restoreShowFiles(set, relaunch: { relaunched += 1 }), "refused")
        expectEqual(model.showFilesStatus, AppModel.restoreFlushFailed, "and says why")
        expectEqual(fsText(f.files[0]), fsShowFile(0, "after"), "nothing was swapped")
        expectEqual(relaunched, 0, "no relaunch")
        expect(!SafeJSONFile.writesSuspended, "saving goes on (and keeps retrying)")
    }

    // M-2: a restore that failed part way left some files swapped and resumed saving.
    static func testPartialRestoreRollsBack() {
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: f.files, now: Date(timeIntervalSince1970: 0))
        for (i, file) in f.files.enumerated() { graphicsWrite(fsShowFile(i, "current"), file) }
        let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        defer { SafeJSONFile.writesSuspended = false }
        var calls = 0
        let failSecond: (String, String) throws -> Void = { from, to in
            calls += 1
            if calls == 2 { throw CocoaError(.fileWriteOutOfSpace) }
            try BackupSets.place(from, at: to)
        }
        expect((try? BackupSets.restore(set, place: failSecond)) == nil, "the restore reports the failure")
        for (i, file) in f.files.enumerated() { expectEqual(fsText(file), fsShowFile(i, "current"), "file \(i) is back as it was") }
        expect(!SafeJSONFile.writesSuspended, "rolled back cleanly: saving resumes")
        // If the rollback itself fails, saving stays held so autosave cannot finish a half-restore.
        calls = 0
        let failFromSecond: (String, String) throws -> Void = { from, to in
            calls += 1
            if calls >= 2 { throw CocoaError(.fileWriteOutOfSpace) }
            try BackupSets.place(from, at: to)
        }
        expect((try? BackupSets.restore(set, place: failFromSecond)) == nil, "fails again")
        expect(SafeJSONFile.writesSuspended, "a half-restore that could not be undone keeps saving held")
    }

    // M-4: switching between two versions with no work in between stored a new identical
    // set each time, pushing the original pre-upgrade copy out.
    static func testIdenticalPreUpgradeSetsAreNotStoredAgain() {
        let f = fsUpgradeFiles()
        _ = PreUpgradeBackup.run(runningVersion: "1.2.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 0))
        for (i, v) in ["1.1.0", "1.2.0", "1.1.0", "1.2.0"].enumerated() {
            expectEqual(PreUpgradeBackup.run(runningVersion: v, files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: Double(i + 1) * 60)),
                        .notNeeded, "switch \(i) to \(v) with nothing changed stores nothing new")
        }
        expectEqual(BackupSets.list(tracked: f.files).filter { $0.kind == .preUpgrade }.count, 1, "one set: the first")
        expect(fsText(f.state)?.contains("1.2.0") == true, "the running version is still recorded")
    }

    static func testFirstCopyOfAVersionSurvivesSwitching() {
        let f = fsUpgradeFiles()
        graphicsWrite(fsShowFile(0, "before 1.2.0 ever ran"), f.files[0])
        _ = PreUpgradeBackup.run(runningVersion: "1.2.0", files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: 0))
        for (i, v) in ["1.1.0", "1.2.0", "1.1.0", "1.2.0", "1.1.0", "1.2.0"].enumerated() {
            graphicsWrite(fsShowFile(0, "work \(i)"), f.files[0])
            _ = PreUpgradeBackup.run(runningVersion: v, files: f.files, statePath: f.state, now: Date(timeIntervalSince1970: Double(i + 1) * 60))
        }
        BackupSets.pruneAutomatically(tracked: f.files)
        let pre = BackupSets.list(tracked: f.files).filter { $0.kind == .preUpgrade }
        let oldest = pre.filter { $0.label == "Before 1.2.0" }.min { ($0.sequence ?? 0) < ($1.sequence ?? 0) }
        expectEqual(oldest.flatMap { $0.files.first { $0.original == f.files[0] } }.flatMap { fsText($0.backup) }, fsShowFile(0, "before 1.2.0 ever ran"),
                    "the first copy made before 1.2.0 ran survives repeated switching")
    }

    static func testStaleStagingFoldersAreSwept() {
        let root = graphicsTempDir()
        let stale = root + "/corevideo-restore-p\(getpid())-" + UUID().uuidString.lowercased()
        let other = root + "/something-else"
        try? FileManager.default.createDirectory(atPath: stale, withIntermediateDirectories: true)
        graphicsWrite("x", stale + "/0-f.json.bak")
        try? FileManager.default.createDirectory(atPath: other, withIntermediateDirectories: true)
        BackupSets.sweepStagingFolders(root: root)
        expect(!FileManager.default.fileExists(atPath: stale), "a staged copy left by a crash is swept at launch")
        expect(FileManager.default.fileExists(atPath: other), "nothing else is touched")
    }
}
