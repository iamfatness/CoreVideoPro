using System.Net.Http;
using System.Text.Json;
using System.Web;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>A read-only Mukana subscription owned by Studio. Start, refresh and stop on the UI thread.</summary>
public sealed class MukanaQuestionSource(Action<GraphicsFeedQuestion?> offer, Action changed) : IDisposable
{
    private static readonly HttpClient Client = new() { Timeout = TimeSpan.FromSeconds(8), MaxResponseContentBufferSize = 256 * 1024 };
    private CancellationTokenSource? _session;
    private string? _preferences;
    public Uri? Endpoint { get; private set; }
    public string Status { get; private set; } = "";
    public string EventName => Endpoint is { } endpoint ? HttpUtility.ParseQueryString(endpoint.Query)["event"] ?? "" : "";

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
        var asker = record.TryGetProperty("n", out var name) && name.ValueKind == JsonValueKind.String ? name.GetString() : "";
        var fields = GraphicsPlayoutService.QuestionFields(text, asker ?? "");
        return new(fields["name"], fields["title"]);
    }

    public void Load(string folder)
    {
        _preferences = Path.Combine(folder, "mukana-question-source.json");
        if (!File.Exists(_preferences)) return;
        try
        {
            var saved = JsonSerializer.Deserialize<string?>(File.ReadAllText(_preferences));
            if (saved is not null) Start(QuestionEndpoint(saved));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException or ArgumentException)
        { SetStatus("Could not load the saved Mukana source."); }
    }

    public void ApplyLegacy(Uri? endpoint)
    {
        if (_preferences is not null && !File.Exists(_preferences)) Start(endpoint);
    }

    public void Connect(string link)
    {
        var endpoint = QuestionEndpoint(link);
        Save(endpoint.AbsoluteUri);
        Start(endpoint);
    }

    public void Disconnect()
    {
        Save(null);
        Start(null);
    }

    private void Save(string? link)
    {
        if (_preferences is null) throw new InvalidOperationException("Question source preferences have not been opened.");
        Directory.CreateDirectory(Path.GetDirectoryName(_preferences)!);
        var temp = _preferences + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try { File.WriteAllText(temp, JsonSerializer.Serialize(link)); File.Move(temp, _preferences, true); }
        finally { if (File.Exists(temp)) File.Delete(temp); }
    }

    public void Refresh() { if (Endpoint is { } endpoint) Start(endpoint, force: true); }

    private void Start(Uri? endpoint, bool force = false)
    {
        if (!force && Endpoint == endpoint) return;
        _session?.Cancel();
        if (Endpoint != endpoint) offer(null);
        Endpoint = endpoint;
        SetStatus(endpoint is null ? "" : "Connecting to Mukana…");
        changed();
        if (endpoint is null) return;
        var session = new CancellationTokenSource();
        _session = session;
        _ = PollAsync(endpoint, session);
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
                    offer(question);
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
        finally { if (ReferenceEquals(_session, session)) _session = null; session.Dispose(); }
    }

    private void SetStatus(string status)
    {
        if (Status == status) return;
        Status = status;
        changed();
    }

    public void Dispose() => _session?.Cancel();
}
