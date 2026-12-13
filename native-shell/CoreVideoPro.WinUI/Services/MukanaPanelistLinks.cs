using System.Text.Json;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Operator links from a Mukana panelist number to an input (a Zoom participant or a local
/// input), kept per meeting. Zoom ids persist as stable <c>zoom-pid:</c>/<c>zoom-name:</c>
/// keys via <see cref="TilesIdentityPolicy"/>; local ids persist unchanged. Links saved in
/// another meeting are dropped.
/// </summary>
public sealed class MukanaPanelistLinks
{
    private const string FileName = "mukana-panelist-links.json";

    private sealed class Document
    {
        public string? MeetingId { get; set; }
        public Dictionary<string, string> Links { get; set; } = [];
    }

    private static readonly JsonSerializerOptions Options = new() { PropertyNameCaseInsensitive = true, WriteIndented = true };
    private readonly object _gate = new();
    private string? _path;
    private string? _meetingId;
    private Dictionary<int, string> _links = [];

    public event Action? Changed;

    public void Load(string folder)
    {
        lock (_gate)
        {
            _path = Path.Combine(folder, FileName);
            _meetingId = null;
            _links = [];
            try
            {
                if (!File.Exists(_path)) return;
                var doc = JsonSerializer.Deserialize<Document>(File.ReadAllText(_path), Options);
                if (doc is null) return;
                var links = new Dictionary<int, string>();
                foreach (var (key, value) in doc.Links ?? [])
                {
                    if (int.TryParse(key, out var pin) && !string.IsNullOrEmpty(value)) links[pin] = value;
                }
                _meetingId = doc.MeetingId;
                _links = links;
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException)
            {
                _meetingId = null;
                _links = [];
            }
        }
    }

    public void Link(int pin, string liveSourceId, IReadOnlyList<TilesIdentityPolicy.Person> roster, string? meetingId)
    {
        lock (_gate)
        {
            var (links, meeting) = (_links, _meetingId);
            if (!string.Equals(_meetingId, meetingId, StringComparison.Ordinal))
            {
                _links = [];
                _meetingId = meetingId;
            }
            else
            {
                _links = new Dictionary<int, string>(_links);
            }

            _links[pin] = TilesIdentityPolicy.Persist(liveSourceId, roster);
            SaveOrRollBack(links, meeting);
        }

        Changed?.Invoke();
    }

    /// <summary>The input a PIN is already linked to when that is not <paramref name="sourceId"/>; null when the PIN is free or
    /// already belongs to <paramref name="sourceId"/>. Pure: decides over the resolved links.</summary>
    public static string? LinkedElsewhere(int pin, string sourceId, IReadOnlyDictionary<int, string> resolved) =>
        resolved.TryGetValue(pin, out var other) && !string.Equals(other, sourceId, StringComparison.Ordinal) ? other : null;

    /// <summary>Links like <see cref="Link"/>, but refuses a PIN that belongs to a different input: returns that input's id and changes
    /// nothing. Null on success. A save failure throws (the previous state is restored).</summary>
    public string? TryLink(int pin, string liveSourceId, IReadOnlyList<TilesIdentityPolicy.Person> roster, string? meetingId)
    {
        lock (_gate)
        {
            if (LinkedElsewhere(pin, liveSourceId, Resolve(roster, meetingId)) is { } other) return other;
            Link(pin, liveSourceId, roster, meetingId);
            return null;
        }
    }

    public void Unlink(int pin)
    {
        lock (_gate)
        {
            if (!_links.ContainsKey(pin)) return;
            var links = _links;
            _links = new Dictionary<int, string>(_links);
            _links.Remove(pin);
            SaveOrRollBack(links, _meetingId);
        }

        Changed?.Invoke();
    }

    public IReadOnlyDictionary<int, string> Resolve(IReadOnlyList<TilesIdentityPolicy.Person> roster, string? meetingId)
    {
        lock (_gate)
        {
            var result = new Dictionary<int, string>();
            if (!string.Equals(_meetingId, meetingId, StringComparison.Ordinal)) return result;
            foreach (var (pin, key) in _links)
            {
                var live = TilesIdentityPolicy.ResolveLiveSourceId(key, roster, meetingId, _meetingId);
                if (!string.IsNullOrEmpty(live)) result[pin] = live;
            }

            return result;
        }
    }

    /// <summary>Saves; on failure restores the previous in-memory state, so a reported failure never took effect.</summary>
    private void SaveOrRollBack(Dictionary<int, string> links, string? meetingId)
    {
        try { Save(); }
        catch
        {
            _links = links;
            _meetingId = meetingId;
            throw;
        }
    }

    private void Save()
    {
        if (_path is null) throw new InvalidOperationException("Panelist links have not been opened.");
        Directory.CreateDirectory(Path.GetDirectoryName(_path)!);
        var doc = new Document { MeetingId = _meetingId, Links = _links.ToDictionary(p => p.Key.ToString(), p => p.Value) };
        var temp = _path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try { File.WriteAllText(temp, JsonSerializer.Serialize(doc, Options)); File.Move(temp, _path, true); }
        finally { if (File.Exists(temp)) File.Delete(temp); }
    }
}
