import Foundation

/// What a scene layer follows. Replaces "nil slot means active speaker" with an
/// explicit target. Roles are per session and are never saved with a participant;
/// only the role id is persisted, and it resolves to its holder at sync time.
enum LayerTarget: Equatable {
    case activeSpeaker
    case slot(Int)
    case screenShare
    case role(String)
    /// A target kind this version does not know (a `follow` string a newer version
    /// wrote): kept verbatim, re-saved unchanged, rendered BLANK with a warning naming it.
    case unsupported(String)

    /// Precedence: a present `follow` (`"screen-share"`, else kept as `.unsupported`),
    /// then a present `roleId` (always a role: a known id is canonicalised, an unknown
    /// one is kept verbatim and renders blank as an unheld role), then `slotId`, else
    /// active speaker. An unknown follow or role never falls back to the slot or the
    /// active speaker: that would invent a source.
    init(slotId: Int?, follow: String?, roleId: String?) {
        if let follow {
            self = follow == "screen-share" ? .screenShare : .unsupported(follow)
        } else if let roleId {
            let known = ProductionRoles.roles.first { $0.value.caseInsensitiveCompare(roleId) == .orderedSame }
            self = .role(known?.value ?? roleId)
        } else if let slotId {
            self = .slot(slotId)
        } else {
            self = .activeSpeaker
        }
    }

    var persisted: (slotId: Int?, follow: String?, roleId: String?) {
        switch self {
        case .activeSpeaker: return (nil, nil, nil)
        case .slot(let n): return (n, nil, nil)
        case .screenShare: return (nil, "screen-share", nil)
        case .role(let id): return (nil, nil, id)
        case .unsupported(let kind): return (nil, kind, nil)
        }
    }
}

/// The three persisted target keys of a layer, exactly as a file carried them.
struct LayerTargetTriple: Equatable {
    var slotId: Int?
    var follow: String?
    var roleId: String?
}

/// What a layer shows and whether it is bound to anything, for the layer row and its warning.
struct LayerResolution: Equatable {
    let label: String
    var warning: String?
    let participantId: String?
    /// Set (1-based) when the core will blank this layer because that earlier layer already
    /// shows the same person (AppModel.layerResolution).
    var blankedByLayer: Int? = nil
}

extension LayerTarget {
    /// Pure. `slotNumber` is the 1-based LAYER number (operator text says "Layer N"; inputs
    /// are "Input N"). Roles resolve to their holder only while the holder is on the roster;
    /// nobody is substituted. No label ever ends in an empty part. `holding`: the core reports
    /// it is holding the last share picture for THIS layer's scene on Program
    /// (sessionState.screenShare, AppModel.screenShareHoldsScene).
    static func resolve(_ target: LayerTarget, slotNumber: Int, slots: [ShowInputSlot],
                        roster: [RosterParticipant], roles: [String: String],
                        holding: Bool = false) -> LayerResolution {
        let layer = "Layer \(slotNumber)"
        switch target {
        case .role(let roleId):
            guard !roleId.isEmpty else {
                return LayerResolution(label: "Unknown role", warning: "\(layer): this layer's role is missing.",
                                       participantId: nil)
            }
            let roleLabel = ProductionRoles.label(roleId)
            let holder = roles.first { $0.value.caseInsensitiveCompare(roleId) == .orderedSame }?.key
            if let holder, let person = roster.first(where: { $0.id == holder }) {
                return LayerResolution(label: "\(roleLabel) · \(person.name.isEmpty ? "unnamed guest" : person.name)",
                                       warning: nil, participantId: person.id)
            }
            guard ProductionRoles.isKnown(roleId) else {
                return LayerResolution(label: "Unknown role · \(roleId)",
                                       warning: "\(layer): role \"\(roleId)\" does not exist in this version.",
                                       participantId: nil)
            }
            return LayerResolution(label: "\(roleLabel) · not assigned",
                                   warning: "\(layer): \(roleLabel) is not assigned.",
                                   participantId: nil)
        case .screenShare:
            // The share route binds the SHARE, never a person: participantId stays nil in every
            // state. The owner's hold is said, never hidden.
            if holding {
                return LayerResolution(label: "Screen share · held picture",
                                       warning: "\(layer): screen share ended. Program is holding the last picture.",
                                       participantId: nil)
            }
            if let sharer = roster.first(where: \.sharingScreen) {
                return LayerResolution(label: "Screen share · \(sharer.name.isEmpty ? "unnamed guest" : sharer.name)",
                                       warning: nil, participantId: nil)
            }
            return LayerResolution(label: "Screen share · nobody sharing",
                                   warning: "\(layer): nobody is sharing a screen.",
                                   participantId: nil)
        case .slot(let id):
            guard let slot = slots.first(where: { $0.id == id }), slot.kind != "unassigned" else {
                return LayerResolution(label: "Input \(id) · not assigned",
                                       warning: "\(layer): Input \(id) is not assigned.",
                                       participantId: nil)
            }
            if slot.kind == ZoomScreenShareInput.kind {
                // #1460: a layer on the share INPUT is a share layer: the same sharer, hold and
                // nobody-sharing states as the Automatic - Screen Share mode, named as the input.
                let share = resolve(.screenShare, slotNumber: slotNumber, slots: slots, roster: roster,
                                    roles: roles, holding: holding)
                return LayerResolution(label: "Input \(id) · \(share.label)", warning: share.warning,
                                       participantId: nil)
            }
            return LayerResolution(label: slot.name.isEmpty ? "Input \(id)" : "Input \(id) · \(slot.name)",
                                   warning: nil, participantId: nil)
        case .unsupported(let kind):
            guard !kind.isEmpty else {
                return LayerResolution(label: "Unsupported target",
                                       warning: "\(layer): this layer's target is not supported by this version.",
                                       participantId: nil)
            }
            return LayerResolution(label: "Unsupported target · \(kind)",
                                   warning: "\(layer): target \"\(kind)\" is not supported by this version.",
                                   participantId: nil)
        case .activeSpeaker:
            return LayerResolution(label: "Active speaker", warning: nil, participantId: nil)
        }
    }
}

/// The core's share hold as published in sessionState.screenShare
/// (native/src/core/CoreStateCapture.cpp:820-826: holding, heldSceneId). Pure parse. An absent
/// node is unknown (the last reading stands); a wrong-typed field is no hold: the shell never
/// claims one the core did not report.
struct ScreenShareHoldObservation: Equatable {
    var holding = false
    var heldSceneId = ""

    /// nil when the node is absent: UNKNOWN, so the caller keeps its last reading (review round 1).
    static func parse(_ snapshot: JSONObject) -> ScreenShareHoldObservation? {
        guard let node = snapshot["screenShare"] as? JSONObject else { return nil }
        return ScreenShareHoldObservation(holding: node["holding"] as? Bool ?? false,
                                          heldSceneId: node["heldSceneId"] as? String ?? "")
    }

    /// Whether the core is holding the last share picture for `sceneId`.
    func holds(_ sceneId: String) -> Bool { holding && !heldSceneId.isEmpty && heldSceneId == sceneId }
}

/// The layer row's source menu: Follow, Roles, Show inputs. Pure.
struct LayerSourceMenu {
    struct Item: Equatable { let title: String; let target: LayerTarget }
    struct Section: Equatable { let title: String; let items: [Item] }

    static func roleItems(roster: [RosterParticipant], roles: [String: String]) -> [Item] {
        ProductionRoles.roles.map { role in
            Item(title: LayerTarget.resolve(.role(role.value), slotNumber: 0, slots: [], roster: roster,
                                            roles: roles).label,
                 target: .role(role.value))
        }
    }

    static func sections(slots: [ShowInputSlot], roster: [RosterParticipant], roles: [String: String],
                         includeScreenShare: Bool) -> [Section] {
        var follow = [Item(title: "Active speaker", target: .activeSpeaker)]
        if includeScreenShare { follow.append(Item(title: "Screen share", target: .screenShare)) }
        return [
            Section(title: "Follow", items: follow),
            Section(title: "Roles", items: roleItems(roster: roster, roles: roles)),
            Section(title: "Show inputs", items: slots.filter { $0.kind != "unassigned" }.map {
                Item(title: "Input \($0.id) · \($0.name)", target: .slot($0.id))
            }),
        ]
    }
}

/// The readiness strip's sharing prompt (C03 Task 10). Pure: the strip and the Scene menu only
/// render it. The button cues the share scene to PREVIEW; nothing here ever Takes.
struct SharePrompt: Equatable {
    let text: String
    /// "Cue <the share scene's name>" (review round 1: never promise a scene it does not cue),
    /// or the guidance when no scene shows a share.
    let buttonTitle: String
    /// The first rail scene with a screen-share layer, nil when there is none.
    let sceneId: String?
    /// False when there is no share scene, or it is already on Preview or Program.
    let canCue: Bool
    /// Why the button is dimmed while a share scene exists ("Already on Preview" / "Already on
    /// Program", the rail's words); nil when it can cue or when the title is itself the guidance.
    var reason: String? = nil

    static let addLayerTitle = "Add a screen share layer in Scenes"
    static let nobodySharing = "Nobody is sharing a screen."
    static let sceneNoLongerShares = "That scene no longer shows a screen share."
    static let onPreview = "Already on Preview"
    static let onProgram = "Already on Program"

    static func cueTitle(_ sceneName: String) -> String {
        let name = sceneName.trimmingCharacters(in: .whitespacesAndNewlines)
        return name.isEmpty ? "Cue the screen share scene" : "Cue \(name)"
    }

    /// A scene whose routes carry a screen share: a non-Tiles scene (a Tiles scene sends no
    /// routes) with a screen-share layer that is not a media layer. #1460: a layer on the Zoom
    /// screen share INPUT counts (resolved through `slots`; the stored target alone misses it).
    static func showsShare(_ scene: SceneDef, slots: [ShowInputSlot] = []) -> Bool {
        scene.tiles == nil && scene.layers.contains {
            ZoomScreenShareInput.isShareLayer($0.target, slots: slots) && $0.mediaAssetId == nil
        }
    }

    /// nil when nobody shares. `scenes` in rail order.
    static func decide(sharerName: String?, scenes: [SceneDef], programSceneId: String = "",
                       previewSceneId: String = "", slots: [ShowInputSlot] = []) -> SharePrompt? {
        guard let sharerName else { return nil }
        let text = "\(sharerName) is sharing"
        guard let scene = scenes.first(where: { showsShare($0, slots: slots) }) else {
            return SharePrompt(text: text, buttonTitle: addLayerTitle, sceneId: nil, canCue: false)
        }
        let reason = scene.id == previewSceneId ? onPreview : scene.id == programSceneId ? onProgram : nil
        return SharePrompt(text: text, buttonTitle: cueTitle(scene.name), sceneId: scene.id,
                           canCue: reason == nil, reason: reason)
    }

    /// Pure click re-check (strip button and menu item alike): the refusal, or nil to cue.
    static func refusal(promisedSceneId: String?, sharing: Bool, scenes: [SceneDef],
                        programSceneId: String, previewSceneId: String, slots: [ShowInputSlot] = []) -> String? {
        guard sharing else { return nobodySharing }
        guard let id = promisedSceneId, let scene = scenes.first(where: { $0.id == id }),
              showsShare(scene, slots: slots) else {
            return sceneNoLongerShares
        }
        if id == previewSceneId { return onPreview }
        if id == programSceneId { return onProgram }
        return nil
    }
}
