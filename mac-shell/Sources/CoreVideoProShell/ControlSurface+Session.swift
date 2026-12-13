// ControlSurface+Session.swift — session actions: the Take transition, the
// capture engine, Zoom join/leave, capture online/offline and the RTMP
// destination. Each calls the entry point the Mac UI uses; where the UI is
// fire-and-forget and Windows awaits an outcome, the model has an awaitable twin.
// Plan: docs/superpowers/plans/2026-11-16-mac-remote-control-phase1.md (Tasks 9-11).

import Foundation

extension AppModelControlSurface {
    /// Windows TakeTransitionChoice.ApplyControl: the mode is normalized like NormalizeTakeTransitionMode; a
    /// `durationMs` is accepted only with smart-move and only 300/500/750/1000 (#1421). Refusals change nothing.
    @MainActor
    static func setTransition(_ model: AppModel, mode: String, durationMs: Int? = nil) -> ControlInvokeResult {
        if let ms = durationMs {
            guard AppModel.normalizeTakeTransitionMode(mode) == "smart-move" else {
                return .fail("Transition time applies to Smart move only.")
            }
            guard AppModel.smartMoveTimes.contains(ms) else {
                return .fail("Transition time must be 300, 500, 750 or 1000 ms.")
            }
            model.setTakeTransition(mode)
            model.smartMoveDurationMs = ms
            return .success
        }
        model.setTakeTransition(mode)
        return .success
    }

    @MainActor
    private static func hasCore(_ model: AppModel) -> Bool {
        model.bridge != nil || model.quitRequestForTesting != nil
    }

    /// Windows RunTransportToggle.
    @MainActor
    static func toggleEngine(_ model: AppModel) -> ControlInvokeResult {
        guard hasCore(model) else {
            return .fail("Cannot toggle capture engine right now (the control is unavailable in the current state).")
        }
        model.setCapture(enabled: !model.captureEnabled)
        return .success
    }

    /// Windows RunTransportSet: an identical request is an idempotent success.
    @MainActor
    static func setEngine(_ model: AppModel, on: Bool) -> ControlInvokeResult {
        if model.captureEnabled == on { return .success }
        guard hasCore(model) else {
            return .fail("Cannot \(on ? "start" : "stop") capture engine right now (the control is unavailable in the current state).")
        }
        model.setCapture(enabled: on)
        return .success
    }

    /// Windows StudioControlSurface.cs:374-386 (texts verbatim).
    @MainActor
    static func setCaptureOnline(_ model: AppModel, sourceId: String, online: Bool) async -> ControlInvokeResult {
        guard case .capture(let deviceId)? = ControlSourceId.parse(sourceId) else {
            return .fail("Choose a capture source ID.")
        }
        return await model.setCaptureDeviceOnline(deviceId, online: online)
    }
}
