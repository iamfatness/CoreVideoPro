// File-safety review round 3. Each case was written first and seen failing.
// Temp directories only, or the harness's per-process prefs folder.

import Foundation

extension ShellTests {

    @MainActor
    static var fileSafetyReview3Cases: [(String, () -> Void)] {
        [
            ("file-safety/review3/before-restore-can-be-restored-after-a-half-done-restore", testBeforeRestoreRecoversAHalfDoneRestore),
            ("file-safety/review3/a-failed-restore-never-resumes-paused-saving", testFailedRestoreNeverResumesPausedSaving),
            ("file-safety/review3/restore-after-restore-without-quit", testRestoreAgainWhileSavingIsHeld),
            ("file-safety/review3/half-done-restore-is-said-at-the-next-launch", testHalfDoneRestoreIsSaidAtTheNextLaunch),
            ("file-safety/review3/a-crash-mid-restore-is-said-at-the-next-launch", testCrashMidRestoreIsSaidAtTheNextLaunch),
            ("file-safety/review3/restore-record-with-nothing-changed-is-silent", testRestoreRecordWithNothingChangedIsSilent),
            ("file-safety/review3/restore-refused-when-the-record-cannot-be-written", testRestoreRefusedWhenTheRecordCannotBeWritten),
            ("file-safety/review3/wrong-typed-nested-values-are-not-damage", testWrongTypedNestedValuesAreNotDamage),
            ("file-safety/review3/scene-structure-damage-is-still-damage", testSceneStructureDamageIsStillDamage),
            ("file-safety/review3/a-live-instances-staged-copy-is-not-swept", testLiveInstanceStagedCopyIsNotSwept),
            ("file-safety/review3/graphics-save-is-held-while-saving-is-paused", testGraphicsSaveIsHeldWhilePaused),
            ("file-safety/review3/a-failed-grade-flush-keeps-retrying", testFailedGradeFlushKeepsRetrying),
        ]
    }

    /// Three current files, a before-import set of older ones, and a swap that fails from
    /// the second file on (so the rollback fails too) until `heal` is called.
    @MainActor
    private static func fs3HalfDone() -> (f: (dir: String, files: [String], state: String), model: AppModel, heal: () -> Void) {
        RestoreJournal.clear()
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: f.files, now: Date(timeIntervalSince1970: 0))
        for (i, file) in f.files.enumerated() { graphicsWrite(fsShowFile(i, "current"), file) }
        let model = AppModel()
        model.applyRestoredPrefs(ShellPrefs())
        var calls = 0, broken = true
        model.restorePlaceForTesting = { from, to in
            calls += 1
            if broken && calls >= 2 { throw CocoaError(.fileWriteOutOfSpace) }
            try BackupSets.place(from, at: to)
        }
        return (f, model, { broken = false })
    }

    // Finding 1: after a restore whose rollback failed, saving is paused. The next restore
    // began with a flush, which is always refused while paused, so it was refused with the
    // "could not be saved" sentence: the recovery the operator is told to use never worked.
    @MainActor static func testBeforeRestoreRecoversAHalfDoneRestore() {
        let (f, model, heal) = fs3HalfDone()
        defer { SafeJSONFile.writesSuspended = false; RestoreJournal.clear() }
        let old = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        var relaunched = 0
        expect(!model.restoreShowFiles(old, relaunch: { relaunched += 1 }), "the restore fails part way")
        expect(SafeJSONFile.writesSuspended, "saving is paused")
        // Files are swapped in path order: the graphics document first, then the settings.
        expectEqual(fsText(f.files[2]), fsShowFile(2, "n2"), "the first file swapped is the restored one")
        expectEqual(fsText(f.files[0]), fsShowFile(0, "current"), "the settings are still the current ones: a mix")
        guard let undo = BackupSets.list(tracked: f.files).first(where: { $0.kind == .beforeRestore }) else {
            expect(false, "a Before restore set exists"); return
        }
        let entry = HalfDoneRestore(setId: undo.id, date: undo.date)
        expectEqual(model.showFilesStatus, AppModel.restoreHalfDone(entry), "the card names the set to restore, by date")
        expect(model.startupFileNotices.contains(AppModel.restoreHalfDone(entry)), "and so does the bar")
        // The operator makes a change while saving is paused; it must not block the recovery.
        model.joinMeetingId = "typed while paused"
        heal()
        expect(model.restoreShowFiles(undo, relaunch: { relaunched += 1 }), "restoring \"Before restore\" works")
        for (i, file) in f.files.enumerated() {
            expectEqual(fsText(file), fsShowFile(i, "current"), "file \(i) is back as it was before the restore")
        }
        expectEqual(relaunched, 1, "then the app reopens, once")
        expect(SafeJSONFile.writesSuspended, "saving stays paused until it does")
        expect(RestoreJournal.read() == nil, "the half-done record is gone")
        expect(!model.startupFileNotices.contains(AppModel.restoreHalfDone(entry)), "and the bar no longer says half done")
        expect(fsText(ShellPrefs.path)?.contains("typed while paused") != true, "what was typed while paused was not written")
    }

    // A second restore attempt that fails before swapping (or rolls back cleanly) must leave
    // saving as it found it. It used to resume saving, letting the autosave write this
    // session's state over a half-restored set.
    @MainActor static func testFailedRestoreNeverResumesPausedSaving() {
        let (f, model, _) = fs3HalfDone()
        defer { SafeJSONFile.writesSuspended = false; RestoreJournal.clear() }
        let old = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        _ = model.restoreShowFiles(old, relaunch: {})
        expect(SafeJSONFile.writesSuspended, "half done: saving is paused")
        let first = RestoreJournal.read()
        // Attempt 2: the first swap fails, so nothing is swapped and the rollback is clean.
        model.restorePlaceForTesting = { _, _ in throw CocoaError(.fileWriteOutOfSpace) }
        let undo = BackupSets.list(tracked: f.files).first { $0.kind == .beforeRestore }!
        expect(!model.restoreShowFiles(undo, relaunch: {}), "the second attempt fails")
        expect(SafeJSONFile.writesSuspended, "saving is STILL paused: the files on disk are still a mix")
        expect(model.showFilesStatus.hasSuffix(AppModel.restoreStillPaused), "and the card says so")
        expectEqual(RestoreJournal.read(), first, "the record still names the first Before restore set")
        // With saving never paused, the same failure leaves saving on.
        SafeJSONFile.writesSuspended = false
        expect((try? BackupSets.restore(old, place: { _, _ in throw CocoaError(.fileWriteOutOfSpace) })) == nil, "fails")
        expect(!SafeJSONFile.writesSuspended, "saving was on before, so it is on after")
    }

    // The same refusal hit a second restore after one that finished but did not reopen the app.
    @MainActor static func testRestoreAgainWhileSavingIsHeld() {
        RestoreJournal.clear()
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: f.files, now: Date(timeIntervalSince1970: 0))
        for (i, file) in f.files.enumerated() { graphicsWrite(fsShowFile(i, "current"), file) }
        defer { SafeJSONFile.writesSuspended = false; RestoreJournal.clear() }
        let model = AppModel()
        model.applyRestoredPrefs(ShellPrefs())
        let old = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        expect(model.restoreShowFiles(old, relaunch: {}), "first restore; the app does not quit")
        model.joinMeetingId = "changed after the restore"
        let undo = BackupSets.list(tracked: f.files).first { $0.kind == .beforeRestore }!
        expect(model.restoreShowFiles(undo, relaunch: {}), "the operator can go back without quitting first")
        for (i, file) in f.files.enumerated() { expectEqual(fsText(file), fsShowFile(i, "current"), "file \(i) is back") }
    }

    // Finding 2: after "quit and reopen" from a half-done restore the app opened on a mix of
    // files and said nothing.
    @MainActor static func testHalfDoneRestoreIsSaidAtTheNextLaunch() {
        let path = ShellPrefs.path
        fsClearHarnessPrefs(); RestoreJournal.clear()
        defer { SafeJSONFile.writesSuspended = false; RestoreJournal.clear(); fsClearHarnessPrefs() }
        graphicsWrite(fsShowFile(0, "older"), path)
        _ = try? BackupSets.create(.beforeImport, files: [path], now: Date(timeIntervalSince1970: 0))
        graphicsWrite(fsShowFile(0, "current"), path)
        let grades = SourceGradeFile.path
        let hadGrades = FileManager.default.fileExists(atPath: grades)
        if !hadGrades { graphicsWrite(fsShowFile(1, "current"), grades) }
        defer {
            let dir = (grades as NSString).deletingLastPathComponent, base = (grades as NSString).lastPathComponent
            for name in (try? FileManager.default.contentsOfDirectory(atPath: dir)) ?? []
            where name.hasPrefix(base + ".") || (!hadGrades && name == base) {
                try? FileManager.default.removeItem(atPath: dir + "/" + name)
            }
        }
        // A two-file set whose second swap (and the rollback) fails.
        let older = graphicsTempDir() + "/older-grades.json"
        graphicsWrite(fsShowFile(1, "older"), older)
        var set = BackupSets.list(tracked: [path]).first { $0.kind == .beforeImport }!
        set.files = [set.files[0], BackupFile(original: grades, backup: older)]
        let first = AppModel()
        var calls = 0
        first.restorePlaceForTesting = { from, to in
            calls += 1
            if calls >= 2 { throw CocoaError(.fileWriteOutOfSpace) }
            try BackupSets.place(from, at: to)
        }
        expect(!first.restoreShowFiles(set, relaunch: {}), "the restore stops half way")
        guard let entry = RestoreJournal.read() else { expect(false, "the half-done state is on disk"); return }
        // Quit and reopen: a new process starts with saving on and reads the record.
        SafeJSONFile.writesSuspended = false
        BackupSets.madeThisSession = []
        let second = AppModel()
        second.noteHalfDoneRestoreAtStartup()
        let sentence = AppModel.restoreHalfDoneAtStartup(entry)
        expect(second.startupFileNotices.contains(sentence), "the next launch says the files are a mix")
        expect(sentence.contains("\"Before restore\" (\(BackupSets.displayDate(entry.date)))"), "and names the set, by date")
        expect(BackupSets.madeThisSession.contains(entry.setId), "the named set cannot be pruned while the notice stands")
        second.dismissStartupFileNotices()
        expect(second.startupFileNotices.contains(sentence), "Dismiss alone does not clear it")
        let third = AppModel()
        third.noteHalfDoneRestoreAtStartup()
        expect(third.startupFileNotices.contains(sentence), "it is said again on the launch after that")
        third.keepFilesAfterHalfDoneRestore()
        expect(third.startupFileNotices.isEmpty, "keeping the files knowingly clears it")
        let fourth = AppModel()
        fourth.noteHalfDoneRestoreAtStartup()
        expect(fourth.startupFileNotices.isEmpty, "for good")
        // Restoring the named set after reopening clears it as well.
        try? RestoreJournal.write(entry)
        let fifth = AppModel()
        fifth.applyRestoredPrefs(ShellPrefs.load())
        fifth.noteHalfDoneRestoreAtStartup()
        let undo = BackupSets.list(tracked: [path, grades]).first { $0.id == entry.setId }!
        expect(fifth.restoreShowFiles(undo, relaunch: {}), "restoring \"Before restore\" after reopening works")
        expectEqual(fsText(path), fsShowFile(0, "current"), "the settings are back")
        expect(RestoreJournal.read() == nil, "the record is gone")
        expect(!fifth.startupFileNotices.contains(sentence), "and so is the notice")
    }

    // The app dying mid-swap (crash, power cut) leaves the same mix; the record is written
    // before the first file is swapped, so the next launch knows.
    @MainActor static func testCrashMidRestoreIsSaidAtTheNextLaunch() {
        RestoreJournal.clear()
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: f.files, now: Date(timeIntervalSince1970: 0))
        for (i, file) in f.files.enumerated() { graphicsWrite(fsShowFile(i, "current"), file) }
        let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        let journal = f.dir + "/show-files-restore.json"
        defer { SafeJSONFile.writesSuspended = false }
        var seenDuringSwap: HalfDoneRestore?
        _ = try? BackupSets.restore(set, journalPath: journal, place: { from, to in
            if seenDuringSwap == nil { seenDuringSwap = RestoreJournal.read(journal) }
            try BackupSets.place(from, at: to)
        })
        let undo = BackupSets.list(tracked: f.files).first { $0.kind == .beforeRestore }
        expect(seenDuringSwap != nil, "the record is on disk before the first file is swapped")
        expectEqual(seenDuringSwap?.setId, undo?.id, "and names the Before restore set")
        expect(RestoreJournal.read(journal) == nil, "a restore that finished leaves no record")
        // The process dies after the first file: the record stays, and the next launch reads a mix.
        SafeJSONFile.writesSuspended = false
        for (i, file) in f.files.enumerated() { graphicsWrite(fsShowFile(i, "work"), file) }
        struct Died: Error {}
        var calls = 0
        _ = try? BackupSets.restore(set, journalPath: journal, place: { from, to in
            calls += 1
            if calls == 2 { throw Died() }
            if calls > 2 { throw Died() }          // the "rollback" never ran: the process was gone
            try BackupSets.place(from, at: to)
        })
        guard let left = RestoreJournal.read(journal) else { expect(false, "the record survives"); return }
        expect(RestoreJournal.stillMixed(left, tracked: f.files), "and the files are known to be a mix")
    }

    // A record left by a restore that died before changing any file says nothing at launch.
    @MainActor static func testRestoreRecordWithNothingChangedIsSilent() {
        let path = ShellPrefs.path
        fsClearHarnessPrefs(); RestoreJournal.clear()
        defer { RestoreJournal.clear(); fsClearHarnessPrefs() }
        graphicsWrite(fsShowFile(0, "current"), path)
        guard let undo = try? BackupSets.create(.beforeRestore, files: [path]) else { expect(false, "set made"); return }
        try? RestoreJournal.write(HalfDoneRestore(setId: undo.id, date: undo.date))
        let model = AppModel()
        model.noteHalfDoneRestoreAtStartup()
        expect(model.startupFileNotices.isEmpty, "no file changed: nothing to say")
        expect(RestoreJournal.read() == nil, "and the record is cleared")
    }

    // If the record cannot be written, nothing is swapped: a restore must never be able to
    // stop half way without the next launch knowing.
    static func testRestoreRefusedWhenTheRecordCannotBeWritten() {
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: f.files, now: Date(timeIntervalSince1970: 0))
        for (i, file) in f.files.enumerated() { graphicsWrite(fsShowFile(i, "current"), file) }
        let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        defer { SafeJSONFile.writesSuspended = false }
        let blocker = f.dir + "/not-a-folder"
        graphicsWrite("x", blocker)
        expect((try? BackupSets.restore(set, journalPath: blocker + "/show-files-restore.json")) == nil, "refused")
        for (i, file) in f.files.enumerated() { expectEqual(fsText(file), fsShowFile(i, "current"), "file \(i) untouched") }
        expect(!SafeJSONFile.writesSuspended, "saving goes on")
    }

    // Finding 3: ndiOutput (and scenes, layers, slots) still threw on a wrong-typed value,
    // and the shape check made that whole-file damage.
    static func testWrongTypedNestedValuesAreNotDamage() {
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"""
        {"version":1,"joinMeetingId":"7",
         "ndiOutput":{"enabled":"yes","programName":"Studio A","groupName":7},
         "scenes":[{"id":"s1","name":"Wide","layout":5,
                    "layers":[{"id":"l1","x":"left","width":0.5,"opacity":null,"slotId":"two"}]}],
         "showInputSlots":[{"slotId":2,"kind":"capture","sourceId":"cam","inShow":"yes"}]}
        """#, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "one wrong-typed value inside a nested object is not damage")
        let p = load.prefs
        expectEqual(p.ndiOutput?.programName, "Studio A", "the readable NDI value is kept")
        expectEqual(p.ndiOutput?.enabled, false, "the unreadable one takes its default")
        expectEqual(p.ndiOutput?.groupName, "public", "the unreadable one takes its default")
        expectEqual(p.scenes.first?.name, "Wide", "the scene is kept")
        expectEqual(p.scenes.first?.layout, PersistedScene().layout, "its unreadable value takes the default")
        expectEqual(p.scenes.first?.layers.first?.width, 0.5, "the layer keeps what it could read")
        expectEqual(p.scenes.first?.layers.first?.x, PersistedLayer().x, "and defaults what it could not")
        expectEqual(p.showInputSlots?.first?.sourceId, "cam", "the slot is kept")
    }

    static func testSceneStructureDamageIsStillDamage() {
        let rows: [(String, String)] = [
            (#"{"version":1,"scenes":[{"id":"s1"},7]}"#, "a scene that is not an object"),
            (#"{"version":1,"scenes":[{"id":"s1","layers":"none"}]}"#, "layers that are not a list"),
            (#"{"version":1,"scenes":[{"id":"s1","layers":[{"id":"l1"},3]}]}"#, "a layer that is not an object"),
            (#"{"version":1,"ndiOutput":[1]}"#, "ndiOutput that is not an object"),
            (#"{"version":1,"scenes":[{"id":7,"name":"Wide"}]}"#, "a scene whose id cannot be read"),
            (#"{"version":1,"showInputSlots":[{"slotId":"two","kind":"capture"}]}"#, "a slot whose number cannot be read"),
        ]
        for (text, what) in rows {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(text, path)
            expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "\(what) is damage, not a silent drop")
        }
    }

    // Finding 4: a second copy of the app starting swept the first one's staged restore copy.
    static func testLiveInstanceStagedCopyIsNotSwept() {
        let root = graphicsTempDir()
        let fm = FileManager.default
        func folder(_ name: String, age: TimeInterval = 0) -> String {
            let path = root + "/" + name
            try? fm.createDirectory(atPath: path, withIntermediateDirectories: true)
            graphicsWrite("x", path + "/0-f.json.bak")
            if age > 0 { try? fm.setAttributes([.modificationDate: Date(timeIntervalSinceNow: -age)], ofItemAtPath: path) }
            return path
        }
        let live = folder("corevideo-restore-p4242-" + UUID().uuidString.lowercased())
        let dead = folder("corevideo-restore-p4343-" + UUID().uuidString.lowercased())
        let own = folder("corevideo-restore-p77-" + UUID().uuidString.lowercased())
        let liveAncient = folder("corevideo-restore-p4242-" + UUID().uuidString.lowercased(), age: 8 * 24 * 3600)
        let legacyNew = folder("corevideo-restore-" + UUID().uuidString.lowercased())
        let legacyOld = folder("corevideo-restore-" + UUID().uuidString.lowercased(), age: 2 * 3600)
        BackupSets.sweepStagingFolders(root: root, ownPid: 77, isAlive: { $0 == 4242 })
        expect(fm.fileExists(atPath: live), "a running instance's staged copy is left alone")
        expect(!fm.fileExists(atPath: dead), "one whose owner has exited is swept")
        expect(!fm.fileExists(atPath: own), "one carrying this process's own (reused) pid is swept: nothing is staged at launch")
        expect(!fm.fileExists(atPath: liveAncient), "a week-old one is swept whoever owns the pid now")
        expect(fm.fileExists(atPath: legacyNew), "one with no owner in its name is kept while it is fresh")
        expect(!fm.fileExists(atPath: legacyOld), "and swept once it is an hour old")
        // What stage() makes carries this process's pid.
        let f = fsUpgradeFiles()
        _ = try? BackupSets.create(.beforeImport, files: [f.files[0]], now: Date(timeIntervalSince1970: 0))
        let set = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        guard let staged = try? BackupSets.stage(set) else { expect(false, "stages"); return }
        defer { BackupSets.discard(staged) }
        expect((staged.directory as NSString).lastPathComponent.hasPrefix("corevideo-restore-p\(getpid())-"), "the staged folder names its owner")
        BackupSets.sweepStagingFolders(root: (staged.directory as NSString).deletingLastPathComponent, ownPid: getpid() &+ 1)
        expect(fm.fileExists(atPath: staged.directory), "another instance's launch sweep leaves this live process's copy")
    }

    // Own pass: the graphics document is a show file, but its save ignored the pause, so
    // after a restore (or a half-done one) a graphics edit could be written over it.
    static func testGraphicsSaveIsHeldWhilePaused() {
        let path = graphicsTempDir() + "/graphics/default.json"
        let store = GraphicsDocumentStore(path: path)
        let load = store.load()
        defer { SafeJSONFile.writesSuspended = false }
        SafeJSONFile.writesSuspended = true
        var refusal = ""
        do { try store.save(load.document) } catch { refusal = GraphicsDocumentStore.message(error) }
        expectEqual(refusal, GraphicsDocumentStore.savingPaused, "refused, and says why")
        expect(!FileManager.default.fileExists(atPath: path), "nothing was written")
        SafeJSONFile.writesSuspended = false
        expect((try? store.save(load.document)) != nil, "saves again once saving is on")
    }

    // Own pass: a flush that failed (cancelled quit, refused restore) ended the grade
    // retries although the bar says "It keeps trying".
    @MainActor static func testFailedGradeFlushKeepsRetrying() {
        let dir = graphicsTempDir()
        let blocked = dir + "/blocked"
        graphicsWrite("x", blocked)                                  // a file where the folder should be
        let store = SourceGradeStore(send: { _ in [:] }, filePath: blocked + "/source-grades.json", saveDelay: 0)
        store.saveRetryDelay = 0.05
        var results: [Bool] = []
        store.onSaveResult = { results.append($0) }
        expect(!store.flush(), "the flush fails")
        try? FileManager.default.removeItem(atPath: blocked)
        RunLoop.main.run(until: Date().addingTimeInterval(0.4))
        expectEqual(results.last, true, "the write is retried and lands once the disk allows it")
    }
}
