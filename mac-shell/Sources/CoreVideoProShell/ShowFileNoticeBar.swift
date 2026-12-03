// The amber bar under the title bar: shown only when a startup file load needed
// attention (recovered, damaged, unreadable) or the pre-upgrade copy was blocked.

import SwiftUI

struct StartupFileNoticeBar: View {
    @EnvironmentObject var model: AppModel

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
                Button("Dismiss") { model.dismissStartupFileNotices() }
                    .buttonStyle(GhostButtonStyle())
            }
            .padding(.horizontal, 12)
            .padding(.vertical, 6)
            .background(Studio.amber.opacity(0.14))
            .overlay(Rectangle().frame(height: 1).foregroundStyle(Studio.amber.opacity(0.5)),
                     alignment: .bottom)
        }
    }
}
