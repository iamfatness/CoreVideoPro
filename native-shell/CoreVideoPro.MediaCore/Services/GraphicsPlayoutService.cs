using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>A roster slot as playout sees it: slot number, canonical source id
/// (zoom:/capture:/media:, null when unassigned) and the derived name.</summary>
public sealed record GraphicsRosterSlot(int SlotNumber, string? SourceId, string DerivedName);

/// <summary>One chip on the on-air strip. Owner is "playlist" (an instance this
/// playlist created), "auto" (targeted by a native automation rule, or a playlist row the
/// OHG show engine asked to show, P1 Task 12) or "design"
/// (any other instance, e.g. a Design workspace cue). OnAirSinceUtc and AutoOutDeadlineUtc are
/// shell-observed (first seen on Program; the deadline the shell armed), not core-reported. Held (P2) is "" for a graphic
/// on Program or Preview, "suspended" (under a Full screen or a Lower third) or "waiting" (for an exit to finish);
/// HeldBy is the label of the first suspender or of the graphic it waits for ("hidden in this scene" for the core's "@scene" hold).
/// WithScene (P3) marks a Preview chip that exists because of the next cut's scene ("with &lt;scene&gt;"): an entering tied row the core
/// marks tiePreview, or (Stays) a tied row on Program that the core says stays on air through the cut (tieStays).</summary>
public sealed record GraphicsStripItem(string InstanceId, string Label, string Owner, string RowId, string SourceId,
    long Revision, string Visibility, bool CuePending, bool AutoOutArmed, string RuleId = "",
    DateTime? OnAirSinceUtc = null, DateTime? AutoOutDeadlineUtc = null, string Held = "", string HeldBy = "", bool WithScene = false, bool Stays = false, string TileState = "");

/// <summary>Strip truth derived ONLY from <see cref="NativeGraphicsState.Instances"/>:
/// never from a locally accepted command. Program = ProgramRevision>0 and not
/// hidden/building-out and not held (P2: suspended or waiting for a slot); Preview = CueRevision>0.</summary>
public sealed record GraphicsStripState
{
    public static readonly GraphicsStripState Empty = new();
    public string CoreEpoch { get; init; } = "";
    public IReadOnlyList<GraphicsStripItem> OnProgram { get; init; } = [];
    public IReadOnlyList<GraphicsStripItem> OnPreview { get; init; } = [];
    /// <summary>P2: graphics the core holds off air (suspended, or waiting for a slot). Never on Program for tally.</summary>
    public IReadOnlyList<GraphicsStripItem> Held { get; init; } = [];
    /// <summary>P4 (ruling 5): tile plates whose group is up but whose tile is not drawn (nobody on screen to name: no multi-up tile or solo shot of that person). Not on Program: never tally.</summary>
    public IReadOnlyList<GraphicsStripItem> Armed { get; init; } = [];
    /// <summary>Instances a native automation rule targets (the "armed rule" chips), whether or not on air.</summary>
    public IReadOnlyList<GraphicsStripItem> Auto { get; init; } = [];
    public string AutomationMode { get; init; } = "manual";
    public bool AutomationArmed { get; init; }
}

/// <summary>Playlist playout over native Graphics instances (issue #1076). Pure and
/// constructible: an invoke delegate, an observe delegate and the library. Show =
/// create/update -> cue(rideTake) -> wait for the cue revision -> trigger show from cue.
/// Preview truth and Program truth come back from native state only.</summary>
public sealed partial class GraphicsPlayoutService
{
    public const string InstancePrefix = "playlist-";
    public const string ClientId = "graphics-playout";
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    /// <summary>The playout default motion for a row that picked none (and is not a design or pack look).</summary>
    public static readonly NativeGraphicsAnimations Motion = new() {
        In = new() { Type = "fade", DurationMs = 250, Easing = "ease-out" }, Out = new() { Type = "fade", DurationMs = 200, Easing = "ease-in" } };
    private readonly GraphicsWorkspaceLibrary _library;
    private readonly Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> _invoke;
    private readonly Func<NativeGraphicsState?> _observe;
    private readonly Func<TimeSpan, CancellationToken, Task> _delay;
    private readonly Func<DateTime> _utcNow;
    private readonly SemaphoreSlim _gate = new(1, 1);
    private readonly Dictionary<string, CancellationTokenSource> _autoOut = new(StringComparer.Ordinal);
    private string _epoch = "", _stripSignature = "";
    private int _pending;
    private readonly Dictionary<string, int> _pendingIds = new(StringComparer.Ordinal);
    private readonly Dictionary<string, (string Text, DateTime At)> _refusals = new(StringComparer.Ordinal);
    /// <summary>How long a refusal stays on its row.</summary>
    public static readonly TimeSpan RefusalVisible = TimeSpan.FromSeconds(6);
    private readonly GraphicsAirClock _clock;

    public GraphicsPlayoutService(GraphicsWorkspaceLibrary library,
        Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> invoke,
        Func<NativeGraphicsState?> observe,
        Func<TimeSpan, CancellationToken, Task>? delay = null, Func<DateTime>? utcNow = null, bool slotsEnabled = false)
    {
        (_library, _invoke, _observe, _slotsEnabled) = (library, invoke, observe, slotsEnabled);
        _delay = delay ?? Task.Delay; _utcNow = utcNow ?? (() => DateTime.UtcNow);
        _clock = new GraphicsAirClock(_utcNow);
        library.Changed += (_, _) => { RecomputeTilePlates(); Observe(_observe()); Changed?.Invoke(this, EventArgs.Empty); };
    }

    /// <summary>#1716: reads the core's state now (a snapshot poll). A Show or Cue waiting for its cue to be prepared asks for it
    /// instead of waiting for the next background poll (up to 250 ms), so the take follows the core's readiness within a frame or
    /// two. Null (tests, no core) keeps the fixed 50 ms re-check.</summary>
    public Func<CancellationToken, Task>? RefreshState { get; init; }
    /// <summary>The least time between two of those reads (one frame at 60 fps), so a read the core answers at once never spins.</summary>
    internal static readonly TimeSpan CueRefreshGap = TimeSpan.FromMilliseconds(16);

    public event EventHandler? Changed;
    public event EventHandler? StripChanged;
    public GraphicsStripState Strip { get; private set; } = GraphicsStripState.Empty;
    private string _status = "";
    /// <summary>The playlist status line. A Tile names line that states a fact about the people ("nobody on the show has a name yet", no room, video off)
    /// is shown only while it is still true (<see cref="TileStatusStale"/>), so naming someone clears it without any other action.</summary>
    public string Status { get => TileStatusStale(_status) ? "" : _status; private set => _status = value; }
    public bool Busy => Volatile.Read(ref _pending) > 0;
    /// <summary>True while an operation on this exact instance is in flight or queued. UI row buttons gate on this, not on <see cref="Busy"/>,
    /// so one slow row never greys out the others (operations still run one at a time behind the gate).</summary>
    public bool IsPending(string instanceId) { lock (_pendingIds) return _pendingIds.ContainsKey(instanceId); }
    /// <summary>True while an operation on any instance of this playlist row (a guest or names-list row has one per line) is pending.</summary>
    public bool IsRowPending(string rowId) { lock (_pendingIds) return _pendingIds.Keys.Any(id => (RowOf(id)?.Id ?? id) == rowId); }
    /// <summary>The core's refusal text for the newest refused operation on this row (or Design instance id), non-null for
    /// <see cref="RefusalVisible"/> after the refusal; null once it expires or a later operation on the row is accepted.</summary>
    public string? Refusal(string rowId)
    {
        lock (_refusals) if (_refusals.TryGetValue(rowId, out var r) && _utcNow() - r.At < RefusalVisible && _utcNow() >= r.At && !TileStatusStale(r.Text)) return r.Text;
        return NotArmedReason(rowId); // P3: a tied row the core could not arm keeps its note until it is armed
    }
    /// <summary>The newest refusal still visible on any row (the rail footer), or null.</summary>
    public string? NewestRefusal() => NewestRecordedRefusal() ?? NoQuestionNote();
    private string? NewestRecordedRefusal() { lock (_refusals) { var now = _utcNow(); return _refusals.Values.Where(r => now - r.At < RefusalVisible && !TileStatusStale(r.Text)).OrderByDescending(r => r.At).Select(r => r.Text).FirstOrDefault(); } }
    /// <summary>Raised (with the row id) when a refusal is recorded or cleared by a later accept. UI re-reads <see cref="Refusal"/>;
    /// expiry raises nothing, so the UI schedules its own refresh after <see cref="RefusalVisible"/>.</summary>
    public event Action<string>? RefusalChanged;
    public IReadOnlyList<GraphicsPlaylistRow> Playlist => _library.Document.Playlist;
    public GraphicsPlaylistRow? Row(string rowId) => Playlist.FirstOrDefault(r => r.Id == rowId);

    /// <summary>Whether a call that the switcher lease does not cover in itself hits a target that drives the switcher (Tile names,
    /// scene ties, a slot group): <see cref="GraphicsLeaseTargets.CallDrivesSwitcher"/> on this show's playlist and instances.</summary>
    public bool CallDrivesSwitcher(string actionId, IReadOnlyList<object?> args) =>
        GraphicsLeaseTargets.CallDrivesSwitcher(actionId, args, Playlist, (_observedGraphics ?? _observe())?.Instances ?? [],
            Strip.OnProgram.Concat(Strip.Held).Select(i => i.InstanceId), RowOf);
    /// <summary>The playlist row that created an instance id, or null for a Design/automation instance or a leftover of a removed row.
    /// Exact, never a prefix guess: the row's own id is <c>playlist-&lt;row&gt;</c>, a source's is <c>playlist-&lt;row&gt;-&lt;12 hex&gt;</c>
    /// (<see cref="InstanceIdFor(string, string)"/>). A prefix match gave a duplicate's <c>playlist-title-copy</c> to <c>title</c>, and,
    /// after the copy's row was removed, still lit the original with the copy's leftover (edit round trip, 2026-11-30).</summary>
    public GraphicsPlaylistRow? RowOf(string instanceId) => RowOf(instanceId, Playlist);
    private static GraphicsPlaylistRow? RowOf(string instanceId, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        if (!instanceId.StartsWith(InstancePrefix, StringComparison.Ordinal)) return null;
        var rest = instanceId[InstancePrefix.Length..];
        if (rows.FirstOrDefault(r => r.Id == rest) is { } own) return own;
        if (rest.Length < 14 || rest[^13] != '-' || rest.AsSpan(rest.Length - 12).IndexOfAnyExcept("0123456789abcdef") >= 0) return null;
        var rowId = rest[..^13];
        return rows.FirstOrDefault(r => r.Id == rowId);
    }
    public bool HasGuestRow => Playlist.Any(r => r.Kind == GraphicsPlaylistRow.Guest);
    public IReadOnlyList<ShotLayout> Layouts => _library.Document.ShotLayouts;
    public ShotLayout? Layout(string layoutId) => Layouts.FirstOrDefault(l => l.Id == layoutId);
    /// <summary>True when a lower-third chip is on Program: a Guest-row instance, or any other
    /// instance whose template family is lower-third. Strip truth, never local intent.</summary>
    public bool LowerThirdOnAir => IsLowerThirdOnAir(Strip, Playlist, _observe());
    public static bool IsLowerThirdOnAir(GraphicsStripState strip, IReadOnlyList<GraphicsPlaylistRow> rows, NativeGraphicsState? state) =>
        strip.OnProgram.Any(item => IsLowerThird(item, rows, state));
    private static bool IsLowerThird(GraphicsStripItem item, IReadOnlyList<GraphicsPlaylistRow> rows, NativeGraphicsState? state)
    {
        if (RowOf(item.InstanceId, rows) is { } row) return row.Kind == GraphicsPlaylistRow.Guest;
        var instance = state?.Instances.FirstOrDefault(i => i.InstanceId == item.InstanceId);
        return instance is not null && (instance.TemplateId is "compact-solid" or "minimal-accent" or "broadcast" ||
            state!.Templates.Any(t => t.TemplateId == instance.TemplateId && t.TemplateVersion == instance.TemplateVersion && t.Family == "lower-third"));
    }

    // ---- identity ---------------------------------------------------------------------
    public static string InstanceIdFor(string rowId, string sourceId) => sourceId.Length == 0 ? InstancePrefix + rowId
        : InstancePrefix + rowId + "-" + Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(sourceId)))[..12].ToLowerInvariant();
    public static string InstanceIdFor(GraphicsPlaylistEntry entry) => InstanceIdFor(entry.RowId, entry.SourceId);
    /// <summary>On Program for tally: a Program revision that is not hidden, leaving, or held by a slot rule (P2). A tile plate also needs its tile drawn (P4: armed is not on Program).</summary>
    public static bool IsOnProgram(NativeGraphicsInstance instance) => instance.ProgramRevision > 0 && instance.Visibility is not ("hidden" or "building-out") && HeldState(instance).Length == 0 && (instance.Tile is null || instance.Tile.Drawn);
    /// <summary>P2: "suspended" (suspendedBy non-empty, including its ~200 ms "exiting" phase, or visibility "suspended"),
    /// "waiting" (visibility "waiting-for-slot"), else "". A held graphic is off air but can still be hidden.</summary>
    public static string HeldState(NativeGraphicsInstance instance) =>
        instance.Visibility == "waiting-for-slot" ? "waiting" : instance.SuspendedBy.Count > 0 || instance.Visibility == "suspended" ? "suspended" : "";
    public static bool IsHeld(NativeGraphicsInstance instance) => HeldState(instance).Length > 0;
    /// <summary>Has a Program copy the operator can Update (owner ruling, P2 Task 6 round 2): on Program, or held with a
    /// Program revision (a suspended graphic restores with the edit). Update on air and its amber dirty state use this.</summary>
    public static bool IsPresented(NativeGraphicsInstance instance) => IsOnProgram(instance) || (IsHeld(instance) && instance.ProgramRevision > 0);
    /// <summary>The order a multi-hide must use (P2): held graphics first, and every graphic before the ones that suspend it.
    /// Hiding a suspender first releases its suspensions as its exit starts, so the held graphic would replay its entrance
    /// on Program and then exit; hidden first, a held graphic is cleared without an entrance or a second exit.</summary>
    public static IReadOnlyList<NativeGraphicsInstance> HideOrder(IEnumerable<NativeGraphicsInstance> instances)
    {
        var remaining = instances.OrderByDescending(IsHeld).ToList(); // stable: snapshot order within each group
        var ordered = new List<NativeGraphicsInstance>(remaining.Count);
        while (remaining.Count > 0) {
            // The first graphic nothing still to be hidden is suspended by (a cycle, which the core never makes, falls back to the first).
            var next = remaining.FirstOrDefault(c => !remaining.Any(o => !ReferenceEquals(o, c) && o.SuspendedBy.Contains(c.InstanceId, StringComparer.Ordinal))) ?? remaining[0];
            ordered.Add(next); remaining.Remove(next);
        }
        return ordered;
    }
    /// <summary><see cref="HideOrder(IEnumerable{NativeGraphicsInstance})"/> for instance ids, against the newest observed state
    /// (ids the core no longer reports keep their relative order at the end).</summary>
    public IReadOnlyList<string> HideOrder(IEnumerable<string> instanceIds)
    {
        var ids = instanceIds.ToArray(); var state = _observedGraphics ?? _observe();
        var known = HideOrder((state?.Instances ?? []).Where(i => ids.Contains(i.InstanceId, StringComparer.Ordinal))).Select(i => i.InstanceId).ToArray();
        return [.. known, .. ids.Where(id => !known.Contains(id, StringComparer.Ordinal))];
    }
    public static bool IsOnPreview(NativeGraphicsInstance instance) => instance.CueRevision > 0;

    // ---- entries ----------------------------------------------------------------------
    public static GraphicsPlaylistEntry EntryFor(GraphicsPlaylistRow row) => new(row.Id, "", row.Name, "");
    /// <summary>One entry per bound roster slot (Zoom, capture, media alike), in slot order, de-duplicated by source id.</summary>
    public static IReadOnlyList<GraphicsPlaylistEntry> GuestEntries(GraphicsPlaylistRow row, IEnumerable<GraphicsRosterSlot> slots, Func<string, string, (string Name, string Title)> text)
    {
        var seen = new HashSet<string>(StringComparer.Ordinal); var entries = new List<GraphicsPlaylistEntry>();
        foreach (var slot in slots.OrderBy(s => s.SlotNumber)) {
            if (slot.SourceId is not { Length: > 0 } sourceId || !seen.Add(sourceId)) continue;
            var copy = text(sourceId, slot.DerivedName);
            entries.Add(new(row.Id, sourceId, copy.Name, copy.Title) { SlotNumber = slot.SlotNumber });
        }
        return entries;
    }
    /// <summary>The <c>variant:&lt;id&gt;</c> source id behind one of a names-list row's
    /// instances, or "" when the instance is not one of its lines.</summary>
    public static string VariantSourceIdOf(GraphicsPlaylistRow row, string instanceId) =>
        row.Variants.Select(v => GraphicsPlaylistEntry.VariantPrefix + v.Id).FirstOrDefault(s => InstanceIdFor(row.Id, s) == instanceId) ?? "";
    /// <summary>One entry per names-list line, in list order.</summary>
    public static IReadOnlyList<GraphicsPlaylistEntry> VariantEntries(GraphicsPlaylistRow row) =>
        row.Variants.Select(v => new GraphicsPlaylistEntry(row.Id, GraphicsPlaylistEntry.VariantPrefix + v.Id, v.Name, v.Title)).ToArray();
    /// <summary>The variant a bare hotkey / rowId-only Show plays: the one after whichever
    /// variant of this row is on Program (wrapping), else the first. Null when the row has none.</summary>
    public static GraphicsPlaylistEntry? NextVariant(GraphicsPlaylistRow row, IEnumerable<string> onProgramSourceIds)
    {
        var entries = VariantEntries(row); if (entries.Count == 0) return null;
        var onAir = onProgramSourceIds.ToHashSet(StringComparer.Ordinal);
        var current = -1; for (var i = 0; i < entries.Count; i++) if (onAir.Contains(entries[i].SourceId)) current = i;
        return entries[(current + 1) % entries.Count];
    }
    /// <summary>Every multi-entry row expanded: Guest rows per bound roster slot, names-list rows
    /// per variant. (Historical name; callers index it by SourceId either way.)</summary>
    public IReadOnlyList<GraphicsPlaylistEntry> GuestEntries(IEnumerable<GraphicsRosterSlot> slots, Func<string, string, (string Name, string Title)> text)
    {
        var list = slots.ToArray();
        return Playlist.SelectMany(r => r.HasVariants ? VariantEntries(r) : r.Kind == GraphicsPlaylistRow.Guest ? GuestEntries(r, list, text) : []).ToArray();
    }
    public GraphicsPlaylistEntry? GuestEntryFor(string sourceId, IEnumerable<GraphicsRosterSlot> slots, Func<string, string, (string Name, string Title)> text) =>
        GuestEntries(slots, text).FirstOrDefault(e => e.SourceId == sourceId);

    // ---- lower-third intent (P1 Task 10, #1166) -------------------------------------------
    /// <summary>Why graphics.lowerThird.* refuses Show without a Guest row.</summary>
    public const string NoGuestRowReason = "The lower third plays the Graphics playlist's Guest row. Add a Guest row in Graphics, Manage.";
    /// <summary>True when an instance of a Guest row is on Program (strip truth). The toggle reads this, so a
    /// lower-third Design cue on Program never makes the button Hide nothing.</summary>
    /// Held Guest-row graphics count (owner ruling, P2 Task 6 round 2): toggling a held lower third hides it, ending the hold.
    public bool GuestLowerThirdOnProgram => GuestLowerThirdUp(Strip, Playlist);
    /// <summary>The toggle and its footer label's one rule: a Guest-row graphic is on Program or held.</summary>
    public static bool GuestLowerThirdUp(GraphicsStripState strip, IReadOnlyList<GraphicsPlaylistRow> rows) =>
        strip.OnProgram.Concat(strip.Held).Any(i => RowOf(i.InstanceId, rows)?.Kind == GraphicsPlaylistRow.Guest);
    /// <summary>A Guest-row graphic is held (suspended or waiting) and none is on Program.</summary>
    public static bool GuestLowerThirdHeldOnly(GraphicsStripState strip, IReadOnlyList<GraphicsPlaylistRow> rows) =>
        !strip.OnProgram.Any(i => RowOf(i.InstanceId, rows)?.Kind == GraphicsPlaylistRow.Guest) && strip.Held.Any(i => RowOf(i.InstanceId, rows)?.Kind == GraphicsPlaylistRow.Guest);
    /// <summary>The row's graphics a toggle treats as up: on Program or held (suspended / waiting). Every toggle path (F-key,
    /// control API, row menu) reads this, so a toggle on a held graphic is Hide everywhere.</summary>
    public IReadOnlyList<GraphicsStripItem> RowUp(string rowId) => Strip.OnProgram.Concat(Strip.Held).Where(i => i.RowId == rowId).ToArray();
    /// <summary>The "LT in/out" intent (footer button, graphics.lowerThird.toggle/set). Instances are the only
    /// lower-third authority (the legacy keyer was retired in 1.3, #1166): <paramref name="subject"/> is the
    /// Guest-row entry of the current Program subject (null when none is bound). In = Show unless already on
    /// air; Out = Play Out every Guest-row instance on Program (the subject may have changed since). There is
    /// no other path to fall back to.</summary>
    public async Task<NativeGraphicsOperationResult> ApplyLowerThirdIntentAsync(bool visible, GraphicsPlaylistEntry? subject, CancellationToken cancellation = default)
    {
        if (!visible) {
            var targets = HideOrder((_observe()?.Instances ?? []).Where(i => (IsOnProgram(i) || IsHeld(i)) && RowOf(i.InstanceId)?.Kind == GraphicsPlaylistRow.Guest)).Select(i => i.InstanceId).ToArray();
            if (targets.Length == 0) { Observe(_observe()); return new() { Accepted = true, Reason = "No playlist lower third is on Program." }; }
            NativeGraphicsOperationResult result = new() { Accepted = true };
            foreach (var instanceId in targets) {
                result = await PlayOutAsync(instanceId, cancellation);
                if (!result.Accepted) return result;
            }
            return result with { Reason = "Lower third hidden." };
        }
        if (!HasGuestRow) return Refuse(NoGuestRowReason);
        if (subject is null) return Refuse("Lower third needs a Program subject bound to a Show Input. Choose a guest in the playlist instead.");
        var id = InstanceIdFor(subject);
        var current = _observe()?.Instances.FirstOrDefault(i => i.InstanceId == id);
        if (current is not null && IsOnProgram(current))
            return new() { Accepted = true, InstanceId = id, CurrentRevision = current.Revision, Reason = "The lower third is already on air." };
        // Held (suspended under a Full screen, or waiting): already shown; a replay would change nothing on Program.
        if (current is not null && IsHeld(current))
            return new() { Accepted = true, InstanceId = id, CurrentRevision = current.Revision, Reason = "The lower third is already shown and held; it appears when the graphic over it leaves." };
        return await PlayInAsync(subject, cancellation);
    }

    // ---- shot layouts (slice 2) -----------------------------------------------------------
    /// <summary>Cue a shot layout: select its scene to Preview through <paramref name="sceneSelect"/>
    /// (the ViewModel's scene cue path; false = the scene is not in this show and the layout is
    /// refused before anything is sent), then Cue every row, so one Take carries the picture
    /// and the graphics. A Guest row cues <paramref name="sceneGuests"/> (entries bound to slots
    /// routed in that scene) when any were resolved, otherwise <paramref name="programSubject"/>.
    /// <see cref="ShotLayout.PlayOutOthers"/> plays out every Program graphic the layout does not
    /// carry. Rows that no longer exist refuse the whole layout; nothing is half-applied.</summary>
    public async Task<NativeGraphicsOperationResult> CueLayoutAsync(string layoutId, Func<string, CancellationToken, Task<bool>> sceneSelect,
        GraphicsPlaylistEntry? programSubject, IReadOnlyList<GraphicsPlaylistEntry>? sceneGuests = null,
        CancellationToken cancellation = default, Func<string>? previewStamp = null)
    {
        // Task 8.3 fix round 1: a layout naming the Q&A row (local queue) loads its question first, or is refused before anything is staged.
        var result = await LayoutQuestionGuardAsync(layoutId) is { } noQuestion ? Refuse(noQuestion)
            : await Run(() => CueLayout(layoutId, sceneSelect, programSubject, sceneGuests, cancellation, previewStamp));
        if (!result.Accepted && Layout(layoutId)?.RowSettings.Count > 0 && !cancellation.IsCancellationRequested &&
            LayoutProgress is { LayoutId: var progressId } progress && progressId == layoutId)
            ReportLayoutProgress(progress with { State = "Blocked", Reason = result.Reason });
        return result;
    }

    /// <summary>CueLayoutAsync, then the ordinary Take through <paramref name="take"/> (null = taken,
    /// otherwise the refusal). A layout with no scene and no rows (Clean) has nothing to Take.</summary>
    public async Task<NativeGraphicsOperationResult> CueAndTakeLayoutAsync(string layoutId, Func<string, CancellationToken, Task<bool>> sceneSelect,
        GraphicsPlaylistEntry? programSubject, IReadOnlyList<GraphicsPlaylistEntry>? sceneGuests, Func<CancellationToken, Task<string?>> take,
        CancellationToken cancellation = default, Func<string>? previewStamp = null)
    {
        var cued = _preparedLayout?.Layout.Id == layoutId
            ? new NativeGraphicsOperationResult { Accepted = true, Reason = "Shot Layout is ready." }
            : await CueLayoutAsync(layoutId, sceneSelect, programSubject, sceneGuests, cancellation, previewStamp);
        if (!cued.Accepted) return cued;
        var layout = _preparedLayout?.Layout ?? Layout(layoutId);
        if (layout is null || (layout.SceneId.Length == 0 && layout.RowIds.Count == 0)) return cued with { Reason = cued.Reason + " Nothing to Take." };
        var error = await take(cancellation);
        return error is null ? cued with { Reason = $"{layout.Name} taken." } : Refuse($"{layout.Name}: {error}");
    }

    /// <summary>The reason Cue and Take on <paramref name="layout"/> are unavailable (the rail disables them with it), or null:
    /// a layout whose only rows are Tile names rows nobody is named for (nothing it could stage), or two rows whose slots interact
    /// (only one of them could be on air after the Take).</summary>
    public string? LayoutBlockedReason(ShotLayout layout)
    {
        if (GraphicsLayoutReferences.CueRefusal(layout, Playlist) is { } missing) return missing;
        var rows = layout.RowIds.Select(Row).OfType<GraphicsPlaylistRow>().ToArray();
        if (layout.SceneId.Length == 0 && !layout.PlayOutOthers && rows.Length > 0 && rows.Length == layout.RowIds.Count && rows.All(r => IsTileNamesRow(r) && PlatesOf(r.Id).Count == 0)) return NobodyNamedReason;
        return _slotsEnabled ? SlotConflict(layout, rows.Where(r => !r.IsNonInstance).ToArray()) : null;
    }

    /// <summary>Two layout rows whose slots interact cannot both be on air after one Take; refused (and the rail's layout button
    /// disabled) before any side effect, so no scene is staged and no status claims a graphic the Take would not carry. The rule is
    /// the core's own (<see cref="GraphicsSlots.Interact"/>, the shared table): the same capacity-one slot, Full screen with a Lower
    /// third or Tile names, and Lower third with Tile names while the core's "Lower third hides tile names" is on. Free and Stack
    /// rows are exempt; a layout's Tile names row is one group, and its pairs follow the same table as any other row (a Lower third with
    /// Tile names while the switch is on gets the plain ruling 8 words).</summary>
    private string? SlotConflict(ShotLayout layout, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var state = _observedGraphics ?? _observe();
        var suspends = state?.Slots?.LowerThirdSuspendsTileNames ?? (_library.Document.SlotSettings ?? new()).LowerThirdSuspendsTileNames;
        var claims = rows.Select(r => (Row: r, Slot: GraphicsSlotDefaults.Effective(r, RowTemplate(r, state))))
            .Where(c => c.Slot != GraphicsSlots.Free).ToArray();
        for (var i = 0; i < claims.Length; i++)
            for (var j = i + 1; j < claims.Length; j++)
            {
                var (a, b) = (claims[i], claims[j]);
                if (!GraphicsSlots.Interact(a.Slot, b.Slot, a.Row.Id == b.Row.Id, suspends)) continue;
                if (a.Slot != b.Slot && a.Slot is GraphicsSlots.LowerThird or GraphicsSlots.TileNames && b.Slot is GraphicsSlots.LowerThird or GraphicsSlots.TileNames)
                    return GraphicsOperateWords.LayoutLowerThirdWithTileNames;
                return a.Slot == b.Slot
                    ? $"{layout.Name}: {a.Row.Name} and {b.Row.Name} share the {GraphicsSlots.Label(a.Slot)} slot; only one can be on air. Set one to Stack instead or edit the layout."
                    : $"{layout.Name}: {a.Row.Name} ({GraphicsSlots.Label(a.Slot)}) and {b.Row.Name} ({GraphicsSlots.Label(b.Slot)}) cannot both be on air; the {GraphicsSlots.Label(a.Slot == GraphicsSlots.FullScreen || b.Slot == GraphicsSlots.FullScreen ? GraphicsSlots.FullScreen : GraphicsSlots.LowerThird)} would hide the other. Set one to Stack instead or edit the layout.";
            }
        return null;
    }

    private async Task<NativeGraphicsOperationResult> CueLayout(string layoutId, Func<string, CancellationToken, Task<bool>> sceneSelect,
        GraphicsPlaylistEntry? programSubject, IReadOnlyList<GraphicsPlaylistEntry>? sceneGuests, CancellationToken cancellation, Func<string>? previewStamp)
    {
        await _library.LoadAsync();
        if (Layout(layoutId) is not { } layout) return Refuse(layoutId.Length == 0 ? "Choose a shot layout." : "That shot layout no longer exists.");
        if (_preparedLayout is not null)
            return Refuse("Cancel the prepared Shot Layout before cueing another.");
        if (layout.RowSettings.Count > 0)
            ReportLayoutProgress(new(layout.Id, "Checking", "", []));
        // Resolve everything before the first side effect so a broken layout is refused whole; a missing graphic is named.
        if (GraphicsLayoutReferences.CueRefusal(layout, Playlist) is { } missing) return Refuse(missing);
        var entries = new List<GraphicsPlaylistEntry>(); var layoutRows = new List<GraphicsPlaylistRow>(); var tileNotes = new List<string>();
        NativeGraphicsState? tileState = null; var tileFree = 0;
        foreach (var rowId in layout.RowIds) {
            if (Row(rowId) is not { } row) return Refuse($"{layout.Name}: playlist row '{rowId}' no longer exists. Edit the layout.");
            if (row.IsNonInstance) return Refuse($"{layout.Name}: {row.Name} is a {(row.Kind == GraphicsPlaylistRow.WebPage ? "Web page" : "Caption")} row. {NoLayoutStage}");
            layoutRows.Add(row);
            if (IsTileNamesRow(row)) { StageTilePlates(row, entries, tileNotes, ref tileState, ref tileFree); continue; } // one plate per person who can have one
            if (row.Kind != GraphicsPlaylistRow.Guest) { entries.Add(EntryFor(row)); continue; }
            // The Lower third is strictly one at a time: a Guest row cues exactly one plate.
            var guests = (sceneGuests ?? []).Where(e => e.RowId == row.Id).OrderBy(e => e.SlotNumber ?? int.MaxValue).ToArray();
            var subject = programSubject is null ? null : guests.FirstOrDefault(e => e.SourceId == programSubject.SourceId);
            if (subject is not null) entries.Add(subject);
            else if (guests.Length > 0) entries.Add(guests[0]);
            else if (programSubject is not null) entries.Add(programSubject with { RowId = row.Id });
            else return Refuse($"{layout.Name}: {row.Name} needs a Program subject bound to a Show Input. Route a guest first.");
        }
        // A layout whose rows were all Tile names rows and none could be staged has nothing to cue: say why, never "cued".
        if (layout.SceneId.Length == 0 && !layout.PlayOutOthers && entries.Count == 0 && layoutRows.Count > 0)
            return Refuse(tileNotes.All(n => n == NobodyNamedNote) ? NobodyNamedReason : $"{layout.Name}: Tile names: " + string.Join("; ", tileNotes) + ".");
        if (_slotsEnabled && SlotConflict(layout, layoutRows) is { } clash) return Refuse(clash);
        GraphicsLayoutResolver.ResolvedRow?[]? resolved = null;
        if (layout.RowSettings.Count > 0)
        {
            var document = _library.Document;
            var state = Available();
            // The 8-graphic bound is the layout's own (it predates the plates); a Tile names plate counts against the core's real cap instead.
            var plates = entries.Where(e => Row(e.RowId) is { Kind: GraphicsPlaylistRow.TileNames }).ToArray();
            var others = entries.Except(plates).ToArray();
            var required = others.Select(InstanceIdFor).ToHashSet(StringComparer.Ordinal);
            if (required.Count != others.Length)
                return Refuse($"{layout.Name}: multiple rows resolve to the same graphic instance.");
            required.UnionWith(state.Instances.Where(i => i.Tile is null).Select(instance => instance.InstanceId));
            var plateIds = plates.Select(InstanceIdFor).Concat(state.Instances.Where(i => i.Tile is not null).Select(i => i.InstanceId)).ToHashSet(StringComparer.Ordinal);
            if (required.Count > 8 || required.Count + plateIds.Count > CoreInstanceCap)
                return Refuse($"{layout.Name}: the required graphics exceed the core's instance capacity.");
            // A Tile names plate resolves its own template (full or compact) in Ensure; a layout carries no overrides for it.
            try { resolved = entries.Select(entry => Row(entry.RowId) is { Kind: GraphicsPlaylistRow.TileNames } ? null : GraphicsLayoutResolver.Resolve(document, state, layout, entry)).ToArray(); }
            catch (InvalidDataException ex) { return Refuse($"{layout.Name}: {ex.Message}"); }
        }
        if (resolved is not null)
        {
            var prepared = await PrepareLayout(layout, entries, resolved, sceneSelect, cancellation, previewStamp);
            return prepared.Accepted && tileNotes.Count > 0 ? prepared with { Reason = prepared.Reason + TileNote(tileNotes) } : prepared;
        }
        if (layout.SceneId.Length > 0 && !await sceneSelect(layout.SceneId, cancellation))
            return Refuse($"{layout.Name}: scene '{layout.SceneId}' is not in this show, so the layout was not cued. Edit the layout to pick a scene.");
        if (await ArmCutTiesAsync(layout, cancellation) is { } tiesRefused) return tiesRefused;
        var carried = new HashSet<string>(StringComparer.Ordinal);
        for (var index = 0; index < entries.Count; index++) {
            var cued = await Cue(entries[index], cancellation);
            if (!cued.Accepted) return cued with { Reason = $"{layout.Name}: {cued.Reason}" };
            carried.Add(cued.InstanceId);
        }
        if (layout.PlayOutOthers) {
            var state = Available();
            foreach (var instance in HideOrder(state.Instances.Where(i => (IsOnProgram(i) || IsHeld(i) || IsArmed(i) || i.ShowPending) && !carried.Contains(i.InstanceId)))) {
                var hidden = await Hide(instance.InstanceId, cancellation);
                if (!hidden.Accepted) return hidden with { Reason = $"{layout.Name}: {hidden.Reason}" };
            }
        }
        var what = layout.SceneId.Length > 0 && entries.Count > 0 ? $"scene {layout.SceneId} and {Plural(entries.Count)} on Preview; Take carries both."
            : layout.SceneId.Length > 0 ? $"scene {layout.SceneId} on Preview." : entries.Count > 0 ? $"{Plural(entries.Count)} on Preview; they ride the next Take." : "Program graphics hidden.";
        return new() { Accepted = true, Reason = $"{layout.Name} cued: {what}" + TileNote(tileNotes) };
        static string Plural(int count) => count == 1 ? "1 graphic" : count + " graphics";
    }

    /// <summary>A Shot Layout's resolved fields (row values, data pin, overrides) as sent: the resolver does not pass <see cref="RowFields"/>,
    /// so they are finished the same way (<see cref="GraphicsQuestionFlags.FinishSentFields"/>): no sample question defaults, the flag
    /// follows an overridden location, and a layout never sends a <c>flag-xx</c> id the template lacks.</summary>
    private static Dictionary<string, JsonElement> LayoutFields(GraphicsPlaylistRow resolved, NativeGraphicsTemplate installed)
    {
        var fields = new Dictionary<string, JsonElement>(resolved.Fields, StringComparer.Ordinal);
        GraphicsQuestionFlags.FinishSentFields(resolved, fields, installed);
        return fields;
    }

    // ---- strip ------------------------------------------------------------------------
    public void Observe(NativeGraphicsState? state)
    {
        _observedGraphics = state;
        if (state is null) return;
        RetryTileSyncAfterFailure();
        ObserveTileVisibility(state);
        if (Strip.CoreEpoch.Length > 0 && Strip.CoreEpoch != state.CoreEpoch) { CancelAllAutoOut(); _clock.Reset(); ForgetAllAutoShown(); }
        PruneAutoShown(state);
        if (state.CoreEpoch.Length > 0) ResetAiredOnEpoch(state.CoreEpoch);
        AutoConfigureSlots(state);
        ReArmWhenCapacityChanges(state);
        ReArmWhenStaleGoesOffAir(state);
        ReassertGroupHolds(state);
        ReleaseExitedUnderPressure(state);
        SettleShows(state);
        ObserveQuestionAir(state); // Task 8.3 fix round 1: the Q&A row's question reached Program (a Take, a tie): answered
        var rows = Playlist;
        ObserveCaptions();
        var nonInstance = NonInstanceOnAirRows(rows).ToArray();
        // Held graphics with a Program copy keep their air clock (the chip says "held"; time resumes when restored).
        _clock.Observe(state.Instances.Where(IsPresented).Select(i => i.InstanceId).Concat(nonInstance.Select(r => InstanceIdFor(r.Id, "")))); var rules = state.Automation?.Configuration.Rules ?? [];
        HashSet<string> armed; lock (_autoOut) armed = [.. _autoOut.Keys];
        string LabelOf(string instanceId) => state.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is { } other ? StripLabel(other, rows) : instanceId;
        GraphicsStripItem Item(NativeGraphicsInstance i)
        {
            var row = RowOf(i.InstanceId, rows);
            var rule = rules.FirstOrDefault(r => r.Enabled && r.InstanceId == i.InstanceId);
            var owner = row is not null ? (IsAutoShown(i.InstanceId) ? AutoOwner : "playlist") : rule is not null ? "auto" : "design";
            var source = i.Binding?.SourceId ?? i.SourceId;
            // A names-list instance has no binding; its line is recoverable from the instance id.
            if (source.Length == 0 && row is { HasVariants: true }) source = VariantSourceIdOf(row, i.InstanceId);
            var held = HeldState(i);
            var heldBy = held switch { "suspended" when i.SuspendedBy.Count > 0 => i.SuspendedBy[0] == SceneHold ? GraphicsOperateWords.HiddenInThisScene : LabelOf(i.SuspendedBy[0]), "waiting" when i.SlotWaitFor.Length > 0 => LabelOf(i.SlotWaitFor), _ => "" };
            return new(i.InstanceId, StripLabel(i, rows), owner, row?.Id ?? "", source, i.Revision, i.Visibility, i.CuePending, armed.Contains(i.InstanceId), rule?.Id ?? "",
                _clock.OnAirSinceUtc(i.InstanceId), _clock.DeadlineUtc(i.InstanceId), held, heldBy, TileState: i.Tile?.State ?? "");
        }
        var next = new GraphicsStripState {
            CoreEpoch = state.CoreEpoch,
            OnProgram = state.Instances.Where(IsOnProgram).Select(Item).Concat(nonInstance.Select(NonInstanceItem)).ToArray(),
            // P3: a tied row the next cut brings (core tiePreview, no operator cue) is on Preview "with <scene>"; the core decides, never the shell.
            OnPreview = state.Instances.Where(i => (IsOnPreview(i) || IsTiePreview(i)) &&
                !i.InstanceId.StartsWith(GraphicsSocialPlayout.InstancePrefix, StringComparison.Ordinal)).Select(i => IsTiePreview(i) ? Item(i) with { WithScene = true } : Item(i))
                .Concat(state.Instances.Where(i => i.TieStays && IsOnProgram(i)).Select(i => Item(i) with { WithScene = true, Stays = true }))
                .Concat(NonInstancePreviewRows(rows).Select(NonInstanceItem)).ToArray(),
            Held = state.Instances.Where(IsHeld).Select(Item).ToArray(),
            Armed = state.Instances.Where(IsArmed).Select(Item).ToArray(),
            Auto = state.Instances.Where(i => !i.InstanceId.StartsWith(InstancePrefix, StringComparison.Ordinal) && rules.Any(r => r.Enabled && r.InstanceId == i.InstanceId)).Select(Item).ToArray(),
            AutomationMode = state.Automation?.Mode ?? "manual", AutomationArmed = state.Automation?.Armed == true
        };
        var signature = next.CoreEpoch + "|" + next.AutomationMode + ":" + next.AutomationArmed + "|" +
            string.Join('|', next.OnProgram.Concat(next.OnPreview).Concat(next.Auto).Concat(next.Held).Concat(next.Armed.Select(a => a with { Visibility = "armed" })).Select(i => $"{i.InstanceId}:{i.Label}:{i.Owner}:{i.Revision}:{i.Visibility}:{i.CuePending}:{i.AutoOutArmed}:{i.RuleId}:{i.Held}:{i.HeldBy}:{i.WithScene}:{i.Stays}:{i.TileState}")) +
            "|" + next.OnProgram.Count + ":" + next.OnPreview.Count + ":" + next.Auto.Count + ":" + next.Held.Count + ":" + next.Armed.Count;
        signature += "|" + string.Join('|', state.Instances.Where(i => i.CrawlPlayback.Length > 0 || RowOf(i.InstanceId, rows)?.DataBinding?.Remote == true)
            .Select(i => $"{i.InstanceId}:{i.CrawlPlayback}:{i.ProgramRevision}:{i.CrawlPendingRevision}:{i.Preparation}:{i.Warning}"));
        signature += "|" + TieSignature(state);
        if (signature == _stripSignature) return;
        _stripSignature = signature; Strip = next; StripChanged?.Invoke(this, EventArgs.Empty);
    }

    // ---- operations -------------------------------------------------------------------
    public Task<NativeGraphicsOperationResult> EnsureInstanceAsync(GraphicsPlaylistEntry entry, CancellationToken cancellation = default) => Run(() => Ensure(entry, cancellation, releaseIdle: true), InstanceIdFor(entry));
    private Task<NativeGraphicsOperationResult> ToPreviewCoreAsync(GraphicsPlaylistEntry entry, CancellationToken cancellation) =>
        Row(entry.RowId) is { IsNonInstance: true } plain ? CueNonInstanceAsync(plain, true)
        : Row(entry.RowId) is { Kind: GraphicsPlaylistRow.TileNames } ? CueTileNamesAsync(entry.RowId, cancellation)
        : Run(() => Cue(entry, cancellation), InstanceIdFor(entry));
    /// <summary>Show. Tracked per instance while in flight, so a toggle arriving before it settles queues a Hide instead of a
    /// second Show (<see cref="HideAfterShowAsync"/>).</summary>
    private Task<NativeGraphicsOperationResult> PlayInCoreAsync(GraphicsPlaylistEntry entry, CancellationToken cancellation) =>
        Row(entry.RowId) is { Kind: GraphicsPlaylistRow.TileNames } ? ShowTileNamesAsync(entry.RowId, cancellation) // tracked per row by the group Show
        : TrackShow(InstanceIdFor(entry), () => PlayInUntrackedAsync(entry, cancellation));
    private Task<NativeGraphicsOperationResult> PlayInUntrackedAsync(GraphicsPlaylistEntry entry, CancellationToken cancellation) =>
        Row(entry.RowId) is { IsNonInstance: true } plain ? ShowNonInstanceAsync(plain)
        : Row(entry.RowId) is { Kind: GraphicsPlaylistRow.TileNames } ? ShowTileNamesAsync(entry.RowId, cancellation)
        : Run(async () => {
        var cued = await Cue(entry, cancellation);
        if (!cued.Accepted) return cued;
        // A names list is one lower third with many lines: showing a line replaces the row's
        // other lines on Program (the operator asked for the next name, not a stack of them).
        if (entry.IsVariant && Row(entry.RowId) is { HasVariants: true } list)
            foreach (var sibling in Strip.OnProgram.Where(i => i.RowId == list.Id && i.InstanceId != cued.InstanceId).ToArray()) {
                var hidden = await Hide(sibling.InstanceId, cancellation);
                if (!hidden.Accepted) return hidden with { Reason = "Could not take the previous name off: " + hidden.Reason };
            }
        var shown = await Send("graphics.instance.trigger", new() { ["instanceId"] = cued.InstanceId, ["expectedRevision"] = cued.CurrentRevision, ["target"] = "cue", ["action"] = "show" }, cancellation);
        if (shown.Accepted && Row(entry.RowId) is { } row) ArmAutoOut(row, cued.InstanceId, _epoch);
        return shown.Accepted ? shown with { InstanceId = cued.InstanceId, Reason = "Shown from Preview." } : shown;
    }, InstanceIdFor(entry));
    public Task<NativeGraphicsOperationResult> PlayOutAsync(GraphicsPlaylistEntry entry, CancellationToken cancellation = default) =>
        Row(entry.RowId) is { Kind: GraphicsPlaylistRow.TileNames } ? HideTileNamesAsync(entry.RowId, cancellation) : PlayOutAsync(InstanceIdFor(entry), cancellation);
    public Task<NativeGraphicsOperationResult> PlayOutAsync(string instanceId, CancellationToken cancellation = default) => Run(() => { ForgetAutoShown(instanceId); return Hide(instanceId, cancellation); }, instanceId);
    public Task<NativeGraphicsOperationResult> RemoveFromPreviewAsync(string instanceId, CancellationToken cancellation = default) =>
        RowOf(instanceId) is { IsNonInstance: true } plain ? CueNonInstanceAsync(plain, false) : Run(() => Uncue(instanceId, cancellation), instanceId);
    public Task<NativeGraphicsOperationResult> PlayOutAllAsync(CancellationToken cancellation = default) => Run(async () => {
        // Web page and Caption rows first: they are outside the native instances Clear all otherwise walks.
        var hiddenPlain = 0;
        foreach (var plain in NonInstanceHideableRows(Playlist).ToArray()) { HideNonInstance(plain); hiddenPlain++; }
        var state = Available(); NativeGraphicsOperationResult result = new() { Accepted = true, Reason = hiddenPlain > 0 ? "All graphics hidden." : "Nothing is on Program." };
        foreach (var instance in HideOrder(state.Instances.Where(i => IsOnProgram(i) || IsHeld(i) || IsArmed(i) || i.ShowPending))) {
            result = await Hide(instance.InstanceId, cancellation);
            if (!result.Accepted) return result;
        }
        return result.Accepted ? result with { Reason = "All graphics hidden." } : result;
    }, [.. OnProgramIds() ?? [], .. NonInstanceHideableRows(Playlist).Select(r => InstanceIdFor(r.Id, ""))]);
    public Task<NativeGraphicsOperationResult> ClearPreviewAsync(CancellationToken cancellation = default) => Run(async () => {
        foreach (var staged in NonInstancePreviewRows(Playlist).ToArray()) CueNonInstance(staged, false);
        var state = Available(); NativeGraphicsOperationResult result = new() { Accepted = true, Reason = "Preview is already clear." };
        foreach (var instance in state.Instances.Where(i => IsOnPreview(i) &&
            !i.InstanceId.StartsWith(GraphicsSocialPlayout.InstancePrefix, StringComparison.Ordinal)).ToArray()) {
            result = await Uncue(instance.InstanceId, cancellation);
            if (!result.Accepted) return result;
        }
        return result.Accepted ? result with { Reason = "Preview cleared." } : result;
    }, _observe()?.Instances.Where(i => IsOnPreview(i)).Select(i => i.InstanceId).ToArray());

    /// <param name="releaseIdle">An operator Cue or Show (programme final review I3): when the core refuses the create for its capacity,
    /// release one hidden, unreferenced row graphic (<see cref="ReleaseIdleAsync"/>) and retry once. Background work (the tie arm, the tile
    /// sync) never releases: it reports the capacity answer as it is.</param>
    private async Task<NativeGraphicsOperationResult> Ensure(GraphicsPlaylistEntry entry, CancellationToken cancellation,
        GraphicsLayoutResolver.ResolvedRow? resolved = null, bool configureClock = true, bool releaseIdle = false)
    {
        await _library.LoadAsync();
        if ((resolved?.Row ?? Row(entry.RowId)) is not { } row) return Refuse("That playlist row no longer exists.");
        if (row.IsNonInstance) return Refuse($"{row.Name}: {(row.Kind == GraphicsPlaylistRow.WebPage ? "a web page is staged with To Preview, not as a native graphic." : NoPreviewStage)}");
        var state = Available(); var epoch = _epoch = state.CoreEpoch;
        var templateId = row.Image?.TemplateId ?? row.TemplateId; var version = row.Image?.TemplateVersion ?? row.TemplateVersion;
        // P4: a Tile names plate. Its template is the pack's full tile-name template, or the compact one when the person has no
        // title (no empty band); the compact template also travels as the plate's `tile`. An aired plate keeps the template it has.
        var tileNames = IsTileNamesRow(row); var compactId = ""; var compactVersion = 1;
        var existingPlate = tileNames ? state.Instances.FirstOrDefault(i => i.InstanceId == InstanceIdFor(entry)) : null;
        if (tileNames) {
            var plate = PlatesOf(row.Id).FirstOrDefault(p => p.SourceId == entry.SourceId);
            if (plate is null) return Refuse(entry.SourceId.Length == 0 ? NobodyNamedReason : $"{row.Name}: nobody is named for that source.");
            var pair = GraphicsTileNames.Templates(row, state.TemplateSummary, Playlist);
            (templateId, version) = plate.HasTitle ? (pair.Full, pair.FullVersion) : (pair.Compact, pair.CompactVersion);
            (compactId, compactVersion) = (pair.Compact, pair.CompactVersion);
            // W3: an aired plate also keeps its compact copy (`tile`). The core rebuilds Program's compact from the draft on Update, so moving
            // the draft to a re-pinned compact design would put the new design on air without its entrance. It waits for Hide and Show
            // (RowDesignChangedOnAir reports it). A plate that is only cued is not aired (review ruling, task 3.5): edits reach Preview at
            // once, so it is replaced on the pinned pair like a hidden plate and the caller cues it again (SyncPlate, RefreshRowCueAsync,
            // Cue). A Shot Layout's guarded cue (a cue owner) is left as its layout cued it.
            var aired = existingPlate is not null && (IsPresented(existingPlate) || IsArmed(existingPlate) || existingPlate.ShowPending ||
                existingPlate.CueRevision > 0 && existingPlate.CueOwner.Length > 0);
            if (aired && existingPlate!.Tile is { } airedTile) (compactId, compactVersion) = (airedTile.CompactTemplateId, airedTile.CompactTemplateVersion);
            if (existingPlate is not null && (existingPlate.TemplateId != templateId || existingPlate.TemplateVersion != version)) {
                if (aired) (templateId, version) = (existingPlate.TemplateId, existingPlate.TemplateVersion);
                else {
                    // Not aired: a title added or removed means the other template. Replace the plate (nothing on screen changes).
                    var removed = await Send("graphics.instance.remove", new() { ["instanceId"] = existingPlate.InstanceId, ["expectedRevision"] = existingPlate.Revision }, cancellation);
                    if (!removed.Accepted) return removed;
                    state = Current(epoch);
                }
            }
        }
        if (templateId.Length == 0) return Refuse($"{row.Name} has no graphic yet. Choose an image or template for it first.");
        var pin = _library.Document.Templates.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == version);
        var installed = Playable(templateId, version, state);
        if (installed is null && state.HasTemplate(templateId, version)) return Refuse($"{row.Name}: {GraphicsShowFileWords.CatalogLoading}");
        if (installed is null && pin is not null) {
            // A full library evicts unused design versions first (the same evictor as the design lifecycle).
            var (landed, refusal) = await GraphicsTemplateInstall.RunAsync(Send, () => Current(epoch), _delay, _utcNow,
                pin.Definition.GetRawText(), pin.PackageRoot, templateId, version, cancellation,
                evictWhenFull: c => GraphicsDesignEviction.EvictUnusedAsync(_library, Current(epoch), Send, _delay, c));
            if (refusal is not null) return refusal;
            installed = landed;
        }
        if (installed is null) return Refuse($"{row.Name}: template {templateId} v{version} is not installed in this core. Open it in Design to import it.");
        if (pin is not null && !installed.BodyFromPin && pin.ManifestHash != installed.ManifestHash) return Refuse($"{row.Name}: the installed template differs from its saved pin. Program is unchanged.");
        state = Current(epoch);
        var declarative = installed.Runtime == "declarative";
        // The row's own resolved fields are the operator-edit baseline of this revision (Update.cs RecordAired);
        // a Shot Layout's overrides are what is sent, never the baseline.
        var rowFields = RowFields(Row(entry.RowId) ?? row, entry, installed);
        var values = resolved is null ? rowFields : LayoutFields(resolved.Row, installed);
        var identity = entry.SourceId.Length == 0 ? null : state.Sources.FirstOrDefault(s => s.VideoOn && s.Identity?.SourceId == entry.SourceId)?.Identity;
        if (resolved is not null && resolved.Identity != identity)
            return Refuse($"{row.Name}: the selected source changed during preparation.");
        var fields = JsonSerializer.SerializeToElement(values, Json);
        var id = InstanceIdFor(entry);
        // A design or a built-in style pack template (slice 11) plays its own authored motion unless the row picked one;
        // the Builder's private preview plays the same (GraphicsBuilder.EffectiveMotion).
        var motion = GraphicsBuilder.EffectiveMotion(installed, row.Motion, row.MotionSpeed, Motion);
        // #1420 Task 10: the pack whose motion style the row plays (its own pack, a design's look or the show's), like `palette`. Sent under
        // `whole` too (the core ignores it there); the private preview and the row thumbnail name the same one.
        var motionStyle = GraphicsMotionStyleChoice.For(installed, Playlist, state.TemplateSummary);
        // A plate's placement is always the plate placement the Tile names editor shows (review fix round 1): a row saved by an earlier test build
        // with a frame placement (x 96 from the safe-area snap) would otherwise put every plate 96 px inside its tile.
        var placement = tileNames ? GraphicsTileNamesLook.Normalize(row.Placement ?? installed.DefaultPlacement) : row.Placement ?? installed.DefaultPlacement;
        var draft = new NativeGraphicsDraft(templateId, version, fields, row.Style, motion, placement, Image: row.Image) { BrandOverrides = row.BrandOverrides };
        // Row override -> show palette (graphics styles slice 1). Compatibility looks keep their appearance. A Tile names plate carries
        // GraphicsTileNames.PlatePalette: its customised style's colours when that is its look, every plate colour at least 25 % opaque.
        var palette = !declarative ? null : tileNames ? GraphicsTileNames.PlatePalette(_library.EffectivePalette, row, state.TemplateSummary, Playlist)
            : draft.PaletteWire(_library.EffectivePalette);
        // P2: the slot this row claims on Show (its choice or the family default); never sent when slots are off.
        var (slot, stack) = SlotFields(row, installed);
        var tileWire = tileNames ? new Dictionary<string, object?> { ["compactTemplateId"] = compactId, ["compactTemplateVersion"] = compactVersion } : null;
        var existing = state.Instances.FirstOrDefault(i => i.InstanceId == id);
        // A native instance's template ID is immutable. Validate the new pin above before retiring
        // a hidden instance. An ordinary cue is rebuilt by its caller; a layout owns its guarded cue.
        if (!tileNames && existing is not null && existing.TemplateId != templateId) {
            if (IsPresented(existing) || existing.ShowPending || existing.Visibility == "exiting" || existing.CueOwner.Length > 0)
                return Refuse($"{row.Name}: hide the current graphic or remove its layout cue before showing the new design.");
            var removed = await Send("graphics.instance.remove", new() { ["instanceId"] = id, ["expectedRevision"] = existing.Revision }, cancellation);
            if (!removed.Accepted) return removed;
            existing = null;
        }
        if (existing is null) {
            if (tileNames && identity is null) return Refuse($"{(entry.Label.Length > 0 ? entry.Label : entry.SourceId)}: its video is off, so it has no tile to name yet.");
            var body = new Dictionary<string, object?> {
                ["instanceId"] = id, ["templateId"] = templateId, ["templateVersion"] = version, ["scope"] = "global", ["sceneId"] = "",
                ["fields"] = fields, ["style"] = draft.StyleWire(), ["animations"] = motion, ["placement"] = placement, ["image"] = row.Image };
            if (palette is not null) body["palette"] = palette;
            if (motionStyle is not null) body["motionStyle"] = motionStyle;
            if (identity is not null) body["binding"] = identity;
            if (_slotsEnabled || tileNames) { body["slot"] = slot; body["stack"] = stack; }
            if (tileNames) { body["slotGroup"] = row.Id; body["tile"] = tileWire; }
            if (row.SceneTies is not null) AddTieFields(body, row); // P3: only a tied row carries tie keys (vectors stay valid)
            var created = await Send("graphics.instance.create", body, cancellation);
            if (!created.Accepted && releaseIdle && IsCapacity(created) && await ReleaseIdleAsync(id, epoch, cancellation)) {
                body.Remove("requestId");
                created = await Send("graphics.instance.create", body, cancellation);
            }
            if (!created.Accepted) return releaseIdle && IsCapacity(created) ? created with { Reason = GraphicsOperateWords.CapacityFull } : created;
            if (created.CurrentRevision < 1 || created.InstanceId != id) return Refuse("The native create result has no matching revision identity.");
            RecordAired(epoch, id, created.CurrentRevision, rowFields);
            if (configureClock) await ConfigureClock(row, Current(epoch).Instances.FirstOrDefault(i => i.InstanceId == id) ?? new() { InstanceId = id, Revision = created.CurrentRevision }, cancellation);
            return created with { Reason = "Ready." };
        }
        if (configureClock) await ConfigureClock(row, existing, cancellation);
        // A running clock can advance between observation and update. Only its controller writes time.
        if (installed.Family is "clock" or "countdown" && values.ContainsKey("time")) {
            values = values.Where(pair => pair.Key != "time").ToDictionary(StringComparer.Ordinal);
            fields = JsonSerializer.SerializeToElement(values, Json);
        }
        // P3: tie metadata travels alone too (graphics-scene-tie-must-be-separate), before P2's slot update and the cue refresh.
        // It never touches Program: ties apply from the next cut.
        if (!GraphicsSceneTieRules.SameWire(row, existing, RailOrder(row.Id))) {
            var tied = await SyncTies(row, existing, epoch, cancellation);
            if (!tied.Accepted) return tied;
            existing = Current(epoch).Instances.FirstOrDefault(i => i.InstanceId == id) ?? existing;
        }
        // P2: slot metadata must travel alone (graphics-slot-metadata-must-be-separate), before the cue refresh. It never
        // bumps the revision and never touches Program: an on-air instance occupies its new slot from its next Show.
        if ((_slotsEnabled || tileNames) && (existing.Slot != slot || existing.Stack != stack || (tileNames && existing.SlotGroup != row.Id))) {
            var move = new Dictionary<string, object?> { ["instanceId"] = id, ["expectedRevision"] = existing.Revision, ["target"] = "cue", ["slot"] = slot, ["stack"] = stack };
            if (tileNames) move["slotGroup"] = row.Id;
            var moved = await Send("graphics.instance.update", move, cancellation);
            if (!moved.Accepted) return moved;
            existing = Current(epoch).Instances.FirstOrDefault(i => i.InstanceId == id) ?? existing;
        }
        // Only the cue copy is refreshed. Program changes only on the next Show or on an explicit
        // Update on air (UpdateRowOnAirAsync, target=program, no replayed entrance), never here.
        // A styled revision reports its in/out as none (T9-c1): compare through SameMotion, which also catches a style change.
        var designChanged = existing.TemplateVersion != version || !GraphicsMotionStyleChoice.SameMotion(existing.Animations, existing.MotionStyle, motion, motionStyle);
        var paletteChanged = declarative && !GraphicsPalette.SameResolved(GraphicsPalette.FromWire(existing.Palette), palette);
        var tileChanged = tileNames && (existing.Tile is null || existing.Tile.CompactTemplateId != compactId || existing.Tile.CompactTemplateVersion != compactVersion);
        // A plate's place and size in the tile (Tile names look editor): the draft follows the row. On air it waits for a Show (RowDesignChangedOnAir).
        var placementChanged = !GraphicsBuilder.PlacementEquals(existing.Placement, placement);
        if (!designChanged && !paletteChanged && !tileChanged && !placementChanged && SameFields(existing.Fields, values) && (identity is null || existing.Binding == identity)) {
            RecordAired(epoch, id, existing.Revision, rowFields);
            return new() { Accepted = true, InstanceId = id, CurrentRevision = existing.Revision, Reason = "Ready." };
        }
        var update = new Dictionary<string, object?> { ["instanceId"] = id, ["expectedRevision"] = existing.Revision, ["target"] = "cue", ["fields"] = fields };
        if (designChanged) {
            update["templateVersion"] = version;
            update["animations"] = motion;
            update["motionStyle"] = motionStyle;   // null = none (absent would keep the current one)
        }
        if (paletteChanged) update["palette"] = palette;
        if (tileChanged) update["tile"] = tileWire;
        if (placementChanged) update["placement"] = placement;
        if (identity is not null) update["binding"] = identity;
        var updated = await Send("graphics.instance.update", update, cancellation);
        if (!updated.Accepted) return updated;
        var revision = updated.CurrentRevision > 0 ? updated.CurrentRevision : Current(epoch).Instances.FirstOrDefault(i => i.InstanceId == id)?.Revision ?? 0;
        if (revision < 1) return Refuse("The native update result has no revision.");
        RecordAired(epoch, id, revision, rowFields);
        return updated with { InstanceId = id, CurrentRevision = revision, Reason = "Ready." };
    }

    /// <summary>Apply the row's clock settings to its instance when they differ from what the
    /// core already has. Non-fatal: a template without a clock answers instance-has-no-clock and
    /// the graphic still plays.</summary>
    private async Task ConfigureClock(GraphicsPlaylistRow row, NativeGraphicsInstance instance, CancellationToken cancellation)
    {
        if (row.Clock is not { IsValid: true } clock) return;
        if (instance.ClockRequestedConfiguration is { } requested && SameClock(requested, clock)) return;
        // The gateway needs the instance revision on every instance command and a clock revision >= 1 (the core starts at 1).
        await Send("graphics.clock.control", new() { ["instanceId"] = instance.InstanceId, ["expectedRevision"] = Math.Max(1, instance.Revision), ["action"] = "configure",
            ["configuration"] = clock, ["expectedClockRevision"] = Math.Max(1, instance.ClockConfigurationRevision) }, cancellation);
    }
    private static bool SameClock(NativeGraphicsClockConfiguration a, NativeGraphicsClockConfiguration b) =>
        a.Mode == b.Mode && a.Zone == b.Zone && a.Format == b.Format && a.Finish == b.Finish && a.OffsetMinutes == b.OffsetMinutes && a.DurationSeconds == b.DurationSeconds;

    /// <summary>Countdown transport for a playlist row's instance: start | pause | resume | reset.
    /// Prepares a hidden countdown when first started.</summary>
    public Task<NativeGraphicsOperationResult> ClockAsync(GraphicsPlaylistEntry entry, string action, CancellationToken cancellation = default) => Run(async () => {
        if (action is not ("start" or "pause" or "resume" or "reset")) return Refuse("Clock action must be start, pause, resume or reset.");
        var id = InstanceIdFor(entry);
        var instance = _observe()?.Instances.FirstOrDefault(i => i.InstanceId == id);
        if (instance is null && Row(entry.RowId)?.Clock?.Mode == "countdown") {
            var ready = await Ensure(entry, cancellation, releaseIdle: true);
            if (!ready.Accepted) return ready;
            instance = _observe()?.Instances.FirstOrDefault(i => i.InstanceId == id);
        }
        if (instance is null) return Refuse("That row is not on Preview or Program yet. Cue or Show it first.");
        var result = await Send("graphics.clock.control", new() { ["instanceId"] = id, ["expectedRevision"] = Math.Max(1, instance.Revision), ["action"] = action }, cancellation);
        return result.Accepted ? result with { InstanceId = id, Reason = "Clock " + action + "." } : result;
    }, InstanceIdFor(entry));

    private async Task<NativeGraphicsOperationResult> Cue(GraphicsPlaylistEntry entry, CancellationToken cancellation,
        GraphicsLayoutResolver.ResolvedRow? resolved = null, string? owner = null, DateTime? deadline = null,
        List<GraphicsLayoutCue>? attempted = null)
    {
        var ensured = await Ensure(entry, cancellation, resolved, releaseIdle: true);
        if (!ensured.Accepted) return ensured;
        var id = ensured.InstanceId; var revision = ensured.CurrentRevision; var epoch = _epoch;
        var body = new Dictionary<string, object?> { ["instanceId"] = id, ["expectedRevision"] = revision, ["rideTake"] = owner is null };
        if (owner is not null)
        {
            body["cueOwner"] = owner;
            attempted!.Add(new(id, revision));
        }
        var cued = await Send("graphics.instance.cue", body, cancellation);
        if (!cued.Accepted) return cued;
        var until = deadline ?? _utcNow().AddSeconds(5);
        while (true) {
            var current = Current(epoch).Instances.FirstOrDefault(i => i.InstanceId == id);
            if (current is null || (owner is null && current.Revision != revision) || (owner is not null && current.CueOwner != owner))
                return Refuse("The graphic changed while cueing. Retry explicitly.");
            // A preparation that failed is final: say why at once (W6 I5: a crawl too long for the canvas), never "still preparing".
            if (current.CuePreparation == "failed") return Refuse(PreparationFailure(current.CueWarning));
            if (current.CueRevision == revision && !current.CuePending) break;
            if (_utcNow() >= until) return Refuse(current.MotionStyleWarning == GraphicsMotionStyleChoice.SlowWarning
                ? GraphicsCoreReasons.Describe(GraphicsMotionStyleChoice.SlowWarning) : "The graphic is still preparing. Retry when ready.");
            await AwaitCueStateAsync(cancellation);
        }
        return new() { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "Cued to Preview; it rides the next Take." };
    }

    /// <summary>#1716: the wait between two readiness checks of a cue being prepared. With <see cref="RefreshState"/> it reads the core's
    /// state now, at least <see cref="CueRefreshGap"/> apart; a sync already in flight publishes its own snapshot, so it only waits the gap.
    /// Any other failed read falls back to the fixed 50 ms re-check. The caller's deadline bounds the wait either way.</summary>
    private async Task AwaitCueStateAsync(CancellationToken cancellation)
    {
        if (RefreshState is not { } refresh) { await _delay(TimeSpan.FromMilliseconds(50), cancellation); return; }
        var gap = _delay(CueRefreshGap, cancellation);
        try { await refresh(cancellation); }
        catch (MediaCoreSyncInFlightException) { }
        catch (Exception ex) when (ex is not OperationCanceledException and not OutOfMemoryException) { await _delay(TimeSpan.FromMilliseconds(50), cancellation); }
        await gap;
    }

    /// <summary>The words for a failed preparation: a known core reason code in plain words (W6 I5: a crawl too long for the canvas), else
    /// "Graphic preparation failed." (the shell-vector wording the Mac shell shares).</summary>
    internal static string PreparationFailure(string? warning)
    {
        var code = (warning ?? "").Trim();
        var known = code.StartsWith(GraphicsCoreReasons.CrawlBeyondBudgetCode + ":", StringComparison.Ordinal) || GraphicsCoreReasons.IsCode(code);
        return known && GraphicsCoreReasons.Describe(code) is var words && words != GraphicsCoreReasons.Fallback ? words : "Graphic preparation failed.";
    }

    private async Task<NativeGraphicsOperationResult> Hide(string instanceId, CancellationToken cancellation)
    {
        CancelAutoOut(instanceId);
        lock (_showsInFlight) _showsAwaitingProgram.Remove(instanceId); // a Hide ends the "showing" window
        if (RowOf(instanceId) is { IsNonInstance: true } plain) return HideNonInstance(plain);
        var state = Available(); _epoch = state.CoreEpoch;
        if (state.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is not { } instance) return Refuse("That graphic no longer exists.");
        // A waiting graphic (P2) holds its slot without a Program revision: Hide cancels the wait.
        if (!(instance.ProgramRevision > 0 || instance.ShowPending || instance.Visibility == "waiting-for-slot")) return Refuse("That graphic is not on Program.");
        var hidden = await Send("graphics.instance.trigger", new() { ["instanceId"] = instanceId, ["expectedRevision"] = instance.Revision, ["action"] = "hide" }, cancellation);
        if (hidden.Accepted) ReleaseAfterExit(instanceId);
        return hidden;
    }

    private async Task<NativeGraphicsOperationResult> Uncue(string instanceId, CancellationToken cancellation)
    {
        var state = Available(); _epoch = state.CoreEpoch;
        if (state.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is not { } instance) return Refuse("That graphic no longer exists.");
        if (!IsOnPreview(instance)) return Refuse("That graphic is not on Preview.");
        return await Send("graphics.instance.trigger", new() { ["instanceId"] = instanceId, ["expectedRevision"] = instance.Revision, ["action"] = "uncue" }, cancellation);
    }

    // ---- auto-out ---------------------------------------------------------------------
    private void ArmAutoOut(GraphicsPlaylistRow row, string instanceId, string epoch)
    {
        CancelAutoOut(instanceId);
        if (row.PlayOutAfterMs <= 0) return;
        var source = new CancellationTokenSource();
        lock (_autoOut) _autoOut[instanceId] = source;
        _clock.Armed(instanceId, _utcNow() + TimeSpan.FromMilliseconds(row.PlayOutAfterMs));
        _ = AutoOutAsync(instanceId, row.PlayOutAfterMs, epoch, source);
    }
    private async Task AutoOutAsync(string instanceId, int afterMs, string epoch, CancellationTokenSource source)
    {
        try { await _delay(TimeSpan.FromMilliseconds(afterMs), source.Token); }
        catch (OperationCanceledException) { return; }
        lock (_autoOut) { if (!_autoOut.TryGetValue(instanceId, out var current) || !ReferenceEquals(current, source)) return; _autoOut.Remove(instanceId); }
        _clock.Disarmed(instanceId); // the timer fired: no countdown remains, even if the hide is refused
        source.Dispose();
        if (_observe() is not { } state || state.CoreEpoch != epoch) return;
        if (state.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is not { } instance || !(instance.ProgramRevision > 0 || instance.ShowPending || instance.Visibility == "waiting-for-slot")) { Observe(state); return; }
        await Run(() => Hide(instanceId, CancellationToken.None), instanceId);
    }
    private void CancelAutoOut(string instanceId)
    {
        CancellationTokenSource? source;
        lock (_autoOut) { if (_autoOut.Remove(instanceId, out source) is false) return; }
        _clock.Disarmed(instanceId);
        source!.Cancel(); source.Dispose();
    }
    /// <summary>The chip menu's Stop auto-hide: cancels the instance's auto-out timer and refreshes the strip so the
    /// countdown line goes away. The graphic stays on Program until the operator hides it. False when none was armed.</summary>
    public bool StopAutoHide(string instanceId)
    {
        bool armed; lock (_autoOut) armed = _autoOut.ContainsKey(instanceId);
        if (!armed) return false;
        CancelAutoOut(instanceId);
        if (_observedGraphics is { } state) Observe(state);
        return true;
    }
    private void CancelAllAutoOut()
    {
        CancellationTokenSource[] sources;
        lock (_autoOut) { sources = [.. _autoOut.Values]; _autoOut.Clear(); }
        foreach (var source in sources) { source.Cancel(); source.Dispose(); }
    }

    // ---- plumbing ---------------------------------------------------------------------
    private string[]? OnProgramIds() => _observe()?.Instances.Where(i => IsOnProgram(i) || IsHeld(i) || IsArmed(i) || i.ShowPending).Select(i => i.InstanceId).ToArray();
    private void Mark(string[]? ids, int delta)
    {
        if (ids is null) return;
        lock (_pendingIds) foreach (var id in ids) {
            var n = (_pendingIds.TryGetValue(id, out var c) ? c : 0) + delta;
            if (n <= 0) _pendingIds.Remove(id); else _pendingIds[id] = n;
        }
    }
    private void RecordOutcome(string[]? ids, NativeGraphicsOperationResult result)
    {
        if (ids is null) return;
        var keys = ids.Select(id => RowOf(id)?.Id ?? id).Distinct(StringComparer.Ordinal).ToArray();
        foreach (var key in keys) {
            bool changed;
            lock (_refusals) changed = result.Accepted ? _refusals.Remove(key) : SetRefusal(key, result.Reason);
            if (changed) RefusalChanged?.Invoke(key);
        }
    }
    private bool SetRefusal(string key, string reason) { _refusals[key] = (reason, _utcNow()); return true; }
    private async Task<NativeGraphicsOperationResult> Run(Func<Task<NativeGraphicsOperationResult>> action, params string[]? ids)
    {
        Mark(ids, +1); MarkUsed(ids); Interlocked.Increment(ref _pending); Changed?.Invoke(this, EventArgs.Empty);
        await _gate.WaitAsync();
        NativeGraphicsOperationResult result;
        try { result = await action(); }
        catch (InvalidOperationException ex) { result = Refuse(ex.Message); }
        catch (OperationCanceledException) { result = Refuse("Graphics playout cancelled. Retry explicitly when ready."); }
        finally { _gate.Release(); Interlocked.Decrement(ref _pending); Mark(ids, -1); }
        // I3: the core's capacity code never reaches the row, the status line or an API reply.
        if (!result.Accepted && GraphicsOperateWords.IsCapacityCode(result.Reason)) result = result with { Reason = GraphicsOperateWords.ForOperator(result.Reason) };
        RecordOutcome(ids, result);
        Status = result.Reason; Observe(_observe()); Changed?.Invoke(this, EventArgs.Empty);
        return result;
    }
    /// <summary>The template a press plays: the core's full row, or, while that row is still being fetched (F.0 fix I1: cold start,
    /// respawn, an install), a body the shell supplies itself without waiting: its own pin, or a compatibility preset's known shape.
    /// Either way the pack, builtIn and tileName keys come from the always-current summary (programme final review I1), so a pack
    /// template plays its own motion, Update on air knows its fields and the slot default reads its family. Null when the core does
    /// not list it, or lists it with no body the shell holds (callers then say graphics are still loading).</summary>
    private NativeGraphicsTemplate? Playable(string templateId, int version, NativeGraphicsState state)
    {
        if (templateId.Length == 0) return null;
        if (state.Templates.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == version) is { } full) return full;
        if (state.SummaryOf(templateId, version) is not { } summary) return null;
        if (_library.Document.Templates.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == version) is { } pin)
            return NativeGraphicsTemplateCatalogConverter.FromDocument(pin.Definition, pin.ManifestHash, pin.PackageRoot, Json, summary);
        return GraphicsBuiltInTemplates.Compatibility.Contains(templateId) && version == 1
            ? new NativeGraphicsTemplate { TemplateId = templateId, TemplateVersion = 1, Name = templateId, Family = summary.Family.Length > 0 ? summary.Family : "lower-third",
                Runtime = "compatibility", Pack = summary.Pack, BuiltIn = summary.BuiltIn, TileName = summary.TileName }
            : null;
    }
    private NativeGraphicsState Available() => _observe() is { } state && state.CoreEpoch.Length > 0 ? state : throw new InvalidOperationException("Native Graphics is unavailable.");
    private NativeGraphicsState Current(string epoch) => _observe() is { } state && state.CoreEpoch == epoch
        ? state : throw new InvalidOperationException("Native core changed. Graphics playout cancelled; no automatic replay.");
    private async Task<NativeGraphicsOperationResult> Send(string action, Dictionary<string, object?> body, CancellationToken cancellation)
    {
        var epoch = _epoch.Length > 0 ? _epoch : Available().CoreEpoch; Current(epoch);
        body["schemaVersion"] = 1; body["clientId"] = ClientId; body.TryAdd("requestId", "playout-" + Guid.NewGuid().ToString("N")); body["coreEpoch"] = epoch;
        var result = await _invoke(action, JsonSerializer.Serialize(body, Json), cancellation);
        // Every accepted operator Program update (row Update, palette Update on air, data publish) stays pending until
        // Program adopts it, so a row save never sends the cue-target update that would cancel it (Update.cs).
        if (result.Accepted && action == "graphics.instance.update" && body.GetValueOrDefault("target") as string == "program" && body["instanceId"] is string instanceId)
            MarkProgramUpdate(instanceId, result.CurrentRevision > 0 ? result.CurrentRevision : Convert.ToInt64(body["expectedRevision"]));
        return result;
    }
    private static bool SameFields(NativeGraphicsFields existing, IReadOnlyDictionary<string, JsonElement> values)
    {
        var current = FieldMap(existing);
        return values.All(pair => current.TryGetValue(pair.Key, out var value) && JsonElement.DeepEquals(value, pair.Value));
    }
    /// <summary>Native fields as wire key -> value (name, title and every template field).</summary>
    private static Dictionary<string, JsonElement> FieldMap(NativeGraphicsFields fields) =>
        JsonSerializer.SerializeToElement(fields, Json).EnumerateObject().ToDictionary(p => p.Name, p => p.Value.Clone(), StringComparer.Ordinal);
    private static NativeGraphicsOperationResult Refuse(string reason) => new() { Reason = reason };
}

/// <summary>The one install-then-poll path for a template manifest: playout's pin reinstall and
/// the design lifecycle both use it. Sends graphics.template.install, then lists until the exact
/// id+version appears, the native install record for this request fails, or 5 s pass. On a
/// <see cref="LibraryFull"/> refusal it runs <c>evictWhenFull</c> once and, when that removed at least
/// one version, retries the install once. A transient "busy" refusal (<see cref="IsBusy"/>) is retried, at most
/// <see cref="BusyTries"/> tries over <see cref="BusyRetryWaits"/> (1 s in all), before the plain sentence is returned
/// (final review I7).</summary>
internal static class GraphicsTemplateInstall
{
    private static readonly JsonSerializerOptions InstallJson = new(JsonSerializerDefaults.Web);
    public const string LibraryFull = GraphicsInstallReasons.LibraryFull;
    internal const int BusyTries = 3;
    /// <summary>The waits between busy tries: 300 ms, then 700 ms (1 s in all, inside the ruling's 2 s).</summary>
    internal static readonly TimeSpan[] BusyRetryWaits = [TimeSpan.FromMilliseconds(300), TimeSpan.FromMilliseconds(700)];

    /// <summary>The core's transient refusals: the library or importer is mid-change, or the command lane is full.</summary>
    internal static bool IsBusy(string? code) => code is "template-library-busy" or "template-import-busy" or "graphics-command-overloaded";

    public static async Task<(NativeGraphicsTemplate? Installed, NativeGraphicsOperationResult? Refusal)> RunAsync(
        Func<string, Dictionary<string, object?>, CancellationToken, Task<NativeGraphicsOperationResult>> send, Func<NativeGraphicsState> current,
        Func<TimeSpan, CancellationToken, Task> delay, Func<DateTime> utcNow, string manifest, string packageRoot, string templateId, int version, CancellationToken cancellation,
        Func<CancellationToken, Task<int>>? evictWhenFull = null)
    {
        var attempt = await AttemptBusyAsync(send, current, delay, utcNow, manifest, packageRoot, templateId, version, cancellation);
        if (attempt.Refusal?.Reason == LibraryFull && evictWhenFull is not null && await evictWhenFull(cancellation) > 0)
            attempt = await AttemptBusyAsync(send, current, delay, utcNow, manifest, packageRoot, templateId, version, cancellation);
        return attempt;
    }

    private static async Task<(NativeGraphicsTemplate? Installed, NativeGraphicsOperationResult? Refusal)> AttemptBusyAsync(
        Func<string, Dictionary<string, object?>, CancellationToken, Task<NativeGraphicsOperationResult>> send, Func<NativeGraphicsState> current,
        Func<TimeSpan, CancellationToken, Task> delay, Func<DateTime> utcNow, string manifest, string packageRoot, string templateId, int version, CancellationToken cancellation)
    {
        for (var tries = 1; ; tries++)
        {
            var (installed, refusal, code) = await AttemptAsync(send, current, delay, utcNow, manifest, packageRoot, templateId, version, cancellation);
            if (!IsBusy(code) || tries >= BusyTries) return (installed, refusal);
            await delay(BusyRetryWaits[tries - 1], cancellation);
        }
    }

    /// <returns>The installed template, or the refusal in words and the core's raw code.</returns>
    private static async Task<(NativeGraphicsTemplate? Installed, NativeGraphicsOperationResult? Refusal, string Code)> AttemptAsync(
        Func<string, Dictionary<string, object?>, CancellationToken, Task<NativeGraphicsOperationResult>> send, Func<NativeGraphicsState> current,
        Func<TimeSpan, CancellationToken, Task> delay, Func<DateTime> utcNow, string manifest, string packageRoot, string templateId, int version, CancellationToken cancellation)
    {
        var requestId = "install-" + Guid.NewGuid().ToString("N");
        var imported = await send("graphics.template.install", new() { ["manifest"] = manifest, ["packageRoot"] = packageRoot, ["requestId"] = requestId }, cancellation);
        if (!imported.Accepted) return (null, imported with { Reason = GraphicsInstallReasons.Describe(imported.Reason) }, imported.Reason);
        var limit = utcNow().AddSeconds(5);
        NativeGraphicsTemplate? installed;
        do {
            await delay(TimeSpan.FromMilliseconds(50), cancellation);
            var listed = await send("graphics.template.list", [], cancellation);
            // A refused list is not an install refusal: the install was accepted, so it is never re-sent (no busy retry).
            if (!listed.Accepted) return (null, listed with { Reason = GraphicsInstallReasons.Describe(listed.Reason) }, "");
            var state = current();
            installed = state.Templates.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == version);
            // F.0 fix I1: once the core lists it, the manifest just installed is its document; never wait for the catalog fetch.
            if (installed is null && state.HasTemplate(templateId, version))
                installed = NativeGraphicsTemplateCatalogConverter.FromDocument(JsonDocument.Parse(manifest).RootElement.Clone(), "", packageRoot, InstallJson, state.SummaryOf(templateId, version));
            if (installed is null && state.TemplateInstalls.FirstOrDefault(i => i.RequestId == requestId && i.State == "failed") is { } failed)
                return (null, new() { RequestId = requestId, Reason = GraphicsInstallReasons.Describe(failed.Reason) }, failed.Reason);
        } while (installed is null && utcNow() < limit);
        return (installed, null, "");
    }
}
