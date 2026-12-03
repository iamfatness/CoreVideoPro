import Foundation

/// What a scene layer follows. Replaces "nil slot means active speaker" with an
/// explicit target. Roles are per session and are never saved with a participant;
/// only the role id is persisted, and it resolves to its holder at sync time.
enum LayerTarget: Equatable {
    case activeSpeaker
    case slot(Int)
    case screenShare
    case role(String)

    /// Precedence: `follow == "screen-share"`, then a `roleId` that names a known
    /// role (case-insensitive), then `slotId`, else active speaker. An unknown
    /// follow or role never invents a source.
    init(slotId: Int?, follow: String?, roleId: String?) {
        if follow == "screen-share" {
            self = .screenShare
        } else if let roleId,
                  let role = ProductionRoles.roles.first(where: {
                      $0.value.caseInsensitiveCompare(roleId) == .orderedSame }) {
            self = .role(role.value)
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
        }
    }
}

/// What a layer shows and whether it is bound to anything, for the layer row and its warning.
struct LayerResolution: Equatable {
    let label: String
    let warning: String?
    let participantId: String?
}

extension LayerTarget {
    /// Pure. `slotNumber` is the 1-based layer index. Roles resolve to their
    /// holder only while the holder is on the roster; nobody is substituted.
    static func resolve(_ target: LayerTarget, slotNumber: Int, slots: [ShowInputSlot],
                        roster: [RosterParticipant], roles: [String: String]) -> LayerResolution {
        switch target {
        case .role(let roleId):
            let roleLabel = ProductionRoles.label(roleId)
            let holder = roles.first { $0.value.caseInsensitiveCompare(roleId) == .orderedSame }?.key
            if let holder, let person = roster.first(where: { $0.id == holder }) {
                return LayerResolution(label: "\(roleLabel) · \(person.name)", warning: nil,
                                       participantId: person.id)
            }
            return LayerResolution(label: "\(roleLabel) · not assigned",
                                   warning: "Slot \(slotNumber): \(roleLabel) is not assigned.",
                                   participantId: nil)
        case .screenShare:
            if let sharer = roster.first(where: { $0.sharingScreen }) {
                return LayerResolution(label: "Screen share · \(sharer.name)", warning: nil,
                                       participantId: sharer.id)
            }
            return LayerResolution(label: "Screen share · nobody sharing",
                                   warning: "Slot \(slotNumber) screen share is unavailable.",
                                   participantId: nil)
        case .slot(let id):
            guard let slot = slots.first(where: { $0.id == id }), slot.kind != "unassigned" else {
                return LayerResolution(label: "Input \(id) · not assigned",
                                       warning: "Slot \(slotNumber): Input \(id) is not assigned.",
                                       participantId: nil)
            }
            return LayerResolution(label: "Input \(id) · \(slot.name)", warning: nil, participantId: nil)
        case .activeSpeaker:
            return LayerResolution(label: "Active speaker", warning: nil, participantId: nil)
        }
    }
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
