// C18a Lane 2: the source row and multiview tile right-click menus, a port of Windows
// SourceMenuBuilder.cs and MultiviewTileMenuBuilder.cs (titles and dimmed reasons verbatim).
// Pure builders over a context read from the model when the view carrying the menu is drawn (not when it opens),
// so the dispatcher re-checks every action at the click.
// A menu never invents a source: an unassigned slot or a rule layer is dimmed with its reason.
// No item here cues or Takes on its own: "Send to Preview" cues a one-up to Preview and says so.

import SwiftUI

struct SourceMenuContext: Equatable {
    var sourceId: String?
    var name: String
    var slot: Int?
    var assigned: Bool
    var isoAvailable: Bool
    var isoOn: Bool
    var audioChannel: String?
    var sceneId: String?
    var layerIndex: Int?
    var sceneOnProgram = false
    var noSourceReason: String?
    /// Why Grade… cannot open a window right now (nil: it can).
    var gradeBlockedReason: String?
    /// The scene layer this menu is for (the monitor menu), by its stable id, and what it showed when the menu was
    /// built (`AppModel.layerLogSource`). Remove from scene… promises both; `performMenu` re-checks them at the click.
    var layerId: String? = nil
    var layerSource: String? = nil
    /// #1335/#1340: why Remove from scene… must refuse (Program, or a busy Take: `removeSourceRefusal`), nil = it can.
    var removeBlockedReason: String? = nil
    /// #1335: why Send to Preview must refuse (a layout Take awaiting confirmation: `previewMoveRefusal`).
    var previewBlockedReason: String? = nil
}

enum SourceMenu {
    // Windows SourceMenuBuilder.cs reasons, verbatim.
    static let noSourceReason = "No source assigned"
    static let ruleLayerReason = "Follows a role or live rule"
    /// A screen-share layer's dimmed source items (C03): it shows whoever shares, never a Show Input.
    static let shareLayerReason = "Shows whoever is sharing a screen"
    static let notOnShowInputReason = "Not on a Show Input"
    static let assignFirstReason = "Assign a source first"
    static let noAudioReason = "Audio for this source isn't on the mixer yet"
    static let noIsoReason = "This source has no ISO"
    static let gradePopoutReason = "Grade from the console window"
    enum NoticeSurface: Equatable { case gradeNotice, studioStatus, none }
    /// Which notice the invoking surface can show: the Sources tab draws `gradeNotice`, the Studio tab of the console
    /// draws the status line, and the pop-out draws neither (its Grade… is dimmed instead of offered).
    static func gradeNoticeSurface(window: String, tab: StudioTab) -> NoticeSurface {
        // A pop-out draws no notice of its own, so Grade… is dimmed there rather than refused out of sight.
        guard window == "main" else { return .none }
        switch MenuNotice.line(action: .sourceGrade(slot: 0), origin: .contextMenu, window: window, tab: tab) {
        case .gradeNotice: return .gradeNotice
        case .studioStatus, .footer, .sceneEditMessage: return .studioStatus
        }
    }

    @MainActor
    static func gradeBlockedReason(_ model: AppModel, window: String) -> String? {
        if model.openSourceGradeWindow == nil { return gradeNotReadyReason }
        return gradeNoticeSurface(window: window, tab: model.selectedTab) == .none ? gradePopoutReason : nil
    }
    static let gradeNotReadyReason = "Grade is not ready yet. Show the Studio or Sources tab, then choose Grade… again."
    static func sourceChangedReason(slot: Int) -> String {
        "Input \(slot) now holds a different source, so nothing was done. Open the menu again."
    }
    static let sceneOnProgramReason = "On air: the scene is on Program"

    private static func edit(_ c: SourceMenuContext) -> MenuItemModel {
        guard let id = c.sourceId else { return .off("Edit source…", nil, c.noSourceReason ?? noSourceReason) }
        return .on("Edit source…", .edit(EditLink(kind: .source, id: id)))
    }

    private static func preview(_ title: String, _ c: SourceMenuContext) -> MenuItemModel {
        guard let key = c.sourceId else { return .off(title, nil, c.noSourceReason ?? noSourceReason) }
        guard let slot = c.slot else { return .off(title, nil, notOnShowInputReason) }
        if let held = c.previewBlockedReason { return .off(title, .sourcePreview(slot: slot, sourceKey: key), held) }
        return .on(title, .sourcePreview(slot: slot, sourceKey: key))
    }

    private static func slotItem(_ title: String, _ c: SourceMenuContext, needsAssigned: Bool,
                                 _ make: (Int) -> MenuAction) -> MenuItemModel {
        guard let slot = c.slot else { return .off(title, nil, notOnShowInputReason) }
        if needsAssigned, !c.assigned { return .off(title, make(slot), assignFirstReason) }
        return .on(title, make(slot))
    }

    /// Rename and Grade… act on a slot: they promise the source it held, so a slot re-seated while the menu was open
    /// is refused at the click (as Send to Preview and ISO record are), never acted on for its new occupant.
    private static func promisingSource(_ item: MenuItemModel, _ c: SourceMenuContext) -> MenuItemModel {
        guard let slot = c.slot, let key = c.sourceId else { return item }
        var item = item
        item.promise = .source(slot: slot, sourceKey: key)
        return item
    }

    private static func rename(_ c: SourceMenuContext) -> MenuItemModel {
        promisingSource(slotItem("Rename", c, needsAssigned: true) { .sourceRename(slot: $0) }, c)
    }

    private static func grade(_ c: SourceMenuContext) -> MenuItemModel {
        var item = promisingSource(slotItem("Grade…", c, needsAssigned: true) { .sourceGrade(slot: $0) }, c)
        if item.enabled, let reason = c.gradeBlockedReason { item.enabled = false; item.reason = reason }
        return item
    }

    private static func audio(_ c: SourceMenuContext) -> MenuItemModel {
        guard let channel = c.audioChannel else { return .off("Audio…", nil, noAudioReason) }
        return .on("Audio…", .edit(EditLink(kind: .audio, id: channel)))
    }

    private static func iso(_ c: SourceMenuContext) -> MenuItemModel {
        // Checked before the slot rule, as Windows does.
        if !c.isoAvailable { return .off("ISO record", nil, noIsoReason) }
        guard let slot = c.slot else { return .off("ISO record", nil, notOnShowInputReason) }
        // Stays: ISO-eligible slots always hold a source today, but the action must name one, so a slot without one is dimmed.
        guard let key = c.sourceId else { return .off("ISO record", nil, c.noSourceReason ?? noSourceReason) }
        var item = MenuItemModel.on("ISO record", .sourceIso(slot: slot, sourceKey: key, on: !c.isoOn))
        item.checked = c.isoOn
        return item
    }

    static func items(_ c: SourceMenuContext) -> [MenuItemModel] {
        var out = [edit(c), preview("Send to Preview", c), rename(c), grade(c), audio(c), iso(c)]
        if let sceneId = c.sceneId, let index = c.layerIndex {
            out.append(.separator)
            let action = MenuAction.sourceRemoveFromScene(sceneId: sceneId, layerIndex: index, layerId: c.layerId)
            let blocked = c.sceneOnProgram ? sceneOnProgramReason : c.removeBlockedReason
            var remove: MenuItemModel = blocked.map { .off("Remove from scene…", action, $0) } ?? .on("Remove from scene…", action)
            remove.confirm = true
            if let layerId = c.layerId, let source = c.layerSource {
                remove.promise = .layer(sceneId: sceneId, layerId: layerId, source: source)
            }
            out.append(remove)
        }
        return out
    }

    static func tileItems(_ c: SourceMenuContext) -> [MenuItemModel] {
        [preview("Send to Preview (one-up)", c), edit(c), audio(c), .separator, rename(c), grade(c), iso(c)]
    }

    /// The strip that carries this source's audio, only when the mixer has it.
    @MainActor
    private static func channel(_ model: AppModel, kind: String, sourceId: String) -> String? {
        let id: String
        switch kind {
        case "zoom": id = sourceId
        case ZoomScreenShareInput.kind: id = AudioConsolePolicy.shareAudioId   // #1460: the fixed share strip
        case "capture": id = "capture:" + sourceId
        case "media": id = AudioConsolePolicy.mediaId
        default: return nil
        }
        return model.strips.contains { $0.id == id } ? id : nil
    }

    @MainActor
    static func context(_ model: AppModel, slot: ShowInputSlot, sceneId: String? = nil, layerIndex: Int? = nil,
                        window: String = "main") -> SourceMenuContext {
        let key = slot.sourceKey
        // A scene layer is named by its stable id and what it shows (seed-aware, never seeding).
        let layer = sceneId.flatMap { id in layerIndex.flatMap { index in
            SceneSources.layers(model, sceneId: id).indices.contains(index) ? SceneSources.layers(model, sceneId: id)[index] : nil
        } }
        return SourceMenuContext(
            sourceId: key, name: slot.name.isEmpty ? "Input \(slot.id)" : slot.name, slot: slot.id,
            assigned: slot.kind != "unassigned",
            // Recording ISO only takes Zoom and capture sources (AppModel.isoResolve's eligible set).
            isoAvailable: slot.kind == "zoom" || slot.kind == "capture",
            isoOn: key.map(model.isoSelectedSourceIds.contains) ?? false,
            audioChannel: channel(model, kind: slot.kind, sourceId: slot.sourceId),
            sceneId: sceneId, layerIndex: layerIndex,
            sceneOnProgram: sceneId.map { $0 == model.programSceneId } ?? false,
            gradeBlockedReason: gradeBlockedReason(model, window: window),
            layerId: layer?.id, layerSource: layer.map { AppModel.layerLogSource($0.target, mediaAssetId: $0.mediaAssetId) },
            removeBlockedReason: sceneId.flatMap(model.removeSourceRefusal),
            previewBlockedReason: model.previewMoveRefusal)
    }

    @MainActor
    static func context(_ model: AppModel, tile: MultiviewTile, window: String = "main") -> SourceMenuContext {
        if let slotId = model.slotForSourceId(tile.id), let slot = model.slots.first(where: { $0.id == slotId }) {
            return context(model, slot: slot, window: window)
        }
        // A tile no slot holds: it is shown as it is, never matched to a guessed slot.
        let canonical = tile.id.hasPrefix("zoom:") || tile.id.hasPrefix("capture:")
        return SourceMenuContext(sourceId: tile.id, name: tile.label, slot: nil, assigned: true,
                                 isoAvailable: canonical, isoOn: model.isoSelectedSourceIds.contains(tile.id), audioChannel: nil,
                                 gradeBlockedReason: gradeBlockedReason(model, window: window))
    }
}

/// The in-window rename bubble (same idea as the Remove confirm: drawn inside the console, never a popover,
/// sheet or alert). Return applies, Esc cancels; it is a text field, so no Take or Return-confirm key acts under it.
struct SourceRenameBubble: View {
    @ObservedObject var model: AppModel
    let slot: Int
    @State private var text = ""
    @State private var expectedKey: String?
    @FocusState private var focused: Bool

    private var currentKey: String? { model.slots.first { $0.id == slot }?.sourceKey }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("Rename input \(slot)").font(.grotesk(13, .semibold)).foregroundStyle(Studio.textPrimary)
            TextField("Name", text: $text)
                .textFieldStyle(StudioFieldStyle())
                .focused($focused)
                .onSubmit(apply)
                .onExitCommand(perform: cancel)
            HStack(spacing: 10) {
                Spacer(minLength: 0)
                Button("Cancel", action: cancel).buttonStyle(GhostButtonStyle(tint: Studio.secondary))
                Button("Rename", action: apply).buttonStyle(AccentButtonStyle())
            }
        }
        .padding(14)
        .frame(width: 300)
        .background(RoundedRectangle(cornerRadius: 8).fill(Studio.panel))
        .overlay(RoundedRectangle(cornerRadius: 8).stroke(Studio.border, lineWidth: 1))
        .onAppear {
            expectedKey = currentKey
            text = model.slots.first { $0.id == slot }?.name ?? ""
            focused = true
        }
        // The slot now holds another source (or none): the bubble goes rather than rename the wrong one.
        .onChange(of: currentKey) { key in if key != expectedKey { cancel() } }
    }

    private func apply() { model.applySourceRename(slot: slot, expectedKey: expectedKey, name: text) }
    private func cancel() { model.sourceRenameRequest = nil }
}

extension View {
    /// Draws the source rename bubble inside this window; attach only where the window gets the model explicitly.
    func sourceRenameHost(model: AppModel) -> some View {
        overlay(alignment: .top) {
            if let slot = model.sourceRenameRequest {
                SourceRenameBubble(model: model, slot: slot).padding(.top, 56).id(slot)
            }
        }
    }
}
