// File-safety review round 4. Each case was written first and seen failing.
// Temp directories only, or the harness's per-process prefs folder.

import Foundation

extension ShellTests {

    @MainActor
    static var fileSafetyReview4Cases: [(String, () -> Void)] {
        [
            ("file-safety/review4/wrong-typed-binding-or-geometry-is-damage", testWrongTypedBindingOrGeometryIsDamage),
            ("file-safety/review4/missing-keys-and-cosmetic-values-are-not-damage", testMissingKeysAndCosmeticValuesAreNotDamage),
            ("file-safety/review4/a-bad-binding-tries-the-backup-and-keeps-the-original", testBadBindingTriesTheBackupAndKeepsTheOriginal),
            ("file-safety/review4/undo-removes-a-file-the-restore-added", testUndoRemovesAFileTheRestoreAdded),
            ("file-safety/review4/a-crash-after-an-added-file-is-known-at-launch", testCrashAfterAnAddedFileIsKnownAtLaunch),
            ("file-safety/review4/the-record-never-removes-a-file-that-is-not-a-show-file", testRecordNeverRemovesAnUnrelatedFile),
            ("file-safety/review4/restore-refused-when-the-graphics-save-fails", testRestoreRefusedWhenTheGraphicsSaveFails),
            ("file-safety/review4/graphics-flush-writes-a-pending-edit", testGraphicsFlushWritesAPendingEdit),
            ("file-safety/review4/a-second-instance-leaves-a-live-restore-alone", testSecondInstanceLeavesALiveRestoreAlone),
        ]
    }

    // Finding 1 (controller ruling): anything that decides WHAT goes on air or WHERE is not
    // lenient. A source binding, geometry or inShow with the wrong type is damage, like a bad id.
    static func testWrongTypedBindingOrGeometryIsDamage() {
        func layer(_ field: String) -> String { #"{"version":1,"scenes":[{"id":"s1","layers":[{"id":"l1",\#(field)}]}]}"# }
        func slot(_ field: String) -> String { #"{"version":1,"showInputSlots":[{"slotId":1,\#(field)}]}"# }
        func scene(_ field: String) -> String { #"{"version":1,"scenes":[{"id":"s1",\#(field)}]}"# }
        let rows: [(String, String)] = [
            (layer(#""slotId":"two""#), "a layer's slot"),
            (layer(#""mediaAssetId":5"#), "a layer's media asset"),
            (layer(#""x":"left""#), "a layer's x"),
            (layer(#""y":true"#), "a layer's y"),
            (layer(#""width":"wide""#), "a layer's width"),
            (layer(#""height":[1]"#), "a layer's height"),
            (layer(#""fitMode":3"#), "a layer's fit"),
            (layer(#""opacity":"half""#), "a layer's opacity"),
            (slot(#""kind":5"#), "a slot's kind"),
            (slot(#""sourceId":5"#), "a slot's source"),
            (slot(#""inShow":"yes""#), "a slot's in-show flag"),
            (scene(#""layout":5"#), "a scene's layout"),
            (scene(#""backgroundAssetId":7"#), "a scene's background"),
        ]
        for (text, what) in rows {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(text, path)
            expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "\(what) with the wrong type is damage")
        }
    }

    static func testMissingKeysAndCosmeticValuesAreNotDamage() {
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"""
        {"version":1,"joinMeetingId":"7",
         "ndiOutput":{"enabled":"yes","programName":"Studio A"},
         "scenes":[{"id":"s1","name":5,"layers":[{"id":"l1","width":0.5,"opacity":null}]}],
         "showInputSlots":[{"slotId":2,"kind":"capture","sourceId":"cam","name":["x"]}]}
        """#, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "missing keys, an unreadable name and an unreadable ndiOutput value are not damage")
        let p = load.prefs
        expectEqual(p.ndiOutput?.programName, "Studio A", "the readable NDI value is kept")
        expectEqual(p.ndiOutput?.enabled, false, "the unreadable one takes its default")
        expectEqual(p.scenes.first?.name, "", "an unreadable scene name takes its default")
        expectEqual(p.scenes.first?.layout, PersistedScene().layout, "a missing layout takes its default")
        expectEqual(p.scenes.first?.layers.first?.width, 0.5, "the layer keeps what was written")
        expectEqual(p.scenes.first?.layers.first?.x, PersistedLayer().x, "a missing x takes its default")
        expectEqual(p.scenes.first?.layers.first?.opacity, PersistedLayer().opacity, "null counts as missing")
        expect(p.scenes.first?.layers.first?.slotId == nil, "a missing slot stays unbound")
        expectEqual(p.showInputSlots?.first?.sourceId, "cam", "the slot is kept")
        expectEqual(p.showInputSlots?.first?.name, "", "an unreadable slot name takes its default")
        expectEqual(p.showInputSlots?.first?.inShow, false, "a missing in-show flag takes its default")
    }

    // The whole damaged path: the backup is tried, the operator is told, and the next
    // save keeps the original aside instead of writing the loss back.
    @MainActor static func testBadBindingTriesTheBackupAndKeepsTheOriginal() {
        let dir = graphicsTempDir(); let path = dir + "/shell-preferences.json"
        let bad = #"{"version":1,"joinMeetingId":"now","scenes":[{"id":"s1","layers":[{"id":"l1","slotId":"two"}]}]}"#
        let good = #"{"version":1,"joinMeetingId":"before","scenes":[{"id":"s1","layers":[{"id":"l1","slotId":2}]}]}"#
        graphicsWrite(bad, path)
        graphicsWrite(good, path + ".bak")
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .recovered, "the backup is used")
        expectEqual(load.prefs.scenes.first?.layers.first?.slotId, 2, "with its binding intact")
        let model = AppModel()
        model.noteStartupFileLoad(settings: load, grades: .loaded)
        expectEqual(model.startupFileNotices, [ShowFileNotice.settings(.recovered)], "and the operator is told")
        _ = load.prefs.save(to: path)
        let kept = fsDamagedNames(dir, stem: "shell-preferences")
        expectEqual(kept.count, 1, "the original is kept aside")
        expectEqual(kept.first.flatMap { fsText(dir + "/" + $0) }, bad, "byte for byte")
    }

    /// Settings and grades exist; the older set also holds a graphics document, which the
    /// restore therefore ADDS. `failAfter` swaps succeed, the rest (and the rollback) fail.
    private static func fs4AddedFile() -> (f: (dir: String, files: [String], state: String), old: BackupSet, journal: String) {
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: f.files, now: Date(timeIntervalSince1970: 0))
        graphicsWrite(fsShowFile(0, "current"), f.files[0])
        graphicsWrite(fsShowFile(1, "current"), f.files[1])
        try? FileManager.default.removeItem(atPath: f.files[2])                 // no graphics document now
        try? FileManager.default.removeItem(atPath: f.files[2] + ".bak")
        let old = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        return (f, old, f.dir + "/show-files-restore.json")
    }

    // Finding 2: a file the restore added is in no "Before restore" copy, so undoing a
    // half-done restore left it in place.
    static func testUndoRemovesAFileTheRestoreAdded() {
        let (f, old, journal) = fs4AddedFile()
        defer { SafeJSONFile.writesSuspended = false }
        var calls = 0
        struct Full: Error {}
        // Path order: graphics (added) is swapped first; the second swap fails; so does the rollback.
        _ = try? BackupSets.restore(old, journalPath: journal, place: { from, to in
            calls += 1
            if calls >= 2 { throw Full() }
            try BackupSets.place(from, at: to)
        }, remove: { _ in throw Full() })
        expectEqual(fsText(f.files[2]), fsShowFile(2, "n2"), "the added graphics document is there: a mix")
        guard let entry = RestoreJournal.read(journal) else { expect(false, "the record is on disk"); return }
        expectEqual(entry.added, [f.files[2]], "the record names the file the restore added")
        expectEqual(entry.ownerPid, getpid(), "and the process that began it")
        guard let undo = BackupSets.list(tracked: f.files).first(where: { $0.id == entry.setId }) else {
            expect(false, "the Before restore set exists"); return
        }
        expectEqual(undo.files.count, 2, "which holds only the two files that existed")
        // (showFiles: the paths an undo may remove are matched exactly; these are in a temp folder.)
        expect((try? BackupSets.restore(undo, journalPath: journal, showFiles: f.files)) != nil, "restoring \"Before restore\" works")
        expect(!FileManager.default.fileExists(atPath: f.files[2]), "and removes the file the restore added")
        expectEqual(fsText(f.files[0]), fsShowFile(0, "current"), "the settings are as they were")
        expect(RestoreJournal.read(journal) == nil, "the record is gone")
    }

    // The app dies right after swapping in the added file: every file in "Before restore"
    // still matches, so only the record of the added file shows that something changed.
    static func testCrashAfterAnAddedFileIsKnownAtLaunch() {
        let (f, old, journal) = fs4AddedFile()
        defer { SafeJSONFile.writesSuspended = false }
        var calls = 0
        struct Died: Error {}
        _ = try? BackupSets.restore(old, journalPath: journal, place: { from, to in
            calls += 1
            if calls >= 2 { throw Died() }
            try BackupSets.place(from, at: to)
        }, remove: { _ in throw Died() })
        guard let entry = RestoreJournal.read(journal) else { expect(false, "the record survives"); return }
        expectEqual(fsText(f.files[0]), fsShowFile(0, "current"), "no existing file was changed")
        expect(RestoreJournal.stillMixed(entry, tracked: f.files), "the added file alone makes it a mix")
        try? FileManager.default.removeItem(atPath: f.files[2])
        expect(!RestoreJournal.stillMixed(entry, tracked: f.files), "without it, nothing changed")
    }

    // The record decides what an undo deletes, so it is checked: only a show file, by name.
    static func testRecordNeverRemovesAnUnrelatedFile() {
        let f = fsUpgradeFiles()
        defer { SafeJSONFile.writesSuspended = false }
        let journal = f.dir + "/show-files-restore.json"
        let bystander = f.dir + "/operator-notes.txt"
        graphicsWrite("keep me", bystander)
        guard let undo = try? BackupSets.create(.beforeRestore, files: [f.files[0]]) else { expect(false, "set made"); return }
        let sneaky = f.dir + "/graphics/../operator-notes.txt"
        try? RestoreJournal.write(HalfDoneRestore(setId: undo.id, date: undo.date, added: [bystander, sneaky], ownerPid: 0), journal)
        expect((try? BackupSets.restore(undo, journalPath: journal)) != nil, "the undo runs")
        expectEqual(fsText(bystander), "keep me", "a path in the record that is not a show file is never removed")
    }

    // Finding 3: a graphics edit that could not be saved was lost by a restore; settings and
    // grades already refused.
    @MainActor static func testRestoreRefusedWhenTheGraphicsSaveFails() {
        RestoreJournal.clear()
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 0))
        graphicsWrite(fsShowFile(0, "after"), f.files[0])
        let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        defer { SafeJSONFile.writesSuspended = false; RestoreJournal.clear() }
        let model = AppModel()
        model.applyRestoredPrefs(ShellPrefs())
        model.restoreGraphicsFlushForTesting = { false }
        var relaunched = 0
        expect(!model.restoreShowFiles(set, relaunch: { relaunched += 1 }), "refused")
        expectEqual(model.showFilesStatus, AppModel.restoreFlushFailed, "and says why")
        expectEqual(fsText(f.files[0]), fsShowFile(0, "after"), "nothing was swapped")
        expectEqual(relaunched, 0, "no relaunch")
        expect(!SafeJSONFile.writesSuspended, "saving goes on")
    }

    @MainActor static func testGraphicsFlushWritesAPendingEdit() {
        let core = ScriptedGraphicsCore()
        let model = graphicsModel(core)
        model.saveDelayNs = 60_000_000_000                     // the debounced save never comes
        expect(model.flushDocumentForRestore(), "nothing pending: nothing to do")
        expect(!FileManager.default.fileExists(atPath: model.documentStore.path), "and nothing is written")
        model.scheduleSave()                                    // an edit
        final class Disk: @unchecked Sendable { var full = true }
        let disk = Disk()
        model.writeDocument = { store, document in
            if disk.full { throw GraphicsDocumentError(message: "disk full") }
            try store.save(document)
        }
        expect(!model.flushDocumentForRestore(), "an edit that cannot be written fails the flush")
        expect(!FileManager.default.fileExists(atPath: model.documentStore.path), "nothing reached the disk")
        disk.full = false
        expect(model.flushDocumentForRestore(), "once the disk allows it, the edit is written now")
        expect(FileManager.default.fileExists(atPath: model.documentStore.path), "it is on disk before the restore copies the files")
        model.saveTask?.cancel()
    }

    // Finding 5: nothing stops a second copy of the app starting. Its launch must not clear
    // the record of a restore another running copy is in the middle of.
    @MainActor static func testSecondInstanceLeavesALiveRestoreAlone() {
        let path = ShellPrefs.path
        fsClearHarnessPrefs(); RestoreJournal.clear()
        let probe = BackupSets.liveInstanceProbe
        defer { BackupSets.liveInstanceProbe = probe; RestoreJournal.clear(); fsClearHarnessPrefs() }
        graphicsWrite(fsShowFile(0, "current"), path)
        guard let undo = try? BackupSets.create(.beforeRestore, files: [path]) else { expect(false, "set made"); return }
        // Another copy has written the record and has not swapped a file yet.
        let entry = HalfDoneRestore(setId: undo.id, date: undo.date, added: [], ownerPid: 4242)
        try? RestoreJournal.write(entry)
        BackupSets.liveInstanceProbe = { $0 == 4242 }
        graphicsWrite("partial", path + ".restore.tmp")
        let second = AppModel()
        second.cleanShowFileLeftoversAtLaunch()
        second.noteHalfDoneRestoreAtStartup()
        // (Compared by id and owner: a date with fractional seconds need not survive the file bit for bit.)
        expectEqual(RestoreJournal.read()?.setId, entry.setId, "a launching copy leaves a running copy's record in place")
        expectEqual(RestoreJournal.read()?.ownerPid, 4242, "still owned by the running copy")
        expectEqual(fsText(path + ".restore.tmp"), "partial", "and its half-written swap file")
        // The owner has exited: the record is stale, nothing changed, it is cleared.
        BackupSets.liveInstanceProbe = { _ in false }
        let third = AppModel()
        third.cleanShowFileLeftoversAtLaunch()
        third.noteHalfDoneRestoreAtStartup()
        expect(RestoreJournal.read() == nil, "with the owner gone the unchanged record is cleared")
        expect(fsText(path + ".restore.tmp") == nil, "and the leftover is cleaned")
    }
}
