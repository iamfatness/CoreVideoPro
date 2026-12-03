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
