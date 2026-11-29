using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Row thumbnails (graphics operate P2 Task 10). Asks the core to render each playlist row's template and fields off
/// Program (<c>graphics.template.thumbnail</c>) and hands the shell the decoded PNG of the row's accepted key.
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
    public static readonly TimeSpan Debounce = TimeSpan.FromMilliseconds(300);
    /// <summary>A busy refusal (library worker busy, command lane busy, render queue full, yielded to an operator) is retried after
    /// each of these waits in turn, then parked until a new core epoch or the template library becoming ready re-arms it once.</summary>
    public static readonly IReadOnlyList<TimeSpan> TransientBackoff = [TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(4), TimeSpan.FromSeconds(16)];
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    public static readonly IReadOnlyList<string> TransientReasons = ["template-library-busy", "graphics-command-overloaded", "thumbnail-queue-full", GraphicsCommandGateway.ThumbnailYielded];
    public const string RetainedReason = "thumbnail-subjects-retained";

    private readonly GraphicsWorkspaceLibrary _library;
    private readonly Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> _invoke;
    private readonly Func<NativeGraphicsState?> _observe;
    private readonly Func<TimeSpan, CancellationToken, Task> _delay;
    private readonly Func<TimeSpan> _now;
    private readonly CancellationTokenSource _stop = new();
    private readonly object _gate = new();
    // All guarded by _gate.
    private IReadOnlyList<GraphicsPlaylistRow> _rows = [];
    private readonly Dictionary<string, string> _accepted = new(StringComparer.Ordinal);      // subject -> body the core accepted
    private readonly Dictionary<string, string> _acceptedKey = new(StringComparer.Ordinal);   // subject -> thumbnail key it answered
    private readonly Dictionary<string, string> _failed = new(StringComparer.Ordinal);                // permanent: until the content changes
    private readonly Dictionary<string, Busy> _busy = new(StringComparer.Ordinal);                    // busy refusals in backoff, or parked
    private readonly Dictionary<string, (string Key, byte[]? Bytes)> _decoded = new(StringComparer.Ordinal);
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
    public GraphicsRowThumbnails(GraphicsWorkspaceLibrary library, Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> invoke,
        Func<NativeGraphicsState?> observe, Func<TimeSpan, CancellationToken, Task>? delay = null, Func<TimeSpan>? now = null)
        => (_library, _invoke, _observe, _delay, _now) = (library, invoke, observe, delay ?? Task.Delay, now ?? (() => TimeSpan.FromMilliseconds(Environment.TickCount64)));

    /// <summary>The Guest row's routed entries (the first of its own is the one thumbnailed). Set once by the shell.</summary>
    public Func<IReadOnlyList<GraphicsPlaylistEntry>>? GuestEntries { get; set; }

    /// <summary>A refusal that will not be retried soon, with its row id and the core's reason: a permanent refusal (until the row
    /// changes), or a busy refusal whose bounded backoff ran out (parked until a new epoch or the library becomes ready). Raised once
    /// per refused body, from the background loop, so the shell can log it and a diagnostic can name it.</summary>
    public event Action<string, string>? Refused;
    /// <summary>The row id whose decoded thumbnail changed (a new picture, or the picture is gone). May be raised from any thread.</summary>
    public event Action<string>? ThumbnailChanged;

    public static string SubjectFor(string rowId) => "row-" + rowId;

    /// <summary>The entry whose text the row's thumbnail shows: a Guest row's first routed entry (else the row itself), a names list's
    /// first line, and the row itself for everything else.</summary>
    public static GraphicsPlaylistEntry Representative(GraphicsPlaylistRow row, IReadOnlyList<GraphicsPlaylistEntry>? guestEntries = null)
    {
        if (row.HasVariants) return GraphicsPlayoutService.VariantEntries(row)[0];
        if (row.Kind == GraphicsPlaylistRow.Guest && guestEntries?.FirstOrDefault(e => e.RowId == row.Id) is { } guest) return guest;
        return GraphicsPlayoutService.EntryFor(row);
    }

    /// <summary>The <c>graphics.template.thumbnail</c> body (without the identity fields) for a row, or null when the row has no
    /// template render: Web page, Caption and Tile names rows, a row with no template yet, or a template this core has not installed.
    /// Fields are the ones Show would send (Sources text, mappings, row values); compatibility looks add <c>style</c>, declarative
    /// ones the already resolved <paramref name="palette"/>, and an image row its <c>image</c>.</summary>
    public static Dictionary<string, object?>? RequestFor(GraphicsPlaylistRow row, NativeGraphicsState state, GraphicsShowDocument document,
        IReadOnlyDictionary<string, string>? palette, IReadOnlyList<GraphicsPlaylistEntry>? guestEntries = null)
    {
        if (row.IsNonInstance || GraphicsTileNamesStub.Is(row)) return null;
        var templateId = row.Image?.TemplateId ?? row.TemplateId; var version = row.Image?.TemplateVersion ?? row.TemplateVersion;
        if (templateId.Length == 0) return null;
        if (state.Templates.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == version) is not { } installed) return null;
        var declarative = installed.Runtime == "declarative";
        var values = GraphicsLayoutResolver.CueFields(row, Representative(row, guestEntries), declarative, declarative ? installed.Fields : [], document.SourceColumns);
        var body = new Dictionary<string, object?> {
            ["subjectId"] = SubjectFor(row.Id), ["templateId"] = templateId, ["templateVersion"] = version,
            // Sorted, so the same values always make the same body and an unchanged row is never re-asked.
            ["fields"] = JsonSerializer.SerializeToElement(new SortedDictionary<string, JsonElement>(values, StringComparer.Ordinal), Json) };
        if (!declarative) body["style"] = new NativeGraphicsDraft(templateId, version, default, row.Style, new NativeGraphicsAnimations()).StyleWire();
        else if (palette is not null) body["palette"] = new SortedDictionary<string, string>(palette.ToDictionary(p => p.Key, p => p.Value), StringComparer.Ordinal);
        if (row.Image is not null) body["image"] = row.Image;
        return body;
    }

    /// <summary>Asks for these rows' thumbnails (debounced 300 ms). Only bodies that differ from the last accepted body for their
    /// subject are sent. Never blocks, never throws.</summary>
    public void Request(IEnumerable<GraphicsPlaylistRow> rows)
    {
        lock (_gate) { _rows = rows.ToArray(); Schedule(); }
    }

    /// <summary>Feeds the latest native state. A new core epoch forgets the accepted bodies and every refusal (the new core has none).
    /// The template library becoming ready (an install or pack job finishing, the installed template or pack count changing) re-arms
    /// busy refusals once; permanent refusals still wait for a content change. A ready thumbnail for an accepted key is decoded once
    /// and announced. Cheap on a state that changed nothing.</summary>
    public void Observe(NativeGraphicsState? state)
    {
        if (state is null) return;
        List<string>? changed = null;
        lock (_gate)
        {
            var again = _needState;
            if (state.CoreEpoch != _epoch) {
                _epoch = state.CoreEpoch; _accepted.Clear(); _failed.Clear(); _busy.Clear(); _prune = null; again = true;
            }
            // A template install can make a row renderable (RequestFor was null for it); a permanently refused body is not re-asked for that.
            if (state.Templates.Count != _templateCount) { _templateCount = state.Templates.Count; again = true; ReArmBusy(); }
            // The library worker finishing a job (an install, or the built-in packs loading) frees it for row renders: busy refusals
            // get one more round. Only on the transition, so a steady state never re-arms anything.
            var busy = LibraryBusy(state); var packs = state.TemplatePacks?.Count ?? 0;
            if ((_libraryBusy && !busy) || packs != _packCount) { if (_packCount >= 0 || _libraryBusy) { again = true; ReArmBusy(); } }
            _libraryBusy = busy; _packCount = packs;
            if (again && _rows.Count > 0) { _needState = false; Schedule(); }
            changed = Reconcile(state);
        }
        Announce(changed);
    }

    /// <summary>The PNG of the row's accepted key, decoded once per key; null while that key has no ready picture (a stale-key entry
    /// is never shown) and for a row nothing was accepted for.</summary>
    public byte[]? Bytes(string rowId)
    {
        lock (_gate) return _decoded.TryGetValue(SubjectFor(rowId), out var entry) && _acceptedKey.TryGetValue(SubjectFor(rowId), out var key) && entry.Key == key ? entry.Bytes : null;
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
        // starts a fresh bounded backoff.
        _busy.Clear();
        if (_prune is not null) _prune = (0, TimeSpan.Zero);
    }

    /// <summary>The earliest time a busy retry (or a refused prune) is due, or null when nothing waits on a timer.</summary>
    private TimeSpan? NextRetry()   // _gate held
    {
        TimeSpan? next = _prune?.RetryAt;
        foreach (var busy in _busy.Values) if (!busy.Parked && (next is null || busy.RetryAt < next)) next = busy.RetryAt;
        return next;
    }

    private void MakeDue(TimeSpan due)   // _gate held
    {
        foreach (var (subject, busy) in _busy.ToArray()) if (!busy.Parked && busy.RetryAt <= due) _busy[subject] = busy with { RetryAt = TimeSpan.Zero };
        if (_prune is { } prune && prune.RetryAt <= due) _prune = (prune.Tries, TimeSpan.Zero);
    }

    private async Task FlushAsync(IReadOnlyList<GraphicsPlaylistRow> rows, CancellationToken cancellation)
    {
        var state = _observe(); var document = _library.Document;
        if (state is not { SchemaVersion: 1 } || string.IsNullOrEmpty(state.CoreEpoch)) { lock (_gate) _needState = true; return; }
        // What this flush was asked against is what Observe must not mistake for a change later.
        lock (_gate) { if (_epoch.Length == 0) { _epoch = state.CoreEpoch; _templateCount = state.Templates.Count; _packCount = state.TemplatePacks?.Count ?? 0; _libraryBusy = LibraryBusy(state); } }
        var guests = GuestEntries?.Invoke();
        var wanted = new List<(GraphicsPlaylistRow Row, string Subject, string Body, Dictionary<string, object?> Request)>();
        foreach (var row in rows)
        {
            if (wanted.Count >= MaxRows) break;
            var palette = _library.EffectivePalette.Resolve(row.BrandOverrides);   // used only by a declarative template
            if (RequestFor(row, state, document, palette, guests) is not { } request) continue;
            wanted.Add((row, SubjectFor(row.Id), JsonSerializer.Serialize(request, Json), request));
        }
        var keep = wanted.Select(w => w.Subject).ToHashSet(StringComparer.Ordinal);
        List<string>? gone = null;
        lock (_gate)
        {
            // Rows that left the list (or lost their template) release their bytes; the picture is gone with them.
            foreach (var subject in _acceptedKey.Keys.Concat(_decoded.Keys).Concat(_failed.Keys).Concat(_busy.Keys).Distinct().Where(s => !keep.Contains(s)).ToArray())
            {
                _accepted.Remove(subject); _acceptedKey.Remove(subject); _failed.Remove(subject); _busy.Remove(subject);
                if (_decoded.Remove(subject, out var old) && old.Bytes is not null) (gone ??= []).Add(subject["row-".Length..]);
            }
        }
        Announce(gone);
        // ... and leave the core's snapshot, so stale pictures stop riding every sync reply (final review I1).
        await PruneAsync(state, keep, cancellation).ConfigureAwait(false);
        foreach (var (row, subject, body, request) in wanted)
        {
            cancellation.ThrowIfCancellationRequested();
            lock (_gate)
            {
                if (_accepted.TryGetValue(subject, out var last) && last == body) continue;
                if (_failed.TryGetValue(subject, out var failure) && failure == body) continue;   // refused: not asked again until the content changes
                if (_busy.TryGetValue(subject, out var busy) && busy.Body == body && (busy.Parked || busy.RetryAt > _now())) continue;   // busy: waits its backoff
            }
            await SendAsync(row.Id, subject, body, request, state.CoreEpoch, cancellation).ConfigureAwait(false);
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

    private async Task SendAsync(string rowId, string subject, string body, Dictionary<string, object?> request, string epoch, CancellationToken cancellation)
    {
        var send = new Dictionary<string, object?>(request) { ["schemaVersion"] = 1, ["clientId"] = ClientId,
            ["requestId"] = "thumb-" + Guid.NewGuid().ToString("N"), ["coreEpoch"] = epoch };
        var result = await _invoke(Action, JsonSerializer.Serialize(send, Json), cancellation).ConfigureAwait(false);
        var announce = false; var refused = ""; List<string>? ready = null;
        lock (_gate)
        {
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
                announce = _decoded.Remove(subject, out var had) && had.Bytes is not null;
            }
        }
        Announce(ready);
        if (announce) ThumbnailChanged?.Invoke(rowId);
        if (refused.Length > 0) Refused?.Invoke(rowId, refused);
    }

    /// <summary>Decodes the entry of every accepted key that is ready and not decoded yet. Returns the row ids whose picture changed.</summary>
    private List<string> Reconcile(NativeGraphicsState state)   // _gate held
    {
        var changed = new List<string>();
        if (_acceptedKey.Count == 0) return changed;
        foreach (var (subject, key) in _acceptedKey)
        {
            if (_decoded.TryGetValue(subject, out var done) && done.Key == key) continue;
            var entry = state.Thumbnails.FirstOrDefault(t => t.SubjectId == subject && t.Key == key);
            if (entry is { State: not ("ready" or "pending") })
            {
                // The core accepted this content but could not render it (budget-refused, unavailable, unsupported): the old picture is not
                // this content, so it goes and the placeholder shows. Announced once: the decoded entry is what is removed.
                if (_decoded.Remove(subject, out var stale) && stale.Bytes is not null) changed.Add(subject["row-".Length..]);
                continue;
            }
            if (entry is not { State: "ready" }) continue;   // pending, or a stale key: no picture yet
            var bytes = GraphicsThumbnailBytes.Decode(entry.ToThumbnail());
            _decoded[subject] = (key, bytes);
            changed.Add(subject["row-".Length..]);
        }
        return changed;
    }

    private void Announce(List<string>? rowIds)
    {
        if (rowIds is null) return;
        foreach (var id in rowIds) ThumbnailChanged?.Invoke(id);
    }
}
