using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>One bus of the core's program-tally-fact (#1426).</summary>
public sealed record TallyBus(long Revision, string? SceneId, IReadOnlyList<string> Sources);

/// <summary>The core's program-tally-fact: which sources each bus rendered, per core epoch. <see cref="CoreStagedQpcMs"/> is when
/// the core staged the fact and <see cref="ProgramDeliveredQpcMs"/> (only when Program moved) when the Program buffer delivered the
/// frame that shows it, both on the QPC clock in ms; null from an older core.</summary>
public sealed record ProgramTallyFact(string CoreEpoch, TallyBus Program, TallyBus Preview, double? CoreStagedQpcMs = null,
    double? ProgramDeliveredQpcMs = null);

/// <summary>How the last accepted change arrived: <c>fact</c>, <c>snapshot</c> (the backstop) or <c>hold</c> (an empty-list hold ran
/// out), both buses' revisions, and <see cref="ReceivedTimestamp"/>, the <see cref="System.Diagnostics.Stopwatch"/> (QPC) timestamp taken
/// when the offer arrived. Used for the one-line-per-change latency log (#1426 Task 8).</summary>
public sealed record TallyInputChange(string Via, long ProgramRevision, long PreviewRevision, long ReceivedTimestamp,
    double? CoreStagedQpcMs = null, double? ProgramDeliveredQpcMs = null)
{
    public static TallyInputChange None { get; } = new("none", 0, 0, 0);

    /// <summary>A Stopwatch timestamp in milliseconds on the QPC clock (the same clock as Node's <c>process.hrtime</c> on Windows).</summary>
    public static double ToQpcMs(long timestamp) => timestamp * 1000.0 / System.Diagnostics.Stopwatch.Frequency;
}

/// <summary>
/// Revision-gated intake of the tally fact and the 250 ms snapshot backstop (#1426).
/// A fact can be dropped under a stdout stall, so <see cref="OfferSnapshot"/> repairs;
/// an older revision (per core epoch, per bus) never overrides a newer one.
///
/// Flash guard: one failed frame makes the core invalidate attribution and emit an EMPTY
/// list, then a refill a frame later. An empty list for the SAME scene as the current
/// non-empty list is held for up to <see cref="EmptyHold"/>; a non-empty list ends the
/// hold, a different scene applies at once. When the hold runs out a
/// <see cref="TimeProvider"/> timer applies the empty list and raises <see cref="Changed"/>
/// without waiting for further input. Thread-safe; <see cref="Changed"/> is raised outside locks.
/// </summary>
public sealed class ProgramTallyInput : IDisposable
{
    public static readonly TimeSpan EmptyHold = TimeSpan.FromMilliseconds(500);

    private static readonly IReadOnlySet<string> NoSources = new HashSet<string>(StringComparer.Ordinal);

    private sealed class Bus
    {
        public long Revision;
        public string? SceneId;
        public IReadOnlySet<string> Sources = NoSources;
        public ITimer? HoldTimer;
        public long HoldToken;
        public bool Holding;
    }

    private readonly object _gate = new();
    private readonly TimeProvider _time;
    private readonly Bus _program = new();
    private readonly Bus _preview = new();
    private string? _epoch;
    private long _tokens;
    private TallyInputChange _lastChange = TallyInputChange.None;

    public ProgramTallyInput(TimeProvider? timeProvider = null) => _time = timeProvider ?? TimeProvider.System;

    public event Action? Changed;

    public (IReadOnlySet<string> Program, IReadOnlySet<string> Preview) Current
    {
        get { lock (_gate) return (_program.Sources, _preview.Sources); }
    }

    /// <summary>How and when the last change to <see cref="Current"/> arrived.</summary>
    public TallyInputChange LastChange
    {
        get { lock (_gate) return _lastChange; }
    }

    public bool OfferFact(ProgramTallyFact f)
    {
        ArgumentNullException.ThrowIfNull(f);
        return Offer(f.CoreEpoch, f.Program, f.Preview, "fact", f.CoreStagedQpcMs, f.ProgramDeliveredQpcMs);
    }

    public bool OfferSnapshot(string coreEpoch, NativeMediaCoreStateSnapshot s)
    {
        ArgumentNullException.ThrowIfNull(s);
        TallyBus? program = s.ProgramFrame is { } p ? new(p.Revision, p.SceneId, Distinct(p.VideoSources)) : null;
        // The tally Preview bus when the core sends it (rendered Preview + a pending Take's incoming sources, the same
        // revision counter as the fact's preview); an older core has only previewFrame. Never mix the two counters.
        TallyBus? preview = s.TallyPreview is { } t
            ? new(t.Revision, t.SceneId, (t.Sources ?? []).Where(x => !string.IsNullOrEmpty(x)).Distinct(StringComparer.Ordinal).ToList())
            : s.PreviewFrame is { } v ? new(v.Revision, v.SceneId, Distinct(v.VideoSources)) : null;
        return Offer(coreEpoch, program, preview, "snapshot");
    }

    public void Reset()
    {
        bool changed;
        lock (_gate)
        {
            changed = _program.Sources.Count != 0 || _preview.Sources.Count != 0;
            _epoch = null;
            ResetBus(_program);
            ResetBus(_preview);
        }
        if (changed) RaiseChanged();
    }

    public void Dispose()
    {
        lock (_gate)
        {
            _program.HoldTimer?.Dispose();
            _preview.HoldTimer?.Dispose();
            _program.HoldTimer = _preview.HoldTimer = null;
        }
    }

    private bool Offer(string coreEpoch, TallyBus? program, TallyBus? preview, string via, double? coreStagedQpcMs = null,
        double? programDeliveredQpcMs = null)
    {
        var received = System.Diagnostics.Stopwatch.GetTimestamp();
        bool accepted, changed;
        lock (_gate)
        {
            bool newEpoch = !string.Equals(_epoch, coreEpoch, StringComparison.Ordinal);
            var beforeProgram = _program.Sources;
            var beforePreview = _preview.Sources;
            if (newEpoch)
            {
                _epoch = coreEpoch; // a new core run: its revisions restart
                ResetBus(_program);
                ResetBus(_preview);
            }
            var a = program is not null && Apply(_program, program);
            var b = preview is not null && Apply(_preview, preview);
            accepted = a || b;
            changed = !beforeProgram.SetEquals(_program.Sources) || !beforePreview.SetEquals(_preview.Sources);
            if (changed) _lastChange = new TallyInputChange(via, _program.Revision, _preview.Revision, received, coreStagedQpcMs, programDeliveredQpcMs);
        }
        if (changed) RaiseChanged();
        return accepted;
    }

    // Caller holds _gate.
    private bool Apply(Bus bus, TallyBus incoming)
    {
        if (incoming.Revision <= bus.Revision) return false;
        bus.Revision = incoming.Revision;
        var next = incoming.Sources.Count == 0
            ? NoSources
            : new HashSet<string>(incoming.Sources, StringComparer.Ordinal);

        if (next.Count == 0 && bus.Sources.Count != 0 && string.Equals(bus.SceneId, incoming.SceneId, StringComparison.Ordinal))
        {
            if (!bus.Holding)
            {
                bus.Holding = true;
                var token = ++_tokens;
                bus.HoldToken = token;
                bus.HoldTimer?.Dispose();
                bus.HoldTimer = _time.CreateTimer(_ => HoldExpired(bus, token), null, EmptyHold, Timeout.InfiniteTimeSpan);
            }
            return true; // keep the previous list; the original deadline stands
        }

        EndHold(bus);
        bus.SceneId = incoming.SceneId;
        bus.Sources = next;
        return true;
    }

    private void HoldExpired(Bus bus, long token)
    {
        bool changed;
        lock (_gate)
        {
            if (!bus.Holding || bus.HoldToken != token) return;
            EndHold(bus);
            changed = bus.Sources.Count != 0;
            bus.Sources = NoSources;
            if (changed) _lastChange = new TallyInputChange("hold", _program.Revision, _preview.Revision, System.Diagnostics.Stopwatch.GetTimestamp());
        }
        if (changed) RaiseChanged();
    }

    private static void EndHold(Bus bus)
    {
        bus.Holding = false;
        bus.HoldTimer?.Dispose();
        bus.HoldTimer = null;
    }

    private static void ResetBus(Bus bus)
    {
        EndHold(bus);
        bus.Revision = 0;
        bus.SceneId = null;
        bus.Sources = NoSources;
    }

    private static List<string> Distinct(IReadOnlyList<NativeMediaCoreRenderedVideoSource>? sources) =>
        sources is null
            ? []
            : sources.Select(x => x.SourceId).Where(x => !string.IsNullOrEmpty(x)).Distinct(StringComparer.Ordinal).ToList();

    private void RaiseChanged()
    {
        try { Changed?.Invoke(); } catch { }
    }
}
