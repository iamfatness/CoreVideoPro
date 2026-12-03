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
        ]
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
}
