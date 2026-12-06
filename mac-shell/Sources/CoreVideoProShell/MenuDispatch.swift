// C18a: the one dispatcher. A MenuAction becomes a call to an action that already exists;
// no menu has a path of its own to the core. This file adds no new command: a Take is
// the one Take entry (`take()`), a removal is `deleteScene`, a cue is `selectPreviewScene`.
// A menu's items are built from the model when the view that carries it is drawn (SwiftUI evaluates a
// `.contextMenu` / `CommandMenu` body with the view, and again on each model change), not at the moment it opens,
// so an item can be stale by the click: every action re-checks here. The pending confirm is shell-only, so a core
// respawn needs no re-arm.

import AppKit
import Foundation

enum MenuConfirmCopy {
    /// "Remove the scene <name>?" (new Mac sentence, owner to read before merge).
    @MainActor
    static func sentence(for action: MenuAction, model: AppModel) -> String {
        switch action {
        case .sceneRemove(let id): return sceneSentence(name: model.sceneName(id))
        case .sourceRemoveFromScene(let sceneId, let index, let layerId):
            // Read only: `performMenu` has already refused an on-air scene and seeded an off-air preset.
            if let layerId { return model.layerRemoval(sceneId: sceneId, layerId: layerId)?.sentence ?? "" }
            return model.removeLayerSentence(sceneId: sceneId, layerIndex: index) ?? ""
        default: return ""
        }
    }

    static func sceneSentence(name: String) -> String { "Remove the scene \(name)?" }

    /// "Remove <source> from <scene>?" (new Mac sentence, owner to read before merge).
    static func sourceRemoveSentence(source: String, scene: String) -> String { "Remove \(source) from \(scene)?" }

    /// "Remove the <layer> layer from <scene>?" (C03 review round 1 ruling): a share, role, slot or speaker layer is
    /// named as the layer, so the confirm never reads like removing a guest from the show.
    static func layerRemoveSentence(target: LayerTarget, scene: String) -> String {
        let layer: String
        switch target {
        case .screenShare: layer = "screen share"
        case .role(let id): layer = id.isEmpty ? "role" : ProductionRoles.label(id)
        case .slot(let n): layer = "Input \(n)"
        case .activeSpeaker: layer = "active speaker"
        case .unsupported: layer = "unsupported"
        }
        return "Remove the \(layer) layer from \(scene)?"
    }

    /// Pure: is this pending confirm no longer true of the show? (Its scene is gone, on air, or renamed.)
    static func isStale(_ pending: PendingConfirm, scenes: [(id: String, name: String)], programSceneId: String) -> Bool {
        guard case .sceneRemove(let id) = pending.action else { return false }
        guard let scene = scenes.first(where: { $0.id == id }), id != programSceneId else { return true }
        return pending.sentence != sceneSentence(name: scene.name)
    }

    /// The stable identity of what the action removes. Read after `sentence(for:)` (which seeds a preset's layers),
    /// so the ids exist.
    @MainActor
    static func target(for action: MenuAction, model: AppModel) -> String? {
        guard case .sourceRemoveFromScene(let sceneId, let index, let layerId) = action else { return nil }
        if let layerId { return layerId }
        let layers = model.scenes.first { $0.id == sceneId }?.layers ?? []
        return layers.indices.contains(index) ? layers[index].id : nil
    }

    /// Where the Abandon Take confirm points: the footer's Abandon Take button.
    static let abandonTakeAnchor = "take:abandon"

    static func anchor(for action: MenuAction) -> String {
        switch action {
        case .sceneRemove(let id): return "scene:\(id)"
        case .sourceRemoveFromScene(let sceneId, let index, _): return "layer:\(sceneId):\(index)"
        case .abandonTake: return abandonTakeAnchor
        default: return ""
        }
    }
}

/// Where a menu was used: a right-click menu, or the menu bar.
enum MenuOrigin: Equatable { case contextMenu, menuBar }

/// The status lines a menu refusal can be shown on.
enum MenuNoticeLine: Equatable {
    /// `takeStatus`: the footer, drawn on every tab of the main window. Written only over a replaceable status
    /// (`MenuRefusalNotice.mayReplace`), never over a failure.
    case footer
    /// `studioCommandStatus`: drawn on the Studio tab's multiview canvas only.
    case studioStatus
    /// `gradeNotice`: drawn in the source inspector's grade section on the Sources tab.
    case gradeNotice
    /// `sceneEditMessage`: drawn by the scene rail (Studio tab) and the Scenes tab. `deleteScene` writes its own
    /// refusal there, so a Remove refused on those tabs is shown once, on that line.
    case sceneEditMessage
}

enum MenuNotice {
    /// THE one decision about where a menu refusal is shown. Pure. The menu bar is used from any tab, so its
    /// refusals go to the footer, which every tab draws. A right-click menu in the console shows its refusal on
    /// the line that tab draws: the Studio status line on Studio; the grade notice for Grade… on Sources;
    /// otherwise the footer. A right-click menu in a pop-out uses the footer (the pop-outs draw no status line).
    static func line(action: MenuAction, origin: MenuOrigin, window: String, tab: StudioTab) -> MenuNoticeLine {
        if case .sceneRemove = action, window == "main", tab == .studio || tab == .scenes { return .sceneEditMessage }
        guard origin == .contextMenu, window == "main" else { return .footer }
        switch tab {
        case .studio: return .studioStatus
        case .sources:
            if case .sourceGrade = action { return .gradeNotice }
            return .footer
        default: return .footer
        }
    }
}

@MainActor
extension AppModel {
    static let sceneQueueFailure = "That scene could not be queued on Preview, so nothing was taken."
    static let takeNotConfirmed = "Take was not confirmed by the engine."

    /// A dimmed item or one without an action does nothing. An item that removes asks first,
    /// in the window it was opened in; everything else dispatches at once.
    /// An item that promised something (`MenuItemModel.promise`) is re-checked first: a mismatch does nothing and
    /// says so where the operator is. Only the console window draws the confirm, so an item that asks one is
    /// refused from a pop-out (its builders dim it there; this is the fail-closed check behind them).
    func performMenu(_ item: MenuItemModel, window: String = "main", anchor: String? = nil,
                     origin: MenuOrigin = .contextMenu) {
        guard item.enabled, !item.isSeparator, var action = item.action else { return }
        func refuse(_ text: String) { showMenuRefusal(text, for: action, origin: origin, window: window) }
        if let promise = item.promise, !menuPromiseHolds(promise, for: action) {
            ShellLog.write("menu: refused, changed since the menu opened: \(Self.promiseLog(promise)) window=\(window)")
            // A slot re-seated meanwhile says so in the same words as Send to Preview and ISO record.
            if case .source(let slot, _) = promise { return refuse(SourceMenu.sourceChangedReason(slot: slot)) }
            return refuse(Self.menuPromiseChanged)
        }
        if item.confirm {
            guard window == "main" else { return refuse(PopoutMenuRule.consoleOnlyReason) }
            var target: String?
            if case .sourceRemoveFromScene(let sceneId, let index, let named) = action {
                // Refused BEFORE anything is seeded: seeding an on-air preset would freeze its layout and change its
                // route ids on Program (the scene went on air, or a Take is running, since the menu was built).
                if let refusal = removeSourceRefusal(sceneId) { return refuse(refusal) }   // #1335/#1340: one decision
                guard sceneExists(sceneId) else { return refuse(Self.menuPromiseChanged) }
                // An off-air preset is seeded with what it already shows (nothing changes on screen), then the
                // layer the menu named is found by its id at the position it holds now.
                ensureLayers(for: sceneId)
                let layers = scenes.first { $0.id == sceneId }?.layers ?? []
                guard let layerId = named ?? (layers.indices.contains(index) ? layers[index].id : nil),
                      let now = layerRemoval(sceneId: sceneId, layerId: layerId) else { return refuse(Self.menuPromiseChanged) }
                action = .sourceRemoveFromScene(sceneId: sceneId, layerIndex: now.index, layerId: layerId)
                target = layerId
            }
            requestConfirm(PendingConfirm(anchor: anchor ?? MenuConfirmCopy.anchor(for: action), window: window,
                                          sentence: MenuConfirmCopy.sentence(for: action, model: self), action: action,
                                          target: target ?? MenuConfirmCopy.target(for: action, model: self), origin: origin))
        } else {
            dispatchMenu(action, window: window, origin: origin)
        }
    }

    /// Shows a menu refusal on the line `MenuNotice.line` names. The footer is written only over a replaceable
    /// status, and the sentence is remembered so it is cleared on the next successful menu action or tab change.
    func showMenuRefusal(_ text: String, for action: MenuAction, origin: MenuOrigin, window: String) {
        guard !text.isEmpty else { return }
        switch MenuNotice.line(action: action, origin: origin, window: window, tab: selectedTab) {
        case .studioStatus: studioCommandStatus = text
        case .gradeNotice: gradeNotice = text
        case .sceneEditMessage: sceneEditMessage = text
        case .footer:
            guard MenuRefusalNotice.mayReplace(takeStatus, lastNotice: menuRefusalText) else { return }
            takeStatus = text
            menuRefusalText = text
        }
    }

    /// Does this slot still hold the source the menu named? (A guest who left and a newcomer auto-seated, or a
    /// reassignment, changes it.)
    func slotHolds(_ slotId: Int, sourceKey: String) -> Bool {
        guard let slot = slots.first(where: { $0.id == slotId }), slot.kind != "unassigned" else { return false }
        return slot.sourceKey == sourceKey
    }

    /// The one switch over MenuAction. Exhaustive, no `default:`: a new case does not compile until it has an arm.
    /// Every refusal goes through `showMenuRefusal` (MenuNotice.line decides the line).
    func dispatchMenu(_ action: MenuAction, window: String, origin: MenuOrigin = .contextMenu) {
        func refuse(_ text: String) { showMenuRefusal(text, for: action, origin: origin, window: window) }
        switch action {
        case .edit(let link):
            // The navigator writes its refusal to the Studio line only; elsewhere it must also show where the menu was.
            if let refusal = openEdit(link, window: window),
               MenuNotice.line(action: action, origin: origin, window: window, tab: selectedTab) != .studioStatus {
                refuse(refusal)
            }
        case .back: goBack()
        // The share cue's whole re-check (sharer, scene, share layer, not on a bus) runs here, on every path.
        case .shareCue(let id): cueScreenShareScene(promisedSceneId: id, origin: origin, window: window)
        case .sceneCue(let id):
            guard sceneExists(id) else { return }
            if let held = previewMoveRefusal { return refuse(held) }   // #1335: a layout Take awaits confirmation
            selectPreviewScene(id)
        case .sceneTake(let id): Task { @MainActor in _ = await self.takeScene(id, origin: origin, window: window) }
        case .sceneRename(let id): sceneRenameRequest = id
        case .sceneDuplicate(let id):
            if let held = previewMoveRefusal { return refuse(held) }   // the copy is cued to Preview (#1335)
            duplicateScene(id)
        case .sceneRemove(let id):
            // Re-checked here, not trusted from when the menu opened.
            if let refusal = deleteScene(id) { refuse(refusal) }
        case .sourcePreview(let slot, let key):
            // Only the source the operator chose: a slot re-seated since the menu was drawn is not cued.
            guard slotHolds(slot, sourceKey: key) else { return refuse(SourceMenu.sourceChangedReason(slot: slot)) }
            if let held = previewMoveRefusal { return refuse(held) }   // #1335: a layout Take awaits confirmation
            // Exactly the tile click: cue that source one-up to Preview. Never a Take.
            previewMultiviewSlot(slot)
        case .sourceIso(let slot, let key, let on):
            guard slotHolds(slot, sourceKey: key) else { return refuse(SourceMenu.sourceChangedReason(slot: slot)) }
            // The state the item promised, never a toggle: an ISO flipped elsewhere meanwhile is left as it is.
            setSlotIso(slot, on: on)
        case .sourceRename(let slot):
            cancelConfirm()           // the bubble and an anchorless confirm draw at the same spot: one at a time
            sourceRenameRequest = slot
            // The bubble is drawn in the console; a Rename asked in a pop-out brings the console forward.
            if window != "main" { MainWindowTracker.openMain?() }
        case .sourceGrade(let slot):
            // No return point: the grade editor is its own window, not a place to come Back from. Never silent.
            let refusal: String?
            if let open = openSourceGradeWindow { refusal = openGradeWorkspace(slotId: slot, openWindow: open) }
            else { refusal = SourceMenu.gradeNotReadyReason }
            if let refusal { refuse(refusal) }
        case .sourceRemoveFromScene(let sceneId, let index, let layerId):
            // Re-checked here, not trusted from when the menu opened. By the layer's id; the index only when the
            // action was built without one.
            let refusal = layerId.map { removeSourceFromScene(sceneId: sceneId, layerId: $0) }
                ?? removeSourceFromScene(sceneId: sceneId, layerIndex: index)
            if let refusal { refuse(refusal) }
        // The state the item promised, never a toggle: a strip changed elsewhere since the menu opened is not flipped back.
        case .audioMute(let id, let on): editStrip(id) { $0.muted = on }      // the operator's mute; never sourceMuted
        case .audioSolo(let id, let on): editStrip(id) { $0.solo = on }
        case .audioRoute(let channel, let bus, let on):
            // Only an existing strip and bus; the same send calls the matrix uses, so no path avoids a strip.
            guard strips.contains(where: { $0.id == channel }), buses.contains(where: { $0.id == bus }) else { return }
            let routed = sendGain(source: channel, bus: bus) != nil
            if on, !routed { selectOrRouteSend(source: channel, bus: bus) }
            else if !on, routed { removeSend(source: channel, bus: bus) }
        case .audioLipSync(let id):
            guard strips.contains(where: { $0.id == id }) else { return }
            // Asked now, not when the menu was drawn. A refused popover leaves the strip selection alone.
            if let reason = guestAvSync.blockedReason(forChannel: id) { return refuse(reason) }
            selectAudioStrip(id)
            guestLipSyncPopoverOpen = guestAvSync.canAdjust
        case .take:
            // Re-checked at the click: a menu drawn a moment ago may be stale. Never queues behind a Take in flight.
            if let reason = takeBlockedReason { return refuse(reason) }
            if let takeForTesting { takeForTesting() } else { Task { @MainActor in _ = await self.take() } }
        case .fadeToBlack:
            if let reason = fadeToBlackRefusal { return refuse(reason) }
            Task { @MainActor in await self.toggleProgramBlackout() }
        case .selectTab(let tab):
            guard tab != .comms || CommsGate.enabled else { return }
            selectedTab = tab
        case .multiviewLayout(let mode):
            guard MenuBarModel.layouts.contains(where: { $0.mode == mode }) else { return }
            configureMultiviewer(mode: mode)
        case .recording(let on):
            // The direction the title promised. Already there (changed elsewhere since the menu was drawn): nothing.
            if let refusal = recordingMenuRefusal(on: on) { return refuse(refusal) }
            if on { toggleRecording() } else { stopRecording() }
        case .streaming(let on):
            if streamingDesired == on { return refuse(on ? Self.streamAlreadyStarted : Self.streamAlreadyStopped) }
            toggleStreaming()
        case .openWindow(let id): openWindowById?(id)
        case .abandonTake(let id):
            // Re-checked at the confirm: the same Take must still be waiting.
            guard waitingTakeId == id, canAbandonTake else { return refuse(Self.abandonTakeGone) }
            Task { @MainActor in _ = await self.abandonGuardedTake(expectedTakeId: id) }
        case .editLayoutHere:
            // The monitor menu's entry to the in-place editor (the Studio "Edit layout" chip). Closing always works;
            // opening is refused, where the operator is, when there is nothing editable or the menu was in a pop-out.
            if !studioLayoutEditing, let refusal = layoutEditRefusal(window: window) { return refuse(refusal) }
            toggleStudioLayoutEditing()
        }
    }

    /// Why the in-place layout editor cannot open from a menu: it is drawn in the console's multiview, it edits
    /// the Preview scene only, and never a Tiles wall. The same sentences the chip shows.
    func layoutEditRefusal(window: String) -> String? {
        if window != "main" { return PopoutMenuRule.consoleOnlyReason }
        guard let target = sceneEditTargetId else { return Self.noPreviewSceneMessage }
        if let refusal = sceneMutationRefusal(target) { return refusal }   // a busy Take: the write is closed
        return isTilesScene(target) ? Self.tilesLayersRefusal : nil
    }

    static let recordingAlreadyStarted = "Recording had already started."
    static let recordingAlreadyStopped = "Recording had already stopped."
    static let recordingStillFinishing = "The last recording is still finishing. Choose Start Recording again in a moment."
    static let streamAlreadyStarted = "The stream had already started."
    static let streamAlreadyStopped = "The stream had already stopped."

    /// Why Start/Stop Recording must not run now, or nil. The same terms as the control API's set (ControlSurface
    /// outputSet): already in that state, or a start while the last take is still live, which would stop it.
    func recordingMenuRefusal(on: Bool) -> String? {
        if on {
            if recordingDesired { return Self.recordingAlreadyStarted }
            if recordingObservedLive { return Self.recordingStillFinishing }
            return nil
        }
        return recordingNeedsStop ? nil : Self.recordingAlreadyStopped
    }

    /// "<name> was not run. Press it again from the Studio tab." (new Mac sentence, owner to read.)
    static func menuSelectionRefused(_ name: String) -> String { TakeStatusText.menuRefused(name) }

    /// Shown on the status line that every tab's footer carries (`takeStatus`), where Take and Fade to black
    /// already report; cleared on the next successful menu action or tab change so it is never stale.
    func clearMenuRefusal() {
        if let text = menuRefusalText, takeStatus == text { takeStatus = "" }
        menuRefusalText = nil
    }

    /// A menu-bar item. What fired it is decided by `MenuInvocationClassifier` from the current event and THIS
    /// item's own shortcut: only that key stroke is a key equivalent and passes the one gate (`MenuKeyGate`) as
    /// such; anything else is a deliberate selection (click, keyboard menu navigation). Take and Fade to black
    /// fail closed when the event is unknown. A held key's repeats never fire Take, Fade to black or anything
    /// else that toggles on-air state. What a refusal shows is `MenuRefusalNotice`'s decision. An explicit
    /// `invocation` overrides the classification.
    func performMenuBar(_ item: MenuItemModel, invocation: MenuInvocation? = nil) {
        guard item.enabled, !item.isSeparator, let action = item.action else { return }
        let event = (currentMenuEventForTesting ?? MenuEventInfo.live)()
        let cls: MenuInvocationClass = invocation.map { $0 == .keyEquivalent ? .keyEquivalent : .selection }
            ?? MenuInvocationClassifier.classify(event: event, shortcut: item.shortcut)
        let how = invocation ?? MenuInvocationClassifier.invocation(cls, action: action)
        let key = menuKeyStateForTesting ?? MenuKeyState.live()
        if let refusal = MenuKeyGate.refusal(action, invocation: how, isRepeat: event?.isRepeat == true, tab: selectedTab,
                                             consoleIsKeyWindow: key.consoleIsKeyWindow, textEntryFocus: key.textEntryFocus,
                                             quitPromptVisible: quitPromptVisible || quitFinishing) {
            if let text = MenuRefusalNotice.text(action: action, refusal: refusal, classification: cls,
                                                 currentStatus: takeStatus, lastNotice: menuRefusalText) {
                showMenuRefusal(text, for: action, origin: .menuBar, window: "main")
            }
            return
        }
        clearMenuRefusal()
        performMenu(item, window: "main", origin: .menuBar)
    }

    /// The Scenes tab's Delete: the same Remove… item and the same in-window confirm as the rail. A refusal is
    /// shown on the status line, not asked about.
    func requestSceneRemove(_ sceneId: String, window: String = "main") {
        guard sceneExists(sceneId),
              let item = SceneMenu.items(SceneMenu.context(self, sceneId: sceneId))
                .first(where: { $0.action == .sceneRemove(sceneId) }) else { return }
        if item.enabled { performMenu(item, window: window) } else { sceneEditMessage = item.reason ?? "" }
    }

    /// Why a scene that is not on Preview yet cannot be Taken; the same terms as `canTake`, asked WITHOUT cueing.
    private func takeSceneBlockedReason(_ sceneId: String) -> String? {
        if takeInFlight { return Self.takeRunning }
        // #1335: a layout Take awaiting confirmation is checked with Check Take, never by cueing another scene (the
        // cue would move Preview under its rollback).
        if pendingGuardedTake != nil { return Self.takeAwaitingConfirmation }
        if unconfirmedTake != nil { return Self.takeUnconfirmedBusy }
        if graphics.playout.layoutPreparing { return Self.takeLayoutPreparing }
        if !sceneExists(programSceneId) { return Self.takeNoProgram }
        if graphics.playout.preparedLayout == nil && sceneId == programSceneId { return Self.takeSceneOnProgram }
        return nil
    }
    static let takeSceneOnProgram = "That scene is already on Program."

    /// Cue, then Take, as one gesture (port of Windows SceneMenuActions.TakeSceneAsync). Returns the
    /// status it set, nil when the Take went through. A refusal is shown where the menu was used (`showMenuRefusal`).
    func takeScene(_ sceneId: String, origin: MenuOrigin = .contextMenu, window: String = "main") async -> String? {
        func fail(_ text: String) -> String {
            showMenuRefusal(text, for: .sceneTake(sceneId), origin: origin, window: window)
            return text
        }
        guard sceneExists(sceneId) else { return fail(Self.sceneQueueFailure) }
        // Asked BEFORE cueing: a cue during a Take in flight would move Preview under that Take's rollback.
        if let reason = takeSceneBlockedReason(sceneId) { return fail(reason) }
        selectPreviewScene(sceneId)
        guard previewSceneId == sceneId else { return fail(Self.sceneQueueFailure) }
        if let reason = takeBlockedReason { return fail(reason) }
        let generation = takeCoreGeneration
        if case .failed(let text) = await take() {
            let reason = text.isEmpty ? Self.takeNotConfirmed : text
            return generation == takeCoreGeneration ? fail(reason) : reason
        }
        return nil
    }

    // ── source actions (C18a Lane 2) ─────────────────────────────────────────

    /// The ONE function that names a layer: the canvas box, the layer card and the menu sentences all call it
    /// (the card's Text, SceneCanvas label(for:) and layerRemoval). A media layer reads its asset; every other target takes PR #1302's label
    /// (LayerTarget.resolve): "Input <n> · <name>", "Input <n> · not assigned", a role with its holder or
    /// "not assigned", "Screen share · <sharer>" / "· nobody sharing" / "· held picture", "Unsupported target",
    /// "Active speaker" (only a layer that follows the speaker).
    func layerSourceName(_ layer: SceneLayer) -> String {
        if let asset = layer.mediaAssetId { return mediaAssets.first { $0.id == asset }?.name ?? asset }
        // A screen-share layer on the scene the core holds a share picture for reads "held picture".
        let owner = scenes.first { $0.layers.contains { $0.id == layer.id } }?.id
        return LayerTarget.resolve(layer.target, slotNumber: 0, slots: slots,
                                   roster: roster, roles: productionRoles.byParticipant,
                                   holding: owner.map(screenShareHoldsScene) ?? false).label
    }

    /// The LOG form of a layer's source: ids only, never a display name (support bundles carry the log).
    /// `slot:3`, `role:host`, `media:<assetId>`, `active-speaker`, `screen-share`, `unsupported:<kind>`.
    /// Pure. Never use `layerSourceName` in a log line: it names guests.
    nonisolated static func layerLogSource(_ target: LayerTarget, mediaAssetId: String? = nil) -> String {
        if let mediaAssetId { return "media:\(mediaAssetId)" }
        switch target {
        case .activeSpeaker: return "active-speaker"
        case .slot(let n): return "slot:\(n)"
        case .screenShare: return "screen-share"
        case .role(let id): return "role:\(id)"
        case .unsupported(let kind): return "unsupported:\(kind)"
        }
    }

    /// Where a layer is now and what its Remove sentence says, or nil when the scene or the layer is gone. Pure read.
    func layerRemoval(sceneId: String, layerId: String) -> (index: Int, sentence: String)? {
        guard let scene = scenes.first(where: { $0.id == sceneId }),
              let index = scene.layers.firstIndex(where: { $0.id == layerId }) else { return nil }
        let layer = scene.layers[index]
        // A media layer names its asset; every other layer is named as a LAYER, never a guest (C03 round 1).
        if layer.mediaAssetId != nil {
            return (index, MenuConfirmCopy.sourceRemoveSentence(source: layerSourceName(layer), scene: scene.name))
        }
        return (index, MenuConfirmCopy.layerRemoveSentence(target: layer.target, scene: scene.name))
    }

    func removeLayerSentence(sceneId: String, layerIndex: Int) -> String? {
        guard let scene = scenes.first(where: { $0.id == sceneId }), scene.layers.indices.contains(layerIndex) else { return nil }
        return layerRemoval(sceneId: sceneId, layerId: scene.layers[layerIndex].id)?.sentence
    }

    /// Removes one layer from a scene and binds nothing in its place (a route with no source renders blank).
    /// Returns the refusal, nil when it went through or there was nothing at that index.
    @discardableResult
    func removeSourceFromScene(sceneId: String, layerIndex: Int) -> String? {
        if let refusal = removeSourceRefusal(sceneId) { return refusal }   // #1335/#1340: one decision
        guard sceneExists(sceneId) else { return nil }
        ensureLayers(for: sceneId)
        guard let scene = scenes.first(where: { $0.id == sceneId }), scene.layers.indices.contains(layerIndex) else { return nil }
        removeLayer(sceneId: sceneId, layerId: scene.layers[layerIndex].id)
        return nil
    }

    /// Removes the layer with this id (and nothing in its place); a layer that is gone removes nothing.
    @discardableResult
    func removeSourceFromScene(sceneId: String, layerId: String) -> String? {
        if let refusal = removeSourceRefusal(sceneId) { return refusal }   // #1335/#1340: one decision
        guard sceneExists(sceneId) else { return nil }
        ensureLayers(for: sceneId)
        guard scenes.first(where: { $0.id == sceneId })?.layers.contains(where: { $0.id == layerId }) == true else { return nil }
        removeLayer(sceneId: sceneId, layerId: layerId)
        return nil
    }

    /// Applies the rename bubble. Only to the source the bubble was opened for: if the slot was reassigned or
    /// unassigned meanwhile, nothing is renamed. The request is cleared either way.
    @discardableResult
    func applySourceRename(slot: Int, expectedKey: String?, name: String) -> Bool {
        defer { if sourceRenameRequest == slot { sourceRenameRequest = nil } }
        guard let held = slots.first(where: { $0.id == slot }), held.kind != "unassigned",
              let key = held.sourceKey, key == expectedKey else { return false }
        ShowInputWriteScope.run("operator-rename") { setSlotName(slotId: slot, name) }
        return true
    }
}
