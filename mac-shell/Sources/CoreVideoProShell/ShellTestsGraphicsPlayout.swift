// Graphics G2 Task 7 — the playout service.
// Vectors: contracts/graphics-shell/playout.vectors.json (GraphicsShellVectorTests.PlayoutVectors).
// Transcripts: a scripted core that models create / update / cue / trigger.

import Foundation

extension ScriptedGraphicsCore {
    /// A core that behaves like GraphicsInstances for the playout path: create adds
    /// the instance at a fresh revision, update(target cue) bumps the revision and
    /// copies the fields, cue sets cueRevision (cuePending while `pendingPolls` > 0),
    /// trigger show-from-cue puts the cue copy on Program, hide takes it off,
    /// install adds the manifest to the catalog.
    /// instancesReaction plus owned cues: a cue records its cueOwner (and is prepared), an owned uncue
    /// clears only the cue that owner holds (rule 9: the double honours cueOwner).
    static func ownedCueReaction() -> (JSONObject, inout JSONObject) -> (accepted: Bool, reason: String) {
        let base = instancesReaction()
        return { command, node in
            let g = command["graphics"] as? JSONObject ?? [:]
            let id = g["instanceId"] as? String ?? ""
            var instances = node["instances"] as? [JSONObject] ?? []
            let index = instances.firstIndex { $0["instanceId"] as? String == id }
            if command["type"] as? String == "graphics-instance-trigger", g["action"] as? String == "uncue", let owner = g["cueOwner"] as? String, let index {
                if instances[index]["cueOwner"] as? String == owner { instances[index]["cueRevision"] = 0; instances[index]["cued"] = false; instances[index]["cueOwner"] = "" }
                node["instances"] = instances
                return (true, "")
            }
            let outcome = base(command, &node)
            if command["type"] as? String == "graphics-instance-cue" {
                var after = node["instances"] as? [JSONObject] ?? []
                if let i = after.firstIndex(where: { $0["instanceId"] as? String == id }) {
                    after[i]["cueOwner"] = g["cueOwner"] ?? ""; after[i]["cued"] = true; after[i]["cuePreparation"] = "ready"
                }
                node["instances"] = after
            }
            return outcome
        }
    }

    static func instancesReaction(pendingPolls: Int = 0) -> (JSONObject, inout JSONObject) -> (accepted: Bool, reason: String) {
        { command, node in
            let g = command["graphics"] as? JSONObject ?? [:]
            var instances = node["instances"] as? [JSONObject] ?? []
            let id = g["instanceId"] as? String ?? ""
            let index = instances.firstIndex { $0["instanceId"] as? String == id }
            let nextRevision = Int64((node["nextRevision"] as? NSNumber)?.int64Value ?? 1)
            switch command["type"] as? String {
            case "graphics-instance-create":
                var created = g
                for key in ["schemaVersion", "requestId", "clientId", "coreEpoch"] { created.removeValue(forKey: key) }
                created["revision"] = nextRevision; created["programRevision"] = 0; created["cueRevision"] = 0
                created["visibility"] = "hidden"
                instances.append(created)
                node["nextRevision"] = nextRevision + 1
            case "graphics-instance-update":
                guard let index else { return (false, "instance-not-found") }
                if let fields = g["fields"] { instances[index]["fields"] = fields }
                if let animations = g["animations"] { instances[index]["animations"] = animations }
                if let style = g["motionStyle"] { instances[index]["motionStyle"] = style }
                if let version = g["templateVersion"] { instances[index]["templateVersion"] = version }
                instances[index]["revision"] = nextRevision
                node["nextRevision"] = nextRevision + 1
            case "graphics-instance-cue":
                guard let index else { return (false, "instance-not-found") }
                instances[index]["cueRevision"] = instances[index]["revision"]
                instances[index]["cuePending"] = pendingPolls > 0
                node["pendingPolls"] = pendingPolls
            case "graphics-instance-trigger":
                guard let index else { return (false, "instance-not-found") }
                switch g["action"] as? String {
                case "show":
                    if (instances[index]["cuePending"] as? Bool) == true { return (false, "cue-not-prepared") }
                    instances[index]["programRevision"] = instances[index]["cueRevision"]; instances[index]["visibility"] = "on-air"
                    instances[index]["cueRevision"] = 0
                case "hide": instances[index]["programRevision"] = 0; instances[index]["visibility"] = "hidden"
                case "uncue": instances[index]["cueRevision"] = 0
                default: break
                }
            case "graphics-clock-control":
                guard let index else { return (false, "instance-not-found") }
                if g["action"] as? String == "configure" {
                    instances[index]["clockRequestedConfiguration"] = g["configuration"]
                    instances[index]["clockConfigurationRevision"] = ((instances[index]["clockConfigurationRevision"] as? NSNumber)?.intValue ?? 1) + 1
                }
            case "graphics-template-install":
                if let manifest = (g["manifest"] as? String).flatMap(GraphicsJSON.parseObject) {
                    var templates = node["templates"] as? [JSONObject] ?? []
                    var listed = manifest
                    listed["manifestHash"] = node["installHash"] as? String ?? ""
                    templates.append(listed)
                    node["pendingTemplates"] = templates
                }
            case "graphics-template-list":
                if let pending = node["pendingTemplates"] { node["templates"] = pending; node.removeValue(forKey: "pendingTemplates") }
            default: break
            }
            node["instances"] = instances
            return (true, "")
        }
    }

    /// One poll of a cue still preparing: counts down and clears cuePending at zero.
    func advancePreparation() {
        var polls = (node["pendingPolls"] as? Int) ?? 0
        guard polls > 0 else { return }
        polls -= 1
        node["pendingPolls"] = polls
        if polls == 0, var instances = node["instances"] as? [JSONObject] {
            for i in instances.indices { instances[i]["cuePending"] = false }
            node["instances"] = instances
        }
    }
}

extension ShellTests {
    static var graphicsPlayoutCases: [(String, () -> Void)] {
        [
            ("graphics-playout/vectors", testGraphicsPlayoutVectors),
            ("graphics-playout/catalog-row-is-the-document", testGraphicsCatalogRowIsTheDocument),
            ("graphics-playout/show-new-row", testGraphicsShowNewRowTranscript),
            ("graphics-playout/show-existing-unchanged", testGraphicsShowExistingUnchanged),
            ("graphics-playout/show-existing-changed-updates-cue-copy", testGraphicsShowExistingChanged),
            ("graphics-playout/cue-waits-for-revision", testGraphicsCueWaitsForTheCueRevision),
            ("graphics-playout/cue-budget-refuses", testGraphicsCueBudgetRefuses),
            ("graphics-playout/auto-out", testGraphicsAutoOut),
            ("graphics-playout/epoch-change-mid-show", testGraphicsEpochChangeMidShow),
            ("graphics-playout/pinned-template-reinstalled", testGraphicsPinnedTemplateReinstalled),
            ("graphics-playout/no-template-refused", testGraphicsRowWithoutTemplateRefused),
            ("graphics-playout/motion-style-vectors", testGraphicsMotionStyleVectors),
            ("graphics-playout/motion-style-sent-and-compared", testGraphicsMotionStyleSentAndCompared),
            ("graphics-playout/motion-style-same-motion", testGraphicsMotionStyleSameMotion),
            ("graphics-playout/motion-style-gateway", testGraphicsMotionStyleGateway),
            ("graphics-playout/motion-easings-accepted", testGraphicsMotionEasingsAccepted),
            ("graphics-playout/motion-style-catalog-row", testGraphicsMotionStyleCatalogRow),
            ("graphics-playout/pack-look-plays-its-authored-motion", testGraphicsPackLookPlaysItsAuthoredMotion),
        ]
    }

    static func playoutVectors() -> [JSONObject] { loadGraphicsVectors("playout") }

    static func interviewRows() -> [GraphicsRow] {
        let row = playoutVectors().first { $0["id"] as? String == "default-rows-interview" }
        return ((row?["expected"] as? JSONObject)?["rows"] as? [JSONObject] ?? []).map(GraphicsRow.init(json:))
    }

    static var realCatalogTemplates: [JSONObject] { loadGraphicsNode("nodes/program-and-cue.json")["templates"] as? [JSONObject] ?? [] }

    /// A model over a scripted core carrying the REAL Metal catalog, with `rows` as the playlist.
    @MainActor
    static func playoutModel(_ rows: [GraphicsRow], pendingPolls: Int = 0, instances: [JSONObject] = [])
        -> (GraphicsModel, ScriptedGraphicsCore) {
        let core = ScriptedGraphicsCore(instances: instances)
        core.node["templates"] = realCatalogTemplates
        core.node["sources"] = [] as [Any]
        core.react = ScriptedGraphicsCore.instancesReaction(pendingPolls: pendingPolls)
        let model = graphicsModel(core)
        model.document.playlist = rows   // playout reads the document, as in the app
        model.playout.sleep = { [weak core, weak model] _ in
            core?.advancePreparation()
            if let core { model?.observe(snapshot: ["graphics": core.node]) }
        }
        return (model, core)
    }

    // ── vectors ────────────────────────────────────────────────────────────

    /// P4 final review I3: the core sends each template document once (the row itself, no duplicate `definition`); the exact document is
    /// the row without the core's keys, an explicit `definition` still wins, and a compatibility preset has none.
    static func testGraphicsCatalogRowIsTheDocument() {
        let document: JSONObject = ["schemaVersion": 1, "templateId": "t", "templateVersion": 2, "name": "T", "family": "lower-third",
                                    "metadata": ["tileName": "full"], "fields": [["id": "name", "type": "string"]], "layers": [] as [Any]]
        var row = document
        for (key, value) in ["runtime": "declarative", "thumbnail": ["state": "pending"], "packageRoot": "/p", "pack": ["id": "p"],
                             "builtIn": true, "tileName": "full", "manifestHash": "ab"] as JSONObject { row[key] = value }
        var explicit = row; explicit["definition"] = ["templateId": "exact"]
        let preset: JSONObject = ["templateId": "broadcast", "templateVersion": 1, "runtime": "compatibility"]
        let state = GraphicsState(node: ["schemaVersion": 1, "coreEpoch": "e", "templates": [row, explicit, preset]])
        expectEqual(state.templates.count, 3, "three catalog rows")
        expectEqual((state.templates[0].definition as NSDictionary?)?.isEqual(to: document), true, "the row without the core's keys is the document")
        expectEqual(state.templates[0].fields.map(\.id), ["name"], "fields still read from the row")
        expectEqual(state.templates[1].definition?["templateId"] as? String, "exact", "an explicit definition wins")
        expectEqual(state.templates[2].definition == nil, true, "a compatibility preset has no definition")
    }

    static func testGraphicsPlayoutVectors() {
        var checked = 0
        let catalog = GraphicsState(node: ["schemaVersion": 1, "coreEpoch": "e", "templates": realCatalogTemplates])
        for row in playoutVectors() {
            let id = row["id"] as? String ?? "?"
            let input = row["input"] as? JSONObject ?? [:], expected = row["expected"] as? JSONObject ?? [:]
            switch row["operation"] as? String {
            case "instanceIdFor":
                expectEqual(GraphicsPlayoutIds.instanceId(rowId: input["rowId"] as? String ?? "", sourceId: input["sourceId"] as? String ?? ""),
                            expected["instanceId"] as? String ?? "", "playout \(id)")
            case "guestEntries":
                let slots = (input["slots"] as? [JSONObject] ?? []).map {
                    GraphicsRosterSlot(slotNumber: $0["slotNumber"] as? Int ?? 0, sourceId: $0["sourceId"] as? String, derivedName: $0["derivedName"] as? String ?? "")
                }
                let row = GraphicsRow(json: ["id": input["rowId"] as? String ?? "", "kind": "guest", "name": "Guest"])
                let got = GraphicsPlayout.guestEntries(row, slots) { _, name in (name, "") }
                let want = expected["entries"] as? [JSONObject] ?? []
                expectEqual(got.map(\.sourceId), want.map { $0["sourceId"] as? String ?? "" }, "playout \(id): sources in slot order, de-duplicated")
                expectEqual(got.map(\.label), want.map { $0["name"] as? String ?? "" }, "playout \(id): names")
                expectEqual(got.map(\.slotNumber), want.map { $0["slotNumber"] as? Int }, "playout \(id): slots")
                expectEqual(got.map(\.instanceId), want.map { $0["instanceId"] as? String ?? "" }, "playout \(id): instance ids")
            case "cueFieldsAndStyle":
                let rowJSON = GraphicsRow(json: input["row"] as? JSONObject ?? [:])
                let e = input["entry"] as? JSONObject ?? [:]
                let entry = GraphicsPlaylistEntry(rowId: rowJSON.id, sourceId: e["sourceId"] as? String ?? "",
                                                  name: e["name"] as? String ?? "", title: e["title"] as? String ?? "", slotNumber: 1)
                guard let template = catalog.template(input["templateId"] as? String ?? "", input["templateVersion"] as? Int ?? 0)
                else { expect(false, "playout \(id): template missing from the real catalog"); continue }
                let fields = GraphicsPlayout.cueFields(rowJSON, entry, declarative: template.runtime == "declarative", descriptors: template.fields)
                expect(jsonEqual(fields, expected["fields"]), "playout \(id): cue fields \(fields)")
                let style = GraphicsStyleWire.wire(rowJSON.style, declarative: !GraphicsPlayout.curated(template.templateId))
                expect(jsonEqual(style, expected["style"]), "playout \(id): style wire \(style)")
            case "defaultRows":
                expect(interviewRows().count == 5 && interviewRows().allSatisfy(\.isValid), "playout \(id): five valid default rows")
            default: expect(false, "playout \(id): unknown operation")
            }
            checked += 1
        }
        expect(checked >= 12, "every playout vector replayed (\(checked))")
    }

    // ── transcripts ────────────────────────────────────────────────────────

    @MainActor
    static func showAndSettle(_ model: GraphicsModel, _ entry: GraphicsPlaylistEntry) -> GraphicsOperationResult? {
        awaitMain(5) { await model.playout.show(entry) }
    }

    @MainActor
    static func testGraphicsShowNewRowTranscript() {
        let rows = interviewRows()
        let title = rows.first { $0.id == "title" }!
        let (model, core) = playoutModel(rows)
        let result = showAndSettle(model, GraphicsPlayout.entry(for: title))
        expectEqual(result?.accepted, true, "Show of a new row is accepted")
        expectEqual(result?.reason, "Shown from Preview.", "Windows' reason")
        expectEqual(core.transcript, ["graphics-instance-create:playlist-title", "graphics-instance-cue:playlist-title",
                                      "graphics-instance-trigger:show:playlist-title"], "create -> cue -> trigger show")
        guard core.commands.count >= 3 else { expect(false, "Show refused: \(result?.reason ?? "nil")"); return }
        let create = core.commands[0]["graphics"] as? JSONObject ?? [:]
        expectEqual(create["scope"] as? String, "global", "global scope")
        expectEqual(create["templateId"] as? String, "centered-title", "the row's pin")
        expect(jsonEqual(create["animations"], GraphicsPlayout.defaultMotion), "default fade motion")
        expect((create["style"] as? JSONObject)?["preset"] == nil, "a declarative template gets only the consumed style keys")
        let cue = core.commands[1]["graphics"] as? JSONObject ?? [:]
        expectEqual(cue["rideTake"] as? Bool, true, "a playlist cue rides the next Take")
        let trigger = core.commands[2]["graphics"] as? JSONObject ?? [:]
        expectEqual(trigger["target"] as? String, "cue", "show FROM the cue")
        expectEqual((trigger["expectedRevision"] as? NSNumber)?.int64Value, (cue["expectedRevision"] as? NSNumber)?.int64Value,
                    "at the cue's revision")
        expectEqual(model.strip.onProgram.map(\.instanceId), ["playlist-title"], "on Program per the core")
    }

    @MainActor
    static func testGraphicsShowExistingUnchanged() {
        let rows = interviewRows()
        let title = rows.first { $0.id == "title" }!
        let (model, core) = playoutModel(rows)
        _ = showAndSettle(model, GraphicsPlayout.entry(for: title))
        _ = awaitMain { await model.playout.hide("playlist-title") }
        let before = core.commands.count
        _ = showAndSettle(model, GraphicsPlayout.entry(for: title))
        expectEqual(Array(core.transcript.dropFirst(before)), ["graphics-instance-cue:playlist-title", "graphics-instance-trigger:show:playlist-title"],
                    "an existing instance with the same fields is cued as is: no update")
    }

    @MainActor
    static func testGraphicsShowExistingChanged() {
        let rows = interviewRows()
        let guestRow = rows.first { $0.id == "guest" }!
        let (model, core) = playoutModel(rows)
        let ada = GraphicsPlaylistEntry(rowId: "guest", sourceId: "zoom:100", name: "Ada", title: "", slotNumber: 1)
        _ = showAndSettle(model, ada)
        let before = core.commands.count
        var renamed = ada
        renamed.bindings["name"] = "Ada Lovelace"
        _ = showAndSettle(model, renamed)
        let id = GraphicsPlayoutIds.instanceId(rowId: "guest", sourceId: "zoom:100")
        // (The Guest row's 8 s auto-out fires on this harness's instant sleep; its own test uses manual timers.)
        expectEqual(Array(core.transcript.dropFirst(before).prefix(3)),
                    ["graphics-instance-update:\(id)", "graphics-instance-cue:\(id)", "graphics-instance-trigger:show:\(id)"],
                    "changed text updates the CUE copy first")
        guard core.commands.count > before else { expect(false, "second Show sent nothing"); return }
        let update = core.commands[before]["graphics"] as? JSONObject ?? [:]
        expectEqual(update["target"] as? String, "cue", "never the Program copy")
        expectEqual((update["fields"] as? JSONObject)?["name"] as? String, "Ada Lovelace", "with the new name")
        expect(update["animations"] == nil, "motion unchanged: not resent")
        expect(guestRow.followSources, "the default Guest row follows Sources")
    }

    @MainActor
    static func testGraphicsCueWaitsForTheCueRevision() {
        let rows = interviewRows()
        let (model, core) = playoutModel(rows, pendingPolls: 3)
        var sleeps = 0
        let inner = model.playout.sleep
        model.playout.sleep = { sleeps += 1; await inner($0) }
        let result = showAndSettle(model, GraphicsPlayout.entry(for: rows.first { $0.id == "title" }!))
        expectEqual(result?.accepted, true, "the show lands once the cue is prepared (the core refuses show while cuePending)")
        expect(sleeps >= 3, "the cue wait polled the core on the injected sleep (\(sleeps))")
        expectEqual(core.transcript.last, "graphics-instance-trigger:show:playlist-title", "trigger sent only after the cue landed")
    }

    @MainActor
    static func testGraphicsCueBudgetRefuses() {
        let rows = interviewRows()
        let (model, core) = playoutModel(rows, pendingPolls: 1_000_000)
        var clock = Date(timeIntervalSince1970: 1000)
        model.playout.now = { clock }
        let inner = model.playout.sleep
        model.playout.sleep = { clock.addTimeInterval(Double($0) / 1e9); await inner($0) }
        let result = showAndSettle(model, GraphicsPlayout.entry(for: rows.first { $0.id == "title" }!))
        expectEqual(result?.reason, "The graphic is still preparing. Retry when ready.", "5 s budget then a refusal")
        expect(!core.transcript.contains { $0.hasPrefix("graphics-instance-trigger") }, "and no trigger")
    }

    @MainActor
    static func testGraphicsAutoOut() {
        let rows = interviewRows()
        let guest = rows.first { $0.id == "guest" }!
        expectEqual(guest.playOutAfterMs, 8000, "the default Guest row hides after 8 s")
        let (model, core) = playoutModel(rows)
        let ada = GraphicsPlaylistEntry(rowId: "guest", sourceId: "zoom:100", name: "Ada", title: "", slotNumber: 1)
        let id = ada.instanceId
        _ = showAndSettle(model, ada)
        // From here on, sleeps park on a manual timer (the auto-out's 8 s).
        let timers = ManualTimers()
        model.playout.sleep = { await timers.sleep($0) }
        _ = showAndSettle(model, ada)   // re-arms with the manual timer
        spin(until: { timers.pending > 0 }, limit: 2)
        expect(model.playout.autoOut[id] != nil, "auto-out armed after Show")
        timers.fireAll()
        spin(until: { core.transcript.last == "graphics-instance-trigger:hide:\(id)" }, limit: 2)
        expectEqual(core.transcript.last, "graphics-instance-trigger:hide:\(id)", "fires a Hide")

        // Hide before it fires cancels it.
        _ = showAndSettle(model, ada)
        spin(until: { timers.pending > 0 }, limit: 2)
        _ = awaitMain { await model.playout.hide(id) }
        let count = core.commands.count
        timers.fireAll()
        RunLoop.main.run(until: Date().addingTimeInterval(0.1))
        expectEqual(core.commands.count, count, "a manual Hide cancels the auto-out")

        // An epoch change cancels it.
        _ = showAndSettle(model, ada)
        spin(until: { timers.pending > 0 }, limit: 2)
        var next = core.node
        next["coreEpoch"] = "epoch-2"
        model.observe(snapshot: ["graphics": next])
        expect(model.playout.autoOut.isEmpty, "an epoch change drops every auto-out")
        let after = core.commands.count
        timers.fireAll()
        RunLoop.main.run(until: Date().addingTimeInterval(0.1))
        expectEqual(core.commands.count, after, "nothing fires into the new core")
    }

    @MainActor
    static func testGraphicsEpochChangeMidShow() {
        let rows = interviewRows()
        let (model, core) = playoutModel(rows, pendingPolls: 5)
        let inner = model.playout.sleep
        var polls = 0
        model.playout.sleep = { ns in
            polls += 1
            if polls == 2 { core.node["coreEpoch"] = "epoch-9"; core.node["instances"] = [] as [Any] }
            await inner(ns)
        }
        let result = showAndSettle(model, GraphicsPlayout.entry(for: rows.first { $0.id == "title" }!))
        expectEqual(result?.reason, GraphicsPlayout.coreChangedMessage, "a core restart mid-Show refuses")
        expect(!core.transcript.contains { $0.hasPrefix("graphics-instance-trigger") }, "and never replays into the new core")
    }

    @MainActor
    static func testGraphicsPinnedTemplateReinstalled() {
        var rows = interviewRows()
        rows[1].templateId = "pinned-title"
        rows[1].templateVersion = 1
        let (model, core) = playoutModel(rows)
        let hash = String(repeating: "c", count: 64)
        core.node["installHash"] = hash
        let pin = GraphicsTemplatePin(templateId: "pinned-title", templateVersion: 1, manifestHash: hash,
                                      definition: ["templateId": "pinned-title", "templateVersion": 1, "runtime": "declarative",
                                                   "fields": [["id": "heading", "type": "string"]]], packageRoot: "")
        model.playout.pins = { [pin] }
        let result = showAndSettle(model, GraphicsPlayout.entry(for: rows[1]))
        expectEqual(result?.accepted, true, "a pinned template missing from the core is installed, then the row plays")
        expectEqual(Array(core.transcript.prefix(3)), ["graphics-template-install", "graphics-template-list", "graphics-instance-create:playlist-title"],
                    "install -> list -> create")
        core.node["installHash"] = String(repeating: "d", count: 64)
        core.node["templates"] = realCatalogTemplates
        var other = rows
        other[1].templateId = "pinned-title"
        let fresh = playoutModel(other)
        fresh.1.node["installHash"] = String(repeating: "d", count: 64)
        fresh.0.playout.pins = { [pin] }
        let mismatch = showAndSettle(fresh.0, GraphicsPlayout.entry(for: other[1]))
        expectEqual(mismatch?.reason, "Show title: the installed template differs from its saved pin. Program is unchanged.",
                    "an installed template whose hash differs from the pin is refused")
    }

    @MainActor
    static func testGraphicsRowWithoutTemplateRefused() {
        let rows = interviewRows()
        let sponsor = rows.first { $0.id == "sponsor" }!
        let (model, core) = playoutModel(rows)
        let result = showAndSettle(model, GraphicsPlayout.entry(for: sponsor))
        expectEqual(result?.reason, "Sponsor card has no graphic yet. Choose an image or template for it first.", "placeholder row refused")
        expect(core.commands.isEmpty, "nothing sent")
    }
    // ── pack motion style (#1420 Task 11) ─────────────────────────────────

    /// The vectors' catalog rows (GraphicsShellVectorTests.CatalogRow): templateId, version, family, runtime, tileName, pack, metadataPack.
    static func motionStyleCatalog(_ rows: [JSONObject]) -> [GraphicsTemplate] {
        rows.map { json in
            var t = GraphicsTemplate()
            t.templateId = GraphicsJSON.string(json["templateId"])
            t.templateVersion = Int(GraphicsJSON.int(json["templateVersion"]))
            t.family = GraphicsJSON.string(json["family"])
            t.runtime = GraphicsJSON.string(json["runtime"])
            t.tileName = GraphicsJSON.string(json["tileName"])
            let pack = json["pack"] as? JSONObject
            t.packId = pack?["id"] as? String
            t.packName = pack?["name"] as? String
            t.metadataPack = json["metadataPack"] as? String
            t.animations = json["animations"] as? JSONObject
            return t
        }
    }

    /// contracts/graphics-shell/motion-style.vectors.json (GraphicsShellVectorTests.MotionStyleVectors, Task 10): every row's
    /// `motionStyle` is the Swift choice, the row thumbnail names it only for an own row, and the pack name matches. Task 15: the
    /// `animations` (Windows' GraphicsBuilder.EffectiveMotion, row speed included) equal `GraphicsPlayout.effectiveMotion`.
    static func testGraphicsMotionStyleVectors() {
        let want = ["pack-look-own", "pack-look-row-slide-whole", "pack-look-speed", "pack-look-speed-half", "pack-look-speed-double",
                    "pack-look-row-slide-speed", "pack-look-other-pack-in-show", "design-from-a-look",
                    "design-look-pack-gone-follows-show", "blank-design-studio-hour-show", "blank-design-no-show",
                    "blank-design-tied-show-smaller-id", "blank-design-tile-names-rows-do-not-count", "curated-look"]
        var replayed: [String] = []
        for vector in loadGraphicsVectors("motion-style") {
            let id = vector["id"] as? String ?? "?"
            guard vector["operation"] as? String == "motionStyle" else { expect(false, "motion-style \(id): unknown operation"); continue }
            let input = vector["input"] as? JSONObject ?? [:], expected = vector["expected"] as? JSONObject ?? [:]
            let catalog = motionStyleCatalog(input["catalog"] as? [JSONObject] ?? [])
            let row = GraphicsRow(json: input["row"] as? JSONObject ?? [:])
            let show = (input["showRows"] as? [JSONObject] ?? []).map(GraphicsRow.init(json:))
            let templateId = input["templateId"] as? String ?? "", version = (input["templateVersion"] as? NSNumber)?.intValue ?? 0
            guard let template = catalog.first(where: { $0.templateId == templateId && $0.templateVersion == version }) else {
                expect(false, "motion-style \(id): template \(templateId) v\(version) in the vector's catalog"); continue
            }
            let style = GraphicsPlayout.motionStyle(for: template, rows: show, catalog: catalog)
            expectEqual(style, expected["motionStyle"] as? String, "motion-style \(id): motionStyle")
            expectEqual(row.motion == nil ? style : nil, expected["thumbnailMotionStyle"] as? String, "motion-style \(id): thumbnail style (own rows only)")
            expectEqual(GraphicsMotionStyleChoice.packName(style, catalog), expected["packName"] as? String, "motion-style \(id): pack name")
            let motion = GraphicsPlayout.effectiveMotion(template, rowMotion: row.motion, speed: row.motionSpeed,
                                                         playoutDefault: input["playoutDefault"] as? JSONObject ?? [:])
            let wanted = GraphicsPlayout.normalizedMotion(expected["animations"] as? JSONObject ?? [:])
            expect((motion as NSDictionary).isEqual(to: wanted), "motion-style \(id): animations \(motion) == \(wanted)")
            print("  motion-style vector \(id): \(style ?? "none")")
            replayed.append(id)
        }
        expectEqual(replayed.sorted(), want.sorted(), "every motion-style vector replayed by name")
    }

    /// A pack look sends its pack on create; a styled revision that reports in/out none is not a change (T9-c1); a different
    /// style on the instance is, and the update names the row's style.
    @MainActor
    static func testGraphicsMotionStyleSentAndCompared() {
        var rows = interviewRows()
        guard let index = rows.firstIndex(where: { $0.id == "title" }),
              var packTemplate = realCatalogTemplates.first(where: { $0["templateId"] as? String == rows[index].templateId }) else {
            expect(false, "the interview title row and its template"); return
        }
        packTemplate["templateId"] = "studio-hour-title"
        packTemplate["pack"] = ["id": "studio-hour", "name": "Studio Hour"] as JSONObject
        rows[index].templateId = "studio-hour-title"
        rows[index].json.removeValue(forKey: "motion")
        let title = rows[index]
        let (model, core) = playoutModel(rows)
        core.node["templates"] = realCatalogTemplates + [packTemplate]
        model.observe(snapshot: ["graphics": core.node])
        let shown = showAndSettle(model, GraphicsPlayout.entry(for: title))
        expectEqual(shown?.accepted, true, "a pack look shows: \(shown?.reason ?? "nil")")
        guard let create = core.commands.first?["graphics"] as? JSONObject else { expect(false, "no create sent"); return }
        expectEqual(create["motionStyle"] as? String, "studio-hour", "create names the look's own pack")
        let id = GraphicsPlayoutIds.instanceId(rowId: title.id, sourceId: "")
        func setInstance(_ body: (inout JSONObject) -> Void) {
            var instances = core.node["instances"] as? [JSONObject] ?? []
            if let i = instances.firstIndex(where: { $0["instanceId"] as? String == id }) { body(&instances[i]) }
            core.node["instances"] = instances
            model.observe(snapshot: ["graphics": core.node])
        }
        // The core reports a styled revision's in/out as none.
        setInstance { instance in
            var motion = instance["animations"] as? JSONObject ?? [:]
            motion["in"] = ["type": "none", "direction": "left", "easing": "linear", "durationMs": 0] as JSONObject
            motion["out"] = ["type": "none", "direction": "left", "easing": "linear", "durationMs": 0] as JSONObject
            instance["animations"] = motion
        }
        _ = awaitMain { await model.playout.hide(id) }
        var before = core.commands.count
        _ = showAndSettle(model, GraphicsPlayout.entry(for: title))
        expectEqual(Array(core.transcript.dropFirst(before)), ["graphics-instance-cue:\(id)", "graphics-instance-trigger:show:\(id)"],
                    "a styled revision reading in/out none is not a design change: no update")
        // Another style on the instance: the cue copy is updated to the row's.
        setInstance { $0["motionStyle"] = "news-signal" }
        _ = awaitMain { await model.playout.hide(id) }
        before = core.commands.count
        _ = showAndSettle(model, GraphicsPlayout.entry(for: title))
        expectEqual(core.transcript.dropFirst(before).first, "graphics-instance-update:\(id)", "a style change updates the cue copy")
        let update = core.commands.count > before ? core.commands[before]["graphics"] as? JSONObject ?? [:] : [:]
        expectEqual(update["motionStyle"] as? String, "studio-hour", "the update names the row's style")
        expect(update["animations"] != nil, "with its motion")
    }

    /// #1420 Task 15 (spec 7.5), the regression for spec 2's defect: a Studio Hour look with no row motion sends its template's own
    /// authored motion (`layers: own`, the template's in/out) with `motionStyle: studio-hour`, never the playout default fade; at
    /// row speed 1.5 it also sends `speed: 1.5`; a row Slide plays the whole graphic at the row speed.
    @MainActor
    static func testGraphicsPackLookPlaysItsAuthoredMotion() {
        let authored: JSONObject = ["layers": "own",
                                    "in": ["type": "slide", "direction": "up", "easing": "expo-out", "durationMs": 400] as JSONObject,
                                    "out": ["type": "fade", "direction": "left", "easing": "ease-in", "durationMs": 180] as JSONObject]
        func create(_ edit: (inout GraphicsRow) -> Void) -> JSONObject? {
            var rows = interviewRows()
            guard let index = rows.firstIndex(where: { $0.id == "title" }),
                  var packTemplate = realCatalogTemplates.first(where: { $0["templateId"] as? String == rows[index].templateId }) else {
                expect(false, "the interview title row and its template"); return nil
            }
            packTemplate["templateId"] = "studio-hour-title"
            packTemplate["pack"] = ["id": "studio-hour", "name": "Studio Hour"] as JSONObject
            packTemplate["animations"] = authored
            rows[index].templateId = "studio-hour-title"
            rows[index].json.removeValue(forKey: "motion")
            rows[index].json.removeValue(forKey: "motionSpeed")
            edit(&rows[index])
            let row = rows[index]
            let (model, core) = playoutModel(rows)
            core.node["templates"] = realCatalogTemplates + [packTemplate]
            model.observe(snapshot: ["graphics": core.node])
            let shown = showAndSettle(model, GraphicsPlayout.entry(for: row))
            expectEqual(shown?.accepted, true, "a pack look shows: \(shown?.reason ?? "nil")")
            guard let body = core.commands.first, body["type"] as? String == "graphics-instance-create" else {
                expect(false, "no create sent: \(core.transcript)"); return nil
            }
            return body["graphics"] as? JSONObject
        }
        func motion(_ body: JSONObject?) -> JSONObject { GraphicsPlayout.normalizedMotion(body?["animations"] as? JSONObject ?? [:]) }
        func equal(_ a: JSONObject, _ b: JSONObject) -> Bool { (a as NSDictionary).isEqual(to: b) }

        let own = create { _ in }
        expectEqual(own?["motionStyle"] as? String, "studio-hour", "the look names its own pack")
        expect(equal(motion(own), GraphicsPlayout.normalizedMotion(authored)), "its own authored motion, layers own: \(motion(own))")
        expect(!equal(motion(own), GraphicsPlayout.normalizedMotion(GraphicsPlayout.defaultMotion)), "never the playout default fade")
        expect(motion(own)["speed"] == nil, "no speed at 1x")

        let fast = create { $0.json["motionSpeed"] = 1.5 }
        var wanted = authored; wanted["speed"] = 1.5
        expect(equal(motion(fast), GraphicsPlayout.normalizedMotion(wanted)), "row speed 1.5 is sent with the pack motion: \(motion(fast))")
        expectEqual((motion(fast)["speed"] as? NSNumber)?.doubleValue, 1.5, "speed 1.5")
        expectEqual(fast?["motionStyle"] as? String, "studio-hour", "still the pack's style")

        let slide: JSONObject = ["layers": "own", "in": ["type": "slide", "direction": "right", "easing": "ease-out", "durationMs": 300] as JSONObject,
                                 "out": ["type": "slide", "direction": "right", "easing": "ease-in", "durationMs": 200] as JSONObject]
        let picked = create { $0.json["motion"] = slide; $0.json["motionSpeed"] = 2 }
        var wantedSlide = slide; wantedSlide["layers"] = "whole"; wantedSlide["speed"] = 2
        expect(equal(motion(picked), GraphicsPlayout.normalizedMotion(wantedSlide)), "a row Slide plays whole at the row speed: \(motion(picked))")

        let outOfRange = GraphicsRow(json: ["motionSpeed": 8])
        expectEqual(outOfRange.motionSpeed, nil, "a speed outside 0.25-4 reads nil")
        expect(!GraphicsRow.validRow(["id": "r", "kind": "title", "name": "R", "motionSpeed": 8]), "and the row is refused")
        expect(GraphicsRow.validRow(["id": "r", "kind": "title", "name": "R", "motionSpeed": 0.5]), "0.5 is a valid row speed")
    }

    static func testGraphicsMotionStyleSameMotion() {
        let sent = GraphicsPlayout.defaultMotion
        let none: JSONObject = ["layers": "own", "in": ["type": "none"] as JSONObject, "out": ["type": "none"] as JSONObject]
        typealias C = GraphicsMotionStyleChoice
        expect(C.sameMotion(sent, nil, sent, nil), "unstyled: exact motion matches")
        expect(!C.sameMotion(none, nil, sent, nil), "unstyled: in/out none is a change")
        expect(C.sameMotion(none, "studio-hour", sent, "studio-hour"), "styled own: in/out none matches whatever was sent")
        expect(!C.sameMotion(none, "news-signal", sent, "studio-hour"), "a different style is a change")
        expect(!C.sameMotion(sent, nil, sent, "studio-hour"), "a style added is a change")
        expect(!C.sameMotion(sent, "studio-hour", sent, nil), "a style removed is a change")
        expect(!C.sameMotion(nil, "studio-hour", sent, "studio-hour"), "no reported motion is a change")
        var whole = sent; whole["layers"] = "whole"
        var wholeNone = none; wholeNone["layers"] = "whole"
        expect(!C.sameMotion(wholeNone, "studio-hour", whole, "studio-hour"), "whole motion is compared exactly")
        var fast = none; fast["speed"] = 1.5
        expect(!C.sameMotion(fast, "studio-hour", sent, "studio-hour"), "a speed change is a change")
        expectEqual(C.preparingReason, "graphics-motion-style-preparing", "the core's transient preparing reason")
    }

    static func testGraphicsMotionStyleGateway() {
        let observed = GraphicsState(node: gatewayObservedNode)
        func refusal(_ style: Any) -> String? {
            let body: JSONObject = ["schemaVersion": 1, "requestId": "req-1", "clientId": "graphics-playout", "coreEpoch": "epoch-1",
                                    "instanceId": "featured", "expectedRevision": 3, "target": "cue", "motionStyle": style]
            let text = String(data: (try? JSONSerialization.data(withJSONObject: body)) ?? Data(), encoding: .utf8) ?? ""
            switch GraphicsCommandRequest.build(action: "graphics.instance.update", request: text, observed: observed) {
            case .success: return nil
            case .failure(let f): return f.error
            }
        }
        expectEqual(refusal("studio-hour"), nil, "a pack id is accepted")
        expectEqual(refusal(NSNull()), nil, "null (none) is accepted")
        expectEqual(refusal("Studio Hour"), "invalid-motion-style", "not an id")
        expectEqual(refusal(3), "invalid-motion-style", "not a string")
        expect(GraphicsCommandRequest.parameters["graphics.instance.create"]?.contains("motionStyle") == true, "create carries motionStyle")
    }

    /// Carry T4-c1: rows accept the core's new easings; back-out only on a slide (it overshoots, a fade would show opacity past 1).
    static func testGraphicsMotionEasingsAccepted() {
        for easing in ["expo-out", "quint-out", "back-out"] {
            expect(GraphicsRow.validTransition(["type": "slide", "direction": "up", "easing": easing, "durationMs": 400]), "\(easing) on a slide")
        }
        for easing in ["expo-out", "quint-out"] {
            expect(GraphicsRow.validTransition(["type": "fade", "direction": "left", "easing": easing, "durationMs": 300]), "\(easing) on a fade")
        }
        expect(!GraphicsRow.validTransition(["type": "fade", "direction": "left", "easing": "back-out", "durationMs": 300]), "back-out refused on a fade")
        expect(!GraphicsRow.validTransition(["type": "none", "direction": "left", "easing": "back-out", "durationMs": 0]), "back-out refused on none")
        expect(!GraphicsRow.validTransition(["type": "slide", "direction": "left", "easing": "bounce", "durationMs": 300]), "an unknown easing is refused")
    }

    /// The core's catalog row: `pack.id`/`pack.name`, `tileName`, and the document's `metadata.pack` (T1-cv1: a layer's `role`
    /// survives in the document).
    static func testGraphicsMotionStyleCatalogRow() {
        let row: JSONObject = ["schemaVersion": 1, "templateId": "design-news-look-d4e5f6", "templateVersion": 1, "name": "N", "family": "lower-third",
                               "runtime": "declarative", "metadata": ["pack": "news-signal"] as JSONObject,
                               "layers": [["id": "name", "type": "text", "role": "primary"] as JSONObject]]
        let look: JSONObject = ["templateId": "news-signal-tile-name", "templateVersion": 2, "runtime": "declarative", "family": "tile-name",
                                "tileName": "full", "pack": ["id": "news-signal", "name": "News: Signal"] as JSONObject]
        let state = GraphicsState(node: ["schemaVersion": 1, "coreEpoch": "e", "templates": [row, look]])
        expectEqual(state.templates[0].metadataPack, "news-signal", "a design's metadata.pack")
        expectEqual(state.templates[0].packId, nil, "a design has no catalog pack")
        expectEqual(((state.templates[0].definition?["layers"] as? [JSONObject])?.first)?["role"] as? String, "primary", "the layer role is kept")
        expectEqual(state.templates[1].packId, "news-signal", "pack.id")
        expectEqual(state.templates[1].packName, "News: Signal", "pack.name")
        expectEqual(state.templates[1].tileName, "full", "tileName")
        let instanceNode: JSONObject = ["instanceId": "i", "motionStyle": "studio-hour", "cueMotionStyle": "studio-hour", "programMotionStyle": NSNull(),
                                        "motionStylePending": true, "motionStyleWarning": "motion-style-slow"]
        let instance = GraphicsState(node: ["schemaVersion": 1, "coreEpoch": "e", "instances": [instanceNode]]).instances[0]
        expectEqual(instance.motionStyle, "studio-hour", "motionStyle")
        expectEqual(instance.cueMotionStyle, "studio-hour", "cueMotionStyle")
        expectEqual(instance.programMotionStyle, nil, "null programMotionStyle is none")
        expect(instance.motionStylePending, "motionStylePending")
        expectEqual(instance.motionStyleWarning, GraphicsMotionStyleChoice.slowWarning, "motionStyleWarning")
    }
}
