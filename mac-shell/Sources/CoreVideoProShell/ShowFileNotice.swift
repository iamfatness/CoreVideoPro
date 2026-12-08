// ShowFileNotice — the startup sentences for a recovered or damaged settings or
// source-grades file, and the launch-log line. The settings sentences are
// word-for-word native-shell/CoreVideoPro.WinUI/Services/ProductionPreferencesNotice.cs.

import Foundation

enum ShowFileNotice {
    static func settings(_ status: SafeFileLoadStatus) -> String {
        switch status {
        case .recovered:
            return "Scenes and output settings were recovered from a backup. Recent changes may be missing. Review the studio settings before going live."
        case .damaged:
            return "Saved scenes and output settings are damaged, and no usable backup was found. Default settings were loaded. Review the studio settings before going live."
        case .unreadable:
            return "CoreVideo Pro could not access the saved scenes and output settings. Default settings were loaded. Check file access and review the studio settings before going live."
        case .loaded, .missing:
            return ""
        }
    }

    static func grades(_ status: SafeFileLoadStatus) -> String {
        switch status {
        case .recovered:
            return "Saved source grades were recovered from a backup. Recent changes may be missing. Check each source's picture before going live."
        case .damaged:
            return "Saved source grades are damaged, and no usable backup was found. Sources start ungraded. Check each source's picture before going live."
        case .unreadable:
            return "CoreVideo Pro could not access the saved source grades. Sources start ungraded. Check file access before going live."
        case .loaded, .missing:
            return ""
        }
    }

    /// `prefs: shell-preferences.json status=recovered primary=damaged`
    static func logLine(file: String, status: SafeFileLoadStatus, primaryFailure: SafeFileLoadStatus?) -> String {
        var line = "prefs: \(file) status=\(status.rawValue)"
        if let primaryFailure { line += " primary=\(primaryFailure.rawValue)" }
        return line
    }
}
