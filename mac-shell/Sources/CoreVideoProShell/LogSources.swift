// C19 Lane A: the one registry of log files, and the bounded writer behind them.
//
// Every log path in the shell is spelled here and nowhere else (the test
// `c19-logs/log-paths-only-in-registry` fails if another source file opens one).
// A new log is added by adding a LogSource; exporters read through LogExport.
//
// Writes never run on the caller: CoreLog and ShellLog queue each line to one serial
// utility queue, so the main thread and the on-air path never wait on the disk.

import Foundation

/// A port of native-shell/CoreVideoPro.MediaCore/Services/BoundedLogFile.cs, safe for two app
/// instances on the same files: every write opens the log O_APPEND under an advisory flock on a
/// separate `<log>.lock` file (a lock on the log itself would be lost when a rollover replaces
/// the file), and a rollover writes a temp file and renames it into place, never truncating.
enum BoundedLog {
    static let defaultMaxBytes = 8 * 1024 * 1024
    static let maxEntryBytes = 1024 * 1024

    private static func stamp() -> String { ISO8601DateFormatter().string(from: Date()) }

    private static func writeAll(_ fd: Int32, _ data: Data) -> Bool {
        data.withUnsafeBytes { raw in
            var offset = 0
            while offset < raw.count {
                let n = write(fd, raw.baseAddress! + offset, raw.count - offset)
                if n < 0 { if errno == EINTR { continue }; return false }
                offset += n
            }
            return true
        }
    }

    /// Runs `body` holding the exclusive lock for `path`. `blocking: false` gives up (nil) if held.
    static func locked<T>(_ path: String, blocking: Bool = true, _ body: () -> T) -> T? {
        let lock = open(path + ".lock", O_RDWR | O_CREAT | O_CLOEXEC, 0o600)
        guard lock >= 0 else { return nil }
        defer { close(lock) }   // closing drops the flock
        if flock(lock, blocking ? LOCK_EX : LOCK_EX | LOCK_NB) != 0 { return nil }
        return body()
    }

    /// Appends `text` as-is (callers include their own newline). An entry over `maxEntryBytes`
    /// is dropped whole behind a size-only marker (never a fragment of a record). When the file
    /// would pass `maxBytes`, the newest `maxBytes / 2` bytes are kept from a record boundary
    /// behind a counts-and-time marker. Never throws.
    static func append(path: String, text: String, maxBytes: Int = defaultMaxBytes) {
        var entry = Data(text.utf8)
        if entry.isEmpty { return }
        if entry.count > maxEntryBytes {
            entry = Data("[log-oversized] entry of \(entry.count) bytes dropped at \(stamp())\n".utf8)
        }
        _ = locked(path) {
            let fd = open(path, O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC, 0o600)
            guard fd >= 0 else { return }
            defer { close(fd) }
            var info = stat()
            guard fstat(fd, &info) == 0 else { return }
            let size = Int(info.st_size)
            if size + entry.count <= maxBytes { _ = writeAll(fd, entry); return }
            // Roll over: keep the newest half from a record boundary.
            let keep = min(size, maxBytes / 2)
            var kept = Data(count: keep)
            let got = kept.withUnsafeMutableBytes { pread(fd, $0.baseAddress, keep, off_t(size - keep)) }
            guard got == keep else { return }
            if keep < size {
                var previous: UInt8 = 0
                let startsLine = pread(fd, &previous, 1, off_t(size - keep - 1)) == 1 && previous == 0x0A
                if !startsLine {
                    if let nl = kept.firstIndex(of: 0x0A) { kept = kept.suffix(from: kept.index(after: nl)) } else { kept = Data() }
                }
            }
            // Counts and a time only: no log content in the marker.
            var out = Data("[log-rollover] older entries removed; retained newest \(kept.count) bytes at \(stamp())\n".utf8)
            out.append(kept)
            out.append(entry)
            let temp = path + ".tmp"
            let tfd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0o600)
            guard tfd >= 0 else { return }
            let ok = writeAll(tfd, out)
            close(tfd)
            if ok && rename(temp, path) == 0 { return }
            unlink(temp)
        }
    }

    /// Replaces `previousPath` with the file at `path` when it exists and is non-empty.
    /// An empty or missing current file leaves the previous one alone.
    static func rotate(path: String, previousPath: String) -> Bool {
        locked(path) {
            let fm = FileManager.default
            guard let size = (try? fm.attributesOfItem(atPath: path))?[.size] as? NSNumber, size.intValue > 0 else { return false }
            try? fm.removeItem(atPath: previousPath)
            do { try fm.moveItem(atPath: path, toPath: previousPath); return true } catch { return false }
        } ?? false
    }
}

/// One launch's claim on the core log. The first live instance holds an exclusive flock on
/// `<core log>.instance` for its lifetime and is the only one that rotates; a second instance
/// (nothing enforces a single instance, issue #1312) appends to the current files and says so.
enum LogSession {
    struct Handle { let primary: Bool; let fd: Int32 }

    static let secondInstanceLine = "log: another CoreVideo Pro is running; this one does not rotate the core log"

    static func begin(directory: String, on queue: DispatchQueue? = nil) -> Handle {
        let core = LogSources.source("core", directory: directory), previous = LogSources.source("core-previous", directory: directory)
        let fd = open(core.path + ".instance", O_RDWR | O_CREAT | O_CLOEXEC, 0o600)
        let primary = fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0
        if !primary && fd >= 0 { close(fd) }
        let work = {
            if primary {
                _ = BoundedLog.rotate(path: core.path, previousPath: previous.path)
            } else {
                BoundedLog.append(path: core.path, text: "\(ISO8601DateFormatter().string(from: Date())) \(secondInstanceLine)\n")
            }
        }
        if let queue { queue.async(execute: work) } else { work() }
        return Handle(primary: primary, fd: primary ? fd : -1)
    }

    static func end(_ handle: Handle) { if handle.fd >= 0 { close(handle.fd) } }
}

/// What a redactor can know about a log. The current session's held secrets are in the
/// literal list; a previous session's are not, so its log can only be pattern-redacted.
enum LogRedactionScope: Equatable {
    case currentSessionLiterals
    case patternsOnly
}

struct LogSource: Equatable {
    let id: String
    let path: String
    let bundleEntry: String
    let previousSession: Bool
    /// True only for a log that is truncated or rotated at every launch, so it holds this session only.
    let resetsEveryLaunch: Bool
    let redactionScope: LogRedactionScope

    /// The default for a new source is the conservative scope. A source can claim
    /// current-session literals only if it resets at every launch and is not a previous session.
    init(id: String, path: String, bundleEntry: String, previousSession: Bool = false,
         resetsEveryLaunch: Bool = false, redactionScope: LogRedactionScope = .patternsOnly) {
        self.id = id
        self.path = path
        self.bundleEntry = bundleEntry
        self.previousSession = previousSession
        self.resetsEveryLaunch = resetsEveryLaunch
        self.redactionScope = (!previousSession && resetsEveryLaunch) ? redactionScope : .patternsOnly
    }
}

enum LogSources {
    static let defaultDirectory: String = StateRoot.current.logs

    static func all(directory: String = defaultDirectory) -> [LogSource] {
        [
            LogSource(id: "shell", path: directory + "/CoreVideoPro-shell.log", bundleEntry: "shell-log-tail.txt"),
            LogSource(id: "core", path: directory + "/CoreVideoPro-core.log", bundleEntry: "core-log-tail.txt",
                      resetsEveryLaunch: true, redactionScope: .currentSessionLiterals),
            LogSource(id: "core-previous", path: directory + "/CoreVideoPro-core.previous.log",
                      bundleEntry: "core-previous-log-tail.txt", previousSession: true),
        ]
    }

    static func source(_ id: String, directory: String = defaultDirectory) -> LogSource {
        all(directory: directory).first { $0.id == id }!
    }
}

enum LogExport {
    /// The only function in the shell that opens a log for export.
    static func tail(_ source: LogSource, maxBytes: Int) -> LogTail.Tail? {
        LogTail.read(path: source.path, maxBytes: maxBytes)
    }
}

/// Core stderr mirror. One serial queue keeps lines ordered and off the caller.
enum CoreLog {
    private static let queue = DispatchQueue(label: "us.iamfatness.corevideopro.corelog", qos: .utility)
    private static let lock = NSLock()
    private static var directory: String?   // nil until startSession; the harness never sets the default
    private static var started = false
    private static var session: LogSession.Handle?

    static var path: String { LogSources.source("core").path }

    /// Rotates the current core log to `core-previous` once per process, when it is
    /// non-empty and this is the only live instance (false for a second instance, which appends). Under the harness the default directory is refused (false, no file access).
    @discardableResult
    static func startSession(directory dir: String = LogSources.defaultDirectory) -> Bool {
        if ShellHarness.isActive && dir == LogSources.defaultDirectory { return false }
        lock.lock()
        if started && directory == dir { lock.unlock(); return false }
        started = true
        directory = dir
        lock.unlock()
        // The instance claim is instant; the rotation itself runs on the log queue, ahead of any write.
        let handle = LogSession.begin(directory: dir, on: queue)
        lock.lock(); session = handle; lock.unlock()
        return handle.primary
    }

    static func write(_ line: String) {
        lock.lock()
        let dir = directory ?? (ShellHarness.isActive ? nil : LogSources.defaultDirectory)
        lock.unlock()
        guard let dir else { return }
        let target = LogSources.source("core", directory: dir).path
        queue.async { BoundedLog.append(path: target, text: line + "\n") }
    }

    /// Waits for queued writes (tests).
    static func flush() { queue.sync {} }

    static func endSessionForTests() {
        flush()
        lock.lock()
        if let session { LogSession.end(session) }
        session = nil; directory = nil; started = false
        lock.unlock()
    }
}

// Always-on file log: LaunchServices launches have no attached stdout, which made
// GUI sessions undiagnosable. Continuous (not rotated) and capped.
enum ShellLog {
    private static let queue = DispatchQueue(label: "us.iamfatness.corevideopro.shelllog", qos: .utility)
    private static let harnessLock = NSLock()
    nonisolated(unsafe) private static var capturedHarnessLines: [String] = []

    /// Harness runs only: the lines written this process (bounded), so tests can assert them.
    static var harnessLines: [String] {
        harnessLock.lock()
        defer { harnessLock.unlock() }
        return capturedHarnessLines
    }

    static func clearHarnessLines() {
        harnessLock.lock()
        defer { harnessLock.unlock() }
        capturedHarnessLines.removeAll()
    }

    static var path: String { LogSources.source("shell").path }

    static func write(_ message: String) {
        let line = "\(Date()) \(message)\n"
        print("shell: \(message)")
        // The in-binary harness must never touch the operator's real log.
        // Cached harness predicate (tests AND selfcheck), not an env read per line.
        if ShellHarness.isActive {
            harnessLock.lock()
            defer { harnessLock.unlock() }
            capturedHarnessLines.append(message)
            if capturedHarnessLines.count > 2000 { capturedHarnessLines.removeFirst(capturedHarnessLines.count - 2000) }
            return
        }
        let target = path
        queue.async { BoundedLog.append(path: target, text: line) }
    }
}
