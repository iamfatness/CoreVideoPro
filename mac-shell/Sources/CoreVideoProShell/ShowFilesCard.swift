// The Show files card (Settings): the current settings file, the backup sets
// (pre-upgrade, before-import, before-restore, last good) with Restore, damaged files
// kept aside, and the manual "Remove older backups". Restore and Remove ask first;
// restore is refused while live.

import AppKit
import SwiftUI

struct ShowFilesCard: View {
    @EnvironmentObject var model: AppModel
    @State private var sets: [BackupSet] = []
    @State private var pendingRestore: StagedRestore?
    @State private var damaged: [String] = []
    @State private var pendingRemoval: [BackupSet]?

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

    private func refresh() {
        sets = BackupSets.list(tracked: ShowFilePaths.tracked)
        damaged = BackupSets.damagedFiles(tracked: ShowFilePaths.tracked)
    }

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
                    Text("\(set.label) · \(BackupSets.displayDate(set.date)) · \(set.files.count) \(set.files.count == 1 ? "file" : "files")")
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
            // Damaged files kept aside at load or save: shown so the operator knows they exist.
            ForEach(damaged, id: \.self) { path in
                HStack(alignment: .firstTextBaseline, spacing: 8) {
                    Text("Kept aside").font(.grotesk(12)).foregroundStyle(Studio.secondary)
                        .frame(width: 130, alignment: .leading)
                    Text("Damaged · \((path as NSString).lastPathComponent)")
                        .font(.grotesk(12)).foregroundStyle(Studio.textPrimary)
                    Spacer()
                    Button("Reveal in Finder") {
                        NSWorkspace.shared.selectFile(path, inFileViewerRootedAtPath: (path as NSString).deletingLastPathComponent)
                    }
                    .buttonStyle(GhostButtonStyle())
                }
            }
            let surplus = BackupSets.surplus(sets)
            if !surplus.isEmpty {
                HStack {
                    Spacer().frame(width: 138)
                    Button("Remove older backups (\(surplus.count))") { pendingRemoval = surplus }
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
                            isPresented: Binding(get: { pendingRestore != nil }, set: { shown in
                                // Closed without a button (Escape, a click outside): the staged copy goes too.
                                if !shown, let staged = pendingRestore { model.cancelShowFileRestore(staged); pendingRestore = nil }
                            }),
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
        .confirmationDialog("Remove \(pendingRemoval?.count ?? 0) older \(pendingRemoval?.count == 1 ? "backup" : "backups")?",
                            isPresented: Binding(get: { pendingRemoval != nil }, set: { if !$0 { pendingRemoval = nil } }),
                            titleVisibility: .visible) {
            Button("Remove", role: .destructive) {
                if let sets = pendingRemoval { BackupSets.remove(sets) }
                pendingRemoval = nil
                refresh()
            }
            Button("Cancel", role: .cancel) { pendingRemoval = nil }
        } message: {
            Text("These copies are deleted for good. The newest copies, the last good save and damaged files are kept.")
        }
    }
}
