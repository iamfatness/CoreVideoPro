// The shell launches its media core (and the camera probe runs it) only when the core's code signature is
// valid, from the SAME Team ID as this running shell, under a Developer ID requirement. The team comes from
// this process's own signature after a DYNAMIC validity check of itself; a shipped shell that is not validly
// signed, has no team, or hits any Security.framework error refuses (fail closed). Only a developer build
// (no COREVIDEO_RELEASE) skips the check. The core checks every helper it starts the same way
// (native/src/modules/HelperSignature.h).
//
// Every check passes kSecCSNoNetworkAccess (an offline show Mac or a stalled OCSP host never blocks a
// launch) and runs under a 5 s deadline on a worker (a timeout refuses with code H-timeout-5000). Verified
// once per path per process, cached by file identity (device, inode, size, mtime, ctime), one verification
// at a time. Never on the main thread: the bridge launches on its state queue; the camera probe's main-
// thread quick read uses only a cached verdict and a team warmed off the main thread at launch.
//
// What this check gives, exactly: it defeats a core replaced ON DISK by something not signed by this app's
// team. It does NOT defeat a same-user process racing the launch: the shell's launch of the core and the
// camera probe are FILE checks only (no pid check), so a writer of the core's folder can swap the file
// between the check and the exec; nor root, nor the same user replacing the whole app with a copy signed by
// someone else. Every refusal writes ONE log line (stage, OSStatus number and text, bundle-relative name)
// and the operator sentence ends with "(code H-<stage>-<status>)".

import Foundation
import Security

enum HelperSignature {
    enum Verdict: Equatable { case valid, wrongTeam, unsigned, invalid }

    /// A verdict with the OSStatus that produced it (0 when not from Security.framework).
    struct Outcome: Equatable {
        var verdict: Verdict
        var status: Int32 = 0
        static let valid = Outcome(verdict: .valid)
        static let wrongTeam = Outcome(verdict: .wrongTeam, status: Int32(errSecCSReqFailed))
        static let unsigned = Outcome(verdict: .unsigned, status: Int32(errSecCSUnsigned))
        static let invalid = Outcome(verdict: .invalid)
    }

    struct Identity: Equatable {
        var device = 0, inode = 0, mtimeSec = 0, mtimeNsec = 0, ctimeSec = 0, ctimeNsec = 0, size = 0
        init() {}
        init(_ info: stat) {
            device = Int(info.st_dev); inode = Int(info.st_ino); size = Int(info.st_size)
            mtimeSec = Int(info.st_mtimespec.tv_sec); mtimeNsec = Int(info.st_mtimespec.tv_nsec)
            ctimeSec = Int(info.st_ctimespec.tv_sec); ctimeNsec = Int(info.st_ctimespec.tv_nsec)
        }
    }

    /// A verified helper: its resolved path (what to spawn) and the descriptor holding the verified inode
    /// open until the spawn has happened (the caller closes it). macOS has no fexecve: the spawn is by path.
    struct Verified {
        let resolvedPath: String
        let descriptor: Int32
        func close() { if descriptor >= 0 { Darwin.close(descriptor) } }
    }

    struct RefusalError: Error, Equatable { let sentence: String; init(_ sentence: String) { self.sentence = sentence } }

    // Seams (tests); production values below. The seam can only make a developer build stricter: a shipped
    // build is always shipped.
    nonisolated(unsafe) static var shippedForTesting: Bool? = nil
    nonisolated(unsafe) static var ownTeam: () -> String? = { runningTeam.team }
    nonisolated(unsafe) static var ownTeamStatus: () -> Int32 = { runningTeam.status }
    nonisolated(unsafe) static var check: (_ path: String, _ team: String) -> Outcome = realCheck
    nonisolated(unsafe) static var deadline: TimeInterval = 5

    private static let lock = NSLock()
    private static let verifyLock = NSLock()
    nonisolated(unsafe) private static var cache: [String: (Identity, Outcome)] = [:]
    nonisolated(unsafe) private static var teamWarmed = false

    static var shipped: Bool { RepositoryHarness.isReleaseBuild || (shippedForTesting ?? false) }

    // ── sentences and codes ───────────────────────────────────────────────────

    static func code(_ stage: String, _ status: Int64) -> String { " (code H-\(stage)-\(status))" }

    static let selfRefusalBase =
        "This copy of CoreVideo Pro is not signed by its developer and will not start its helpers; reinstall CoreVideo Pro."

    static func selfRefusalSentence(status: Int32) -> String { selfRefusalBase + code("self", Int64(status)) }

    static func refusalSentence(_ helperName: String, stage: String = "file", status: Int64 = 0) -> String {
        "CoreVideo Pro will not start \(helperName): its signature does not match this copy of CoreVideo Pro; reinstall CoreVideo Pro."
            + code(stage, status)
    }

    /// The bundle-relative name a log line uses (never an absolute path with a home folder).
    static func displayName(_ path: String) -> String {
        if let app = path.range(of: ".app/") {
            let prefix = path[..<app.lowerBound]
            let start = prefix.lastIndex(of: "/").map { path.index(after: $0) } ?? path.startIndex
            return String(path[start...])
        }
        return (path as NSString).lastPathComponent
    }

    static func securityMessage(_ status: Int32) -> String {
        guard status != 0, let text = SecCopyErrorMessageString(OSStatus(status), nil) else { return "-" }
        return text as String
    }

    static func logLine(stage: String, status: Int64, path: String) -> String {
        "helper-signature: refused stage=\(stage) status=\(status) (\(securityMessage(Int32(truncatingIfNeeded: status)))) helper=\(displayName(path))"
    }

    private static func refuse(_ helperName: String, stage: String, status: Int64, path: String) -> RefusalError {
        ShellLog.write(logLine(stage: stage, status: status, path: path))
        return RefusalError(refusalSentence(helperName, stage: stage, status: status))
    }

    // ── team ──────────────────────────────────────────────────────────────────

    /// A Team ID is exactly ten upper-case letters or digits; nothing else reaches a requirement string.
    static func plausibleTeam(_ team: String) -> Bool {
        team.count == 10 && team.unicodeScalars.allSatisfy { ("A"..."Z").contains($0) || ("0"..."9").contains($0) }
    }

    static func requirement(for team: String) -> String? {
        guard plausibleTeam(team) else { return nil }
        return "anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] exists and "
            + "certificate leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = \"\(team)\""
    }

    /// The print mode's line: nil when this shell may start helpers (or is a developer build).
    static var selfRefusal: String? {
        guard shipped else { return nil }
        guard let team = ownTeam(), plausibleTeam(team) else { return selfRefusalSentence(status: ownTeamStatus()) }
        return nil
    }

    /// Computes the team off the main thread at launch, so the main-thread quick read never does.
    static func warmTeamInBackground() {
        DispatchQueue.global(qos: .utility).async {
            _ = ownTeam()
            lock.lock(); teamWarmed = true; lock.unlock()
        }
    }

    // ── files ─────────────────────────────────────────────────────────────────

    static func identity(_ path: String) -> Identity? {
        var info = stat()
        guard stat(path, &info) == 0 else { return nil }
        return Identity(info)
    }

    private static func identity(descriptor: Int32) -> Identity? {
        var info = stat()
        guard fstat(descriptor, &info) == 0 else { return nil }
        return Identity(info)
    }

    private static func resolved(_ path: String) -> String? {
        var buffer = [CChar](repeating: 0, count: Int(PATH_MAX))
        return realpath(path, &buffer) != nil ? String(cString: buffer) : nil
    }

    /// Runs `body` on a worker; nil when it did not finish within `seconds`.
    static func withDeadline(_ seconds: TimeInterval, _ body: @escaping () -> Outcome) -> Outcome? {
        let done = DispatchSemaphore(value: 0)
        let box = OutcomeBox()
        DispatchQueue.global(qos: .userInitiated).async {
            box.set(body())
            done.signal()
        }
        return done.wait(timeout: .now() + seconds) == .success ? box.get() : nil
    }

    private final class OutcomeBox: @unchecked Sendable {
        private let lock = NSLock()
        private var value: Outcome?
        func set(_ outcome: Outcome) { lock.lock(); value = outcome; lock.unlock() }
        func get() -> Outcome? { lock.lock(); defer { lock.unlock() }; return value }
    }

    /// Opens the helper (resolved path, O_NOFOLLOW), verifies THAT file and accepts it only when the
    /// descriptor's identity before and after the check and the path's identity after it are all equal.
    /// Call off the main thread. `.success` with descriptor -1 = developer build (no check).
    static func acquire(path: String, helperName: String) -> Result<Verified, RefusalError> {
        guard shipped else { return .success(Verified(resolvedPath: path, descriptor: -1)) }  // developer build
        guard let team = ownTeam(), plausibleTeam(team) else {
            ShellLog.write(logLine(stage: "self", status: Int64(ownTeamStatus()), path: path))
            return .failure(RefusalError(selfRefusalSentence(status: ownTeamStatus())))  // fail closed
        }
        guard let real = resolved(path) else { return .failure(refuse(helperName, stage: "file", status: Int64(errno), path: path)) }
        let fd = open(real, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)
        guard fd >= 0, let before = identity(descriptor: fd) else {
            let error = errno
            if fd >= 0 { Darwin.close(fd) }
            return .failure(refuse(helperName, stage: "file", status: Int64(error), path: path))
        }
        // One verification at a time, never waited on past our own deadline.
        guard verifyLock.lock(before: Date().addingTimeInterval(deadline)) else {
            Darwin.close(fd)
            return .failure(refuse(helperName, stage: "timeout", status: Int64(deadline * 1000), path: path))
        }
        defer { verifyLock.unlock() }
        lock.lock()
        let cached = cache[real]
        lock.unlock()
        if let cached, cached.0 == before, identity(real) == before {
            if cached.1.verdict == .valid { return .success(Verified(resolvedPath: real, descriptor: fd)) }
            Darwin.close(fd)
            return .failure(refuse(helperName, stage: "file", status: Int64(cached.1.status), path: path))
        }
        let checker = check
        guard let outcome = withDeadline(deadline, { checker(real, team) }) else {
            Darwin.close(fd)
            return .failure(refuse(helperName, stage: "timeout", status: Int64(deadline * 1000), path: path))
        }
        let after = identity(descriptor: fd), pathNow = identity(real)
        guard after == before, pathNow == before else {
            Darwin.close(fd)  // swapped or changed while it was checked: refuse, cache nothing
            return .failure(refuse(helperName, stage: "file", status: Int64(errSecCSStaticCodeChanged), path: path))
        }
        lock.lock(); cache[real] = (before, outcome); lock.unlock()
        guard outcome.verdict == .valid else {
            Darwin.close(fd)
            return .failure(refuse(helperName, stage: "file", status: Int64(outcome.status), path: path))
        }
        return .success(Verified(resolvedPath: real, descriptor: fd))
    }

    /// nil = may launch (or the check does not apply); else the operator sentence.
    static func refusal(path: String, helperName: String) -> String? {
        switch acquire(path: path, helperName: helperName) {
        case .success(let verified): verified.close(); return nil
        case .failure(let error): return error.sentence
        }
    }

    /// The main-thread form: the cached verdict for the file as it is now, or nil when none (or the team was
    /// not yet warmed off the main thread): the caller then verifies in the background. `.some(nil)` = may launch.
    static func cachedVerdictOnly(path: String) -> String?? {
        guard shipped else { return .some(nil) }
        lock.lock(); let warmed = teamWarmed; lock.unlock()
        guard warmed || shippedForTesting != nil else { return nil }
        guard let team = ownTeam(), plausibleTeam(team) else { return .some(selfRefusalSentence(status: ownTeamStatus())) }
        _ = team
        guard let real = resolved(path), let id = identity(real) else { return nil }
        lock.lock(); defer { lock.unlock() }
        guard let cached = cache[real], cached.0 == id else { return nil }
        return .some(cached.1.verdict == .valid ? nil : refusalSentence("its media core", status: Int64(cached.1.status)))
    }

    static func resetForTesting() {
        lock.lock(); cache = [:]; lock.unlock()
        shippedForTesting = nil
        ownTeam = { runningTeam.team }
        ownTeamStatus = { runningTeam.status }
        check = realCheck
        deadline = 5
    }

    // ── Security.framework ────────────────────────────────────────────────────

    /// kSecCSNoNetworkAccess (CSCommon.h: 1 << 29), which the Swift overlay does not export by name.
    static let noNetworkAccess: UInt32 = 1 << 29
    private static let noNetwork = SecCSFlags(rawValue: noNetworkAccess)

    /// This shell's team after a DYNAMIC validity check of itself (no network), with the OSStatus.
    static let runningTeam: (team: String?, status: Int32) = {
        var code: SecCode?
        let copied = SecCodeCopySelf([], &code)
        guard copied == errSecSuccess, let code else { return (nil, copied) }
        let valid = SecCodeCheckValidity(code, noNetwork, nil)
        guard valid == errSecSuccess else { return (nil, valid) }
        var info: CFDictionary?
        let got = SecCodeCopySigningInformation(unsafeBitCast(code, to: SecStaticCode.self),
                                                SecCSFlags(rawValue: kSecCSSigningInformation), &info)
        guard got == errSecSuccess, let dict = info as? [String: Any] else { return (nil, got) }
        guard let team = dict[kSecCodeInfoTeamIdentifier as String] as? String, plausibleTeam(team) else {
            return (nil, errSecCSReqFailed)
        }
        return (team, 0)
    }()

    static func realCheck(_ path: String, _ team: String) -> Outcome {
        var code: SecStaticCode?
        let created = SecStaticCodeCreateWithPath(URL(fileURLWithPath: path) as CFURL, [], &code)
        guard created == errSecSuccess, let code else { return Outcome(verdict: .invalid, status: created) }
        var requirement: SecRequirement?
        guard let text = Self.requirement(for: team),
              SecRequirementCreateWithString(text as CFString, [], &requirement) == errSecSuccess, let requirement else {
            return Outcome(verdict: .invalid, status: errSecCSReqInvalid)
        }
        let flags = SecCSFlags(rawValue: kSecCSCheckAllArchitectures | kSecCSStrictValidate | noNetworkAccess)
        let status = SecStaticCodeCheckValidity(code, flags, requirement)
        switch status {
        case errSecSuccess: return .valid
        case errSecCSUnsigned: return Outcome(verdict: .unsigned, status: status)
        case errSecCSReqFailed: return Outcome(verdict: .wrongTeam, status: status)
        default: return Outcome(verdict: .invalid, status: status)
        }
    }
}
