import Foundation

struct MukanaQuestion: Equatable {
    let text: String
    let asker: String
    let location: String
    let topic: String

    enum PollReply: Equatable {
        case unchanged
        case changed(id: String?, question: MukanaQuestion?)
        case closed(reason: String)
    }

    enum FeedError: Error { case invalidReply }

    static func legacyURL(server: URL) -> URL? {
        guard let source = URLComponents(url: server, resolvingAgainstBaseURL: false),
              let scheme = source.scheme?.lowercased(), ["http", "https"].contains(scheme),
              let host = source.host?.lowercased(), !host.isEmpty, source.user == nil, source.password == nil,
              ["mukana.pxclabs.com", "hoka.pxclabs.com"].contains(host)
                || source.queryItems?.contains(where: { $0.name == "req" && $0.value == "question" }) == true,
              let event = source.queryItems?.first(where: { $0.name == "event" })?.value?.trimmingCharacters(in: .whitespaces),
              !event.isEmpty else { return nil }
        var endpoint = host == "mukana.pxclabs.com"
            ? URLComponents(string: "https://hoka.pxclabs.com/phpsdk/php-panel-rest.php")! : source
        var query = endpoint.queryItems?.filter { $0.name != "event" && $0.name != "req" } ?? []
        query.append(URLQueryItem(name: "event", value: event))
        query.append(URLQueryItem(name: "req", value: "question"))
        endpoint.queryItems = query
        endpoint.percentEncodedQuery = endpoint.percentEncodedQuery?.replacingOccurrences(of: "+", with: "%2B")
        endpoint.fragment = nil
        return endpoint.url
    }

    static func pollURL(server: URL, lastID: String?) -> URL? {
        guard var endpoint = URLComponents(url: server, resolvingAgainstBaseURL: false),
              let host = endpoint.host?.lowercased(), !host.isEmpty, endpoint.user == nil, endpoint.password == nil,
              !["mukana.pxclabs.com", "hoka.pxclabs.com"].contains(host),
              let scheme = endpoint.scheme?.lowercased(), ["http", "https", "ws", "wss"].contains(scheme),
              endpoint.queryItems?.contains(where: { $0.name == "req" && $0.value == "question" }) != true
        else { return nil }
        endpoint.scheme = (scheme == "https" || scheme == "wss") ? "https" : "http"
        var base = endpoint.path
        if let api = base.range(of: "/api/", options: .caseInsensitive) {
            base = String(base[..<api.lowerBound])
        }
        if !base.hasSuffix("/") { base += "/" }
        endpoint.path = base + "api/poll/question"
        endpoint.fragment = nil
        endpoint.queryItems = [URLQueryItem(name: "timeout", value: "25000"),
                               URLQueryItem(name: "sendUnchanged", value: "true")]
        if let lastID, !lastID.isEmpty {
            endpoint.queryItems?.append(URLQueryItem(name: "lastId", value: lastID))
            endpoint.percentEncodedQuery = endpoint.percentEncodedQuery?.replacingOccurrences(of: "+", with: "%2B")
        }
        return endpoint.url
    }

    static func parsePoll(_ data: Data) throws -> PollReply {
        guard let reply = try JSONSerialization.jsonObject(with: data) as? [String: Any],
              reply["status"] as? String == "success" else { throw FeedError.invalidReply }
        guard let payload = reply["data"] else { return .unchanged }
        if payload is NSNull { return .changed(id: nil, question: nil) }
        guard let record = payload as? [String: Any] else { throw FeedError.invalidReply }
        let raw = record["question"]
        guard raw == nil || raw is String || raw is NSNull else { throw FeedError.invalidReply }
        let id = (record["id"] as? String).flatMap { $0.utf8.count <= 512 ? $0 : nil }
        return .changed(id: id, question: question(raw, asker: record["name"], location: record["location"], topic: record["tag"]))
    }

    static func parseLegacy(_ data: Data) throws -> PollReply {
        guard let envelope = try JSONSerialization.jsonObject(with: data) as? [String: Any] else { throw FeedError.invalidReply }
        if envelope["status"] != nil {
            let reason = clip(envelope["detail"] as? String ?? "", limit: 200)
            return .closed(reason: reason.isEmpty ? "Mukana event is idle." : "Mukana feed closed: " + reason)
        }
        let record = envelope["q"] as? [String: Any] ?? envelope
        return .changed(id: nil, question: question(record["q"], asker: record["n"], location: record["l"], topic: record["tag"]))
    }

    private static func question(_ raw: Any?, asker: Any?, location: Any?, topic: Any?) -> MukanaQuestion? {
        let text = clip((raw as? String ?? "").split(whereSeparator: \.isNewline).joined(separator: " "), limit: 256)
        guard !text.isEmpty else { return nil }
        return MukanaQuestion(text: text, asker: clip(asker as? String ?? "", limit: 128),
                              location: clip(location as? String ?? "", limit: 128),
                              topic: clip(topic as? String ?? "", limit: 64))
    }

    var fields: [String: String] {
        ["name": text, "title": asker.isEmpty ? "" : Self.clip("from " + asker, limit: 128), "asker": asker,
         "location": location, "flag": Self.flag(for: location), "topic": topic]
    }

    private static func clip(_ text: String, limit: Int) -> String {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard trimmed.utf8.count > limit else { return trimmed }
        var clipped = ""
        var remaining = limit - "…".utf8.count
        for character in trimmed {
            let size = String(character).utf8.count
            if size > remaining { break }
            clipped.append(character)
            remaining -= size
        }
        return clipped.trimmingCharacters(in: .whitespaces) + "…"
    }

    // OH2 v1 ships these flag assets. A missing or unrecognized country has no flag.
    private static let shipped = Set("""
        us ca mx gt bz sv hn ni cr pa cu jm ht do bs bb tt ag dm gd kn lc vc co ve ec pe bo br py uy ar cl gy sr pr
        gb ie fr de nl be lu ch at es pt dk no se fi is ee lv lt pl cz sk hu ro bg gr si hr ba rs me mk al mt cy li
        ua md ru tr it sm ad va au nz fj pg cn jp kr in pk bd id ph vn th my sg tw hk il sa ae qa kw ir iq lk np kz
        ng za eg ke gh et ma dz tn tz ug zw ge am az
        """.split(whereSeparator: \.isWhitespace).map(String.init))
    private static let usRegions = Set("""
        AL AK AZ AR CA CO CT DE FL GA HI ID IL IN IA KS KY LA ME MD MA MI MN MS MO MT NE NV NH NJ NM NY NC ND OH OK
        OR PA RI SC SD TN TX UT VT VA WA WV WI WY DC PR GU VI AS MP
        """.split(whereSeparator: \.isWhitespace).map(String.init))
    private static let canadaRegions = Set("AB BC MB NB NL NS NT NU ON PE QC SK YT".split(separator: " ").map(String.init))
    private static let names: [String: String] = {
        var names = ["UK": "gb", "USA": "us", "U.S.A": "us", "U.S": "us", "D.C": "us", "UAE": "ae",
                     "CAN": "ca", "NGA": "ng", "Great Britain".uppercased(): "gb", "England".uppercased(): "gb",
                     "Scotland".uppercased(): "gb", "Wales".uppercased(): "gb", "Northern Ireland".uppercased(): "gb"]
        let locale = Locale(identifier: "en_US")
        for code in shipped {
            if let name = locale.localizedString(forRegionCode: code.uppercased()) { names[name.uppercased()] = code }
        }
        return names
    }()

    private static func flag(for location: String) -> String {
        func token(_ text: String) -> String {
            text.trimmingCharacters(in: .whitespaces.union(CharacterSet(charactersIn: "."))).uppercased()
        }
        func country(_ candidate: String) -> String? {
            shipped.contains(candidate.lowercased()) ? candidate.lowercased() : names[candidate]
        }
        let tail = token(location.components(separatedBy: ",").last ?? "")
        let lastWord = token(location.split(whereSeparator: \.isWhitespace).last.map(String.init) ?? "")
        let code: String?
        if location.contains(","), usRegions.contains(tail) { code = "us" }
        else if location.contains(","), canadaRegions.contains(tail) { code = "ca" }
        else if let full = country(tail) { code = full }
        else if let last = country(lastWord) { code = last }
        else if usRegions.contains(lastWord) { code = "us" }
        else if canadaRegions.contains(lastWord) { code = "ca" }
        else { code = nil }
        return code.map { "flag-" + $0 } ?? ""
    }
}
