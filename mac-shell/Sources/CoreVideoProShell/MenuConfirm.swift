// C18a: the non-blocking Remove confirm. It is a value on the model, drawn as an overlay
// INSIDE the window it was asked in. Never a popover, sheet or alert: a popover is its
// own key window, and the Take key monitor ignores every window but the console, so
// Space would stop Taking. The bubble takes no keyboard focus on appearing; Return and
// Esc reach it through the key monitor below (never a SwiftUI default or cancel button, which would
// fire from a focused text field), and no key acts on a confirm while the operator is typing.

import SwiftUI

struct PendingConfirm: Equatable {
    let anchor: String      // "scene:<id>" or "layer:<sceneId>:<index>"
    let window: String      // "main" or a PopoutWindow id
    let sentence: String
    let action: MenuAction
    /// What the action targets by identity (a layer's id), so a shifted list position can never retarget it.
    var target: String? = nil
    /// Where the menu was used, so a refusal at confirm time is shown on the right line.
    var origin: MenuOrigin = .contextMenu
}

private struct ConfirmAnchorKey: PreferenceKey {
    static var defaultValue: [String: Anchor<CGRect>] = [:]
    static func reduce(value: inout [String: Anchor<CGRect>], nextValue: () -> [String: Anchor<CGRect>]) {
        value.merge(nextValue()) { _, new in new }
    }
}

/// A key as the confirm sees it. Space is here only so the decision can say it is never ours.
struct ConfirmKeyEvent: Equatable {
    enum Kind: Equatable { case returnKey, escape, space, other }
    var kind: Kind
    var hasModifiers: Bool
    var isTextEntryFocus: Bool
}

enum ConfirmKeyAction: Equatable { case confirm, cancel, ignore }

enum ConfirmKeys {
    /// Pure routing decision, over the same text-entry check the transport key monitor uses. Bare Return
    /// confirms and Esc cancels, and only with a confirm pending, nobody typing, and no quit prompt.
    static func decide(_ event: ConfirmKeyEvent, hasPending: Bool, quitPromptShowing: Bool) -> ConfirmKeyAction {
        guard hasPending, !quitPromptShowing, !event.isTextEntryFocus, !event.hasModifiers else { return .ignore }
        switch event.kind {
        case .returnKey: return .confirm
        case .escape: return .cancel
        case .space, .other: return .ignore
        }
    }

    /// The key monitor runs only while a confirm asked in the console window is pending.
    static func monitorShouldBeActive(_ pending: PendingConfirm?) -> Bool { pending?.window == "main" }

    static func event(from nsEvent: NSEvent) -> ConfirmKeyEvent {
        let kind: ConfirmKeyEvent.Kind
        switch nsEvent.keyCode {
        case 36, 76: kind = .returnKey
        case 53: kind = .escape
        case 49: kind = .space
        default: kind = .other
        }
        return ConfirmKeyEvent(kind: kind,
                               hasModifiers: !nsEvent.modifierFlags.intersection([.command, .shift, .option, .control]).isEmpty,
                               isTextEntryFocus: TransportKeys.isTextEntry(nsEvent.window?.firstResponder))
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
                Button("Remove", action: confirm)
                    .buttonStyle(AccentButtonStyle())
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
    /// Handed in, not read from the environment: a window root that lacks the environment object must not crash.
    @ObservedObject var model: AppModel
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
    func confirmHost(window: String, model: AppModel) -> some View { modifier(ConfirmHost(model: model, window: window)) }

    /// Registers this view as where a confirm with the given anchor key points.
    func confirmAnchor(_ key: String) -> some View {
        anchorPreference(key: ConfirmAnchorKey.self, value: .bounds) { [key: $0] }
    }
}
