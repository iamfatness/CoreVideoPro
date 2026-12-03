// SafeJSONFile — last-good backup and damaged-file retention for the JSON
// stores (shell-preferences.json, source-grades.json). One small routine:
//   load: primary, else `<path>.bak`, with a status the shell can tell the operator.
//   save: the primary is rotated into `.bak` only while it is still usable; a
//         damaged primary is moved aside (never overwritten, never deleted).
// Under the harness callers pass temp paths; this type never chooses a path.

import Foundation

enum SafeFileLoadStatus: String { case loaded, missing, recovered, damaged, unreadable }

struct SafeFileLoad {
    var status: SafeFileLoadStatus
    var data: Data?
    var primaryFailure: SafeFileLoadStatus?
}

enum SafeJSONFile {
    /// Set while a restore swaps files: every save is refused until relaunch.
    static var writesSuspended = false

    static func load(path: String, isUsable: (Data) -> Bool) -> SafeFileLoad {
        let fm = FileManager.default
        let primaryExists = fm.fileExists(atPath: path)
        var primaryFailure: SafeFileLoadStatus?
        if primaryExists {
            if let data = fm.contents(atPath: path) {
                if isUsable(data) { return SafeFileLoad(status: .loaded, data: data, primaryFailure: nil) }
                primaryFailure = .damaged
            } else {
                primaryFailure = .unreadable
            }
        } else {
            primaryFailure = .missing
        }
        let backupPath = path + ".bak"
        let backupExists = fm.fileExists(atPath: backupPath)
        if let backup = fm.contents(atPath: backupPath), isUsable(backup) {
            return SafeFileLoad(status: .recovered, data: backup, primaryFailure: primaryFailure)
        }
        if !primaryExists && !backupExists {
            return SafeFileLoad(status: .missing, data: nil, primaryFailure: nil)
        }
        if primaryFailure == .unreadable {
            return SafeFileLoad(status: .unreadable, data: nil, primaryFailure: .unreadable)
        }
        // A missing primary with a damaged backup is damage too.
        return SafeFileLoad(status: .damaged, data: nil, primaryFailure: primaryFailure)
    }

    @discardableResult
    static func save(_ data: Data, path: String, isUsable: (Data) -> Bool, now: Date = Date()) -> Bool {
        if writesSuspended { return false }
        let fm = FileManager.default
        do {
            try fm.createDirectory(atPath: (path as NSString).deletingLastPathComponent,
                                   withIntermediateDirectories: true)
            if fm.fileExists(atPath: path) {
                if let current = fm.contents(atPath: path), isUsable(current) {
                    let tmp = path + ".bak.tmp"
                    try? fm.removeItem(atPath: tmp)
                    try fm.copyItem(atPath: path, toPath: tmp)
                    let backup = path + ".bak"
                    if fm.fileExists(atPath: backup) { try fm.removeItem(atPath: backup) }
                    try fm.moveItem(atPath: tmp, toPath: backup)
                } else {
                    // Damaged or unreadable: keep it aside, leave the good .bak alone.
                    var target = damagedPath(for: path, at: now)
                    var n = 2
                    let ext = (path as NSString).pathExtension
                    while fm.fileExists(atPath: target) {
                        let base = damagedPath(for: path, at: now)
                        let stem = ext.isEmpty ? base : String(base.dropLast(ext.count + 1))
                        target = stem + "-\(n)" + (ext.isEmpty ? "" : "." + ext)
                        n += 1
                    }
                    try fm.moveItem(atPath: path, toPath: target)
                }
            }
            try data.write(to: URL(fileURLWithPath: path), options: .atomic)
            return true
        } catch {
            return false
        }
    }

    static func stamp(_ date: Date) -> String {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.timeZone = TimeZone(identifier: "UTC")
        f.dateFormat = "yyyyMMddHHmmss"
        return f.string(from: date)
    }

    static func damagedPath(for path: String, at date: Date) -> String {
        let dir = (path as NSString).deletingLastPathComponent
        let name = (path as NSString).lastPathComponent as NSString
        let ext = name.pathExtension
        let stem = name.deletingPathExtension
        let file = "\(stem).damaged-\(stamp(date))" + (ext.isEmpty ? "" : "." + ext)
        return dir.isEmpty ? file : dir + "/" + file
    }
}
