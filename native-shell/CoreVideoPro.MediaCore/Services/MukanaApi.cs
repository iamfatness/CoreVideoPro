using System.Text.Json;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>A hand on the active question, from MukanaAPI's <c>hands-state-all</c> broadcast.</summary>
public enum MukanaHandStatus { Unknown, Active, Queued, Called, Raised }

/// <summary>One panelist hand. <paramref name="Pin"/> is null when the server could not parse the panelist's PIN.</summary>
public sealed record MukanaHand(string Name, int? Pin, string Location, MukanaHandStatus Status);

/// <summary>The hands on the active question, in the host's order (queued/active/called first, raised-only after).
/// An empty list with a null question id is the server's explicit "no active question".</summary>
public sealed record MukanaHands(string? QuestionId, IReadOnlyList<MukanaHand> Panelists);

/// <summary>A logged-in panelist from the server's panelist list (<c>/api/panelist</c>); <paramref name="Pin"/> is the number hands carry.</summary>
public sealed record MukanaPanelist(int Pin, string Name, string Location, bool Online);

public enum MukanaApiMessageKind { Ignored, Question, Hands, Error, Panelists, Registry }

/// <summary>One parsed WebSocket message. For <see cref="MukanaApiMessageKind.Question"/>, a null question withdraws the offer.</summary>
public sealed record MukanaApiMessage(MukanaApiMessageKind Kind, GraphicsFeedQuestion? Question = null, MukanaHands? Hands = null, string? Error = null,
    IReadOnlyList<MukanaPanelist>? Panelists = null, IReadOnlyList<MukanaPanelist>? Registry = null)
{
    public static readonly MukanaApiMessage Ignored = new(MukanaApiMessageKind.Ignored);
}

/// <summary>One long-poll reply. <see cref="HasData"/> false means the reply says nothing about the question (keep the current one).</summary>
public sealed record MukanaPollReply(bool HasData, string? QuestionId, GraphicsFeedQuestion? Question);

public enum MukanaApiMode { Live, Polling }

/// <summary>Transport timings. Defaults: 5 s connect, 25 s long-poll wait (a clear shows within it), WebSocket retried every
/// 60 s while polling, a session that lasted 30 s counts as healthy, 1 s doubling backoff capped at 30 s, polling after 3 failures.</summary>
public sealed record MukanaApiTimings(TimeSpan Connect, TimeSpan PollWait, TimeSpan ProbeInterval, TimeSpan StableAfter,
    TimeSpan BackoffBase, TimeSpan BackoffCap, int FailuresBeforePolling)
{
    public static readonly MukanaApiTimings Default = new(TimeSpan.FromSeconds(5), TimeSpan.FromSeconds(25), TimeSpan.FromSeconds(60),
        TimeSpan.FromSeconds(30), TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(30), 3);
}

/// <summary>The owner's MukanaAPI server (ohglobal/MukanaAPI, owner ruling 2026-12-08): pure address, message and status logic.
/// Shapes come from its src/server.ts. The server has no client auth, so it belongs on a trusted network.</summary>
public static class MukanaApi
{
    public const string LiveStatus = "Connected to MukanaAPI (live)";
    public const string PollingStatus = "Connected to MukanaAPI (polling)";
    public const string ConnectingStatus = "Connecting to MukanaAPI…";
    private const string ActiveQuestionId = "cvp-active-question";

    /// <summary>The WebSocket request for the panelist list; sent on connect and every 30 s.</summary>
    public const string PanelistRequest = """{"type":"request","id":"cvp-panelist","endpoint":"panelist"}""";

    /// <summary>The WebSocket request for the registration list (every panelist who registered, online or not); refreshed every 60 s.</summary>
    public const string RegistryRequest = """{"type":"request","id":"cvp-registry","endpoint":"all-hands"}""";

    /// <summary>The messages sent on every WebSocket open: opt in to cleared questions (nulls are sent only to opted-in
    /// clients) and to hands with raised-only hands, then ask for the current question (broadcasts only fire on change).</summary>
    public static readonly IReadOnlyList<string> OpeningMessages = [
        """{"type":"subscribe","event":"question-cleared","enabled":true}""",
        """{"type":"subscribe","event":"hands-state-all","enabled":true}""",
        PanelistRequest,
        RegistryRequest,
        $$"""{"type":"request","id":"{{ActiveQuestionId}}","endpoint":"active-question"}"""];

    private static bool IsLegacyHost(Uri uri) => uri.IdnHost is "mukana.pxclabs.com" or "hoka.pxclabs.com";

    /// <summary>True for an http/https/ws/wss address off the Mukana hosts, unless it is an explicit PHP-panel question feed
    /// (<c>req=question</c>, kept legacy for self-hosted feeds and the acceptance probe's loopback fixture).</summary>
    public static bool IsApiServer(Uri uri)
    {
        if (!uri.IsAbsoluteUri || IsLegacyHost(uri)) return false;
        return uri.Scheme switch {
            "ws" or "wss" => true,
            "http" or "https" => !string.Equals(System.Web.HttpUtility.ParseQueryString(uri.Query)["req"], "question", StringComparison.Ordinal),
            _ => false
        };
    }

    /// <summary>The canonical server address that is saved and shown: http(s), no query or fragment, path ending in '/'.
    /// A pasted <c>/api/...</c> path is dropped back to the server root.</summary>
    public static Uri ServerAddress(Uri uri)
    {
        if (!IsApiServer(uri) || uri.UserInfo.Length != 0) throw new ArgumentException("That is not a MukanaAPI server address.");
        var path = uri.AbsolutePath;
        var api = path.IndexOf("/api/", StringComparison.OrdinalIgnoreCase);
        if (api >= 0) path = path[..api];
        if (!path.EndsWith('/')) path += "/";
        var builder = new UriBuilder(uri) {
            Scheme = uri.Scheme is "wss" or "https" ? "https" : "http",
            Port = uri.IsDefaultPort ? -1 : uri.Port, Path = path, Query = "", Fragment = "" };
        return builder.Uri;
    }

    public static Uri SocketAddress(Uri server) =>
        new UriBuilder(server) { Scheme = server.Scheme == "https" ? "wss" : "ws", Port = server.IsDefaultPort ? -1 : server.Port }.Uri;

    /// <summary>The long-poll request. lastId is omitted, never empty, when no question is known: the server compares it to its
    /// null id, and an empty string would answer immediately on every request.</summary>
    public static Uri PollAddress(Uri server, string? lastId, TimeSpan wait)
    {
        var query = (string.IsNullOrEmpty(lastId) ? "" : "lastId=" + Uri.EscapeDataString(lastId) + "&") +
            $"timeout={(long)wait.TotalMilliseconds}&sendUnchanged=true";
        return new UriBuilder(new Uri(server, "api/poll/question")) { Query = query }.Uri;
    }

    public static string UnreachableStatus(TimeSpan delay) =>
        $"MukanaAPI unreachable, retrying in {Math.Max(1, (int)Math.Ceiling(delay.TotalSeconds - 0.001))}s";

    /// <summary>A question record (<c>{id,name,question,location,tag,timestamp}</c>) as the Q&amp;A row's fields, location and
    /// topic included; null when absent or blank.</summary>
    public static GraphicsFeedQuestion? Question(JsonElement data)
    {
        if (data.ValueKind != JsonValueKind.Object) return null;
        if (!data.TryGetProperty("question", out var q) || q.ValueKind != JsonValueKind.String) return null;
        var text = string.Join(" ", (q.GetString() ?? "").Split(['\n', '\r'], StringSplitOptions.RemoveEmptyEntries)).Trim();
        if (text.Length == 0) return null;
        string Text(string key) => data.TryGetProperty(key, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : "";
        return GraphicsFeedQuestion.From(text, Text("name"), Text("location"), Text("tag"));
    }

    private static bool IsMalformedQuestion(JsonElement data) =>
        data.ValueKind != JsonValueKind.Null && (data.ValueKind != JsonValueKind.Object ||
            data.TryGetProperty("question", out var q) && q.ValueKind is not (JsonValueKind.String or JsonValueKind.Null));

    /// <summary>Parses one WebSocket text message. Never throws: anything unknown or malformed is ignored.</summary>
    public static MukanaApiMessage ParseMessage(string json)
    {
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object || !root.TryGetProperty("type", out var typeElement)) return MukanaApiMessage.Ignored;
            var type = typeElement.ValueKind == JsonValueKind.String ? typeElement.GetString() : null;
            string? Text(JsonElement element, string property) =>
                element.TryGetProperty(property, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() : null;
            switch (type)
            {
                case "error":
                    return new(MukanaApiMessageKind.Error, Error: Text(root, "error") ?? "MukanaAPI reported an error.");
                case "response":
                    var endpoint = Text(root, "endpoint");
                    if (endpoint == "panelist")
                    {
                        if (Text(root, "error") is { Length: > 0 } panelistError) return new(MukanaApiMessageKind.Error, Error: panelistError);
                        return root.TryGetProperty("data", out var panelistData) && PanelistRows(panelistData) is { } rows
                            ? new(MukanaApiMessageKind.Panelists, Panelists: rows) : MukanaApiMessage.Ignored;
                    }
                    if (endpoint == "all-hands")
                    {
                        // A failed registry read is not a feed failure: ignore it so it neither clears the registry nor changes the status.
                        if (Text(root, "error") is { Length: > 0 }) return MukanaApiMessage.Ignored;
                        return root.TryGetProperty("data", out var registryData) && PanelistRows(registryData, registry: true) is { } registryRows
                            ? new(MukanaApiMessageKind.Registry, Registry: registryRows) : MukanaApiMessage.Ignored;
                    }
                    if (endpoint != "active-question") return MukanaApiMessage.Ignored;
                    if (Text(root, "error") is { Length: > 0 } error) return new(MukanaApiMessageKind.Error, Error: error);
                    if (!root.TryGetProperty("data", out var response) || response.ValueKind != JsonValueKind.Object ||
                        !response.TryGetProperty("active", out var active) || IsMalformedQuestion(active)) return MukanaApiMessage.Ignored;
                    return new(MukanaApiMessageKind.Question, Question(active));
                case "broadcast":
                    if (!root.TryGetProperty("data", out var data)) return MukanaApiMessage.Ignored;
                    switch (Text(root, "event"))
                    {
                        case "question-changed":
                            return IsMalformedQuestion(data) ? MukanaApiMessage.Ignored : new(MukanaApiMessageKind.Question, Question(data));
                        case "hands-state-all" or "hands-state":
                            return ParseHands(data) is { } hands ? new(MukanaApiMessageKind.Hands, Hands: hands) : MukanaApiMessage.Ignored;
                    }
                    return MukanaApiMessage.Ignored;
                default:
                    return MukanaApiMessage.Ignored;
            }
        }
        catch (JsonException) { return MukanaApiMessage.Ignored; }
    }

    /// <summary>Parses a <c>/api/panelist</c> body; null when it is not a success reply with a panelist list. Rows without a
    /// PIN are skipped (they cannot be matched to a hand).</summary>
    public static IReadOnlyList<MukanaPanelist>? ParsePanelists(string body) => SuccessData(body) is { } data ? PanelistRows(data) : null;

    /// <summary>Parses a <c>/api/all-hands</c> body (the registration list: <c>PanelName</c>, <c>PanelPIN</c>, <c>PanelLoc</c>);
    /// null when it is not a success reply with a panelist list. Rows without a PIN are skipped. Rows are never online.</summary>
    public static IReadOnlyList<MukanaPanelist>? ParseRegistry(string body) => SuccessData(body) is { } data ? PanelistRows(data, registry: true) : null;

    /// <summary>Parses a <c>/api/active-hands</c> body (the same rows as the hands broadcast, without raised-only hands).</summary>
    public static MukanaHands? ParseRestHands(string body) => SuccessData(body) is { } data ? ParseHands(data) : null;

    private static JsonElement? SuccessData(string body)
    {
        try
        {
            using var doc = JsonDocument.Parse(body);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object || !root.TryGetProperty("status", out var status) ||
                status.ValueKind != JsonValueKind.String || status.GetString() != "success" || !root.TryGetProperty("data", out var data)) return null;
            return data.Clone();
        }
        catch (JsonException) { return null; }
    }

    // The WebSocket wraps the REST body in "data", so a panelist response may carry {panelists} or {status,data:{panelists}}.
    private static IReadOnlyList<MukanaPanelist>? PanelistRows(JsonElement data, bool registry = false)
    {
        if (data.ValueKind == JsonValueKind.Object && !data.TryGetProperty("panelists", out _) &&
            data.TryGetProperty("data", out var inner)) data = inner;
        if (data.ValueKind != JsonValueKind.Object || !data.TryGetProperty("panelists", out var list) || list.ValueKind != JsonValueKind.Array) return null;
        var rows = new List<MukanaPanelist>();
        foreach (var row in list.EnumerateArray())
        {
            if (row.ValueKind != JsonValueKind.Object) continue;
            string Field(string name) => row.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() ?? "" : "";
            int pin;
            var pinKey = registry ? "PanelPIN" : "pin";
            if (row.TryGetProperty(pinKey, out var p) && p.ValueKind == JsonValueKind.Number && p.TryGetInt32(out var n)) pin = n;
            else if (!int.TryParse(Field(pinKey), out pin)) continue;
            if (registry) { rows.Add(new(pin, Field("PanelName"), Field("PanelLoc"), false)); continue; }
            var online = row.TryGetProperty("online", out var o) && o.ValueKind == JsonValueKind.True;
            rows.Add(new(pin, Field("displayName"), Field("loc"), online));
        }
        return rows;
    }

    private static MukanaHands? ParseHands(JsonElement data)
    {
        if (data.ValueKind != JsonValueKind.Object || !data.TryGetProperty("panelists", out var list) || list.ValueKind != JsonValueKind.Array) return null;
        var questionId = data.TryGetProperty("questionId", out var id) && id.ValueKind == JsonValueKind.String ? id.GetString() : null;
        var hands = new List<MukanaHand>();
        foreach (var row in list.EnumerateArray())
        {
            if (row.ValueKind != JsonValueKind.Object) continue;
            string Field(string name) => row.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() ?? "" : "";
            int? pin = row.TryGetProperty("PanelPIN", out var p) && p.ValueKind == JsonValueKind.Number && p.TryGetInt32(out var n) ? n
                : int.TryParse(Field("PanelPIN"), out var s) ? s : null;
            var status = Field("Status") switch {
                "a" => MukanaHandStatus.Active, "q" => MukanaHandStatus.Queued, "c" => MukanaHandStatus.Called,
                "r" or "raised" => MukanaHandStatus.Raised, _ => MukanaHandStatus.Unknown };
            hands.Add(new(Field("PanelName"), pin, Field("PanelLoc"), status));
        }
        return new(questionId, hands);
    }

    /// <summary>Parses a <c>/api/poll/question</c> reply. Throws <see cref="JsonException"/> for anything that is not a success reply.</summary>
    public static MukanaPollReply ParsePoll(string body)
    {
        using var doc = JsonDocument.Parse(body);
        var root = doc.RootElement;
        if (root.ValueKind != JsonValueKind.Object || !root.TryGetProperty("status", out var status) ||
            status.ValueKind != JsonValueKind.String || status.GetString() != "success")
            throw new JsonException("Expected a MukanaAPI poll reply.");
        if (!root.TryGetProperty("data", out var data)) return new(false, null, null);
        if (IsMalformedQuestion(data)) throw new JsonException("Expected a MukanaAPI question.");
        var questionId = data.ValueKind == JsonValueKind.Object && data.TryGetProperty("id", out var id) && id.ValueKind == JsonValueKind.String
            ? id.GetString() : null;
        return new(true, questionId, Question(data));
    }
}

/// <summary>WebSocket first; after <see cref="MukanaApiTimings.FailuresBeforePolling"/> failed or short-lived sockets, long-poll,
/// and retry the WebSocket every <see cref="MukanaApiTimings.ProbeInterval"/>. Pure: the caller supplies the clock.</summary>
public sealed class MukanaApiFallback(MukanaApiTimings timings)
{
    private int _socketFailures;
    private int _pollFailures;
    private DateTimeOffset _nextProbe;
    public MukanaApiMode Mode { get; private set; } = MukanaApiMode.Live;

    /// <summary>A socket attempt ended (failed to open, or opened and later closed). Returns the wait before the next attempt;
    /// zero when the plan has just switched to polling.</summary>
    public TimeSpan SocketEnded(bool opened, TimeSpan uptime, DateTimeOffset now)
    {
        if (opened && uptime >= timings.StableAfter)
        {
            _socketFailures = 0;
            Mode = MukanaApiMode.Live;
            return timings.BackoffBase;
        }
        _socketFailures++;
        if (_socketFailures >= timings.FailuresBeforePolling)
        {
            Mode = MukanaApiMode.Polling;
            _nextProbe = now + timings.ProbeInterval;
            return TimeSpan.Zero;
        }
        return Backoff(_socketFailures);
    }

    public bool ProbeDue(DateTimeOffset now) => Mode == MukanaApiMode.Polling && now >= _nextProbe;

    /// <summary>A socket retry from polling could not open: keep polling.</summary>
    public void ProbeFailed(DateTimeOffset now) => _nextProbe = now + timings.ProbeInterval;

    public TimeSpan PollFailed() => Backoff(++_pollFailures);

    public void PollSucceeded() => _pollFailures = 0;

    private TimeSpan Backoff(int failures)
    {
        var ticks = timings.BackoffBase.Ticks * Math.Pow(2, Math.Min(30, failures - 1));
        return ticks >= timings.BackoffCap.Ticks ? timings.BackoffCap : TimeSpan.FromTicks((long)ticks);
    }
}
