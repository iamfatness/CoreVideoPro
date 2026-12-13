using System.Diagnostics;
using System.Net.Http;
using System.Net.WebSockets;
using System.Text;
using System.Text.Json;
using System.Web;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>A read-only Mukana subscription owned by Studio. Start, refresh and stop on the UI thread; the session's awaits
/// resume there, so <c>offer</c> and <c>changed</c> run on it too.
/// <para>Two kinds of source (owner ruling 2026-12-08): a Mukana page link polls the legacy hoka PHP feed every 2 s; any other
/// http/https/ws/wss address is the owner's MukanaAPI server, read over its WebSocket with a long-poll fallback
/// (<see cref="MukanaApi"/>, <see cref="MukanaApiFallback"/>).</para></summary>
public sealed class MukanaQuestionSource : IDisposable
{
    private static readonly HttpClient Client = new() { Timeout = TimeSpan.FromSeconds(8), MaxResponseContentBufferSize = 256 * 1024 };
    // Long-poll requests are held by the server for up to PollWait (25 s): their own client, with headroom over that.
    private static readonly HttpClient PollClient = new() { Timeout = TimeSpan.FromSeconds(45), MaxResponseContentBufferSize = 256 * 1024 };
    private const int MaxSocketMessageBytes = 256 * 1024;

    private readonly Action<GraphicsFeedQuestion?> _offer;
    private readonly Action _changed;
    private readonly MukanaApiTimings _timings;
    private CancellationTokenSource? _session;
    private string? _preferences;

    public MukanaQuestionSource(Action<GraphicsFeedQuestion?> offer, Action changed) : this(offer, changed, MukanaApiTimings.Default) { }

    internal MukanaQuestionSource(Action<GraphicsFeedQuestion?> offer, Action changed, MukanaApiTimings timings)
    {
        _offer = offer;
        _changed = changed;
        _timings = timings;
    }

    /// <summary>The legacy question feed URL, or the MukanaAPI server's canonical http(s) address.</summary>
    public Uri? Endpoint { get; private set; }
    public bool IsApi => Endpoint is { } endpoint && MukanaApi.IsApiServer(endpoint);
    public string Status { get; private set; } = "";
    public string EventName => Endpoint is { } endpoint && !IsApi ? HttpUtility.ParseQueryString(endpoint.Query)["event"] ?? "" : "";
    /// <summary>What the rail button names: the event for the legacy feed, "MukanaAPI host:port" for a server.</summary>
    public string Label => Endpoint is not { } endpoint ? "" : IsApi ? "MukanaAPI " + endpoint.Authority : EventName;
    /// <summary>The last hands seen on the active question (live socket or REST read). Kept after a socket ends (see
    /// <see cref="HandsLive"/>); null for the legacy feed and until the first read, and cleared by a new endpoint or stop.</summary>
    public MukanaHands? Hands { get; private set; }
    /// <summary>True while <see cref="Hands"/> came from a live socket or the latest successful REST read; false after a socket
    /// ends or a REST read fails, until new data arrives.</summary>
    public bool HandsLive { get; private set; }
    /// <summary>True when <see cref="Hands"/> includes raised-only hands (live socket); false for the REST read in polling mode.</summary>
    public bool HandsIncludeRaised { get; private set; }
    /// <summary>The logged-in panelists from the server; empty until known.</summary>
    public IReadOnlyList<MukanaPanelist> Panelists { get; private set; } = [];
    private static readonly TimeSpan PanelistRefresh = TimeSpan.FromSeconds(30);
    /// <summary>Everyone who registered (online or not), from the server's all-hands list; empty until known. Kept when a
    /// socket ends or a read fails; cleared by a new endpoint or stop.</summary>
    public IReadOnlyList<MukanaPanelist> Registry { get; private set; } = [];
    public static readonly TimeSpan RegistryRefresh = TimeSpan.FromSeconds(60);

    /// <summary>The row for a PIN: the registry first, then the online list. A blank or "Unknown" name still counts as
    /// registered (the row is returned); callers treat that name as absent. Because the registry
    /// is read first, a registry row with a blank or "Unknown" name wins over a named online row for the same PIN.</summary>
    public bool TryRegistration(int pin, out MukanaPanelist row)
    {
        foreach (var candidate in Registry) if (candidate.Pin == pin) { row = candidate; return true; }
        foreach (var candidate in Panelists) if (candidate.Pin == pin) { row = candidate; return true; }
        row = default!;
        return false;
    }

    /// <summary>Classifies a pasted link: a Mukana page or PHP feed link becomes the legacy feed URL, anything else on
    /// http/https/ws/wss becomes a MukanaAPI server address.</summary>
    public static Uri Resolve(string link)
    {
        if (!Uri.TryCreate((link ?? "").Trim(), UriKind.Absolute, out var uri) || uri.Scheme is not ("http" or "https" or "ws" or "wss") || uri.UserInfo.Length != 0)
            throw new ArgumentException("Paste the Mukana event link or your MukanaAPI server address (for example http://192.168.1.20:3001).");
        return MukanaApi.IsApiServer(uri) ? MukanaApi.ServerAddress(uri) : QuestionEndpoint(uri.AbsoluteUri);
    }

    public static Uri QuestionEndpoint(string link, string? fallbackEvent = null)
    {
        if (!Uri.TryCreate(link.Trim(), UriKind.Absolute, out var uri) || uri.Scheme is not ("http" or "https") || uri.UserInfo.Length != 0)
            throw new ArgumentException("Paste the Mukana event link or its question feed URL.");
        var query = HttpUtility.ParseQueryString(uri.Query);
        var eventName = (query["event"] ?? fallbackEvent)?.Trim();
        if (string.IsNullOrEmpty(eventName)) throw new ArgumentException("The Mukana link needs an event, for example ?event=officehours.");
        var builder = new UriBuilder(uri);
        // Every Mukana page (the root, full.html, ...) is a browser page, never the feed: map them all.
        if (uri.IdnHost == "mukana.pxclabs.com")
        {
            builder = new UriBuilder("https://hoka.pxclabs.com/phpsdk/php-panel-rest.php");
            query.Clear();
        }
        query["event"] = eventName;
        query["req"] = "question";
        builder.Query = query.ToString();
        builder.Fragment = "";
        return builder.Uri;
    }

    /// <summary>The operator status for a dormant reply: Mukana's own reason (e.g. its UTC time window) when it gives one.</summary>
    public static string DormantStatus(string body)
    {
        try
        {
            using var doc = JsonDocument.Parse(body);
            if (doc.RootElement.ValueKind == JsonValueKind.Object &&
                doc.RootElement.TryGetProperty("detail", out var detail) && detail.ValueKind == JsonValueKind.String &&
                detail.GetString()?.Trim() is { Length: > 0 } reason)
                return "Mukana feed closed: " + (reason.Length > 200 ? reason[..200] + "…" : reason);
        }
        catch (JsonException) { }
        return "Mukana event is idle.";
    }

    public static GraphicsFeedQuestion? Parse(string body, out bool dormant)
    {
        using var doc = JsonDocument.Parse(body);
        var record = doc.RootElement;
        if (record.ValueKind != JsonValueKind.Object) throw new JsonException("Expected a Mukana question.");
        dormant = record.TryGetProperty("status", out _);
        if (dormant || !record.TryGetProperty("q", out var q)) return null;
        if (q.ValueKind == JsonValueKind.Object) { record = q; if (!record.TryGetProperty("q", out q)) return null; }
        if (q.ValueKind != JsonValueKind.String) return null;
        var text = string.Join(" ", (q.GetString() ?? "").Split(['\n', '\r'], StringSplitOptions.RemoveEmptyEntries)).Trim();
        if (text.Length == 0) return null;
        string Text(string key) => record.TryGetProperty(key, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : "";
        // qs_liveQ keys (ohglobal/MukanaAPI src/server.ts:176-177): n = name, l = location, tag = topic.
        return GraphicsFeedQuestion.From(text, Text("n"), Text("l"), Text("tag"));
    }

    public void Load(string folder)
    {
        _preferences = Path.Combine(folder, "mukana-question-source.json");
        if (!File.Exists(_preferences)) return;
        try
        {
            var saved = JsonSerializer.Deserialize<string?>(File.ReadAllText(_preferences));
            if (saved is not null) Start(Resolve(saved));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException or ArgumentException)
        { SetStatus("Could not load the saved Mukana source."); }
    }

    public void Connect(string link)
    {
        var endpoint = Resolve(link);
        Save(endpoint.AbsoluteUri);
        Start(endpoint);
    }

    public void Disconnect()
    {
        Save(null);
        Start(null);
    }

    /// <summary>Start a source without saving it (tests and probes).</summary>
    internal void Open(string link) => Start(Resolve(link));

    /// <summary>Stop without saving (tests and probes).</summary>
    internal void Close() => Start(null);

    private void Save(string? link)
    {
        if (_preferences is null) throw new InvalidOperationException("Question source preferences have not been opened.");
        Directory.CreateDirectory(Path.GetDirectoryName(_preferences)!);
        var temp = _preferences + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            File.WriteAllText(temp, JsonSerializer.Serialize(link));
            // An antivirus scan or the search indexer can hold the prefs file for a moment; a failed save keeps
            // Connect/Disconnect from taking effect, so retry briefly (3 x 100 ms) before reporting it.
            for (var attempt = 0; ; attempt++)
            {
                try { File.Move(temp, _preferences, true); break; }
                catch (IOException) when (attempt < SaveRetries) { SaveRetrying?.Invoke(attempt); Thread.Sleep(SaveRetryDelay); }
                catch (UnauthorizedAccessException) when (attempt < SaveRetries) { SaveRetrying?.Invoke(attempt); Thread.Sleep(SaveRetryDelay); }
            }
        }
        finally { if (File.Exists(temp)) File.Delete(temp); }
    }

    private const int SaveRetries = 3;
    /// <summary>Test seam (#1403): called with the attempt number each time a locked save is about to be retried,
    /// so a test can release its lock at a known point instead of racing the retry delay.</summary>
    internal Action<int>? SaveRetrying { get; set; }
    private static readonly TimeSpan SaveRetryDelay = TimeSpan.FromMilliseconds(100);

    public void Refresh() { if (Endpoint is { } endpoint) Start(endpoint, force: true); }

    private void Start(Uri? endpoint, bool force = false)
    {
        if (!force && Endpoint == endpoint) return;
        _session?.Cancel();
        var newEndpoint = Endpoint != endpoint;
        if (newEndpoint) _offer(null);
        Endpoint = endpoint;
        // A refresh of the same server keeps what is known (flagged not live until new data); only a new endpoint forgets it.
        if (newEndpoint) { Hands = null; Panelists = []; Registry = []; }
        HandsLive = false;
        HandsIncludeRaised = false;
        var api = endpoint is not null && MukanaApi.IsApiServer(endpoint);
        SetStatus(endpoint is null ? "" : api ? MukanaApi.ConnectingStatus : "Connecting to Mukana…");
        _changed();
        if (endpoint is null) return;
        var session = new CancellationTokenSource();
        _session = session;
        _ = api ? RunApiAsync(endpoint, session) : PollAsync(endpoint, session);
    }

    private async Task PollAsync(Uri endpoint, CancellationTokenSource session)
    {
        var token = session.Token;
        var delay = 2;
        try
        {
            while (!token.IsCancellationRequested)
            {
                try
                {
                    var body = await Client.GetStringAsync(endpoint, token);
                    token.ThrowIfCancellationRequested();
                    var question = Parse(body, out var dormant);
                    _offer(question);
                    SetStatus(dormant ? DormantStatus(body) : $"Connected to {EventName}");
                    delay = dormant ? 15 : 2;
                }
                catch (Exception ex) when (!token.IsCancellationRequested && ex is HttpRequestException or JsonException or OperationCanceledException)
                {
                    delay = Math.Min(60, delay * 2);
                    SetStatus($"Mukana feed unavailable. Retrying in {delay}s.");
                }
                await Task.Delay(TimeSpan.FromSeconds(delay), token);
            }
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
        finally { End(session); }
    }

    /// <summary>MukanaAPI: WebSocket first, long-poll after repeated socket failures, socket retried periodically while polling.</summary>
    private async Task RunApiAsync(Uri server, CancellationTokenSource session)
    {
        var token = session.Token;
        var plan = new MukanaApiFallback(_timings);
        string? lastId = null;
        var panelistsDue = DateTimeOffset.MinValue;
        var registryDue = DateTimeOffset.MinValue;
        try
        {
            while (!token.IsCancellationRequested)
            {
                if (plan.Mode == MukanaApiMode.Live || plan.ProbeDue(DateTimeOffset.UtcNow))
                {
                    var probing = plan.Mode == MukanaApiMode.Polling;
                    var (opened, uptime) = await RunSocketAsync(server, token);
                    token.ThrowIfCancellationRequested();
                    if (HandsLive) { HandsLive = false; _changed(); }
                    if (probing && !opened) { plan.ProbeFailed(DateTimeOffset.UtcNow); continue; }
                    var wait = plan.SocketEnded(opened, uptime, DateTimeOffset.UtcNow);
                    if (plan.Mode == MukanaApiMode.Live)
                    {
                        SetStatus(MukanaApi.UnreachableStatus(wait));
                        await Task.Delay(wait, token);
                    }
                    // The socket's question id is unknown to the poller: start the poll from scratch (it answers at once on a change).
                    lastId = null;
                    continue;
                }
                try
                {
                    var body = await PollClient.GetStringAsync(MukanaApi.PollAddress(server, lastId, _timings.PollWait), token);
                    token.ThrowIfCancellationRequested();
                    var reply = MukanaApi.ParsePoll(body);
                    if (reply.HasData) { lastId = reply.QuestionId; _offer(reply.Question); }
                    plan.PollSucceeded();
                    SetStatus(MukanaApi.PollingStatus);
                    var refreshPanelists = panelistsDue <= DateTimeOffset.UtcNow;
                    if (refreshPanelists) panelistsDue = DateTimeOffset.UtcNow + PanelistRefresh;
                    var refreshRegistry = registryDue <= DateTimeOffset.UtcNow;
                    if (refreshRegistry) registryDue = DateTimeOffset.UtcNow + RegistryRefresh;
                    await ReadRestAsync(server, refreshPanelists, refreshRegistry, token);
                }
                catch (Exception ex) when (!token.IsCancellationRequested && ex is HttpRequestException or JsonException or OperationCanceledException)
                {
                    var wait = plan.PollFailed();
                    SetStatus(MukanaApi.UnreachableStatus(wait));
                    await Task.Delay(wait, token);
                }
            }
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
        finally { End(session); }
    }

    /// <summary>Polling mode: read the queued hands (and, when due, the panelist list) over REST. A failed read marks the hands
    /// not live and keeps the last data; it never fails the poll loop.</summary>
    private async Task ReadRestAsync(Uri server, bool panelists, bool registry, CancellationToken token)
    {
        try
        {
            var hands = MukanaApi.ParseRestHands(await Client.GetStringAsync(new Uri(server, "api/active-hands"), token));
            if (hands is null) SetHands(Hands, live: false, includeRaised: false);
            else SetHands(hands, live: true, includeRaised: false);
        }
        catch (Exception ex) when (!token.IsCancellationRequested && ex is HttpRequestException or OperationCanceledException)
        { SetHands(Hands, live: false, includeRaised: false); }
        if (panelists)
        {
            try
            {
                if (MukanaApi.ParsePanelists(await Client.GetStringAsync(new Uri(server, "api/panelist"), token)) is { } list) SetPanelists(list);
            }
            catch (Exception ex) when (!token.IsCancellationRequested && ex is HttpRequestException or OperationCanceledException) { }
        }
        if (!registry) return;
        try
        {
            if (MukanaApi.ParseRegistry(await Client.GetStringAsync(new Uri(server, "api/all-hands"), token)) is { } rows) SetRegistry(rows);
            else NoteRegistryFailure("unreadable reply");
        }
        catch (Exception ex) when (!token.IsCancellationRequested && ex is HttpRequestException or OperationCanceledException)
        { NoteRegistryFailure(ex.Message); }
    }

    private bool _registryFailing;

    /// <summary>One Trace line per failure streak; the last registry is kept.</summary>
    private void NoteRegistryFailure(string why)
    {
        if (_registryFailing) return;
        _registryFailing = true;
        System.Diagnostics.Trace.WriteLine("mukana-names: registry read failed (" + why + "); keeping the last list");
    }

    private void SetHands(MukanaHands? hands, bool live, bool includeRaised)
    {
        var same = SameHands(Hands, hands) && HandsLive == live && HandsIncludeRaised == includeRaised;
        Hands = hands;
        HandsLive = live;
        HandsIncludeRaised = includeRaised;
        if (!same) _changed();
    }

    private void SetPanelists(IReadOnlyList<MukanaPanelist> list)
    {
        if (Panelists.SequenceEqual(list)) return;
        Panelists = list;
        _changed();
    }

    internal void SetRegistry(IReadOnlyList<MukanaPanelist> list)
    {
        _registryFailing = false;
        if (Registry.SequenceEqual(list)) return;
        Registry = list;
        _changed();
    }

    private static bool SameHands(MukanaHands? a, MukanaHands? b) =>
        a is null || b is null ? a is null && b is null : a.QuestionId == b.QuestionId && a.Panelists.SequenceEqual(b.Panelists);

    /// <summary>One WebSocket session: connect, opt in, then apply messages until it closes. Returns whether it opened and for how long.</summary>
    private async Task<(bool Opened, TimeSpan Uptime)> RunSocketAsync(Uri server, CancellationToken token)
    {
        using var socket = new ClientWebSocket();
        // The server pings every 30 s (ws lib) and ClientWebSocket answers automatically; our own keep-alive detects a dead link.
        socket.Options.KeepAliveInterval = TimeSpan.FromSeconds(15);
        socket.Options.KeepAliveTimeout = TimeSpan.FromSeconds(10);
        using (var connect = CancellationTokenSource.CreateLinkedTokenSource(token))
        {
            connect.CancelAfter(_timings.Connect);
            try { await socket.ConnectAsync(MukanaApi.SocketAddress(server), connect.Token); }
            catch (Exception ex) when (!token.IsCancellationRequested && ex is WebSocketException or HttpRequestException or OperationCanceledException or IOException)
            { return (false, TimeSpan.Zero); }
        }
        var opened = Stopwatch.StartNew();
        using var refreshStop = CancellationTokenSource.CreateLinkedTokenSource(token);
        try
        {
            foreach (var message in MukanaApi.OpeningMessages)
                await socket.SendAsync(Encoding.UTF8.GetBytes(message), WebSocketMessageType.Text, true, token);
            SetStatus(MukanaApi.LiveStatus);
            // The panelist list changes without a broadcast: ask again every 30 s for as long as the socket lives.
            _ = RefreshPanelistsAsync(socket, refreshStop.Token);
            var buffer = new byte[16 * 1024];
            using var assembled = new MemoryStream();
            while (true)
            {
                var result = await socket.ReceiveAsync(buffer, token);
                if (result.MessageType == WebSocketMessageType.Close) break;
                assembled.Write(buffer, 0, result.Count);
                if (assembled.Length > MaxSocketMessageBytes) throw new InvalidDataException("MukanaAPI message too large.");
                if (!result.EndOfMessage) continue;
                var text = result.MessageType == WebSocketMessageType.Text ? Encoding.UTF8.GetString(assembled.GetBuffer(), 0, (int)assembled.Length) : "";
                assembled.SetLength(0);
                token.ThrowIfCancellationRequested();
                Apply(MukanaApi.ParseMessage(text));
            }
        }
        catch (Exception ex) when (!token.IsCancellationRequested && ex is WebSocketException or InvalidDataException or IOException or OperationCanceledException) { }
        finally { refreshStop.Cancel(); }
        return (true, opened.Elapsed);
    }

    private static async Task RefreshPanelistsAsync(ClientWebSocket socket, CancellationToken stop)
    {
        try
        {
            using var timer = new PeriodicTimer(PanelistRefresh);
            var ticks = 0;
            while (await timer.WaitForNextTickAsync(stop))
            {
                await socket.SendAsync(Encoding.UTF8.GetBytes(MukanaApi.PanelistRequest), WebSocketMessageType.Text, true, stop);
                // The registry changes slowly: every second tick (60 s).
                if (++ticks % 2 == 0)
                    await socket.SendAsync(Encoding.UTF8.GetBytes(MukanaApi.RegistryRequest), WebSocketMessageType.Text, true, stop);
            }
        }
        catch (Exception ex) when (ex is OperationCanceledException or WebSocketException or ObjectDisposedException or InvalidOperationException) { }
    }

    private void Apply(MukanaApiMessage message)
    {
        switch (message.Kind)
        {
            case MukanaApiMessageKind.Question:
                _offer(message.Question);
                SetStatus(MukanaApi.LiveStatus);
                break;
            case MukanaApiMessageKind.Hands:
                SetStatus(MukanaApi.LiveStatus);
                SetHands(message.Hands, live: true, includeRaised: true);
                break;
            case MukanaApiMessageKind.Panelists:
                SetPanelists(message.Panelists ?? []);
                break;
            case MukanaApiMessageKind.Registry:
                SetRegistry(message.Registry ?? []);
                break;
            case MukanaApiMessageKind.Error:
                var error = message.Error ?? "";
                SetStatus("MukanaAPI server error: " + (error.Length > 200 ? error[..200] + "…" : error));
                break;
        }
    }

    private void End(CancellationTokenSource session)
    {
        if (ReferenceEquals(_session, session)) _session = null;
        session.Dispose();
    }

    private void SetStatus(string status)
    {
        if (Status == status) return;
        Status = status;
        _changed();
    }

    public void Dispose() => _session?.Cancel();
}
