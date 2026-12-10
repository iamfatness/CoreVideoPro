import Foundation

private actor MukanaTestFeed {
    var active = MukanaQuestion(text: "First question?", asker: "Maya", location: "Lagos NG", topic: "Audio")

    func edit() { active = MukanaQuestion(text: "Updated question?", asker: "", location: "", topic: "") }
    func read() -> MukanaQuestion.PollReply { .changed(id: "same-id", question: active) }
}

extension ShellTests {
    static func testMukanaProtocol() {
        let event = URL(string: "https://mukana.pxclabs.com/full.html?event=OH%2B2&extra=ignore#panel")!
        expectEqual(MukanaQuestion.legacyURL(server: event)?.absoluteString,
                    "https://hoka.pxclabs.com/phpsdk/php-panel-rest.php?event=OH%2B2&req=question", "Mukana event URL resolves to the legacy feed")
        let api = URL(string: "wss://mukana.example.org/office/api/poll/question")!
        expectEqual(MukanaQuestion.pollURL(server: api, lastID: "a+b")?.absoluteString,
                    "https://mukana.example.org/office/api/poll/question?timeout=25000&sendUnchanged=true&lastId=a%2Bb", "Mukana poll cursor is encoded")
        expectEqual(try? MukanaQuestion.parsePoll(Data(#"{"status":"success"}"#.utf8)), .unchanged,
                    "A response with no data preserves the active question")
        expectEqual(try? MukanaQuestion.parsePoll(Data(#"{"status":"success","data":null}"#.utf8)), .changed(id: nil, question: nil),
                    "A null data reply explicitly clears the active question")
        expectEqual(try? MukanaQuestion.parseLegacy(Data(#"{"status":"closed","detail":"Available from noon UTC"}"#.utf8)),
                    .closed(reason: "Mukana feed closed: Available from noon UTC"), "The supplied closed-event reason is shown")
        let legacy = try? MukanaQuestion.parseLegacy(Data(#"{"q":{"q":"What comes next?","n":"Maya","l":"Lagos NG","tag":"Audio"}}"#.utf8))
        expectEqual(legacy, .changed(id: nil, question: MukanaQuestion(text: "What comes next?", asker: "Maya", location: "Lagos NG", topic: "Audio")),
                    "A legacy question retains its attribution and topic")
        expectEqual(MukanaQuestion(text: "Q", asker: "A", location: "Austin, TX", topic: "").fields["flag"], "flag-us",
                    "The question uses the US flag for a state abbreviation")
    }

    @MainActor
    static func testMukanaApprovalCueAndUpdate() {
        let (graphics, core) = playoutModel([])
        core.node["templates"] = [[
            "templateId": "oh2-qa-question", "templateVersion": 1, "runtime": "declarative", "name": "OH2 Q&A question",
            "fields": ["name", "title", "asker", "location", "topic"].map { ["id": $0, "type": "string"] }
                + [["id": "flag", "type": "image"]]
        ]]
        graphics.observe(snapshot: ["graphics": core.node])
        let feed = MukanaTestFeed()
        let review = MukanaReviewModel(playout: graphics.playout, read: { _, _ in await feed.read() })
        review.connect("http://127.0.0.1:3001")
        defer { review.disconnect() }
        spin(until: { review.candidate != nil }, limit: 3)
        guard let first = review.candidate else { expect(false, "Mukana question should arrive"); return }
        _ = awaitMain { await review.cue() }
        expect(core.commands.isEmpty, "An unapproved question cannot cue")
        review.approve(first)
        expect(core.commands.isEmpty, "Approval does not send a graphics command")
        _ = awaitMain { await review.cue() }
        expectEqual(core.commands.compactMap { $0["type"] as? String }, ["graphics-instance-create", "graphics-instance-cue"],
                    "An approved question is created and cued for a regular Take")
        let cue = core.commands.last?["graphics"] as? JSONObject
        expectEqual(cue?["rideTake"] as? Bool, true, "The approved question rides the next Take")
        guard var instances = core.node["instances"] as? [JSONObject], !instances.isEmpty else { return }
        let revision = instances[0]["revision"]
        instances[0]["programRevision"] = revision
        instances[0]["programTemplateVersion"] = 1
        instances[0]["cueRevision"] = 0
        instances[0]["visibility"] = "on-air"
        core.node["instances"] = instances
        graphics.observe(snapshot: ["graphics": core.node])

        _ = awaitMain { await feed.edit() }
        spin(until: { review.candidate != first }, limit: 3)
        guard let updated = review.candidate, updated != first else { expect(false, "An edit to the same question ID should arrive"); return }
        review.approve(first)
        expectEqual(review.approved, first, "A stale approval click leaves the original approval intact")
        review.approve(updated)
        expectEqual(core.commands.count, 2, "Approving an edited question leaves Program alone")
        let draft = ScriptedGraphicsCore.instancesReaction()
        core.react = { command, state in
            let result = draft(command, &state)
            if command["type"] as? String == "graphics-instance-update", var rows = state["instances"] as? [JSONObject],
               let index = rows.indices.first {
                rows[index]["programRevision"] = rows[index]["revision"]
                state["instances"] = rows
            }
            return result
        }
        _ = awaitMain { await review.updateOnAir() }
        expectEqual(core.commands.count, 3, "An update sends one command without hiding or replaying the graphic")
        let update = core.commands.last?["graphics"] as? JSONObject
        expectEqual(update?["target"] as? String, "program", "The update targets Program")
        expect(jsonEqual(update?["expectedRevision"], revision), "The update is guarded by the observed revision")
        let fields = update?["fields"] as? JSONObject
        expectEqual(fields?["name"] as? String, "Updated question?", "The update carries the exact approved text")
        expectEqual(fields?["flag"] as? String, "", "Cleared attribution removes the earlier flag")
        expectEqual(review.actionStatus, "The approved question is on Program.", "The core revision confirms the update")
    }
}
