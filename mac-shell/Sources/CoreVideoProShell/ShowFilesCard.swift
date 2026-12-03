// The Show files card (Settings): the current settings file, the backup sets
// (pre-upgrade, before-import, before-restore, last good) with Restore, and the
// manual "Remove older backups". Restore asks first and is refused while live.

import AppKit
import SwiftUI

struct ShowFilesCard: View {
    @EnvironmentObject var model: AppModel
    @State private var sets: [BackupSet] = []
    @State private var pendingRestore: StagedRestore?

    private static let when: DateFormatter = {
        let f = DateFormatter()
        f.dateFormat = "d MMM yyyy HH:mm"
        return f
    }()
    private static let clock: DateFormatter = {
        let f = DateFormatter()
        f.dateFormat = "HH:mm"
        return f
    }()

    private var currentLine: String {
        let attrs = try? FileManager.default.attributesOfItem(atPath: ShellPrefs.path)
        let saved = (attrs?[.modificationDate] as? Date).map { " · saved " + Self.clock.string(from: $0) } ?? ""
        return "shell-preferences.json" + saved
    }

    private func refresh() { sets = BackupSets.list(tracked: ShowFilePaths.tracked) }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 8) {
                Text("Current").font(.grotesk(12)).foregroundStyle(Studio.secondary)
                    .frame(width: 130, alignment: .leading)
                Text(currentLine).font(.grotesk(12)).foregroundStyle(Studio.textPrimary)
                Spacer()
                Button("Reveal in Finder") {
                    NSWorkspace.shared.selectFile(
                        ShellPrefs.path,
                        inFileViewerRootedAtPath: (ShellPrefs.path as NSString).deletingLastPathComponent)
                }
                .buttonStyle(GhostButtonStyle())
            }
            ForEach(sets) { set in
                HStack(alignment: .firstTextBaseline, spacing: 8) {
                    Text("Backups").font(.grotesk(12)).foregroundStyle(Studio.secondary)
                        .frame(width: 130, alignment: .leading)
                    Text("\(set.label) · \(Self.when.string(from: set.date)) · \(set.files.count) \(set.files.count == 1 ? "file" : "files")")
                        .font(.grotesk(12)).foregroundStyle(Studio.textPrimary)
                    Spacer()
                    Button("Restore…") { pendingRestore = model.prepareShowFileRestore(set) }
                        .buttonStyle(GhostButtonStyle())
                }
            }
            if sets.isEmpty {
                Text("No backups yet. A copy is made before the first launch of each new version.")
                    .font(.grotesk(11)).foregroundStyle(Studio.textDim)
            }
            let surplus = BackupSets.surplus(sets)
            if !surplus.isEmpty {
                HStack {
                    Spacer().frame(width: 138)
                    Button("Remove older backups (\(surplus.count))") {
                        BackupSets.remove(surplus)
                        refresh()
                    }
                    .buttonStyle(GhostButtonStyle())
                    Spacer()
                }
            }
            if !model.showFilesStatus.isEmpty {
                Text(model.showFilesStatus).font(.grotesk(11)).foregroundStyle(Studio.textPrimary)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .onAppear { refresh() }
        .confirmationDialog("Restore \(pendingRestore?.picked.label ?? "")?",
                            isPresented: Binding(get: { pendingRestore != nil }, set: { if !$0 { pendingRestore = nil } }),
                            titleVisibility: .visible) {
            Button("Restore") {
                let staged = pendingRestore
                pendingRestore = nil
                if let staged { _ = model.restoreShowFiles(staged) }
                refresh()
            }
            Button("Cancel", role: .cancel) {
                if let staged = pendingRestore { model.cancelShowFileRestore(staged) }
                pendingRestore = nil
            }
        } message: {
            Text("The current files are kept as \"Before restore\". CoreVideo Pro reopens with the restored files.")
        }
    }
}
