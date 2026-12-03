// macOS control parity, Phase 4 RC7 Task 6: transport.ndi.set / transport.ndi.toggle
// and the `ndi` feedback (docs/superpowers/plans/2026-11-22-mac-control-telemetry-leftovers-phase4.md).
//
// Windows reference: StudioControlSurface.cs:274-277 (both actions are
// NdiSetResult(_vm.SetNdiOutput(...))), StudioViewModel.SetNdiOutput (:1999-2011),
// StudioStreamOutputValidation.ValidateNdiOutput (:262-273), ControlState.NdiOutputOn /
// NdiOutputStatus and OscFeedback.cs:20 (`ndi` = NdiOutputOn = NdiOutputEnabled, the
// operator's selection). Every refusal sentence comes from the WT-written `ndi-set`
// section of contracts/control.action-vectors.json; nothing is typed here.
// ContractParity skips *Tests.swift files.

import Foundation

extension ShellTests {

    @MainActor
    static var controlRC7NdiCases: [(String, () -> Void)] {
        [
            ("control/rc7-ndi-vectors", testRC7NdiVectors),
            ("control/rc7-ndi-actions", testRC7NdiActions),
            ("control/rc7-ndi-runtime-missing", testRC7NdiRuntimeMissing),
            ("control/rc7-ndi-core-not-running", testRC7NdiCoreNotRunning),
            ("control/rc7-ndi-feedback", testRC7NdiFeedback),
            ("control/rc7-ndi-transports", testRC7NdiTransports),
        ]
    }

    /// A model with a capturing core seam (no media core process).
    @MainActor
    static func rc7NdiModel() -> (AppModel, () -> [JSONObject]) {
        let model = AppModel()
        final class Bodies: @unchecked Sendable {
            let lock = NSLock()
            var all: [JSONObject] = []
        }
        let bodies = Bodies()
        model.quitRequestForTesting = { body, _ in
            bodies.lock.withLock { bodies.all.append(body) }
            return [:]
        }
        model.streamSecretSaver = { _, _ in }
        return (model, { bodies.lock.withLock { bodies.all } })
    }

    static func rc7NdiCommands(_ bodies: [JSONObject]) -> [JSONObject] {
        bodies.flatMap { $0["commands"] as? [JSONObject] ?? [] }
    }

    /// The vectors the Mac cannot replay, with the reason. The Mac has no NDI graphics
    /// key (`transport.ndi.graphicsKey.set` is notApplicable in the platform file), so a
    /// key name can never collide with the program name: the Mac twin of
    /// ValidateNdiOutput drops that clause (NdiOutputPolicy.validate). Adding a name here
    /// is a decision, not a fix.
    static let rc7NdiMacInapplicable: [String: String] = [
        "graphics-key-equals-program": "no NDI graphics key on Mac (notApplicable row)",
    ]

    /// Every ndi-set vector through the REAL dispatcher on a real AppModel: the reply is
    /// Windows' (exact sentence), a refusal changes nothing but the reason and sends
    /// nothing, a success turns NDI on and sends ONE full-state start carrying only NDI.
    /// Mutations: validate the off path (no vector covers off; see rc7-ndi-actions);
    /// drop the capability check (capability-missing goes green-to-red); return nil from
    /// a refusal (reply ok).
    @MainActor
    static func testRC7NdiVectors() {
        let vectors = loadActionVectors(section: "ndi-set")
        expect(vectors.count >= 5, "the ndi-set section carries the plan's cases (\(vectors.count))")
        let names = Set(vectors.map(\.name))
        for name in rc7NdiMacInapplicable.keys {
            expect(names.contains(name), "documented Mac exclusion '\(name)' is still a vector (drop it if Windows removed it)")
        }
        var replayed = 0
        for vector in vectors {
            let label = "ndi/\(vector.name)"
            expectEqual(vector.action, "transport.ndi.set", "\(label): action")
            let (model, bodies) = rc7NdiModel()
            model.ndiOutput.programName = vector.given["programName"] as? String ?? ""
            model.coreHasNdiOutput = vectorScalar(vector.given["coreHasNdiOutput"] ?? NSNull()) as? Bool
            let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
            let result = invoke(surface, vector.action, vector.args)
            spin(until: { !bodies().isEmpty }, limit: vector.ok ? 3 : 0.2)
            if let reason = rc7NdiMacInapplicable[vector.name] {
                // The Mac answers what its own validation says: NDI goes on.
                expectEqual(result, .success, "\(label): Mac has no key, so no collision (\(reason))")
                continue
            }
            replayed += 1
            expectVectorReply(result, vector, label)
            expect(!model.streamingDesired && !model.recordingDesired, "\(label): never touches Stream or Record")
            if vector.ok {
                expect(model.ndiOutput.enabled, "\(label): NDI is on")
                expect(model.ndiRefusalReason == nil, "\(label): a success clears the reason")
                let sent = rc7NdiCommands(bodies())
                expectEqual(sent.map { $0["type"] as? String ?? "" }, ["start-program-output"], "\(label): one full-state start")
                expectEqual(sent.first?["destinations"] as? [String], ["ndi"], "\(label): NDI alone")
            } else {
                expect(!model.ndiOutput.enabled, "\(label): a refusal leaves NDI off")
                expectEqual(model.ndiRefusalReason, vector.error, "\(label): the reason is the reply")
                expect(bodies().isEmpty, "\(label): a refusal sends nothing")
            }
        }
        expectEqual(replayed, vectors.count - rc7NdiMacInapplicable.count, "every other vector is replayed")
    }

    /// toggle = set(!enabled) (Windows :276-277); off always succeeds, even while the name
    /// would refuse an on; the same value is idempotent (one command). Mutations: validate
    /// the turn-off path (off-while-unnamed red); toggle from the refusal reason instead
    /// of `enabled` (second toggle red).
    @MainActor
    static func testRC7NdiActions() {
        let (model, bodies) = rc7NdiModel()
        model.coreHasNdiOutput = true
        model.ndiOutput.programName = "Studio A"
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)

        expectEqual(invoke(surface, "transport.ndi.toggle"), .success, "toggle on")
        expect(model.ndiOutput.enabled, "toggle turned NDI on")
        spin(until: { !bodies().isEmpty }, limit: 3)
        expectEqual(rc7NdiCommands(bodies()).count, 1, "one start")

        expectEqual(invoke(surface, "transport.ndi.set", [true]), .success, "same value is a success")
        spin(until: { false }, limit: 0.2)
        expectEqual(rc7NdiCommands(bodies()).count, 1, "same value sends nothing more (idempotent)")

        // Off while the name would refuse an on: always succeeds.
        model.ndiOutput.programName = "   "
        expectEqual(invoke(surface, "transport.ndi.toggle"), .success, "toggle off while unnamed")
        expect(!model.ndiOutput.enabled, "toggle turned NDI off")
        spin(until: { rc7NdiCommands(bodies()).count >= 2 }, limit: 3)
        expectEqual(rc7NdiCommands(bodies()).last?["type"] as? String, "stop-encoder-session",
                    "NDI off with nothing else running stops the session")
        expectEqual(invoke(surface, "transport.ndi.set", [false]), .success, "set off while off: success")
        spin(until: { false }, limit: 0.2)
        expectEqual(rc7NdiCommands(bodies()).count, 2, "a repeat off sends nothing")

        // Toggle on while unnamed: Windows' sentence, NDI stays off.
        let nameVector = loadActionVectors(section: "ndi-set").first { $0.name == "no-program-name" }
        expectEqual(invoke(surface, "transport.ndi.toggle"), .fail(nameVector?.error ?? "<missing vector>"),
                    "toggle on refused with the name sentence")
        expect(!model.ndiOutput.enabled, "refused toggle leaves NDI off")
        expect(!model.streamingDesired && !model.recordingDesired, "never touches Stream or Record")

        // NDI never touches a running stream either.
        let (streaming, streamingBodies) = rc7NdiModel()
        streaming.coreHasNdiOutput = true
        streaming.streamKey = "rtmp-key-1"
        streaming.toggleStreaming()
        spin(until: { !streamingBodies().isEmpty }, limit: 3)
        let streamSurface = AppModelControlSurface(model: streaming, box: streaming.controlSnapshotBox)
        expectEqual(invoke(streamSurface, "transport.ndi.set", [true]), .success, "NDI on beside a stream")
        expectEqual(invoke(streamSurface, "transport.ndi.set", [false]), .success, "NDI off beside a stream")
        spin(until: { rc7NdiCommands(streamingBodies()).count >= 3 }, limit: 3)
        expect(streaming.streamingDesired, "the stream intent is untouched")
        expectEqual(rc7NdiCommands(streamingBodies()).last?["destinations"] as? [String], ["rtmp"],
                    "NDI off leaves the stream alone (no stop-encoder-session)")
    }

    /// The NDI runtime is the operator's own install. Without it the core reports
    /// profile.capabilityStates["ndi-output"] = omitted / ndi-runtime-missing
    /// (native/src/modules/ModuleComposition.cpp:527), and both actions answer Windows'
    /// capability sentence (HTTP 422) with NDI left off. Turning off still succeeds.
    @MainActor
    static func testRC7NdiRuntimeMissing() {
        let capability = loadActionVectors(section: "ndi-set").first { $0.name == "capability-missing" }
        let sentence = capability?.error ?? "<missing vector>"
        let (model, bodies) = rc7NdiModel()
        model.ndiOutput.programName = "Studio A"
        model.applyNdiCapability(["profile": ["capabilityStates": [
            "ndi-output": ["state": "omitted", "reason": "ndi-runtime-missing"],
        ]]])
        expectEqual(model.coreHasNdiOutput, false, "fixture: the core says ndi-output is not available")
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        expectEqual(invoke(surface, "transport.ndi.set", [true]), .fail(sentence), "set on: Windows' capability sentence")
        expectEqual(invoke(surface, "transport.ndi.toggle"), .fail(sentence), "toggle on: the same sentence")
        expect(!model.ndiOutput.enabled, "NDI stays off")
        expectEqual(model.ndiOutputStatus, "Unavailable \u{00B7} \(sentence)", "the status line says why")
        spin(until: { false }, limit: 0.2)
        expect(bodies().isEmpty, "nothing is sent")

        let router = ControlRouter(surface: surface)
        let http = route(router, "POST", "/invoke", #"{"action":"transport.ndi.set","args":[true]}"#)
        expectEqual(http.status, 422, "HTTP: a refusal is 422")
        expectEqual(json(http.body)["error"] as? String, sentence, "HTTP: the refusal body is the sentence")

        // Persisted on from an earlier session, then the runtime is gone: off still works.
        model.ndiOutput.enabled = true
        expectEqual(invoke(surface, "transport.ndi.toggle"), .success, "toggle off with the runtime missing")
        expect(!model.ndiOutput.enabled, "off")
    }

    /// No core yet (capability unknown): Windows defers to the core's own sender status
    /// (core-not-up-defers). The selection is stored and persisted; nothing is sent until a
    /// core comes up (rearmNdiOutput). Not refused for "core not running".
    @MainActor
    static func testRC7NdiCoreNotRunning() {
        let model = AppModel()   // no bridge, no test seam
        model.ndiOutput.programName = "Studio A"
        expect(model.coreHasNdiOutput == nil, "fixture: no core has answered")
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        expectEqual(invoke(surface, "transport.ndi.set", [true]), .success, "set on with no core: deferred, not refused")
        expect(model.ndiOutput.enabled, "the selection is stored")
        expectEqual(model.ndiOutputStatus, "Starting", "no sender yet reads Starting, never Live")
        expectEqual(model.currentPrefs().ndiOutput?.enabled, true, "the selection reaches prefs")
        expectEqual(AppModelControlSurface.state(model).dictionary["ndiOutputOn"] as? Bool, true, "feedback follows the selection")
        expectEqual(invoke(surface, "transport.ndi.toggle"), .success, "toggle off with no core")
        expect(!model.ndiOutput.enabled, "off")
        model.ndiOutput.programName = ""
        let nameVector = loadActionVectors(section: "ndi-set").first { $0.name == "no-program-name" }
        expectEqual(invoke(surface, "transport.ndi.set", [true]), .fail(nameVector?.error ?? "<missing vector>"),
                    "the name is still validated with no core")
    }

    /// State: `ndiOutputOn` = the selection (Windows NdiOutputOn = NdiOutputEnabled) and
    /// `ndiOutputStatus` = the status label (Windows NdiOutputStatusLabel); OSC `ndi`
    /// reads `ndiOutputOn` (OscFeedback.cs:20). The plan said "observed, not intent"; the
    /// Windows code publishes the selection, and the live truth is in ndiOutputStatus.
    @MainActor
    static func testRC7NdiFeedback() {
        let (model, _) = rc7NdiModel()
        model.coreHasNdiOutput = true
        model.ndiOutput.programName = "Studio A"
        func state() -> [String: Any] { AppModelControlSurface.state(model).dictionary }
        func oscNdi() -> ControlOscArg? {
            ControlOscFeedback.encode(state()).first { $0.address == ControlOscAddressMap.stateAddress("ndi") }?.args.first
        }
        expectEqual(state()["ndiOutputOn"] as? Bool, false, "off")
        expectEqual(state()["ndiOutputStatus"] as? String, "Off", "Off label")
        expectEqual(oscNdi(), .int(0), "OSC ndi 0")
        model.setNdiOutput(true)
        expectEqual(state()["ndiOutputOn"] as? Bool, true, "on (selected, sender not live yet)")
        expectEqual(state()["ndiOutputStatus"] as? String, "Starting", "Starting until the sender is live")
        expectEqual(oscNdi(), .int(1), "OSC ndi 1")
        model.ndiSenders = [["destination": "ndi", "status": "live"]]
        expectEqual(state()["ndiOutputStatus"] as? String, "Live \u{00B7} Studio A", "Live label")
        model.setNdiOutput(false)
        model.coreHasNdiOutput = false
        _ = model.setNdiOutput(true)
        expectEqual(state()["ndiOutputOn"] as? Bool, false, "a refused on publishes off")
        expect((state()["ndiOutputStatus"] as? String ?? "").hasPrefix("Unavailable \u{00B7} "), "refusal label")
        expectEqual(oscNdi(), .int(0), "OSC ndi 0 after a refusal")
        // The push key moves with the selection, so /ws and OSC feedback push.
        var on = state(); on["ndiOutputOn"] = true
        expect(ControlStatePushKey.key(on) != ControlStatePushKey.key(state()), "ndiOutputOn is a push field")
    }

    /// The same actions over each transport: HTTP POST /invoke (in-process router), OSC
    /// (/cvp/transport/ndi/set with an int, /cvp/transport/ndi/toggle with no args), and
    /// the /ws state push + OSC feedback after the change.
    @MainActor
    static func testRC7NdiTransports() {
        let (model, _) = rc7NdiModel()
        model.coreHasNdiOutput = true
        model.ndiOutput.programName = "Studio A"
        let surface = AppModelControlSurface(model: model, box: model.controlSnapshotBox)
        let host = ControlApiHost()
        var pushed: [String] = []
        host.broadcastSinkForTesting = { pushed.append($0) }
        host.attachForTesting(model: model)
        spin(until: { !pushed.isEmpty }, limit: 1)
        expectEqual(json(pushed.last ?? "")["ndiOutputOn"] as? Bool, false, "/ws first state: off")

        // HTTP
        let router = ControlRouter(surface: surface)
        let on = route(router, "POST", "/invoke", #"{"action":"transport.ndi.set","args":[true]}"#)
        expectEqual(on.status, 200, "HTTP set on is 200")
        expectEqual(json(on.body)["ok"] as? Bool, true, "HTTP ok")
        expect(model.ndiOutput.enabled, "HTTP turned NDI on")
        spin(until: { json(pushed.last ?? "")["ndiOutputOn"] as? Bool == true }, limit: 1)
        expectEqual(json(pushed.last ?? "")["ndiOutputOn"] as? Bool, true, "/ws pushes the change")
        let missing = route(router, "POST", "/invoke", #"{"action":"transport.ndi.set","args":[]}"#)
        expectEqual(missing.status, 400, "HTTP: the required bool is enforced by the catalog")

        // OSC
        let osc = ControlOscRouter(surface: surface)
        func send(_ address: String, _ args: [ControlOscArg]) -> ControlInvokeResult? {
            let box = Box<ControlInvokeResult?>()
            let message = ControlOscMessage(address: address, args: args)
            Task.detached { box.value = .some(await osc.route(message)) }
            spin(until: { box.value != nil }, limit: 3)
            return box.value ?? nil
        }
        expectEqual(send("/cvp/transport/ndi/toggle", []), .success, "OSC toggle off")
        expect(!model.ndiOutput.enabled, "OSC toggled NDI off")
        expectEqual(send("/cvp/transport/ndi/set", [.int(1)]), .success, "OSC set 1")
        expect(model.ndiOutput.enabled, "OSC turned NDI on")
        expectEqual(ControlOscFeedback.encode(AppModelControlSurface.state(model).dictionary)
                        .first { $0.address == "/cvp/state/ndi" }?.args, [.int(1)], "OSC feedback /cvp/state/ndi 1")
        model.ndiOutput.programName = ""
        expectEqual(send("/cvp/transport/ndi/set", [.int(0)]), .success, "OSC set 0 while unnamed: off always succeeds")
        let refusal = send("/cvp/transport/ndi/set", [.int(1)])
        expectEqual(refusal?.ok, false, "OSC set 1 while unnamed is refused")
        expectEqual(refusal?.error, model.ndiRefusalReason, "OSC refusal carries the sentence")
        host.stop()
    }
}
