// Scenes tab — the 16:9 canvas editor (docs/sources-redesign-spec.md §B /
// the WinUI SourcesPage scene builder): drag/resize layers on the preview
// canvas, with the layer dock for source binding, numeric rects, fit mode
// and opacity. Edits target the PREVIEW scene draft — program is untouched
// until Take, which is the S2b contract.
//
// The canvas is a normalized 0..1 space; only rect/fit/opacity + the slot
// binding reach the wire (SceneRoute.json), so nothing here can invent a
// field the core would ignore.

import SwiftUI

struct ScenesPane: View {
    @EnvironmentObject var model: AppModel
    @State private var selectedLayerId: String?
    @State private var nameDraft = ""

    // The PREVIEW scene only. With Preview empty there is no edit target —
    // never the live Program scene (#1196).
    var sceneId: String { model.sceneEditTargetId ?? "" }

    var scene: SceneDef? { model.scenes.first { $0.id == sceneId } }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(spacing: 8) {
                Text("Scene builder").font(.grotesk(15, .semibold))
                Text(scene?.name ?? "No scene")
                    .font(.grotesk(12)).foregroundStyle(Studio.secondary)
                MonoChip("1920×1080")
                // #1341 I4: the lock reason, shown in place once a Take has been busy for longer than a cut takes.
                // Always in the tree (no structural change per Take); empty when nothing is locked.
                Text(model.sceneEditLockShown ?? "")
                    .font(.plexMono(10)).foregroundStyle(Studio.amber).lineLimit(1)
                    .accessibilityHidden(model.sceneEditLockShown == nil)
                Spacer()
                // A Tiles wall has no layers on Mac yet (D5): the canvas actions are off.
                Button("Add layer") { model.addLayer(to: sceneId) }
                    .buttonStyle(GhostButtonStyle())
                    .disabled(sceneId.isEmpty || model.tilesEditTargetId != nil || model.sceneEditLockShown != nil)
                Button("Reset to preset") { model.resetLayers(for: sceneId) }
                    .buttonStyle(GhostButtonStyle())
                    .disabled((scene?.layers.isEmpty ?? true) || model.tilesEditTargetId != nil || model.sceneEditLockShown != nil)
                Button("Save") { model.saveScenes() }
                    .buttonStyle(GhostButtonStyle(tint: Studio.accent))
                Menu("Scene") {
                    Button("New — fullscreen") { model.newScene(layout: "single") }
                    Button("New — side by side") { model.newScene(layout: "two-up") }
                    Button("New — picture in picture") { model.newScene(layout: "pip") }
                    Button("New — CoreVideo Tiles · Auto-reflow wall") { model.newTilesScene() }
                    Divider()
                    Button("Restore starter scenes") { model.restoreStarterScenes() }
                        .help("Re-add any removed Fullscreen, Side by side or Picture in picture scene")
                    Divider()
                    Button("Duplicate") { model.duplicateScene(sceneId) }
                        .disabled(sceneId.isEmpty)
                    Button("Delete") { model.requestSceneRemove(sceneId) }
                    .disabled(sceneId.isEmpty)
                }
                .menuStyle(.borderlessButton)
                .fixedSize()
                Button(model.takeButtonTitle) { Task { await model.take() } }
                    .buttonStyle(AccentButtonStyle())
                    .disabled(!model.canTake)
            }
            HStack(spacing: 8) {
                Text("Name").font(.grotesk(12)).foregroundStyle(Studio.secondary)
                TextField("Scene name", text: $nameDraft)
                    .onSubmit { model.renameScene(sceneId, to: nameDraft)
                        nameDraft = scene?.name ?? "" }
                    .disabled(sceneId.isEmpty)
                    .textFieldStyle(StudioFieldStyle())
                    .frame(width: 220)
                if !model.sceneEditMessage.isEmpty {
                    Text(model.sceneEditMessage).font(.plexMono(10))
                        .foregroundStyle(Studio.red)
                }
                if !model.sceneSaveStatus.isEmpty {
                    Text(model.sceneSaveStatus).font(.plexMono(10))
                        .foregroundStyle(Studio.accent)
                }
                Spacer()
            }
            if model.tilesEditTargetId != nil {
                // A CoreVideo Tiles wall on Preview: the two-column Tiles workspace
                // (Windows Scene Builder centre + 292 pt inspector), not the canvas.
                // Its identity does not depend on a Take: it stays mounted and dims in place while locked.
                TilesWorkspace()
                    .disabled(model.sceneEditLockShown != nil)
            } else {
            Text(sceneId.isEmpty
                 ? AppModel.noPreviewSceneMessage
                 : "Editing the PREVIEW scene — program is untouched until Take. "
                 + "Drag to move, drag the corner to resize. Scenes persist across "
                 + "relaunches.")
                .font(.grotesk(12)).foregroundStyle(Studio.secondary)
            HStack(alignment: .top, spacing: 10) {
                CanvasEditor(sceneId: sceneId, selectedLayerId: $selectedLayerId)
                LayerDock(sceneId: sceneId, selectedLayerId: $selectedLayerId)
                    .frame(width: 280)
            }
            .disabled(model.sceneEditLockShown != nil)   // in place: nothing is rebuilt, the write is refused anyway
            }
        }
        .padding(14)
        .background(RoundedRectangle(cornerRadius: 10).fill(Studio.panel))
        .overlay(RoundedRectangle(cornerRadius: 10).stroke(Studio.border, lineWidth: 1))
        .frame(maxWidth: model.tilesEditTargetId != nil ? .infinity : 1000,
               maxHeight: model.tilesEditTargetId != nil ? .infinity : nil, alignment: .top)
        .onAppear { model.ensureLayers(for: sceneId); nameDraft = scene?.name ?? "" }
        .onChange(of: sceneId) { _ in
            model.ensureLayers(for: sceneId)
            nameDraft = scene?.name ?? ""
            model.sceneEditMessage = ""
        }
    }
}

struct CanvasEditor: View {
    @EnvironmentObject var model: AppModel
    let sceneId: String
    @Binding var selectedLayerId: String?
    @State private var dragOrigin: SceneLayer?
    @State private var resizing = false

    var layers: [SceneLayer] {
        model.scenes.first { $0.id == sceneId }?.layers ?? []
    }

    /// The one layer label: the same function the right-click menu's sentences use.
    func label(for layer: SceneLayer) -> String { model.layerSourceName(layer) }

    var body: some View {
        GeometryReader { geometry in
            let size = geometry.size
            ZStack(alignment: .topLeading) {
                Rectangle().fill(Color.black)
                // Safe-area guide (5%, the overlay-placement margin).
                Rectangle()
                    .stroke(Studio.line2, style: StrokeStyle(lineWidth: 1, dash: [4, 4]))
                    .padding(size.width * 0.05)
                ForEach(layers.filter { SceneLayerPresentation.drawsCanvasBox(SceneLayerPresentation.kind($0, assets: model.mediaAssets)) }) { layer in
                    let selected = selectedLayerId == layer.id
                    ZStack(alignment: .bottomTrailing) {
                        Rectangle()
                            .fill(Studio.accent.opacity(selected ? 0.16 : 0.08))
                            .overlay(Rectangle().stroke(
                                selected ? Studio.accent : Studio.secondary.opacity(0.7),
                                lineWidth: selected ? 2 : 1))
                            .overlay(
                                Text(label(for: layer))
                                    .font(.grotesk(11, .medium))
                                    .foregroundStyle(Studio.textPrimary)
                                    .padding(4),
                                alignment: .topLeading)
                        // Resize grip.
                        Rectangle()
                            .fill(selected ? Studio.accent : Studio.secondary)
                            .frame(width: 12, height: 12)
                            .gesture(DragGesture()
                                .onChanged { value in
                                    if dragOrigin == nil {
                                        dragOrigin = layer
                                        resizing = true
                                    }
                                    guard let origin = dragOrigin else { return }
                                    let width = max(0.08, min(1 - origin.x,
                                        origin.width + value.translation.width / size.width))
                                    let height = max(0.08, min(1 - origin.y,
                                        origin.height + value.translation.height / size.height))
                                    model.updateLayer(sceneId: sceneId, layerId: layer.id,
                                                      sync: false) {
                                        $0.width = width
                                        $0.height = height
                                    }
                                }
                                .onEnded { _ in
                                    dragOrigin = nil
                                    resizing = false
                                    model.syncScenes()
                                })
                    }
                    .frame(width: max(8, layer.width * size.width),
                           height: max(8, layer.height * size.height))
                    .offset(x: layer.x * size.width, y: layer.y * size.height)
                    .opacity(max(0.25, layer.opacity))
                    .onTapGesture { selectedLayerId = layer.id }
                    .gesture(DragGesture()
                        .onChanged { value in
                            // The resize grip owns its own drag; without this
                            // guard the parent moved the layer at the same time.
                            guard !resizing else { return }
                            if dragOrigin == nil {
                                dragOrigin = layer
                                selectedLayerId = layer.id
                            }
                            guard let origin = dragOrigin else { return }
                            let x = min(max(0, origin.x + value.translation.width / size.width),
                                        max(0, 1 - origin.width))
                            let y = min(max(0, origin.y + value.translation.height / size.height),
                                        max(0, 1 - origin.height))
                            model.updateLayer(sceneId: sceneId, layerId: layer.id,
                                              sync: false) {
                                $0.x = x
                                $0.y = y
                            }
                        }
                        .onEnded { _ in
                            guard !resizing else { return }
                            dragOrigin = nil
                            model.syncScenes()
                        })
                }
                if layers.isEmpty {
                    Text("This scene follows its layout preset. "
                         + "Add a layer to take manual control.")
                        .font(.grotesk(12)).foregroundStyle(Studio.secondary)
                        .frame(maxWidth: .infinity, maxHeight: .infinity)
                }
            }
        }
        .aspectRatio(16.0 / 9.0, contentMode: .fit)
        .overlay(Rectangle().stroke(Studio.border, lineWidth: 1))
    }
}

struct LayerDock: View {
    @EnvironmentObject var model: AppModel
    let sceneId: String
    @Binding var selectedLayerId: String?

    var layers: [SceneLayer] {
        model.scenes.first { $0.id == sceneId }?.layers ?? []
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            MonoLabel("Layers")
            if layers.isEmpty {
                Text("No manual layers.").font(.grotesk(12))
                    .foregroundStyle(Studio.secondary)
            }
            ScrollView {
                VStack(spacing: 8) {
                    ForEach(Array(layers.enumerated()), id: \.element.id) { index, layer in
                        LayerCard(sceneId: sceneId, layer: layer, index: index,
                                  selected: selectedLayerId == layer.id) {
                            selectedLayerId = layer.id
                        }
                    }
                }
            }
        }
    }
}

struct LayerCard: View {
    @EnvironmentObject var model: AppModel
    let sceneId: String
    let layer: SceneLayer
    let index: Int
    let selected: Bool
    let select: () -> Void

    /// The target's resolution plus the duplicate-person sentence when the core blanks it.
    var resolution: LayerResolution { model.layerResolution(sceneId: sceneId, index: index) }

    var body: some View {
        let kind = SceneLayerPresentation.kind(layer, assets: model.mediaAssets)
        if !SceneLayerPresentation.drawsCanvasBox(kind) {
            bedCard(kind)
        } else {
            fullCard
        }
    }

    /// An audio bed or a layer whose asset left the bin: no source menu, no geometry, no fit/opacity.
    func bedCard(_ kind: SceneLayerKind) -> some View {
        HStack(spacing: 6) {
            Text("\(index + 1)").font(.plexMono(10, .semibold)).foregroundStyle(Studio.secondary)
            switch kind {
            case .audioBed(let name):
                Image(systemName: SceneLayerPresentation.bedGlyph)  // design-lint: allow
                    .foregroundStyle(Studio.accent)
                VStack(alignment: .leading, spacing: 1) {
                    Text(name).font(.grotesk(11)).lineLimit(1)
                    Text(SceneLayerPresentation.bedDetail).font(.plexMono(9)).foregroundStyle(Studio.secondary)
                }
            default:
                Text("Missing media").font(.grotesk(11, .medium)).foregroundStyle(Studio.amber)
            }
            Spacer()
            Button {
                model.removeLayer(sceneId: sceneId, layerId: layer.id)
            } label: {
                Image(systemName: "trash").font(.system(size: 9))  // design-lint: allow
            }
            .buttonStyle(.plain).foregroundStyle(Studio.red)
            .accessibilityLabel("Remove layer")
        }
        .padding(8)
        .background(RoundedRectangle(cornerRadius: 8)
            .fill(selected ? Studio.surfaceRaised : Studio.surface))
        .overlay(RoundedRectangle(cornerRadius: 8)
            .stroke(selected ? Studio.accent.opacity(0.6) : Studio.border, lineWidth: 1))
        .onTapGesture(perform: select)
    }

    var fullCard: some View {
        VStack(alignment: .leading, spacing: 5) {
            HStack(spacing: 4) {
                Text("\(index + 1)").font(.plexMono(10, .semibold))
                    .foregroundStyle(Studio.secondary)
                Menu {
                    ForEach(LayerSourceMenu.sections(
                        slots: model.slots, roster: model.roster,
                        roles: model.productionRoles.byParticipant,
                        includeScreenShare: true), id: \.title) { section in
                        Section(section.title) {
                            ForEach(section.items, id: \.title) { item in
                                Button(item.title) {
                                    model.chooseLayerTarget(sceneId: sceneId, layerId: layer.id, item.target)
                                }
                            }
                        }
                    }
                } label: {
                    Text(model.layerSourceName(layer)).font(.grotesk(11)).lineLimit(1)
                }
                .menuStyle(.borderlessButton)
                if let warning = resolution.warning {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .font(.system(size: 10))  // design-lint: allow
                        .foregroundStyle(Studio.amber)
                        .help(warning)
                        .accessibilityLabel(warning)
                }
                Spacer()
                Button {
                    model.moveLayer(sceneId: sceneId, layerId: layer.id, forward: false)
                } label: {
                    Image(systemName: "chevron.up").font(.system(size: 9))  // design-lint: allow
                }
                .buttonStyle(.plain).foregroundStyle(Studio.secondary)
                Button {
                    model.moveLayer(sceneId: sceneId, layerId: layer.id, forward: true)
                } label: {
                    Image(systemName: "chevron.down").font(.system(size: 9))  // design-lint: allow
                }
                .buttonStyle(.plain).foregroundStyle(Studio.secondary)
                Button {
                    model.removeLayer(sceneId: sceneId, layerId: layer.id)
                } label: {
                    Image(systemName: "trash").font(.system(size: 9))  // design-lint: allow
                }
                .buttonStyle(.plain).foregroundStyle(Studio.red)
            }
            HStack(spacing: 4) {
                rectField("X", layer.x) { value in
                    model.updateLayer(sceneId: sceneId, layerId: layer.id) { $0.x = value }
                }
                rectField("Y", layer.y) { value in
                    model.updateLayer(sceneId: sceneId, layerId: layer.id) { $0.y = value }
                }
                rectField("W", layer.width) { value in
                    model.updateLayer(sceneId: sceneId, layerId: layer.id) {
                        $0.width = max(0.08, value)
                    }
                }
                rectField("H", layer.height) { value in
                    model.updateLayer(sceneId: sceneId, layerId: layer.id) {
                        $0.height = max(0.08, value)
                    }
                }
            }
            HStack(spacing: 6) {
                Picker("", selection: Binding(
                    get: { layer.fitMode },
                    set: { value in
                        model.updateLayer(sceneId: sceneId, layerId: layer.id) {
                            $0.fitMode = value
                        }
                    })) {
                    Text("Fit").tag("fit")
                    Text("Fill").tag("fill")
                    // #1383: Fit + blur, drawn by the shared core (Metal pass).
                    Text("Fit+blur").tag("fit-blur")
                    Text("Stretch").tag("stretch")
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .frame(width: 210)
                Text("\(Int(layer.opacity * 100))%")
                    .font(.plexMono(9)).foregroundStyle(Studio.secondary)
            }
            Slider(value: Binding(
                get: { layer.opacity },
                set: { value in
                    model.updateLayer(sceneId: sceneId, layerId: layer.id) {
                        $0.opacity = value
                    }
                }), in: 0.1...1)
        }
        .padding(8)
        .background(RoundedRectangle(cornerRadius: 8)
            .fill(selected ? Studio.surfaceRaised : Studio.surface))
        .overlay(RoundedRectangle(cornerRadius: 8)
            .stroke(selected ? Studio.accent.opacity(0.6) : Studio.border, lineWidth: 1))
        .onTapGesture(perform: select)
    }

    func rectField(_ label: String, _ value: Double,
                   _ set: @escaping (Double) -> Void) -> some View {
        VStack(spacing: 1) {
            Text(label).font(.plexMono(8)).foregroundStyle(Studio.textDim)
            TextField("", value: Binding(get: { value }, set: set),
                      format: .number.precision(.fractionLength(2)))
                .textFieldStyle(.plain)
                .font(.plexMono(10))
                .frame(width: 44)
                .padding(.horizontal, 4).padding(.vertical, 3)
                .background(RoundedRectangle(cornerRadius: 4).fill(Studio.field))
                .overlay(RoundedRectangle(cornerRadius: 4)
                    .stroke(Studio.border, lineWidth: 1))
        }
    }
}
