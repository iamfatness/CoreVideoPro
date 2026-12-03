// The amber bar under the title bar: shown only when a startup file load needed
// attention (recovered, damaged, unreadable) or the pre-upgrade copy was blocked.

import SwiftUI

struct StartupFileNoticeBar: View {
    @EnvironmentObject var model: AppModel
    @State private var askKeepFiles = false

    var body: some View {
        if !model.startupFileNotices.isEmpty {
            HStack(alignment: .top, spacing: 8) {
                Image(systemName: "exclamationmark.triangle.fill")
                    .font(.system(size: 12))  // design-lint: allow
                    .foregroundStyle(Studio.amber)
                VStack(alignment: .leading, spacing: 2) {
                    ForEach(model.startupFileNotices, id: \.self) { sentence in
                        Text(sentence).font(.grotesk(11)).foregroundStyle(Studio.textPrimary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
                Spacer()
                Button("Show Files…") { model.showFilesCard() }
                    .buttonStyle(GhostButtonStyle())
                // The other sentences go at once. The unfinished-restore sentence goes only
                // when the operator says, having read it, that the current files are kept.
                Button("Dismiss") {
                    model.dismissStartupFileNotices()
                    if model.halfDoneRestore != nil { askKeepFiles = true }
                }
                .buttonStyle(GhostButtonStyle())
            }
            .padding(.horizontal, 12)
            .padding(.vertical, 6)
            .background(Studio.amber.opacity(0.14))
            .overlay(Rectangle().frame(height: 1).foregroundStyle(Studio.amber.opacity(0.5)),
                     alignment: .bottom)
            .confirmationDialog("Keep the current show files?", isPresented: $askKeepFiles, titleVisibility: .visible) {
                Button("Keep Current Files") { model.keepFilesAfterHalfDoneRestore() }
                Button("Cancel", role: .cancel) {}
            } message: {
                Text(AppModel.keepFilesMessage(model.halfDoneRestore))
            }
        }
    }
}
