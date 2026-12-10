import SwiftUI

struct MukanaReviewPane: View {
    @ObservedObject var model: MukanaReviewModel
    @Binding var address: String
    let onAir: Bool
    let available: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 6) {
                TextField("Mukana event link or server URL", text: $address)
                    .textFieldStyle(.roundedBorder)
                    .font(.grotesk(11))
                    .disabled(model.connected || model.busy)
                if model.connected {
                    Button("Disconnect") { model.disconnect() }
                        .buttonStyle(GhostButtonStyle())
                        .disabled(model.busy)
                } else {
                    Button("Connect") { model.connect(address) }
                        .buttonStyle(GhostButtonStyle())
                        .disabled(address.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                }
            }
            Text(model.feedStatus)
                .font(.grotesk(11)).foregroundStyle(Studio.secondary)
            if let candidate = model.candidate {
                VStack(alignment: .leading, spacing: 3) {
                    Text(candidate.question.text)
                        .font(.grotesk(12, .semibold)).foregroundStyle(Studio.textPrimary)
                        .fixedSize(horizontal: false, vertical: true)
                    let attribution = [candidate.question.asker, candidate.question.location, candidate.question.topic]
                        .filter { !$0.isEmpty }.joined(separator: " · ")
                    if !attribution.isEmpty {
                        Text(attribution).font(.grotesk(11)).foregroundStyle(Studio.secondary)
                    }
                }
                Button("Approve question") { model.approve(candidate) }
                    .buttonStyle(GhostButtonStyle())
                    .disabled(!model.feedHealthy || model.busy || model.approved == candidate)
            }
            if let approved = model.approved {
                Text("Approved · " + approved.question.text)
                    .font(.grotesk(11)).foregroundStyle(Studio.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                if onAir {
                    Button("Update on Air") { Task { await model.updateOnAir() } }
                        .buttonStyle(GhostButtonStyle())
                        .disabled(model.busy || !available)
                } else {
                    Button("Cue in Preview") { Task { await model.cue() } }
                        .buttonStyle(GhostButtonStyle())
                        .disabled(model.busy || !available)
                }
            }
            if !model.actionStatus.isEmpty {
                Text(model.actionStatus).font(.grotesk(11)).foregroundStyle(Studio.secondary)
            }
        }
        .padding(8)
        .accessibilityElement(children: .contain)
        .accessibilityLabel("Mukana question review")
    }
}
