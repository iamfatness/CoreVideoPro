// File-safety review round 6. Each case was written first and seen failing, except the
// round trip, which is the standing guard that the strict rule never rejects a file the
// app itself wrote. Temp directories only.

import Foundation

extension ShellTests {

    @MainActor
    static var fileSafetyReview6Cases: [(String, () -> Void)] {
        [
            ("file-safety/review6/the-record-never-removes-a-same-named-file-elsewhere", testRecordNeverRemovesASameNamedFileElsewhere),
            ("file-safety/review6/a-later-restore-adds-its-files-to-an-existing-record", testLaterRestoreAddsItsFilesToAnExistingRecord),
            ("file-safety/review6/everything-the-app-writes-loads-back-equal", testEverythingTheAppWritesLoadsBackEqual),
            ("file-safety/review6/the-self-check-instance-is-fully-populated", testSelfCheckInstanceIsFullyPopulated),
            ("file-safety/review6/wrong-typed-on-air-settings-are-damage", testWrongTypedOnAirSettingsAreDamage),
            ("file-safety/review6/lenient-sections-stay-lenient", testLenientSectionsStayLenient),
        ]
    }

    // Finding 1: the record's paths were accepted by FILE NAME, so a record naming
    // /anywhere/shell-preferences.json let an undo delete that file.
    static func testRecordNeverRemovesASameNamedFileElsewhere() {
        let f = fsUpgradeFiles()
        defer { SafeJSONFile.writesSuspended = false }
        let journal = f.dir + "/show-files-restore.json"
        let elsewhere = graphicsTempDir()
        let victims = [elsewhere + "/shell-preferences.json", elsewhere + "/source-grades.json", elsewhere + "/default.json"]
        for v in victims { graphicsWrite("someone else's", v) }
        try? FileManager.default.removeItem(atPath: f.files[2])
        guard let undo = try? BackupSets.create(.beforeRestore, files: [f.files[0], f.files[1]]) else { expect(false, "set made"); return }
        // The record also names a real added file, to show the undo still removes that one.
        graphicsWrite(fsShowFile(2, "added"), f.files[2])
        try? RestoreJournal.write(HalfDoneRestore(setId: undo.id, date: undo.date, added: victims + [f.files[2]], ownerPid: 0), journal)
        expect((try? BackupSets.restore(undo, journalPath: journal, showFiles: f.files)) != nil, "the undo runs")
        for v in victims { expectEqual(fsText(v), "someone else's", "\((v as NSString).lastPathComponent) in another folder is never removed") }
        expect(!FileManager.default.fileExists(atPath: f.files[2]), "the show file the restore added is removed")
        expect(!RestoreJournal.removable(victims[0], among: f.files), "a same-named path elsewhere is not removable")
        expect(RestoreJournal.removable(f.files[2], among: f.files), "the exact show-file path is")
    }

    // Finding 1b: with an earlier half-done record in place, a new restore's added files were
    // not recorded, so undoing could not remove them and the launch check could miss them.
    static func testLaterRestoreAddsItsFilesToAnExistingRecord() {
        let f = fsUpgradeFiles()
        defer { SafeJSONFile.writesSuspended = false }
        let journal = f.dir + "/show-files-restore.json"
        _ = try? BackupSets.create(.beforeImport, files: f.files, now: Date(timeIntervalSince1970: 0))
        let old = BackupSets.list(tracked: f.files).first { $0.kind == .beforeImport }!
        guard let first = try? BackupSets.create(.beforeRestore, files: [f.files[0], f.files[1]]) else { expect(false, "set made"); return }
        let earlier = HalfDoneRestore(setId: first.id, date: first.date, added: [], ownerPid: getpid())
        struct Full: Error {}
        func attempt(rollbackFails: Bool) {
            try? RestoreJournal.write(earlier, journal)
            try? FileManager.default.removeItem(atPath: f.files[2])              // the new restore will ADD the graphics document
            var calls = 0
            _ = try? BackupSets.restore(old, journalPath: journal, showFiles: f.files, place: { from, to in
                calls += 1
                if calls >= 2 { throw Full() }
                try BackupSets.place(from, at: to)
            }, remove: { path in
                if rollbackFails { throw Full() }
                try FileManager.default.removeItem(atPath: path)
            })
        }
        attempt(rollbackFails: true)
        expectEqual(RestoreJournal.read(journal)?.setId, first.id, "the record still names the first Before restore set")
        expectEqual(RestoreJournal.read(journal)?.added, [f.files[2]], "and now also the file the later restore added")
        SafeJSONFile.writesSuspended = false
        attempt(rollbackFails: false)
        expect(!FileManager.default.fileExists(atPath: f.files[2]), "a clean rollback removes the added file")
        expectEqual(RestoreJournal.read(journal)?.added, [], "and takes it back out of the record")
        expectEqual(RestoreJournal.read(journal)?.setId, first.id, "which is otherwise as it was")
    }

    // Finding 2: the guard that the strict rule never rejects a file the app itself wrote.
    static func testEverythingTheAppWritesLoadsBackEqual() {
        let dir = graphicsTempDir(); let path = dir + "/shell-preferences.json"
        let written = ShellPrefs.populatedForSelfCheck()
        expect(written.save(to: path), "the real save writes it")
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "what the app wrote is never damaged")
        expect(load.prefs == written, "and comes back equal, field for field")
        // A second save (which rotates the first into .bak through isUsable) and reload.
        expect(written.save(to: path), "saves again")
        expectEqual(ShellPrefs.loadWithResult(path: path).status, .loaded, "still loaded after the rotation")
        expect(fsText(path + ".bak") != nil, "the first save was usable, so it became the last good copy")
        expect(ShellPrefs.roundTripSelfCheck() == nil, "the self-check agrees")
        // Grades: the other operator file with its own rules.
        var grades = SourceGradeFile()
        var advanced = SourceColorGrade(); advanced.lut = "warm-film"; advanced.exposure = 12; advanced.contrast = -7
        advanced.saturation = 30; advanced.temperature = -40
        advanced.advanced = AdvancedGradeDocument()
        _ = grades.remember(advanced, key: "capture:cam-a")
        var plain = SourceColorGrade(); plain.lut = "punch"; plain.saturation = 5
        _ = grades.remember(plain, key: "zoom-person:ann-1")
        let gradesPath = dir + "/source-grades.json"
        expect((try? grades.save(to: gradesPath)) != nil, "the real grades save writes it")
        let back = SourceGradeFile.loadWithStatus(from: gradesPath)
        expectEqual(back.status, .loaded, "saved grades are never damaged")
        expect(back.notices.isEmpty, "no entry is dropped")
        expect(back.file == grades, "and they come back equal")
    }

    // The round trip only guards what the populated instance contains.
    static func testSelfCheckInstanceIsFullyPopulated() {
        let p = ShellPrefs.populatedForSelfCheck()
        let layers = p.scenes.flatMap(\.layers)
        expect(layers.contains { $0.slotId != nil && $0.mediaAssetId == nil }, "a slot layer")
        expect(layers.contains { $0.mediaAssetId != nil }, "a media layer")
        expect(p.scenes.contains { !$0.backgroundAssetId.isEmpty }, "a scene background")
        let tiles = p.scenes.compactMap(\.tiles).first
        expect(tiles?.overrides.values.contains { $0.rect != nil && $0.z != nil } == true, "a Tiles override with a rect and an order")
        expect(tiles?.manualSlots.contains { $0 == nil } == true, "a null manual slot")
        expect(tiles?.manualSlots.contains { $0 != nil } == true, "a filled manual slot")
        expect(tiles?.excludedSourceIds.isEmpty == false && tiles?.omittedSourceIds.isEmpty == false, "excluded and omitted sources")
        expect(tiles?.membershipMode != nil && tiles?.boundMeetingId != nil, "the optional Tiles strings")
        let d = p.streamDestinations
        expect(d?.rtmpEnabled == false && d?.srtEnabled == true && d?.hlsEnabled == true, "a destination of each kind, away from the defaults")
        expect(d?.srtHost.isEmpty == false && d?.hlsPlaylistUrl.isEmpty == false && d?.srtStreamId.isEmpty == false, "with their addresses")
        expect((p.capturePairings?.count ?? 0) >= 2 && p.capturePairings?.contains { $0.sourceKey == nil } == true, "pairings with and without a source key")
        expect((p.chromaKeys?.count ?? 0) >= 2 && p.chromaKeys?.contains { $0.sourceKey == nil } == true, "chroma keys with and without a source key")
        expect((p.slotDropoutPolicies?.count ?? 0) >= 2, "dropout policies")
        expect((p.showInputSlots?.count ?? 0) >= 2, "show input slots")
        expect(p.overlays != OverlaysState() && p.automation != nil, "overlays away from the defaults")
        // Every optional top-level field is set: a nil would leave that section unguarded.
        let unset = Mirror(reflecting: p).children.filter { child in
            Mirror(reflecting: child.value).displayStyle == .optional && Mirror(reflecting: child.value).children.isEmpty
        }.compactMap(\.label)
        expectEqual(unset, [], "no optional field of the populated instance is nil")
    }

    // Finding 3 (controller ruling): overlay visibility, logo bug asset, lower-third position,
    // the Program grade, mastering params, NDI names and the canvas follow the on-air rule.
    static func testWrongTypedOnAirSettingsAreDamage() {
        let rows: [(String, String)] = [
            (#""lowerThirdPosition":5"#, "the lower-third position"),
            (#""logoBugAssetId":7"#, "the logo bug asset"),
            (#""colorGrade":"warm""#, "a Program grade that is not a list"),
            (#""colorGrade":[1,"a",3,4]"#, "a Program grade value"),
            (#""canvasWidth":"wide""#, "the canvas width"),
            (#""canvasHeight":1080.5"#, "the canvas height"),
            (#""canvasFps":"sixty""#, "the canvas frame rate"),
            (#""overlays":{"captionsEnabled":"yes"}"#, "captions on/off"),
            (#""overlays":{"defaultOverlayBehavior":5}"#, "the default overlay behaviour"),
            (#""masteringCurrent":{"targetLufs":"loud"}"#, "a mastering value"),
            (#""masteringCompareA":{"enabled":"yes"}"#, "a compare-slot mastering value"),
            (#""masteringCompareB":{"limiterEnabled":1}"#, "a compare-slot mastering flag"),
            (#""masteringUserPresets":[{"id":"u1","name":"Sunday","settings":{"ceilingDbfs":"x"}}]"#, "a user preset's mastering value"),
            (#""masteringUserPresets":[{"id":"u1","name":"Sunday","settings":5}]"#, "a user preset's settings"),
            (#""ndiOutput":{"programName":5}"#, "the NDI program name"),
            (#""ndiOutput":{"groupName":7}"#, "the NDI group name"),
        ]
        for (field, what) in rows {
            let path = graphicsTempDir() + "/shell-preferences.json"
            graphicsWrite(#"{"version":1,\#(field)}"#, path)
            expectEqual(ShellPrefs.loadWithResult(path: path).status, .damaged, "\(what) with the wrong type is damage")
        }
    }

    static func testLenientSectionsStayLenient() {
        let path = graphicsTempDir() + "/shell-preferences.json"
        graphicsWrite(#"""
        {"version":1,"joinMeetingId":"7",
         "lowerThirdPosition":null,"canvasWidth":null,
         "automation":{"lowerThirdsEnabled":"yes","panelParticipantThreshold":4},
         "sourcesWorkspace":{"showType":"no","showAudio":false},
         "multiviewOverlays":{"showLabels":5,"showClock":true},
         "recordingProfile":{"width":"wide","height":720},
         "streamEncoder":{"bFrames":"none","rateControl":"vbr"},
         "virtualCamera":{"enabled":"yes","deviceName":"Cam"},
         "overlays":{"brandName":5,"buildInMs":"fast","brandColor":7,"captionsEnabled":true},
         "masteringUserPresets":[{"id":"u1","name":5}],
         "masteringCurrent":{"enabled":true},
         "ndiOutput":{"enabled":"yes","programName":"Studio A"}}
        """#, path)
        let load = ShellPrefs.loadWithResult(path: path)
        expectEqual(load.status, .loaded, "an unreadable value in a lenient section, a missing key or null is not damage")
        let p = load.prefs
        expectEqual(p.lowerThirdPosition, "lower-left", "null counts as missing")
        expectEqual(p.automation?.panelParticipantThreshold, 4, "automation keeps what it could read")
        expectEqual(p.sourcesWorkspace?.showAudio, false, "the Sources columns keep what they could read")
        expectEqual(p.multiviewOverlays?.showClock, true, "the multiview toggles keep what they could read")
        expectEqual(p.recordingProfile?.height, 720, "the recording profile keeps what it could read")
        expectEqual(p.streamEncoder?.rateControl, "vbr", "the encoder keeps what it could read")
        expectEqual(p.virtualCamera?.deviceName, "Cam", "the virtual camera keeps what it could read")
        expectEqual(p.overlays?.captionsEnabled, true, "overlays keep the readable flag")
        expectEqual(p.overlays?.brandName, OverlaysState().brandName, "an unreadable brand name takes its default")
        expectEqual(p.masteringUserPresets?.first?.name, "", "an unreadable preset name takes its default")
        expectEqual(p.masteringCurrent?.enabled, true, "mastering with missing values loads")
        expectEqual(p.ndiOutput?.programName, "Studio A", "the NDI names are kept")
        expectEqual(p.ndiOutput?.enabled, false, "an unreadable NDI on/off takes its default")
    }
}
