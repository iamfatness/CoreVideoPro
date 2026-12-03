// C18a: the non-blocking Remove confirm. It is a value on the model, drawn as an overlay
// INSIDE the window it was asked in. Never a popover, sheet or alert: a popover is its
// own key window, and the Take key monitor ignores every window but the console, so
// Space would stop Taking. The bubble takes no keyboard focus on appearing; Return and
// Esc reach it through its default and cancel buttons.

import SwiftUI

struct PendingConfirm: Equatable {
    let anchor: String      // "scene:<id>" or "layer:<sceneId>:<index>"
    let window: String      // "main" or a PopoutWindow id
    let sentence: String
    let action: MenuAction
}

private struct ConfirmAnchorKey: PreferenceKey {
    static var defaultValue: [String: Anchor<CGRect>] = [:]
    static func reduce(value: inout [String: Anchor<CGRect>], nextValue: () -> [String: Anchor<CGRect>]) {
        value.merge(nextValue()) { _, new in new }
    }
}

struct ConfirmBubble: View {
    let pending: PendingConfirm
    let confirm: () -> Void
    let cancel: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text(pending.sentence)
                .font(.grotesk(13, .semibold))
                .foregroundStyle(Studio.textPrimary)
                .fixedSize(horizontal: false, vertical: true)
            HStack(spacing: 10) {
                Spacer(minLength: 0)
                Button("Cancel", action: cancel)
                    .buttonStyle(GhostButtonStyle(tint: Studio.secondary))
                    .keyboardShortcut(.cancelAction)
                Button("Remove", action: confirm)
                    .buttonStyle(AccentButtonStyle())
                    .keyboardShortcut(.defaultAction)
            }
        }
        .padding(14)
        .frame(width: 300)
        .background(RoundedRectangle(cornerRadius: 8).fill(Studio.panel))
        .overlay(RoundedRectangle(cornerRadius: 8).stroke(Studio.border, lineWidth: 1))
        .accessibilityElement(children: .contain)
        .accessibilityLabel(pending.sentence)
    }
}

private struct ConfirmHost: ViewModifier {
    @EnvironmentObject var model: AppModel
    let window: String

    func body(content: Content) -> some View {
        content.overlayPreferenceValue(ConfirmAnchorKey.self) { anchors in
            GeometryReader { proxy in
                if let pending = model.pendingConfirm, pending.window == window {
                    let rect = anchors[pending.anchor].map { proxy[$0] }
                    let width: CGFloat = 300
                    let x = min(max((rect?.midX ?? proxy.size.width / 2) - width / 2, 8), max(8, proxy.size.width - width - 8))
                    let y = rect.map { min($0.maxY + 6, max(8, proxy.size.height - 110)) } ?? 56
                    ConfirmBubble(pending: pending, confirm: { model.confirmPending() }, cancel: { model.cancelConfirm() })
                        .offset(x: x, y: y)
                }
            }
        }
    }
}

extension View {
    /// Draws the pending confirm inside this window when it was asked here.
    func confirmHost(window: String) -> some View { modifier(ConfirmHost(window: window)) }

    /// Registers this view as where a confirm with the given anchor key points.
    func confirmAnchor(_ key: String) -> some View {
        anchorPreference(key: ConfirmAnchorKey.self, value: .bounds) { [key: $0] }
    }
}
