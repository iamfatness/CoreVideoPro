// GraphicsMotionStyleChoice — pack motion style (#1420 Task 11, spec 8.1.1 "Which pack applies").
//
// Windows reference: MC/Services/GraphicsMotionStyleChoice.cs (For, PackName, SameMotion) and
// MC/Services/GraphicsTileNames.cs ShowPack (the one rule for "the show's pack"). The shell names the
// pack whose motion style a graphic plays (`motionStyle`) on instance create / update, the same
// row -> show -> pack pattern as `palette`. The core never picks one itself; it applies it only under
// `animations.layers: "own"`, and a pack with no `motion` block is "no style".
// Conformance: contracts/graphics-shell/motion-style.vectors.json (exported from the C#).

import Foundation

enum GraphicsMotionStyleChoice {
    /// The core's transient refusal while a styled definition is still resolving on its worker (T9-c2).
    static let preparingReason = "graphics-motion-style-preparing"
    /// The core's per-instance warning when a style has waited more than 2 s.
    static let slowWarning = "motion-style-slow"
    /// What the operator reads when a Cue times out on `slowWarning` (GraphicsCoreReasons "motion-style-slow").
    static let slowText = "The graphic's pack motion is taking longer than usual to prepare. Retry when ready."

    /// A pack template: its own pack. A design: its manifest's `metadata.pack` (a design made from a look keeps its look's) when
    /// that pack is installed, else the show's pack (`showPack`, the Tile names rule). A curated, imported or compatibility look:
    /// nil. Never a pack the catalog does not list.
    static func choose(_ template: GraphicsTemplate, rows: [GraphicsRow], catalog: [GraphicsTemplate]) -> String? {
        if let pack = template.packId, !pack.isEmpty { return installed(pack, catalog) ? pack : nil }
        guard GraphicsDesignIds.isDesignTemplateId(template.templateId) else { return nil }
        if let look = template.metadataPack, !look.isEmpty, installed(look, catalog) { return look }
        return showPack(rows, catalog)
    }

    /// The show's look (GraphicsTileNames.ShowPack): among the show's guest rows and rows whose template is a lower third, the
    /// pack most of them use, counting only packs with a tile name pair; ties go to the smaller pack id (ordinal). Tile names
    /// rows never count. Row order never matters. Nil when no such row exists.
    static func showPack(_ rows: [GraphicsRow], _ catalog: [GraphicsTemplate]) -> String? {
        var counts: [String: Int] = [:]
        for row in rows where row.kind != "tileNames" {
            let image = row.image
            let id = (image?["templateId"] as? String) ?? row.templateId
            let version = (image?["templateVersion"] as? NSNumber)?.intValue ?? row.templateVersion
            guard let t = template(id, version, catalog), let pack = t.packId, !pack.isEmpty,
                  row.kind == GraphicsRow.guest || t.family == "lower-third" else { continue }
            counts[pack, default: 0] += 1
        }
        return counts.filter { hasPair($0.key, catalog) }
            .sorted { $0.value != $1.value ? $0.value > $1.value : ordinalLess($0.key, $1.key) }
            .first?.key
    }

    /// The pack's name as the catalog lists it ("Studio Hour"), or nil for none or a pack that is not installed.
    static func packName(_ packId: String?, _ catalog: [GraphicsTemplate]) -> String? {
        guard let packId, !packId.isEmpty, let t = catalog.first(where: { $0.packId == packId }) else { return nil }
        let name = t.packName ?? ""
        return name.isEmpty ? packId : name
    }

    /// True when `motion` plays the template's own layer motion (the only case a style applies).
    static func playsOwn(_ motion: JSONObject) -> Bool { (motion["layers"] as? String ?? "own") != "whole" }

    /// Review carry T9-c1: does the motion an instance reports (`reported`, `reportedStyle`) equal what the shell would send? A
    /// styled revision reports its in/out as `none` (the choreography carries the graphic), so it matches a sent `own` motion with
    /// the same style, layers and speed whatever in/out was sent; anything else must match exactly. Without this a styled row would
    /// read as changed forever (an update on every Cue).
    static func sameMotion(_ reported: JSONObject?, _ reportedStyle: String?, _ sent: JSONObject, _ sentStyle: String?) -> Bool {
        guard reportedStyle == sentStyle, let reported else { return false }
        if GraphicsPlayout.sameMotion(reported, sent) && speed(reported) == speed(sent) { return true }
        func type(_ key: String) -> String { (reported[key] as? JSONObject)?["type"] as? String ?? "none" }
        return sentStyle != nil && playsOwn(sent) && playsOwn(reported) && speed(reported) == speed(sent)
            && type("in") == "none" && type("out") == "none"
    }

    // ── helpers ─────────────────────────────────────────────────────────────

    private static func speed(_ motion: JSONObject) -> Double? { (motion["speed"] as? NSNumber)?.doubleValue }

    private static func installed(_ packId: String, _ catalog: [GraphicsTemplate]) -> Bool { catalog.contains { $0.packId == packId } }

    /// GraphicsTileNames.Template: the exact version, else any version of the id.
    private static func template(_ id: String, _ version: Int, _ catalog: [GraphicsTemplate]) -> GraphicsTemplate? {
        guard !id.isEmpty else { return nil }
        return catalog.first { $0.templateId == id && $0.templateVersion == version } ?? catalog.first { $0.templateId == id }
    }

    /// GraphicsTileNames.HasPair: the pack ships both a full and a compact tile name plate.
    private static func hasPair(_ packId: String, _ catalog: [GraphicsTemplate]) -> Bool {
        func pair(_ kind: String) -> Bool {
            catalog.contains { $0.tileName == kind && $0.packId == packId && $0.templateId.hasPrefix(packId + "-tile-name") }
        }
        return pair("full") && pair("compact")
    }

    /// StringComparer.Ordinal (UTF-16 code units), as the C# tie-break.
    private static func ordinalLess(_ a: String, _ b: String) -> Bool { a.utf16.lexicographicallyPrecedes(b.utf16) }
}

extension GraphicsPlayout {
    /// The pack whose motion style a row's graphic plays (GraphicsMotionStyleChoice.For on Windows): sent as `motionStyle` on the
    /// instance create and on a motion-changing cue update.
    nonisolated static func motionStyle(for template: GraphicsTemplate, rows: [GraphicsRow], catalog: [GraphicsTemplate]) -> String? {
        GraphicsMotionStyleChoice.choose(template, rows: rows, catalog: catalog)
    }
}
