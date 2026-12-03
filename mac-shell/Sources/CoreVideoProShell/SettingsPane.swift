// Settings — the app-level surface the shell was missing entirely: the Zoom
// account, output destinations and folders, monitor device, engine/app paths
// and the diagnostics the operator needs when something is wrong. Everything
// here is real state the shell already owns; nothing is a stub.

import AppKit
import SwiftUI

struct SettingsPane: View {
    @EnvironmentObject var model: AppModel

    var body: some View {
        ScrollViewReader { proxy in
            content
                .onChange(of: model.settingsScrollTarget) { target in
                    guard let target else { return }
                    proxy.scrollTo(target, anchor: .top)
                    model.settingsScrollTarget = nil
                }
        }
    }

    var content: some View {
        VStack(alignment: .leading, spacing: 12) {
            card("Zoom account") {
                if model.zoomSignedIn {
                    HStack(spacing: 8) {
                        Text("Signed in").font(.grotesk(12, .medium))
                            .foregroundStyle(Studio.accent)
                        Text("Joins use your account — host privileges, no waiting room.")
                            .font(.grotesk(11)).foregroundStyle(Studio.secondary)
                        Spacer()
                        Button("Sign out") { model.signOutZoom() }
                            .buttonStyle(GhostButtonStyle())
                    }
                } else {
                    HStack(spacing: 8) {
                        Button("Sign in with Zoom") { model.signInWithZoom() }
                            .buttonStyle(AccentButtonStyle())
                        Text(model.zoomOAuthStatus.isEmpty
                             ? "Guest joins wait in the waiting room and must be granted "
                               + "recording permission."
                             : model.zoomOAuthStatus)
                            .font(.grotesk(11)).foregroundStyle(Studio.secondary)
                    }
                }
                labeled("Display name") {
                    TextField("CoreVideo Pro (mac)", text: $model.displayName)
                        .textFieldStyle(StudioFieldStyle())
                        .frame(width: 240)
                }
            }

            // CANVAS — the render size everything downstream inherits
            // (ProductionSettingsWindow "Canvas" group: Canvas size, Canvas FPS).
            card("Canvas") {
                labeled("Canvas size") {
                    Picker("", selection: Binding(
                        get: { "\(model.canvasWidth)x\(model.canvasHeight)" },
                        set: { value in
                            let parts = value.split(separator: "x").compactMap { Int($0) }
                            if parts.count == 2 {
                                model.canvasWidth = parts[0]
                                model.canvasHeight = parts[1]
                                model.applyOutputProfile()
                            }
                        })) {
                        Text("3840×2160 (4K)").tag("3840x2160")
                        Text("2560×1440").tag("2560x1440")
                        Text("1920×1080").tag("1920x1080")
                        Text("1280×720").tag("1280x720")
                    }
                    .labelsHidden().frame(width: 180)
                }
                labeled("Canvas FPS") {
                    Picker("", selection: Binding(
                        get: { model.canvasFps },
                        set: { model.setCanvasFps($0) })) {
                        Text("60").tag(60)
                        Text("30").tag(30)
                        Text("24").tag(24)
                    }
                    .labelsHidden().frame(width: 100)
                    .accessibilityLabel("Canvas frame rate")
                    if let refusal = model.canvasFpsRefusal(ProductionSettingsPolicy.canvasFpsChoices.min() ?? 24) {
                        Text(refusal).font(.grotesk(11)).foregroundStyle(Studio.amber)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
                Text("The compositor renders at this size; stream and recording "
                     + "inherit it unless overridden.")
                    .font(.grotesk(11)).foregroundStyle(Studio.textDim)
            }

            // MULTIVIEW — layout mode + tile count (the reference's Layout group).
            card("Multiview") {
                labeled("Layout mode") {
                    Picker("", selection: Binding(
                        get: { model.multiviewLayoutMode },
                        set: { model.configureMultiviewer(mode: $0) })) {
                        Text("P/P top").tag("pgmPvwTop")
                        Text("P/P large").tag("pgmPvwLarge")
                        Text("P/P side").tag("pgmPvwSide")
                        Text("Grid").tag("grid")
                    }
                    .labelsHidden().frame(width: 160)
                }
                labeled("Tile count") {
                    Stepper(value: Binding(
                        get: { model.multiviewTileCount },
                        set: { model.multiviewTileCount = $0; model.applyMultiviewConfig() }),
                        in: 1...16) {
                        Text("\(model.multiviewTileCount)").font(.plexMono(11))
                    }
                    .frame(width: 120)
                }
            }

            // Windows ProductionSettingsWindow.xaml:850-869: the "Overlays" group,
            // same order and words.
            card("Overlays") {
                overlayToggle("Source labels", \.showLabels)
                overlayToggle("Tally borders", \.showTally)
                overlayToggle("Audio meters", \.showMeters)
                overlayToggle("Clock", \.showClock)
            }

            card("Stream") {
                labeled("Preset") {
                    Picker("", selection: Binding(
                        get: { StreamPresetPolicy.displayedId(
                            model.currentStreamValues, canvas: (model.canvasWidth, model.canvasHeight, model.canvasFps),
                            gpuDirect: model.coreHasGpuDirectStreamEncode) },
                        set: { model.applyStreamPreset($0) })) {
                        ForEach(StreamPresets.all, id: \.id) { Text($0.label).tag($0.id) }
                    }
                    .labelsHidden().frame(width: 220)
                    .accessibilityLabel("Stream preset")
                }
                labeled("Codec") {
                    VStack(alignment: .leading, spacing: 4) {
                        HStack(spacing: 6) {
                            ForEach(StreamOptionsPolicy.codecChoices(gpuDirect: model.coreHasGpuDirectStreamEncode)
                                .filter { $0.value != "av1" }, id: \.value) { choice in
                                streamChoiceButton(choice.label, selected: model.streamOptions.codec == choice.value,
                                                   available: choice.available, reason: choice.reason) {
                                    model.setStreamCodec(choice.value)
                                }
                            }
                        }
                        if let av1 = StreamOptionsPolicy.codecChoices(gpuDirect: model.coreHasGpuDirectStreamEncode)
                            .first(where: { $0.value == "av1" })?.reason {
                            Text(av1).font(.grotesk(11)).foregroundStyle(Studio.textDim)
                        }
                    }
                }
                labeled("Frame rate") {
                    HStack(spacing: 6) {
                        ForEach(StreamOptionsPolicy.fpsChoices(canvasFps: model.canvasFps,
                                                               gpuDirect: model.coreHasGpuDirectStreamEncode), id: \.value) { choice in
                            streamChoiceButton(choice.label, selected: model.streamOptions.fps == choice.value,
                                               available: choice.available, reason: choice.reason) {
                                model.setStreamFps(choice.value)
                            }
                        }
                    }
                }
                labeled("Size") {
                    Text("Same as canvas").font(.plexMono(10)).foregroundStyle(Studio.secondary)
                }
                labeled("Bitrate") {
                    StreamBitrateField()
                }
                if StreamOptionsPolicy.showsEnhancedRtmp(codec: model.streamOptions.codec,
                                                         rtmpEnabled: model.streamDestinations.rtmpEnabled) {
                    labeled("Enhanced RTMP") {
                        VStack(alignment: .leading, spacing: 4) {
                            Toggle("", isOn: $model.streamOptions.allowEnhancedRtmp)
                                .labelsHidden().accessibilityLabel("Enhanced RTMP")
                            if let hint = StreamOptionsPolicy.enhancedRtmpHint(
                                codec: model.streamOptions.codec, rtmpEnabled: model.streamDestinations.rtmpEnabled,
                                allowEnhancedRtmp: model.streamOptions.allowEnhancedRtmp) {
                                Text(hint).font(.grotesk(11)).foregroundStyle(Studio.amber)
                                    .fixedSize(horizontal: false, vertical: true)
                            }
                        }
                    }
                }
                labeled("Stream URL") {
                    TextField("rtmp://…", text: $model.streamUrl)
                        .textFieldStyle(StudioFieldStyle())
                        .frame(width: 320)
                }
                labeled("Stream key") {
                    HStack(spacing: 6) {
                        SecureField("Stored in the Keychain", text: $model.streamKey)
                            .textFieldStyle(StudioFieldStyle())
                            .frame(width: 240)
                        Text("Keychain").font(.plexMono(9))
                            .foregroundStyle(Studio.textDim)
                    }
                }
                DisclosureGroup("Advanced") {
                    VStack(alignment: .leading, spacing: 8) {
                        labeled("Stream audio kbps") {
                            Stepper(value: Binding(get: { model.streamEncoder.audioBitrateKbps },
                                                   set: { model.streamEncoder.audioBitrateKbps = $0; model.streamEncoder = model.streamEncoder.sanitized() }),
                                    in: StreamEncoderSettings.audioKbpsRange, step: 16) {
                                Text("\(model.streamEncoder.audioBitrateKbps) kbps").font(.plexMono(11))
                            }
                            .accessibilityLabel("Stream audio kilobits per second")
                        }
                        labeled("Keyframe interval") {
                            Stepper(value: Binding(get: { model.streamEncoder.keyframeIntervalSeconds },
                                                   set: { model.streamEncoder.keyframeIntervalSeconds = $0; model.streamEncoder = model.streamEncoder.sanitized() }),
                                    in: StreamEncoderSettings.keyframeRange, step: 0.5) {
                                Text(String(format: "%.1f s", model.streamEncoder.keyframeIntervalSeconds)).font(.plexMono(11))
                            }
                            .accessibilityLabel("Keyframe interval")
                        }
                        labeled("Rate control") {
                            Picker("", selection: $model.streamEncoder.rateControl) {
                                ForEach(StreamEncoderSettings.rateControls, id: \.value) { Text($0.label).tag($0.value) }
                            }
                            .labelsHidden().frame(width: 200).accessibilityLabel("Rate control")
                        }
                        labeled("H.264 profile") {
                            Picker("", selection: $model.streamEncoder.h264Profile) {
                                ForEach(StreamEncoderSettings.h264Profiles, id: \.value) { Text($0.label).tag($0.value) }
                            }
                            .labelsHidden().frame(width: 200).accessibilityLabel("H.264 profile")
                        }
                        labeled("B-frames (software path only)") {
                            Stepper(value: $model.streamEncoder.bFrames, in: StreamEncoderSettings.bFramesRange) {
                                Text("\(model.streamEncoder.bFrames)").font(.plexMono(11))
                            }
                            .accessibilityLabel("B-frames, software path only")
                        }
                    }
                }
                labeled("Encoder") {
                    Text("VideoToolbox (hardware)").font(.plexMono(10)).foregroundStyle(Studio.secondary)
                }
                ForEach(model.streamPresetNotes, id: \.self) { note in
                    Text(note).font(.grotesk(11)).foregroundStyle(Studio.amber)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if model.streamChangesPending {
                    Text("Applies when the stream next starts.")
                        .font(.grotesk(11)).foregroundStyle(Studio.textDim)
                }
                if let advisory = model.streamAdvisory {
                    Label(advisory, systemImage: "exclamationmark.triangle.fill")
                        .font(.grotesk(11)).foregroundStyle(Studio.amber)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityLabel("Performance advisory")
                        .accessibilityValue(advisory)
                }
            }

            card("Recording") {
                // O1 (Windows Render profiles: Recording row, :214-251).
                labeled("Recording size") {
                    Picker("", selection: Binding(
                        get: { "\(model.recordingProfile.width)x\(model.recordingProfile.height)" },
                        set: { value in
                            if let size = RecordingProfile.sizes.first(where: { "\($0.width)x\($0.height)" == value }) {
                                model.recordingProfile.width = size.width
                                model.recordingProfile.height = size.height
                            }
                        })) {
                        ForEach(RecordingProfile.sizes, id: \.label) { Text($0.label).tag("\($0.width)x\($0.height)") }
                    }
                    .labelsHidden().frame(width: 200)
                }
                labeled("Recording FPS") {
                    // Review #4: no writer decimates, so the file runs at the canvas rate.
                    Text("Follows the canvas (\(model.canvasFps) fps)").font(.plexMono(10)).foregroundStyle(Studio.secondary)
                }
                labeled("Recording codec") {
                    Picker("", selection: Binding(
                        get: { model.recordingProfile.codec },
                        set: { value in
                            if RecordingProfile.codecs.contains(where: { $0.value == value && $0.available }) {
                                model.recordingProfile.codec = value
                            }
                        })) {
                        ForEach(RecordingProfile.codecs, id: \.value) { codec in
                            Text(codec.available ? codec.label : "\(codec.label) (unavailable)").tag(codec.value)
                                .disabled(!codec.available)
                        }
                    }
                    .labelsHidden().frame(width: 200)
                    .help(RecordingProfile.av1Unavailable)
                }
                labeled("Recording bitrate") {
                    HStack(spacing: 6) {
                        Slider(value: $model.recordingProfile.targetBitrateMbps,
                               in: RecordingProfile.bitrateRange, step: 1)
                            .frame(width: 180)
                        Text(String(format: "%.0f Mbps", model.recordingProfile.targetBitrateMbps))
                            .font(.plexMono(10)).foregroundStyle(Studio.secondary)
                    }
                }
                labeled("Recording audio kbps") {
                    Stepper(value: $model.recordingProfile.audioBitrateKbps,
                            in: RecordingProfile.audioKbpsRange, step: 16) {
                        Text("\(model.recordingProfile.audioBitrateKbps) kbps").font(.plexMono(11))
                    }
                }
                labeled("Recording format") {
                    Picker("", selection: $model.recordFormat) {
                        Text("MP4").tag("mp4")
                        Text("MOV").tag("mov")
                    }
                    .labelsHidden().frame(width: 120)
                }
                labeled("Filename prefix") {
                    TextField("show", text: $model.recordPrefix)
                        .textFieldStyle(StudioFieldStyle())
                        .frame(width: 160)
                }
                labeled("Recording folder") {
                    VStack(alignment: .leading, spacing: 4) {
                        HStack(spacing: 6) {
                            Text(model.recordingFolderDisplay).font(.plexMono(10))
                                .foregroundStyle(Studio.secondary)
                                .lineLimit(1).truncationMode(.head)
                                .help(model.recordingFolderDisplay)
                            Button("Browse\u{2026}") { model.chooseRecordingFolder() }
                                .buttonStyle(GhostButtonStyle())
                            Button("Open folder") { model.openRecordingFolder() }
                                .buttonStyle(GhostButtonStyle())
                            if !model.recordingFolderChoice.isEmpty {
                                Button("Use default") { model.useDefaultRecordingFolder() }
                                    .buttonStyle(GhostButtonStyle())
                            }
                        }
                        Text(RecordingFolderPolicy.note)
                            .font(.grotesk(11)).foregroundStyle(Studio.textDim)
                        if !model.recordingFolderWarning.isEmpty {
                            Text(model.recordingFolderWarning)
                                .font(.grotesk(11)).foregroundStyle(Studio.amber)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                    }
                }
                Toggle("Record ISO tracks alongside the program",
                       isOn: $model.isoRecordingEnabled)
                    .font(.grotesk(12))
            }

            card("Streaming destinations") {
                StreamDestinationSettingsView()
            }

            // N1b: the Windows NDI card (ProductionSettingsWindow.xaml:451-494), after Streaming.
            card("NDI") {
                NdiOutputEditor()
            }

            card("Monitor output") {
                labeled("Output device") { MonitorDevicePicker() }
                Text(model.monitorTargetStatus)
                    .font(.grotesk(11)).foregroundStyle(Studio.secondary)
                Toggle("Monitor", isOn: Binding(
                    get: { model.monitorEnabled },
                    set: { model.setMonitor(enabled: $0, volume: model.monitorVolume) }))
                    .font(.grotesk(12))
                labeled("Volume") {
                    Slider(value: Binding(
                        get: { model.monitorVolume },
                        set: { model.setMonitor(enabled: model.monitorEnabled, volume: $0) }),
                        in: 0...1)
                        .frame(width: 200)
                }
                if !model.monitorStatus.isEmpty {
                    Text("Engine reports: \(model.monitorStatus)")
                        .font(.plexMono(10)).foregroundStyle(Studio.secondary)
                }
            }

            card("System") {
                row("Media core", statusText)
                row("Renderer", rendererText)
                row("Virtual camera", model.virtualCameraLabel)
                labeled("") {
                    VStack(alignment: .leading, spacing: 4) {
                        if let notice = model.virtualCameraUpdateNotice {
                            Text(notice).font(.grotesk(11)).foregroundStyle(Studio.textPrimary)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                        if VirtualCameraPresentation.showsUpdateButton(model.cameraExtensionState,
                                                             updating: model.cameraUpdateInProgress) {
                            Button("Update camera") { model.updateCameraExtension() }
                                .buttonStyle(AccentButtonStyle())
                        }
                        Button("Remove virtual camera") { model.removeVirtualCamera() }
                            .buttonStyle(GhostButtonStyle())
                        if let status = model.virtualCameraRemovalStatus {
                            Text(status).font(.grotesk(11)).foregroundStyle(Studio.textPrimary)
                        }
                        Text("macOS may ask for your password. The camera disappears from other apps.")
                            .font(.grotesk(11)).foregroundStyle(Studio.textDim)
                    }
                }
                labeled("Logs") {
                    HStack(spacing: 6) {
                        Button("Shell log") { reveal("CoreVideoPro-shell.log") }
                            .buttonStyle(GhostButtonStyle())
                        Button("Core log") { reveal("CoreVideoPro-core.log") }
                            .buttonStyle(GhostButtonStyle())
                    }
                }
            }
            card("Show files") { ShowFilesCard() }
                .id("show-files")
            card("Remote control") {
                // Read-only (D4): ports, LAN opt-in and token stay environment-only.
                ForEach(Array(model.remoteControlStatus.lines.enumerated()), id: \.offset) { _, line in
                    row(line.label, line.value)
                }
            }
            Spacer(minLength: 0)
        }
        .frame(maxWidth: 720, alignment: .leading)
        .onAppear { model.refreshZoomSignedIn() }
    }

    var statusText: String {
        switch model.status {
        case .connected(let renderer): return "Connected (\(renderer))"
        case .launching: return "Launching…"
        case .exited(let code): return "Exited (\(code)) — relaunching"
        case .failed(let why): return why
        }
    }

    var rendererText: String {
        if case .connected(let renderer) = model.status { return renderer }
        return "—"
    }

    func reveal(_ name: String) {
        let path = NSHomeDirectory() + "/Library/Logs/" + name
        NSWorkspace.shared.selectFile(path,
                                      inFileViewerRootedAtPath: NSHomeDirectory() + "/Library/Logs")
    }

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

    /// One multiview overlay switch (Windows ToggleSwitch: header left, Off/On right).
    func overlayToggle(_ label: String, _ keyPath: WritableKeyPath<MultiviewOverlays, Bool>) -> some View {
        labeled(label) {
            Toggle(label, isOn: Binding(get: { model.multiviewOverlays[keyPath: keyPath] },
                                        set: { model.setMultiviewOverlay(keyPath, $0) }))
                .labelsHidden().toggleStyle(.switch).controlSize(.small)
            Text(model.multiviewOverlays[keyPath: keyPath] ? "On" : "Off")
                .font(.grotesk(11)).foregroundStyle(Studio.secondary)
        }
    }

    func labeled(_ label: String, @ViewBuilder content: () -> some View) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
            Text(label).font(.grotesk(12)).foregroundStyle(Studio.secondary)
                .frame(width: 130, alignment: .leading)
            content()
            Spacer()
        }
    }

    func row(_ label: String, _ value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
            Text(label).font(.grotesk(12)).foregroundStyle(Studio.secondary)
                .frame(width: 130, alignment: .leading)
            Text(value).font(.grotesk(12)).foregroundStyle(Studio.textPrimary)
            Spacer()
        }
    }
}

extension SettingsPane {
    /// One option of a segmented choice. An unavailable value is dimmed, not hidden,
    /// and its reason is the help text.
    @ViewBuilder
    func streamChoiceButton(_ label: String, selected: Bool, available: Bool, reason: String?,
                            action: @escaping () -> Void) -> some View {
        if selected {
            Button(label, action: action).buttonStyle(AccentButtonStyle())
                .disabled(!available).opacity(available ? 1 : 0.5).help(reason ?? "")
                .accessibilityLabel(label)
        } else {
            Button(label, action: action).buttonStyle(GhostButtonStyle())
                .disabled(!available).opacity(available ? 1 : 0.5).help(reason ?? "")
                .accessibilityLabel(available ? label : "\(label), not available")
        }
    }
}

/// The stream bitrate: a number field and a 0.5 stepper. Committing normalizes through
/// `setStreamBitrate`, so the field cannot leave 0.5 to 80 (a slider cannot land on 4.5).
struct StreamBitrateField: View {
    @EnvironmentObject var model: AppModel
    @State private var text = ""

    var body: some View {
        HStack(spacing: 6) {
            TextField("6.0", text: $text, onCommit: commit)
                .textFieldStyle(StudioFieldStyle()).frame(width: 70)
                .accessibilityLabel("Stream bitrate in megabits per second")
            Stepper("", onIncrement: { model.setStreamBitrate(model.streamBitrateMbps + 0.5); sync() },
                    onDecrement: { model.setStreamBitrate(model.streamBitrateMbps - 0.5); sync() })
                .labelsHidden().accessibilityLabel("Adjust stream bitrate by half a megabit")
            Text("Mbps").font(.plexMono(10)).foregroundStyle(Studio.secondary)
        }
        .onAppear(perform: sync)
        .onChange(of: model.streamBitrateMbps) { _ in sync() }
    }

    private func sync() { text = String(format: "%.1f", model.streamBitrateMbps) }
    private func commit() {
        if let value = Double(text.trimmingCharacters(in: .whitespaces)) { model.setStreamBitrate(value) }
        sync()
    }
}
