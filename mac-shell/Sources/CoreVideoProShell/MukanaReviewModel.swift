import Combine
import Foundation

private final class MukanaSessionDelegate: NSObject, URLSessionTaskDelegate {
    func urlSession(_ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest, completionHandler: @escaping @Sendable (URLRequest?) -> Void) {
        completionHandler(nil)
    }
}

@MainActor
final class MukanaReviewModel: ObservableObject {
    struct Candidate: Equatable {
        let sourceID: String?
        let question: MukanaQuestion
    }

    @Published private(set) var candidate: Candidate?
    @Published private(set) var approved: Candidate?
    @Published private(set) var connected = false
    @Published private(set) var feedHealthy = false
    @Published private(set) var busy = false
    @Published private(set) var feedStatus = "Disconnected"
    @Published private(set) var actionStatus = ""

    static let rowID = "mukana-active-question"
    static let instanceID = GraphicsPlayoutIds.instanceId(rowId: rowID, sourceId: "")
    static let templateID = "oh2-qa-question"
    static let templateVersion = 1

    private let playout: GraphicsPlayout
    private let read: @Sendable (URL, Bool) async throws -> MukanaQuestion.PollReply
    private var connection: Task<Void, Never>?
    private var generation = UUID()

    init(playout: GraphicsPlayout, read: (@Sendable (URL, Bool) async throws -> MukanaQuestion.PollReply)? = nil) {
        self.playout = playout
        self.read = read ?? { try await Self.poll($0, legacy: $1) }
    }
    deinit { connection?.cancel() }

    func connect(_ address: String) {
        guard !busy else { return }
        guard let server = URL(string: address.trimmingCharacters(in: .whitespacesAndNewlines)) else {
            feedStatus = "Enter a Mukana event link or API server URL."
            return
        }
        let legacy = MukanaQuestion.legacyURL(server: server)
        guard legacy != nil || MukanaQuestion.pollURL(server: server, lastID: nil) != nil else {
            feedStatus = "Enter a Mukana event link or API server URL."
            return
        }
        disconnect()
        let token = generation
        connected = true
        feedStatus = "Connecting…"
        connection = Task { [weak self, read] in
            var lastID: String?
            var retrySeconds: UInt64 = 1
            while !Task.isCancelled, let url = legacy ?? MukanaQuestion.pollURL(server: server, lastID: lastID) {
                let delay: UInt64
                do {
                    let reply = try await read(url, legacy != nil)
                    guard let self, self.generation == token, !Task.isCancelled else { return }
                    if case let .closed(reason) = reply {
                        self.candidate = nil
                        self.feedStatus = reason
                        delay = 15_000_000_000
                    } else {
                        if case let .changed(id, question) = reply {
                            lastID = id
                            self.candidate = question.map { Candidate(sourceID: id, question: $0) }
                        }
                        self.feedStatus = self.candidate == nil ? "Connected. Waiting for a question." : "Connected"
                        delay = legacy == nil ? 400_000_000 : 2_000_000_000
                    }
                    self.feedHealthy = true
                    retrySeconds = 1
                } catch {
                    guard let self, self.generation == token, !Task.isCancelled else { return }
                    self.feedHealthy = false
                    self.feedStatus = "Mukana feed interrupted. Reconnecting…"
                    delay = retrySeconds * 1_000_000_000
                    retrySeconds = min(retrySeconds * 2, 8)
                }
                try? await Task.sleep(nanoseconds: delay)
            }
        }
    }

    func disconnect() {
        generation = UUID()
        connection?.cancel()
        connection = nil
        connected = false
        feedHealthy = false
        feedStatus = "Disconnected"
        candidate = nil
        approved = nil
        actionStatus = ""
    }

    func approve(_ displayed: Candidate) {
        guard feedHealthy, !busy, displayed == candidate else {
            actionStatus = "The displayed question changed. Review the current question."
            return
        }
        approved = displayed
        actionStatus = "Question approved."
    }

    func cue() async { await publish(update: false) }
    func updateOnAir() async { await publish(update: true) }

    private func publish(update: Bool) async {
        guard let approval = approved, !busy else { return }
        let token = generation
        busy = true
        defer { busy = false }
        let result = await playout.run {
            @MainActor func stillApproved() -> Bool { self.generation == token && self.approved == approval }
            guard stillApproved() else { return self.playout.refuse("Review and approve the question again.") }
            let state = try self.playout.available()
            self.playout.epoch = state.coreEpoch
            let fields = approval.question.fields
            let instance = state.instance(Self.instanceID)
            if update {
                guard let live = instance, live.isOnProgram, live.templateId == Self.templateID,
                      live.programTemplateVersion == Self.templateVersion else {
                    return self.playout.refuse("Cue and Take the Mukana question before you update it on air.")
                }
                let landed = try await self.playout.send("graphics.instance.update", [
                    "instanceId": Self.instanceID, "expectedRevision": live.revision, "target": "program", "fields": fields
                ])
                guard landed.accepted, landed.currentRevision > 0 else { return landed }
                let deadline = self.playout.now().addingTimeInterval(5)
                while self.playout.now() < deadline {
                    let rendering = try self.playout.current(state.coreEpoch).instance(Self.instanceID)
                    if rendering?.isOnProgram == true, rendering?.programRevision == landed.currentRevision {
                        return GraphicsOperationResult(accepted: true, reason: "The approved question is on Program.")
                    }
                    guard let rendering, rendering.isOnProgram, rendering.revision == landed.currentRevision,
                          rendering.preparation != "failed" else {
                        return self.playout.refuse("Program did not adopt the approved question.")
                    }
                    await self.playout.sleep(50_000_000)
                    try Task.checkCancellation()
                }
                return GraphicsOperationResult(accepted: true, reason: "The Program update is still preparing.")
            }

            guard instance?.isOnProgram != true else {
                return self.playout.refuse("The Mukana question is on Program. Choose Update on Air.")
            }
            let row = GraphicsRow(json: ["id": Self.rowID, "name": "Mukana question", "kind": GraphicsRow.title,
                                         "templateId": Self.templateID, "templateVersion": Self.templateVersion, "fields": fields])
            return try await self.playout.cueCore(GraphicsPlayout.entry(for: row),
                                                 resolved: GraphicsResolvedRow(row: row, identity: nil, dataRevision: nil, dataReceivedAt: nil),
                                                 mayCue: stillApproved)
        }
        if generation == token { actionStatus = result.reason }
    }

    private nonisolated static let session: URLSession = {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.urlCache = nil
        configuration.urlCredentialStorage = nil
        configuration.httpShouldSetCookies = false
        configuration.timeoutIntervalForRequest = 35
        configuration.timeoutIntervalForResource = 45
        return URLSession(configuration: configuration, delegate: MukanaSessionDelegate(), delegateQueue: nil)
    }()

    private nonisolated static func poll(_ url: URL, legacy: Bool) async throws -> MukanaQuestion.PollReply {
        let maxBytes = 256 * 1024
        let (bytes, response) = try await session.bytes(from: url)
        guard let http = response as? HTTPURLResponse, http.statusCode == 200,
              http.expectedContentLength <= maxBytes else { throw MukanaQuestion.FeedError.invalidReply }
        var data = Data()
        for try await byte in bytes {
            guard data.count < maxBytes else { throw MukanaQuestion.FeedError.invalidReply }
            data.append(byte)
        }
        return try (legacy ? MukanaQuestion.parseLegacy(data) : MukanaQuestion.parsePoll(data))
    }
}
