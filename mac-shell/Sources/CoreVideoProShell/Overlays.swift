// Overlays — bringing the macOS tab up to the WinUI OverlaysPage.
//
// The macOS tab was one card (lower-third name/title/position/Show) against
// four Windows sections. That is the gap the owner could feel but not point at:
// no build timing, no brand kit, no caption controls, no keyer status.
//
// All of this is SHELL work — the core already accepts:
//   set-overlay-asset   text/imageUri/position/title/org/keyPosition/keyer
//                       + buildInMs/buildOutMs (clamped 50-2000 core-side)
//   set-brand-kit       name/brandColor/accentColor/backgroundColor
//                       (#764: the core no longer stores logoText,
//                       lowerThirdStyle, captionStyle or defaultOverlayBehavior,
//                       so the shell neither offers nor sends them)
//   set-caption-enabled, push-caption-cue
// and publishes `brandKit` in the snapshot.
//
// DELIBERATELY NOT BUILT: browser overlays (DSK). That needs a macOS browser
// host — the Windows one is a WebView2 process — so the section states it is
// unavailable rather than being silently omitted.

import SwiftUI

// The brand kit stores colours as "#rrggbb" strings because that is what the
// core's set-brand-kit takes; DesignSystem's Color(hex:) is UInt32-based, so
// these bridge the two without duplicating the swatch logic.
extension Color {
    init?(brandHex: String) {
        let cleaned = brandHex.trimmingCharacters(in: .whitespaces)
            .replacingOccurrences(of: "#", with: "")
        guard cleaned.count == 6, let value = UInt32(cleaned, radix: 16) else { return nil }
        self.init(hex: value)
    }

    /// "#rrggbb" for the core. Falls back to the input on an unconvertible
    /// colour rather than silently writing black.
    func brandHexString(fallback: String) -> String {
        guard let components = NSColor(self).usingColorSpace(.sRGB) else { return fallback }
        let r = Int((components.redComponent * 255).rounded())
        let g = Int((components.greenComponent * 255).rounded())
        let b = Int((components.blueComponent * 255).rounded())
        return String(format: "#%02x%02x%02x", r, g, b)
    }
}

// Motion timing presets, matching the WinUI dropdown exactly
// (StudioViewModel.cs:758-768, 3476-3490): Quick 220/160 (the default), Smooth
// 420/320, Gentle 700/550, Custom keeps whatever the operator dialled in. The raw
// values are the Windows names, so a saved Mac preference from before this fix
// ("snap", "standard", "gentle" in lower case) can never be mistaken for one of
// these: it loads as Custom with its saved numbers (OverlaysState.migratingLegacyTiming).
enum MotionTiming: String, CaseIterable {
    case quick = "Quick", smooth = "Smooth", gentle = "Gentle", custom = "Custom"

    var label: String { rawValue }

    var timing: (inMs: Int, outMs: Int)? {
        switch self {
        case .quick: return (220, 160)
        case .smooth: return (420, 320)
        case .gentle: return (700, 550)
        case .custom: return nil
        }
    }
}

/// Lower-third key positions: Windows LowerThirdLayoutHelper.LowerThirdPositionOptions.
enum LowerThirdPositions {
    static let all: [(value: String, label: String)] = [
        ("lower-left", "Lower left"), ("lower-right", "Lower right"), ("upper-left", "Upper left"), ("upper-right", "Upper right"),
    ]
    /// A saved position the Windows list does not have ("center", from the old
    /// Mac picker) loads as lower-left, the Windows default.
    static func migrate(_ saved: String) -> String { all.contains { $0.value == saved } ? saved : "lower-left" }
}

struct OverlaysState: Codable, Equatable {
    // The core clamps both to 50-2000ms; the UI must not offer dead travel.
    var buildInMs = 220
    var buildOutMs = 160
    var motionTiming = MotionTiming.quick.rawValue
    var brandName = "CoreVideo"
    var brandColor = "#44c1a1"
    var accentColor = "#f0a85c"
    var backgroundColor = "#0c1118"
    // Shell-side only (Windows keeps this control: StudioViewModel.ApplyBrandOverlayDefaults);
    // never sent to the core (#764).
    var defaultOverlayBehavior = "all-off"
    var captionsEnabled = false

    /// A preference saved under a preset name this build does not know (the old
    /// Mac presets) loads as Custom WITH its saved numbers: the operator's timing
    /// never changes silently (plan D9). Numbers clamp to the core's 50-2000.
    func migratingLegacyTiming() -> OverlaysState {
        var next = self
        next.buildInMs = min(2000, max(50, buildInMs))
        next.buildOutMs = min(2000, max(50, buildOutMs))
        if MotionTiming(rawValue: motionTiming) == nil { next.motionTiming = MotionTiming.custom.rawValue }
        return next
    }
}

extension AppModel {
    static let buildMsRange: ClosedRange<Double> = 50...2000
    static let defaultOverlayBehaviors = ["all-off", "manual"]  // Windows BrandDefaultOverlayBehaviorOptions

    /// Pushes the brand kit. Coalesced: colour pickers and text fields emit a
    /// change per keystroke/drag, and one request per delta is what starved the
    /// command queue until everything timed out.
    func applyBrandKit() {
        brandSyncTask?.cancel()
        brandSyncTask = Task { [weak self] in
            try? await Task.sleep(nanoseconds: 200_000_000)
            guard !Task.isCancelled else { return }
            await self?.pushBrandKit()
        }
    }

    /// The set-brand-kit command for the given settings. Static so the field
    /// set is testable without a bridge.
    nonisolated static func brandKitCommand(_ o: OverlaysState) -> JSONObject {
        [
            "type": "set-brand-kit",
            "name": o.brandName,
            "brandColor": o.brandColor,
            "accentColor": o.accentColor,
            "backgroundColor": o.backgroundColor,
        ]
    }

    @MainActor
    func pushBrandKit() async {
        pushBrandKitNow()
    }

    /// Brand-kit apply (Windows StudioViewModel.SetBrandKit): send the kit.
    @MainActor
    func pushBrandKitNow() {
        applyBrandOverlayDefaults(overlays.defaultOverlayBehavior)
        sendOverlay(Self.brandKitCommand(overlays))
    }

    /// Windows StudioViewModel.ApplyBrandOverlayDefaults (:1060): "manual" is a
    /// no-op; "all-off" disables every GRAPHICS ROW; anything else leaves them.
    /// It never touches the operator's MANUAL lower third: on Windows that key
    /// is independent (StudioViewModel.cs:13851 ShouldEnableProgramLowerThird =
    /// manuallyEnabled || graphicLowerThirdEnabled || ...). The Mac has no
    /// Graphics rows yet (the graphics backend is a later milestone), so today
    /// all-off is a deliberate no-op here. When graphics rows exist, all-off
    /// disables THEM in this function — still never the manual lower third.
    /// Runs only on a brand-kit apply, never on an ordinary sync.
    @MainActor
    func applyBrandOverlayDefaults(_ behavior: String) {
        switch behavior {
        case "all-off":
            break  // graphics rows only; none exist on the Mac yet
        default:  // "manual" and every other value leave graphics unchanged
            break
        }
    }

    func setCaptionsEnabled(_ enabled: Bool) {
        overlays.captionsEnabled = enabled
        sendOverlay(["type": "set-caption-enabled", "enabled": enabled])
    }

    /// Applies a motion preset to the build times, or leaves them alone for
    /// Custom. Selecting a preset must MOVE the numbers so the readout never
    /// disagrees with what will actually be sent.
    func applyMotionTiming(_ timing: MotionTiming) {
        overlays.motionTiming = timing.rawValue
        if let preset = timing.timing {
            overlays.buildInMs = preset.inMs
            overlays.buildOutMs = preset.outMs
        }
        lowerThirdTimingChanged()
    }

    /// A typed or stepped build time: Custom, clamped, applied live (Windows
    /// OnLowerThirdBuildInMsChanged).
    func setBuildInMs(_ value: Int) {
        overlays.buildInMs = min(2000, max(50, value))
        overlays.motionTiming = MotionTiming.custom.rawValue
        lowerThirdTimingChanged()
    }

    func setBuildOutMs(_ value: Int) {
        overlays.buildOutMs = min(2000, max(50, value))
        overlays.motionTiming = MotionTiming.custom.rawValue
        lowerThirdTimingChanged()
    }

    /// Windows ApplyProgramLowerThirdTimingChange (:3527-3541): an on-air key
    /// takes the new timing at once. The update carries NO keyPhase, so the core
    /// keeps the key where it is (MediaCore::setOverlayAsset restarts an animation
    /// only on a phase change) and only its build-in/out times move. Off air,
    /// nothing is sent: the next Key in carries the timing.
    func lowerThirdTimingChanged() {
        guard lowerThirdPhase == "on-air" || lowerThirdPhase == "building-in", !lowerThirdRetireInFlight else { return }
        sendOverlay([
            "type": "set-overlay-asset", "overlayId": "key:lower-third", "enabled": true,
            "buildInMs": overlays.buildInMs, "buildOutMs": overlays.buildOutMs, "keyer": "downstream",
        ])
    }
}

struct OverlaysPane: View {
    @EnvironmentObject var model: AppModel

    var onAir: Bool {
        model.lowerThirdPhase == "on-air" || model.lowerThirdPhase == "building-in"
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                HStack(alignment: .top, spacing: 12) {
                    liveKeyer
                    brandKit
                }
                browserOverlays
                captions
                Spacer(minLength: 0)
            }
            .padding(.vertical, 4)
        }
    }

    // ── Live keyer ───────────────────────────────────────────────────────────

    var liveKeyer: some View {
        card("Live keyer") {
            // Keyer state first: an operator needs to know what is on air before
            // they touch anything.
            // What the CORE draws (overlayState visible), not what was asked:
            // a key whose source is off Program is suppressed by the core.
            HStack(spacing: 8) {
                Circle().fill(model.lowerThirdOnAirCount > 0 ? Studio.red : Studio.textDim)
                    .frame(width: 8, height: 8)
                Text(model.lowerThirdKeyStatus)
                    .font(.grotesk(12, .medium))
                    .foregroundStyle(model.lowerThirdOnAirCount > 0 ? Studio.textPrimary
                                     : (onAir ? Studio.amber : Studio.secondary))
                    .lineLimit(1).truncationMode(.tail)
                Spacer()
                Text("\(model.lowerThirdOnAirCount) on air")
                    .font(.plexMono(10)).foregroundStyle(Studio.textDim)
            }
            Text("Key in names the source on Program now (its Sources name). If "
                 + "that source leaves Program, the media core stops drawing the key.")
                .font(.grotesk(11)).foregroundStyle(Studio.textDim)

            labeled("Program source") {
                Text(model.programLowerThirdSubject().map { "Ready: \($0.name)" }
                     ?? "Take a scene with a source first")
                    .font(.grotesk(12)).foregroundStyle(Studio.secondary)
            }
            labeled("Title") {
                TextField("Title", text: $model.lowerThirdTitle)
                    .textFieldStyle(StudioFieldStyle()).frame(width: 240)
            }
            labeled("Position") {
                Picker("", selection: $model.lowerThirdPosition) {
                    ForEach(LowerThirdPositions.all, id: \.value) { Text($0.label).tag($0.value) }
                }.labelsHidden().frame(width: 170)
            }

            // Build timing — previously hardcoded at 250/200ms with no way to
            // change it. The core clamps to 50-2000, so the stepper matches.
            labeled("Build in") {
                msField(Binding(get: { model.overlays.buildInMs }, set: { model.setBuildInMs($0) }))
            }
            labeled("Build out") {
                msField(Binding(get: { model.overlays.buildOutMs }, set: { model.setBuildOutMs($0) }))
            }
            labeled("Motion timing") {
                HStack(spacing: 6) {
                    Picker("", selection: Binding(
                        get: { MotionTiming(rawValue: model.overlays.motionTiming) ?? .custom },
                        set: { model.applyMotionTiming($0) })) {
                        ForEach(MotionTiming.allCases, id: \.self) { Text($0.label).tag($0) }
                    }.labelsHidden().frame(width: 130)
                    Text("in \(model.overlays.buildInMs) ms · out \(model.overlays.buildOutMs) ms")
                        .font(.plexMono(10)).foregroundStyle(Studio.textDim)
                }
            }

            HStack(spacing: 8) {
                Button(onAir ? "Key out" : "Key in") {
                    model.toggleLowerThirdIntent()   // the one lower-third entry (spec 5.5)
                }
                .buttonStyle(AccentButtonStyle())
                Button("Rebuild") {
                    // Build out then back in, so a style or timing change is
                    // visible without the operator toggling twice.
                    model.rebuildLowerThird()
                }
                .buttonStyle(GhostButtonStyle())
                .disabled(!onAir)
                if !model.lowerThirdCommandStatus.isEmpty {
                    Text(model.lowerThirdCommandStatus)
                        .font(.grotesk(11)).foregroundStyle(Studio.secondary)
                }
                Spacer()
            }
        }
    }

    func msField(_ value: Binding<Int>) -> some View {
        HStack(spacing: 6) {
            // The binding's setter makes the preset Custom and applies it live
            // (setBuildInMs/setBuildOutMs). An onChange here also fired when a
            // PRESET moved the numbers, flipping every preset pick to Custom.
            Stepper(value: value, in: 50...2000, step: 50) {
                Text("\(value.wrappedValue) ms").font(.plexMono(11))
            }
            .frame(width: 150)
        }
    }

    // ── Brand kit ────────────────────────────────────────────────────────────

    var brandKit: some View {
        card("Brand kit") {
            labeled("Kit name") {
                TextField("CoreVideo", text: Binding(
                    get: { model.overlays.brandName },
                    set: { model.overlays.brandName = $0; model.applyBrandKit() }))
                    .textFieldStyle(StudioFieldStyle()).frame(width: 200)
            }
            labeled("Logo asset") {
                Text(model.logoBug?.name ?? "No logo asset selected")
                    .font(.grotesk(11))
                    .foregroundStyle(model.logoBug == nil ? Studio.textDim : Studio.textPrimary)
            }
            labeled("Default overlay") {
                Picker("", selection: Binding(
                    get: { model.overlays.defaultOverlayBehavior },
                    set: { model.overlays.defaultOverlayBehavior = $0; model.applyBrandKit() })) {
                    ForEach(AppModel.defaultOverlayBehaviors, id: \.self) { Text($0).tag($0) }
                }.labelsHidden().frame(width: 190)
            }
            colorRow("Primary", Binding(
                get: { model.overlays.brandColor },
                set: { model.overlays.brandColor = $0; model.applyBrandKit() }))
            colorRow("Accent", Binding(
                get: { model.overlays.accentColor },
                set: { model.overlays.accentColor = $0; model.applyBrandKit() }))
            colorRow("Background", Binding(
                get: { model.overlays.backgroundColor },
                set: { model.overlays.backgroundColor = $0; model.applyBrandKit() }))
        }
    }

    func colorRow(_ label: String, _ hex: Binding<String>) -> some View {
        labeled(label) {
            HStack(spacing: 6) {
                RoundedRectangle(cornerRadius: 4)
                    .fill(Color(brandHex: hex.wrappedValue) ?? Studio.surface)
                    .frame(width: 22, height: 22)
                    .overlay(RoundedRectangle(cornerRadius: 4)
                        .stroke(Studio.border, lineWidth: 1))
                TextField("#000000", text: hex)
                    .textFieldStyle(StudioFieldStyle()).frame(width: 110)
                ColorPicker("", selection: Binding(
                    get: { Color(brandHex: hex.wrappedValue) ?? Studio.accent },
                    set: { hex.wrappedValue = $0.brandHexString(fallback: hex.wrappedValue) }),
                    supportsOpacity: false)
                    .labelsHidden()
            }
        }
    }

    // ── Browser overlays (honest unavailable state) ──────────────────────────

    var browserOverlays: some View {
        card("Browser overlays (DSK)") {
            Text("Unavailable on macOS — browser sources run in a WebView2 host "
                 + "process that exists only on Windows. A macOS host (WKWebView) "
                 + "is core work, not a shell setting.")
                .font(.grotesk(11)).foregroundStyle(Studio.textDim)
        }
    }

    // ── Captions ─────────────────────────────────────────────────────────────

    var captions: some View {
        card("Captions") {
            Toggle("Render caption cues on program", isOn: Binding(
                get: { model.overlays.captionsEnabled },
                set: { model.setCaptionsEnabled($0) }))
                .font(.grotesk(12))
            // Honest about the whole feature: the core RENDERS cues a shell
            // pushes, but nothing in this product generates them. Saying so
            // beats an enabled-looking control that can never show text.
            Text("The core renders caption cues, but this build has no "
                 + "transcription source — no captions will appear until one "
                 + "pushes cues.")
                .font(.grotesk(11)).foregroundStyle(Studio.amber)
        }
    }

    // ── chrome ───────────────────────────────────────────────────────────────

    func card(_ title: String, @ViewBuilder content: () -> some View) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(title).font(.grotesk(14, .semibold))
            content()
        }
        .padding(14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(RoundedRectangle(cornerRadius: 10).fill(Studio.panel))
        .overlay(RoundedRectangle(cornerRadius: 10).stroke(Studio.border, lineWidth: 1))
    }

    func labeled(_ label: String, @ViewBuilder content: () -> some View) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
            Text(label).font(.grotesk(12)).foregroundStyle(Studio.secondary)
                .frame(width: 110, alignment: .leading)
            content()
            Spacer()
        }
    }
}

extension OverlaysState {
    /// Field by field: a missing key keeps its default. Timing, brand name and colours are
    /// lenient; the two values that decide what is shown are strict (review round 6).
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = OverlaysState()
        buildInMs = c.lenient(.buildInMs, d.buildInMs); buildOutMs = c.lenient(.buildOutMs, d.buildOutMs)
        motionTiming = c.lenient(.motionTiming, d.motionTiming); brandName = c.lenient(.brandName, d.brandName)
        brandColor = c.lenient(.brandColor, d.brandColor); accentColor = c.lenient(.accentColor, d.accentColor)
        backgroundColor = c.lenient(.backgroundColor, d.backgroundColor)
        // What is on air: strict (a present key of the wrong type is damage; ShellPrefs.isUsable).
        defaultOverlayBehavior = try c.strict(.defaultOverlayBehavior, d.defaultOverlayBehavior)
        captionsEnabled = try c.strict(.captionsEnabled, d.captionsEnabled)
    }
}
