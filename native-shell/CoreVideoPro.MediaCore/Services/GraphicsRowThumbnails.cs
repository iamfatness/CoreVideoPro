using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Row thumbnails (graphics operate P2 Task 10). Asks the core to render each playlist row's template and fields off
/// Program (<c>graphics.template.thumbnail</c>) and hands the shell the decoded PNG of the row's accepted key.
///
/// Pixels never ride the core snapshot (Task 12): the snapshot carries each entry's state and picture revision plus one
/// <c>thumbnailsRevision</c>. Only when that revision moves and a shown row's key is ready with a revision this class has not
/// decoded does the background loop fetch the PNGs (<c>graphics-template-thumbnail-fetch</c>, on the gateway's cosmetic lane that
/// yields to operator commands). Decoded pictures are cached by key, so rows that share a look are fetched and decoded once. A key
/// the fetch did not find, or whose PNG does not decode, keeps the honest placeholder until the core publishes a new revision. A busy
/// fetch uses the same bounded backoff as a busy render request.
///
/// The shell owns no pixels: it sends what a row would send on Show, remembers which request body the core accepted per
/// subject (<c>row-&lt;rowId&gt;</c>), and never asks for the same body twice. A permanently refused body (budget, unavailable,
/// unsupported, invalid) is remembered, so it is not re-asked in a storm: the row keeps its placeholder until its content changes
/// or the core restarts. A busy refusal (library worker busy, command lane busy, render queue full, yielded to an operator) is
/// retried with a bounded backoff (<see cref="TransientBackoff"/>: 1 s, 4 s, 16 s), then parked until the core reports a new epoch
/// or its template library becomes ready, which re-arms it once. Rows that leave the list are pruned from the core's snapshot
/// (<c>retainSubjects</c>). Nothing here blocks a caller: <see cref="Request"/> only records the rows, a background loop sends
/// them (debounced), and <see cref="Observe"/> only compares keys.</summary>
public sealed class GraphicsRowThumbnails : IDisposable
{
    public const string ClientId = "graphics-thumbnails";
    public const string Action = "graphics.template.thumbnail";
    /// <summary>The core carries at most this many thumbnails in a snapshot (newest request first), so no more rows are asked for.</summary>
    public const int MaxRows = 16;
    /// <summary>People thumbnailed at most (one picture per person on air, newest request first). Rows and people together stay within
    /// the core's 32 subjects, so retainSubjects never names more than the core carries.</summary>
    public const int MaxPeople = 16;
    /// <summary>The core answers a fetch for at most this many keys (a bounded reply, W5 Task 5.1).</summary>
    public const int FetchKeyLimit = 16;
    public static readonly TimeSpan Debounce = TimeSpan.FromMilliseconds(300);
    /// <summary>A busy refusal (library worker busy, command lane busy, render queue full, yielded to an operator) is retried after
    /// each of these waits in turn, then parked until a new core epoch or the template library becoming ready re-arms it once.</summary>
    public static readonly IReadOnlyList<TimeSpan> TransientBackoff = [TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(4), TimeSpan.FromSeconds(16)];
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    public static readonly IReadOnlyList<string> TransientReasons = ["template-library-busy", "graphics-command-overloaded", "thumbnail-queue-full", GraphicsCommandGateway.ThumbnailYielded,
        GraphicsMotionStyleChoice.PreparingReason];   // a styled definition still resolving on the core's worker (#1420 T9-c2)
    public const string RetainedReason = "thumbnail-subjects-retained";

    private readonly GraphicsWorkspaceLibrary _library;
    private readonly Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> _invoke;
    private readonly Func<NativeGraphicsState?> _observe;
    private readonly Func<TimeSpan, CancellationToken, Task> _delay;
    private readonly Func<TimeSpan> _now;
    private readonly Func<IReadOnlyList<string>, CancellationToken, Task<NativeGraphicsThumbnailFetchResult>>? _fetch;
    private readonly CancellationTokenSource _stop = new();
    private readonly object _gate = new();
    // All guarded by _gate.
    private IReadOnlyList<GraphicsPlaylistRow> _rows = [];
    private readonly Dictionary<string, string> _accepted = new(StringComparer.Ordinal);      // subject -> body the core accepted
    private readonly Dictionary<string, string> _acceptedKey = new(StringComparer.Ordinal);   // subject -> thumbnail key it answered
    private readonly Dictionary<string, string> _failed = new(StringComparer.Ordinal);                // permanent: until the content changes
    private readonly Dictionary<string, Busy> _busy = new(StringComparer.Ordinal);                    // busy refusals in backoff, or parked
    private readonly Dictionary<string, (string Key, long Revision, byte[] Bytes)> _decoded = new(StringComparer.Ordinal);   // subject -> shown picture
    private readonly Dictionary<string, (long Revision, byte[]? Bytes)> _images = new(StringComparer.Ordinal);   // key -> decoded picture (null = placeholder)
    private readonly Dictionary<string, (string RowId, string SourceId)> _personSubjects = new(StringComparer.Ordinal);   // person subject -> who it shows
    private readonly HashSet<string> _samples = new(StringComparer.Ordinal);   // Tile names rows thumbnailed with the sample name
    private IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)> _people = [];
    private NativeGraphicsState? _lastState;          // the state Observe last saw: what the fetch is judged against
    private long _seenRevision = -1;                   // the thumbnailsRevision Reconcile last ran for
    private bool _fetchDue;                            // a shown row's key is ready with a revision not decoded yet
    private (int Tries, TimeSpan RetryAt, bool Parked)? _fetchBusy;   // a busy fetch on the bounded backoff, or parked
    private Task _loop = Task.CompletedTask;
    private bool _loopRunning, _dirty, _needState;
    private string _epoch = "";
    private int _templateCount = -1, _packCount = -1;
    private bool _libraryBusy;
    private CancellationTokenSource? _wake;          // cancels a backoff wait when new work arrives
    private (int Tries, TimeSpan RetryAt)? _prune;    // a retain the core refused as busy, retried on the same backoff

    /// <summary>A busy-refused body: the retry count so far and when it may be sent again, or parked (no more retries until re-armed).</summary>
    private sealed record Busy(string Body, int Tries, TimeSpan RetryAt, bool Parked);

    /// <param name="delay">The debounce and backoff wait (tests inject one). A finished backoff wait makes its retries due even if
    /// <paramref name="now"/> did not move, so an instant fake delay can never spin the loop.</param>
    /// <param name="now">A monotonic clock (tests inject one); only used to measure how long to wait.</param>
    /// <param name="fetch">Fetches the PNGs of ready keys (<see cref="GraphicsCommandGateway.FetchThumbnailsAsync"/>). Null: no pictures.</param>
    public GraphicsRowThumbnails(GraphicsWorkspaceLibrary library, Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> invoke,
        Func<NativeGraphicsState?> observe, Func<TimeSpan, CancellationToken, Task>? delay = null, Func<TimeSpan>? now = null,
        Func<IReadOnlyList<string>, CancellationToken, Task<NativeGraphicsThumbnailFetchResult>>? fetch = null)
        => (_library, _invoke, _observe, _delay, _now, _fetch) = (library, invoke, observe, delay ?? Task.Delay, now ?? (() => TimeSpan.FromMilliseconds(Environment.TickCount64)), fetch);

    /// <summary>The Guest row's routed entries (the first of its own is the one thumbnailed). Set once by the shell.</summary>
    public Func<IReadOnlyList<GraphicsPlaylistEntry>>? GuestEntries { get; set; }

    /// <summary>A Tile names row's first plate (P4 Task 9): the person whose name its thumbnail shows, null while nobody is named (the
    /// thumbnail then shows a sample name). One representative plate, not one thumbnail per person: a plate's content hash includes its
    /// compact copy, so a per-person key would never match what Program draws anyway. Set once by the shell.</summary>
    public Func<string, GraphicsTileNamePlate?>? FirstTilePlate { get; set; }

    /// <summary>The Program subject's entry (the person on air in the solo or Program shot), or null. A Guest row's thumbnail shows it
    /// when it belongs to that row, so the picture is the one Show would put on air.</summary>
    public Func<GraphicsPlaylistEntry?>? ProgramSubject { get; set; }
    /// <summary>The name a Tile names thumbnail shows while nobody is routed.</summary>
    public const string SampleTileName = "Ada Otieno";

    /// <summary>A refusal that will not be retried soon, with its row id and the core's reason: a permanent refusal (until the row
    /// changes), or a busy refusal whose bounded backoff ran out (parked until a new epoch or the library becomes ready). Raised once
    /// per refused body, from the background loop, so the shell can log it and a diagnostic can name it.</summary>
    public event Action<string, string>? Refused;
    /// <summary>The row id whose decoded thumbnail changed (a new picture, or the picture is gone). May be raised from any thread.</summary>
    public event Action<string>? ThumbnailChanged;
    /// <summary>A person's decoded thumbnail changed (a new picture, or it is gone): row id, source id. May be raised from any thread.</summary>
    public event Action<string, string>? PersonThumbnailChanged;

    public static string SubjectFor(string rowId) => "row-" + rowId;

    /// <summary><c>person-&lt;rowId&gt;-&lt;first 12 hex of sha256(sourceId)&gt;</c>: one core subject per person per row.</summary>
    public static string SubjectForPerson(string rowId, string sourceId) =>
        "person-" + rowId + "-" + Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(sourceId))).ToLowerInvariant()[..12];

    /// <summary>True for a Tile names row thumbnailed with <see cref="SampleTileName"/> because nobody is named. The rail labels it "Sample".</summary>
    public bool IsSample(string rowId) { lock (_gate) return _samples.Contains(rowId); }

    /// <summary>The entry whose text the row's thumbnail shows: a Guest row's Program subject when it belongs to the row, else its first
    /// routed entry (else the row itself), a names list's first line, and the row itself for everything else.</summary>
    public static GraphicsPlaylistEntry Representative(GraphicsPlaylistRow row, IReadOnlyList<GraphicsPlaylistEntry>? guestEntries = null, GraphicsPlaylistEntry? programSubject = null)
    {
        if (row.HasVariants) return GraphicsPlayoutService.VariantEntries(row)[0];
        if (row.Kind == GraphicsPlaylistRow.Guest && programSubject is { } onAir && onAir.RowId == row.Id) return onAir;
        if (row.Kind == GraphicsPlaylistRow.Guest && guestEntries?.FirstOrDefault(e => e.RowId == row.Id) is { } guest) return guest;
        return GraphicsPlayoutService.EntryFor(row);
    }

    /// <summary>The <c>graphics.template.thumbnail</c> body (without the identity fields) for a row, or null when the row has no
    /// template render: Web page, Caption and Tile names rows, a row with no template yet, or a template this core has not installed.
    /// Fields are the ones Show would send (Sources text, mappings, row values); compatibility looks add <c>style</c>, declarative
    /// ones the already resolved <paramref name="palette"/>, and an image row its <c>image</c>.</summary>
    public static Dictionary<string, object?>? RequestFor(GraphicsPlaylistRow row, NativeGraphicsState state, GraphicsShowDocument document,
        IReadOnlyDictionary<string, string>? palette, IReadOnlyList<GraphicsPlaylistEntry>? guestEntries = null, GraphicsTileNamePlate? firstPlate = null,
        GraphicsPlaylistEntry? programSubject = null, GraphicsPlaylistEntry? person = null)
    {
        if (row.IsNonInstance) return null;
        var tiles = row.Kind == GraphicsPlaylistRow.TileNames;
        string templateId; int version; GraphicsPlaylistEntry representative;
        if (tiles)
        {
            // A Tile names row thumbnails its FULL template (the row's own, or its pack's pair when it has not chosen one) with the first
            // plate's name, else a sample name, so the row shows its look before anybody is routed.
            var pair = GraphicsTileNames.Templates(row, state.TemplateSummary, document.Playlist);
            (templateId, version) = (pair.Full, pair.FullVersion);
            representative = person ?? (firstPlate is { } plate ? GraphicsTileNames.Entry(row, plate) : new GraphicsPlaylistEntry(row.Id, "zoom:sample", SampleTileName, ""));
            row = row with { FollowSources = true, Image = null }; // the plate's text is the person's, never the row's own fields
        }
        else
        {
            templateId = row.Image?.TemplateId ?? row.TemplateId; version = row.Image?.TemplateVersion ?? row.TemplateVersion;
            representative = person ?? Representative(row, guestEntries, programSubject);
        }
        if (templateId.Length == 0) return null;
        if (state.Templates.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == version) is not { } installed) return null;
        var declarative = installed.Runtime == "declarative";
        var values = GraphicsLayoutResolver.CueFields(row, representative, declarative, declarative ? installed.Fields : [], document.SourceColumns);
        GraphicsQuestionFlags.FinishSentFields(row, values, installed); // the same question keys and flag Show sends
        var body = new Dictionary<string, object?> {
            ["subjectId"] = person is null ? SubjectFor(row.Id) : SubjectForPerson(row.Id, person.SourceId), ["templateId"] = templateId, ["templateVersion"] = version,
            // Sorted, so the same values always make the same body and an unchanged row is never re-asked.
            ["fields"] = JsonSerializer.SerializeToElement(new SortedDictionary<string, JsonElement>(values, StringComparer.Ordinal), Json) };
        if (!declarative) body["style"] = new NativeGraphicsDraft(templateId, version, default, row.Style, new NativeGraphicsAnimations()).StyleWire();
        else if (palette is not null) body["palette"] = new SortedDictionary<string, string>(palette.ToDictionary(p => p.Key, p => p.Value), StringComparer.Ordinal);
        if (row.Image is not null) body["image"] = row.Image;
        // #1420 Task 10 (T9-c1): the style the row's instance is sent, so the thumbnail key equals Program's content hash. The request has no
        // `animations` (the core assumes own), so a row that plays whole (its own Slide / Fade / Cut) sends none.
        if (row.Motion is null && GraphicsMotionStyleChoice.For(installed, document.Playlist, state.TemplateSummary) is { } motionStyle) body["motionStyle"] = motionStyle;
        return body;
    }

    /// <summary>Asks for these rows' thumbnails (debounced 300 ms). Only bodies that differ from the last accepted body for their
    /// subject are sent. Never blocks, never throws.</summary>
    public void Request(IEnumerable<GraphicsPlaylistRow> rows)
    {
        lock (_gate) { _rows = rows.ToArray(); Schedule(); }
    }

    /// <summary>Asks for one thumbnail per person on air (debounced like <see cref="Request"/>): each is the row's design with that
    /// person's name and title. A person no longer listed is pruned, picture and subject. At most <see cref="MaxPeople"/> are asked for.</summary>
    public void RequestPeople(IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)> people)
    {
        lock (_gate) { _people = people.ToArray(); Schedule(); }
    }

    /// <summary>Feeds the latest native state. A new core epoch forgets the accepted bodies and every refusal (the new core has none).
    /// The template library becoming ready (an install or pack job finishing, the installed template or pack count changing) re-arms
    /// busy refusals once; permanent refusals still wait for a content change. When <c>thumbnailsRevision</c> moved, a ready entry for
    /// an accepted key shows its cached picture at once or is queued for one fetch. Cheap on a state that changed nothing.</summary>
    public void Observe(NativeGraphicsState? state)
    {
        if (state is null) return;
        List<(string RowId, string? SourceId)>? changed = null;
        lock (_gate)
        {
            var again = _needState;
            if (state.CoreEpoch != _epoch) {
                // A new core renders afresh and numbers its picture revisions anew: forget its predecessor's pictures too.
                _epoch = state.CoreEpoch; _accepted.Clear(); _failed.Clear(); _busy.Clear(); _prune = null; _images.Clear(); _fetchBusy = null; again = true;
            }
            // A template install can make a row renderable (RequestFor was null for it); a permanently refused body is not re-asked for that.
            if (state.Templates.Count != _templateCount) { _templateCount = state.Templates.Count; again = true; ReArmBusy(); }
            // The library worker finishing a job (an install, or the built-in packs loading) frees it for row renders: busy refusals
            // get one more round. Only on the transition, so a steady state never re-arms anything.
            var busy = LibraryBusy(state); var packs = state.TemplatePacks?.Count ?? 0;
            if ((_libraryBusy && !busy) || packs != _packCount) { if (_packCount >= 0 || _libraryBusy) { again = true; ReArmBusy(); } }
            _libraryBusy = busy; _packCount = packs;
            if (again && _rows.Count > 0) { _needState = false; Schedule(); }
            _lastState = state;
            // Pixels are judged only when the core's thumbnail list moved (or the shell's own view of it did).
            if (again || state.ThumbnailsRevision != _seenRevision) { _seenRevision = state.ThumbnailsRevision; changed = Reconcile(state); }
        }
        Announce(changed);
    }

    /// <summary>The PNG of the row's accepted key, decoded once per key; null while that key has no ready picture (a stale-key entry
    /// is never shown) and for a row nothing was accepted for.</summary>
    public byte[]? Bytes(string rowId)
    {
        lock (_gate) return _decoded.TryGetValue(SubjectFor(rowId), out var entry) && _acceptedKey.TryGetValue(SubjectFor(rowId), out var key) && entry.Key == key ? entry.Bytes : null;
    }

    /// <summary>The PNG of a person's accepted key, or null while there is none.</summary>
    public byte[]? PersonBytes(string rowId, string sourceId)
    {
        var subject = SubjectForPerson(rowId, sourceId);
        lock (_gate) return _decoded.TryGetValue(subject, out var entry) && _acceptedKey.TryGetValue(subject, out var key) && entry.Key == key ? entry.Bytes : null;
    }

    /// <summary>The key <see cref="PersonBytes"/> belongs to, or null when there is none.</summary>
    public string? PersonKeyOf(string rowId, string sourceId)
    {
        var subject = SubjectForPerson(rowId, sourceId);
        lock (_gate) return _decoded.TryGetValue(subject, out var entry) && entry.Bytes is not null && _acceptedKey.TryGetValue(subject, out var key) && entry.Key == key ? key : null;
    }

    /// <summary>The key <see cref="Bytes"/> belongs to (a stable cache identity for the shell), or null when there is none.</summary>
    public string? KeyOf(string rowId)
    {
        lock (_gate) return _decoded.TryGetValue(SubjectFor(rowId), out var entry) && entry.Bytes is not null && _acceptedKey.TryGetValue(SubjectFor(rowId), out var key) && entry.Key == key ? key : null;
    }

    /// <summary>Completes when the background loop has nothing left to send (tests, and a clean shutdown).</summary>
    public Task WhenIdleAsync() { lock (_gate) return _loop; }

    public void Dispose() { _stop.Cancel(); }

    // ---- the loop ---------------------------------------------------------------------------------------
    private void Schedule()   // _gate held
    {
        _dirty = true;
        try { _wake?.Cancel(); } catch (ObjectDisposedException) { }   // a backoff wait yields to new work
        if (_loopRunning || _stop.IsCancellationRequested) return;
        _loopRunning = true; _loop = Task.Run(LoopAsync);
    }

    private async Task LoopAsync()
    {
        try
        {
            while (true)
            {
                await _delay(Debounce, _stop.Token).ConfigureAwait(false);
                IReadOnlyList<GraphicsPlaylistRow> rows;
                lock (_gate) { _dirty = false; rows = _rows; }
                await FlushAsync(rows, _stop.Token).ConfigureAwait(false);
                await FetchPixelsAsync(_stop.Token).ConfigureAwait(false);
                TimeSpan wait, due; CancellationTokenSource wake;
                lock (_gate)
                {
                    if (_dirty) continue;
                    if (NextRetry() is not { } next) { _loopRunning = false; return; }
                    due = next; wait = next - _now(); if (wait < TimeSpan.Zero) wait = TimeSpan.Zero;
                    _wake = wake = CancellationTokenSource.CreateLinkedTokenSource(_stop.Token);
                }
                var woken = false;
                try { await _delay(wait, wake.Token).ConfigureAwait(false); }
                catch (OperationCanceledException) when (!_stop.IsCancellationRequested) { woken = true; }   // new work arrived: flush now
                finally { lock (_gate) { if (_wake == wake) _wake = null; } wake.Dispose(); }
                // The wait is the timer: what it waited for is due now, even if the clock did not move.
                if (!woken) lock (_gate) MakeDue(due);
            }
        }
        catch (OperationCanceledException) { lock (_gate) _loopRunning = false; }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            // A bug here must never take the shell down or leave the loop wedged "running".
            lock (_gate) _loopRunning = false;
            Refused?.Invoke("", "thumbnail-loop-failed: " + ex.Message);
        }
    }

    private static bool LibraryBusy(NativeGraphicsState state) => state.TemplateInstalls.Any(i => i.State is "queued" or "validating");

    private void ReArmBusy()   // _gate held
    {
        // Once: every busy body (parked or still in backoff) is forgotten, so the next flush sends it as new and a later busy refusal
        // starts a fresh bounded backoff. A parked or waiting fetch gets the same fresh start.
        _busy.Clear();
        if (_prune is not null) _prune = (0, TimeSpan.Zero);
        if (_fetchBusy is not null) { _fetchBusy = null; _fetchDue = true; }
    }

    /// <summary>The earliest time a busy retry (or a refused prune) is due, or null when nothing waits on a timer.</summary>
    private TimeSpan? NextRetry()   // _gate held
    {
        TimeSpan? next = _prune?.RetryAt;
        foreach (var busy in _busy.Values) if (!busy.Parked && (next is null || busy.RetryAt < next)) next = busy.RetryAt;
        if (_fetchBusy is { Parked: false } fetch && (next is null || fetch.RetryAt < next)) next = fetch.RetryAt;
        return next;
    }

    private void MakeDue(TimeSpan due)   // _gate held
    {
        foreach (var (subject, busy) in _busy.ToArray()) if (!busy.Parked && busy.RetryAt <= due) _busy[subject] = busy with { RetryAt = TimeSpan.Zero };
        if (_prune is { } prune && prune.RetryAt <= due) _prune = (prune.Tries, TimeSpan.Zero);
        if (_fetchBusy is { Parked: false } fetch && fetch.RetryAt <= due) _fetchBusy = fetch with { RetryAt = TimeSpan.Zero };
    }

    /// <summary>A row's resolved palette as its instances carry it (a Tile names row: <see cref="GraphicsTileNames.PlatePalette"/>).</summary>
    private IReadOnlyDictionary<string, string> RowPalette(GraphicsPlaylistRow row, NativeGraphicsState state, GraphicsShowDocument document) =>
        row.Kind == GraphicsPlaylistRow.TileNames ? GraphicsTileNames.PlatePalette(_library.EffectivePalette, row, state.TemplateSummary, document.Playlist)
            : _library.EffectivePalette.Resolve(row.BrandOverrides);

    private async Task FlushAsync(IReadOnlyList<GraphicsPlaylistRow> rows, CancellationToken cancellation)
    {
        var state = _observe(); var document = _library.Document;
        if (state is not { SchemaVersion: 1 } || string.IsNullOrEmpty(state.CoreEpoch)) { lock (_gate) _needState = true; return; }
        // What this flush was asked against is what Observe must not mistake for a change later.
        lock (_gate) { if (_epoch.Length == 0) { _epoch = state.CoreEpoch; _templateCount = state.Templates.Count; _packCount = state.TemplatePacks?.Count ?? 0; _libraryBusy = LibraryBusy(state); } }
        var guests = GuestEntries?.Invoke();
        var programSubject = ProgramSubject?.Invoke();
        var wanted = new List<(string RowId, string Subject, string Body, Dictionary<string, object?> Request)>();
        var samples = new HashSet<string>(StringComparer.Ordinal);
        var personSubjects = new Dictionary<string, (string RowId, string SourceId)>(StringComparer.Ordinal);
        IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)> people; lock (_gate) people = _people;
        var rowCount = 0;
        foreach (var row in rows)
        {
            if (rowCount >= MaxRows) break;
            var palette = RowPalette(row, state, document);   // used only by a declarative template
            var firstPlate = row.Kind == GraphicsPlaylistRow.TileNames ? FirstTilePlate?.Invoke(row.Id) : null;
            if (RequestFor(row, state, document, palette, guests, firstPlate, programSubject) is not { } request) continue;
            if (row.Kind == GraphicsPlaylistRow.TileNames && firstPlate is null) samples.Add(row.Id);
            wanted.Add((row.Id, SubjectFor(row.Id), JsonSerializer.Serialize(request, Json), request)); rowCount++;
        }
        var peopleCount = 0;
        foreach (var (personRow, entry) in people)
        {
            if (peopleCount >= MaxPeople) break;
            if (rows.FirstOrDefault(r => r.Id == personRow) is not { } row) continue;
            var subject = SubjectForPerson(personRow, entry.SourceId);
            if (personSubjects.ContainsKey(subject)) continue;
            var palette = RowPalette(row, state, document);
            if (RequestFor(row, state, document, palette, guests, null, programSubject, entry) is not { } request) continue;
            personSubjects[subject] = (personRow, entry.SourceId);
            wanted.Add((personRow, subject, JsonSerializer.Serialize(request, Json), request)); peopleCount++;
        }
        var keep = wanted.Select(w => w.Subject).ToHashSet(StringComparer.Ordinal);
        List<(string RowId, string? SourceId)>? gone = null;
        lock (_gate)
        {
            foreach (var (subject, who) in personSubjects) _personSubjects[subject] = who;
            _samples.Clear(); _samples.UnionWith(samples);
            // Rows that left the list (or lost their template) release their bytes; the picture is gone with them.
            foreach (var subject in _acceptedKey.Keys.Concat(_decoded.Keys).Concat(_failed.Keys).Concat(_busy.Keys).Distinct().Where(s => !keep.Contains(s)).ToArray())
            {
                _accepted.Remove(subject); _acceptedKey.Remove(subject); _failed.Remove(subject); _busy.Remove(subject);
                if (_decoded.Remove(subject, out _)) (gone ??= []).Add(Ident(subject));
            }
            foreach (var subject in _personSubjects.Keys.Where(s => !keep.Contains(s)).ToArray()) _personSubjects.Remove(subject);
            PruneImages();
        }
        Announce(gone);
        // ... and leave the core's snapshot, so stale pictures stop riding every sync reply (final review I1).
        await PruneAsync(state, keep, cancellation).ConfigureAwait(false);
        foreach (var (_, subject, body, request) in wanted)
        {
            cancellation.ThrowIfCancellationRequested();
            lock (_gate)
            {
                if (_accepted.TryGetValue(subject, out var last) && last == body) continue;
                if (_failed.TryGetValue(subject, out var failure) && failure == body) continue;   // refused: not asked again until the content changes
                if (_busy.TryGetValue(subject, out var busy) && busy.Body == body && (busy.Parked || busy.RetryAt > _now())) continue;   // busy: waits its backoff
            }
            await SendAsync(subject, body, request, state.CoreEpoch, cancellation).ConfigureAwait(false);
        }
    }

    private async Task PruneAsync(NativeGraphicsState state, HashSet<string> keep, CancellationToken cancellation)
    {
        var stale = state.Thumbnails.Any(t => !keep.Contains(t.SubjectId));
        lock (_gate)
        {
            if (!stale) { _prune = null; return; }
            if (_prune is { } waiting && waiting.RetryAt > _now()) return;
        }
        var send = new Dictionary<string, object?> { ["schemaVersion"] = 1, ["clientId"] = ClientId, ["requestId"] = "thumb-" + Guid.NewGuid().ToString("N"),
            ["coreEpoch"] = state.CoreEpoch, ["retainSubjects"] = keep.Order(StringComparer.Ordinal).ToArray() };
        var result = await _invoke(Action, JsonSerializer.Serialize(send, Json), cancellation).ConfigureAwait(false);
        lock (_gate)
        {
            if (result.Accepted || !TransientReasons.Contains(result.Reason, StringComparer.Ordinal)) { _prune = null; return; }
            // Busy: retried on the same bounded backoff; after the last wait the next list change prunes.
            var tries = (_prune?.Tries ?? -1) + 1;
            _prune = tries < TransientBackoff.Count ? (tries, _now() + TransientBackoff[tries]) : null;
        }
    }

    private async Task SendAsync(string subject, string body, Dictionary<string, object?> request, string epoch, CancellationToken cancellation)
    {
        var send = new Dictionary<string, object?>(request) { ["schemaVersion"] = 1, ["clientId"] = ClientId,
            ["requestId"] = "thumb-" + Guid.NewGuid().ToString("N"), ["coreEpoch"] = epoch };
        var result = await _invoke(Action, JsonSerializer.Serialize(send, Json), cancellation).ConfigureAwait(false);
        (string RowId, string? SourceId)? announce = null; var refused = ""; List<(string RowId, string? SourceId)>? ready = null; string rowId;
        lock (_gate)
        {
            var who = Ident(subject); rowId = who.RowId;
            if (result.Accepted && result.ThumbnailKey.Length > 0)
            {
                _accepted[subject] = body; _acceptedKey[subject] = result.ThumbnailKey; _failed.Remove(subject); _busy.Remove(subject);
                // Same key as before (an identical look): nothing to redraw. A new key keeps the old picture until the new one is ready.
                if (_observe() is { } now) ready = Reconcile(now);
            }
            else
            {
                var reason = result.Accepted ? "thumbnail-key-missing" : result.Reason;
                if (TransientReasons.Contains(reason, StringComparer.Ordinal))
                {
                    // Busy: never stored as a permanent refusal. Retried after 1 s, 4 s, 16 s; then parked (and logged once) until a new
                    // epoch or the library becoming ready re-arms it.
                    var tries = _busy.TryGetValue(subject, out var before) && before.Body == body ? before.Tries + 1 : 0;
                    var parked = tries >= TransientBackoff.Count;
                    _busy[subject] = new Busy(body, tries, parked ? TimeSpan.MaxValue : _now() + TransientBackoff[tries], parked);
                    if (parked) refused = reason;
                }
                else
                {
                    // Refused for good: this body is not asked again until the row's content changes (or the core restarts).
                    refused = reason;
                    _failed[subject] = body; _busy.Remove(subject);
                }
                // Either way the old picture no longer shows this row's content, so it goes.
                _accepted.Remove(subject); _acceptedKey.Remove(subject);
                if (_decoded.Remove(subject, out _)) announce = who;
            }
        }
        Announce(ready);
        if (announce is { } gone) Announce([gone]);
        if (refused.Length > 0) Refused?.Invoke(rowId, refused);
    }

    /// <summary>Shows the cached picture of every accepted key that is ready (decoded once per key and revision), clears a row whose
    /// current content failed to render, and marks a fetch due for a ready key whose revision has no decoded picture yet. Returns the
    /// row ids whose picture changed.</summary>
    private List<(string RowId, string? SourceId)> Reconcile(NativeGraphicsState state)   // _gate held
    {
        var changed = new List<(string RowId, string? SourceId)>();
        if (_acceptedKey.Count == 0) return changed;
        var wanted = false;
        foreach (var (subject, key) in _acceptedKey)
        {
            var entry = state.Thumbnails.FirstOrDefault(t => t.SubjectId == subject && t.Key == key);
            if (entry is { State: not ("ready" or "pending") })
            {
                // The core accepted this content but could not render it (budget-refused, unavailable, unsupported): the old picture is not
                // this content, so it goes and the placeholder shows. Announced once: the decoded entry is what is removed.
                if (_decoded.Remove(subject, out _)) changed.Add(Ident(subject));
                continue;
            }
            if (entry is not { State: "ready" }) continue;   // pending, or a stale key: no picture yet
            if (_decoded.TryGetValue(subject, out var shown) && shown.Key == key && shown.Revision == entry.Revision) continue;
            if (_images.TryGetValue(key, out var image) && image.Revision == entry.Revision)
            {
                // Already fetched for this revision. A placeholder (not found, or not a valid PNG) waits for a new revision: no storm.
                if (image.Bytes is null) continue;
                _decoded[subject] = (key, entry.Revision, image.Bytes);
                changed.Add(Ident(subject));
                continue;
            }
            wanted = true;
        }
        if (wanted && _fetch is not null)
        {
            _fetchDue = true;
            // A fetch waiting out its backoff (or parked) is not hurried by a new snapshot; the loop's timer, or a re-arm, runs it.
            if (_fetchBusy is null) Schedule();
        }
        return changed;
    }

    /// <summary>The distinct keys (at most <see cref="MaxRows"/>) a shown row needs pixels for under <paramref name="state"/>, with the
    /// revision the state names for each.</summary>
    private Dictionary<string, long> WantedKeys(NativeGraphicsState state)   // _gate held
    {
        var wanted = new Dictionary<string, long>(StringComparer.Ordinal);
        foreach (var (subject, key) in _acceptedKey)
        {
            if (wanted.Count >= FetchKeyLimit) break;   // the core answers at most 16 keys per fetch; the rest follow on the next pass
            if (wanted.ContainsKey(key)) continue;
            if (state.Thumbnails.FirstOrDefault(t => t.SubjectId == subject && t.Key == key) is not { State: "ready" } entry) continue;
            if (_images.TryGetValue(key, out var image) && image.Revision == entry.Revision) continue;
            wanted[key] = entry.Revision;
        }
        return wanted;
    }

    /// <summary>A fetch refusal worth retrying: a busy one, or the gateway's "thumbnail-fetch-failed: ..." (a timeout or an I/O failure on
    /// the pipe), which says nothing about the picture itself.</summary>
    private static bool IsTransientFetch(string reason) =>
        TransientReasons.Contains(reason, StringComparer.Ordinal) || reason.StartsWith(FetchFailedPrefix, StringComparison.Ordinal);
    public const string FetchFailedPrefix = "thumbnail-fetch-failed";

    private async Task FetchPixelsAsync(CancellationToken cancellation)
    {
        if (_fetch is null) return;
        Dictionary<string, long> wanted;
        lock (_gate)
        {
            if (!_fetchDue) return;
            if (_fetchBusy is { } waiting && (waiting.Parked || waiting.RetryAt > _now())) return;
            _fetchDue = false;
            if ((_lastState ?? _observe()) is not { } state) return;
            wanted = WantedKeys(state);
            if (wanted.Count == 0) { _fetchBusy = null; return; }
        }
        var keys = wanted.Keys.ToArray();
        var result = await _fetch(keys, cancellation).ConfigureAwait(false);
        List<(string RowId, string? SourceId)>? changed = null; var refused = ""; var refusedRow = "";
        lock (_gate)
        {
            if (!result.Accepted && IsTransientFetch(result.Reason))
            {
                // Busy (the cosmetic lane yielded to an operator, or the command lane is full) or a fetch that timed out or failed in
                // transit: 1 s, 4 s, 16 s, then parked (and logged once) until a new epoch or the library becoming ready re-arms it. The
                // rows keep the picture they show meanwhile, never blanked and never marked as "no picture for this revision".
                var tries = (_fetchBusy?.Tries ?? -1) + 1;
                var parked = tries >= TransientBackoff.Count;
                _fetchBusy = (tries, parked ? TimeSpan.MaxValue : _now() + TransientBackoff[tries], parked);
                _fetchDue = true;
                if (parked) refused = result.Reason;
            }
            else
            {
                _fetchBusy = null;
                if (!result.Accepted) refused = "thumbnail-fetch-refused: " + result.Reason;
                foreach (var (key, revision) in wanted)
                {
                    // Not returned (evicted, re-rendering) or refused: the placeholder for this revision; a new revision asks again.
                    var pixels = result.Accepted ? result.Thumbnails.FirstOrDefault(t => t.Key == key) : null;
                    _images[key] = pixels is null ? (revision, null) : (pixels.Revision, GraphicsThumbnailBytes.Decode(pixels.ToThumbnail()));
                }
                PruneImages();
                if ((_lastState ?? _observe()) is { } now) changed = Reconcile(now);
            }
            if (refused.Length > 0) refusedRow = _acceptedKey.FirstOrDefault(p => wanted.ContainsKey(p.Value)).Key is { Length: > 0 } subject ? Ident(subject).RowId : "";
        }
        Announce(changed);
        if (refused.Length > 0) Refused?.Invoke(refusedRow, refused);
    }

    /// <summary>Keeps only the decoded pictures an accepted key still names (at most twice the row cap).</summary>
    private void PruneImages()   // _gate held
    {
        var used = _acceptedKey.Values.ToHashSet(StringComparer.Ordinal);
        foreach (var key in _images.Keys.Where(k => !used.Contains(k)).ToArray()) _images.Remove(key);
        while (_images.Count > 2 * (MaxRows + MaxPeople)) _images.Remove(_images.Keys.First());
    }

    /// <summary>Who a subject shows: its row, and the source id for a person's subject (null for a row's own).</summary>
    private (string RowId, string? SourceId) Ident(string subject)   // _gate held
        => _personSubjects.TryGetValue(subject, out var who) ? (who.RowId, who.SourceId)
            : (subject.StartsWith("row-", StringComparison.Ordinal) ? subject["row-".Length..] : subject, null);

    private void Announce(List<(string RowId, string? SourceId)>? changed)
    {
        if (changed is null) return;
        foreach (var (rowId, sourceId) in changed)
        {
            if (sourceId is null) ThumbnailChanged?.Invoke(rowId);
            else PersonThumbnailChanged?.Invoke(rowId, sourceId);
        }
    }
}
