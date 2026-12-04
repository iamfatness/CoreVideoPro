// The shell launches its media core (and the camera probe runs it) only when the core's code signature is
// valid and from the SAME Team ID as this running shell (review round 7). The team comes from the running
// process's own signature: no hard-coded team. An ad-hoc or unsigned running shell (a developer build), or
// any build without COREVIDEO_RELEASE, skips the check. The core does the same for every helper it starts
// (native/src/modules/HelperSignature.h), so no hop runs code nobody checked.
//
// Verified once per path per process, cached by file identity (device, inode, mtime, size) and verified
// again when that changes. Never on the main thread: the bridge launches on its state queue; the camera
// probe's main-thread quick read uses only a cached verdict and verifies in the background on a miss.
//
// Boundary, honestly: root, or the same user replacing the WHOLE app (this shell included) with a copy
// signed by someone else, is not stopped: the check compares against whoever signed the running shell.

import Foundation
import Security

enum HelperSignature {
    enum Verdict: Equatable { case valid, wrongTeam, unsigned, invalid }

    struct Identity: Equatable {
        var device = 0, inode = 0, mtimeSec = 0, mtimeNsec = 0, size = 0
    }

    // Seams (tests); production values below.
    nonisolated(unsafe) static var shippedForTesting: Bool? = nil
    nonisolated(unsafe) static var ownTeam: () -> String? = { runningTeamIdentifier }
    nonisolated(unsafe) static var check: (_ path: String, _ team: String) -> Verdict = realCheck

    private static let lock = NSLock()
    nonisolated(unsafe) private static var cache: [String: (Identity, Verdict)] = [:]

    static var shipped: Bool { shippedForTesting ?? RepositoryHarness.isReleaseBuild }

    static func refusalSentence(_ helperName: String) -> String {
        "CoreVideo Pro will not start \(helperName): its signature does not match this copy of CoreVideo Pro; reinstall CoreVideo Pro."
    }

    static func identity(_ path: String) -> Identity? {
        var info = stat()
        guard stat(path, &info) == 0 else { return nil }
        return Identity(device: Int(info.st_dev), inode: Int(info.st_ino), mtimeSec: Int(info.st_mtimespec.tv_sec),
                        mtimeNsec: Int(info.st_mtimespec.tv_nsec), size: Int(info.st_size))
    }

    /// nil = may launch (or the check does not apply); else the operator sentence. Verifies on a cache miss:
    /// call it off the main thread.
    static func refusal(path: String, helperName: String) -> String? {
        guard shipped, let team = ownTeam(), !team.isEmpty else { return nil }
        guard let id = identity(path) else { return refusalSentence(helperName) }
        lock.lock()
        if let cached = cache[path], cached.0 == id {
            lock.unlock()
            return cached.1 == .valid ? nil : refusalSentence(helperName)
        }
        lock.unlock()
        let verdict = check(path, team)
        lock.lock(); cache[path] = (id, verdict); lock.unlock()
        return verdict == .valid ? nil : refusalSentence(helperName)
    }

    /// The main-thread form: the cached verdict for the file as it is now, or nil when none (the caller
    /// then verifies in the background). `.some(nil)` = may launch.
    static func cachedVerdictOnly(path: String) -> String?? {
        guard shipped, let team = ownTeam(), !team.isEmpty else { return .some(nil) }
        _ = team
        guard let id = identity(path) else { return nil }
        lock.lock(); defer { lock.unlock() }
        guard let cached = cache[path], cached.0 == id else { return nil }
        return .some(cached.1 == .valid ? nil : refusalSentence("its media core"))
    }

    static func resetForTesting() {
        lock.lock(); cache = [:]; lock.unlock()
        shippedForTesting = nil
        ownTeam = { runningTeamIdentifier }
        check = realCheck
    }

    // ── Security.framework ────────────────────────────────────────────────────

    static let runningTeamIdentifier: String? = {
        var code: SecCode?
        guard SecCodeCopySelf([], &code) == errSecSuccess, let code else { return nil }
        var staticCode: SecStaticCode?
        guard SecCodeCopyStaticCode(code, [], &staticCode) == errSecSuccess, let staticCode else { return nil }
        var info: CFDictionary?
        guard SecCodeCopySigningInformation(staticCode, SecCSFlags(rawValue: kSecCSSigningInformation), &info) == errSecSuccess,
              let dict = info as? [String: Any] else { return nil }
        let team = dict[kSecCodeInfoTeamIdentifier as String] as? String
        return (team?.isEmpty ?? true) ? nil : team
    }()

    static func realCheck(_ path: String, _ team: String) -> Verdict {
        var code: SecStaticCode?
        guard SecStaticCodeCreateWithPath(URL(fileURLWithPath: path) as CFURL, [], &code) == errSecSuccess, let code else { return .invalid }
        var requirement: SecRequirement?
        let text = "anchor apple generic and certificate leaf[subject.OU] = \"\(team)\""
        guard SecRequirementCreateWithString(text as CFString, [], &requirement) == errSecSuccess, let requirement else { return .invalid }
        let flags = SecCSFlags(rawValue: kSecCSCheckAllArchitectures | kSecCSStrictValidate)
        switch SecStaticCodeCheckValidity(code, flags, requirement) {
        case errSecSuccess: return .valid
        case errSecCSUnsigned: return .unsigned
        case errSecCSReqFailed: return .wrongTeam
        default: return .invalid
        }
    }
}
