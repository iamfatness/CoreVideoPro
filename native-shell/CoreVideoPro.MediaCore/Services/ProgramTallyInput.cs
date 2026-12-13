using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>One bus of the core's program-tally-fact (#1426).</summary>
public sealed record TallyBus(long Revision, string? SceneId, IReadOnlyList<string> Sources);

/// <summary>The core's program-tally-fact: which sources each bus rendered, per core epoch.</summary>
public sealed record ProgramTallyFact(string CoreEpoch, TallyBus Program, TallyBus Preview);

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

    public ProgramTallyInput(TimeProvider? timeProvider = null) => _time = timeProvider ?? TimeProvider.System;

    public event Action? Changed;

    public (IReadOnlySet<string> Program, IReadOnlySet<string> Preview) Current
    {
        get { lock (_gate) return (_program.Sources, _preview.Sources); }
    }

    public bool OfferFact(ProgramTallyFact f)
    {
        ArgumentNullException.ThrowIfNull(f);
        return Offer(f.CoreEpoch, f.Program, f.Preview);
    }

    public bool OfferSnapshot(string coreEpoch, NativeMediaCoreStateSnapshot s)
    {
        ArgumentNullException.ThrowIfNull(s);
        TallyBus? program = s.ProgramFrame is { } p ? new(p.Revision, p.SceneId, Distinct(p.VideoSources)) : null;
        TallyBus? preview = s.PreviewFrame is { } v ? new(v.Revision, v.SceneId, Distinct(v.VideoSources)) : null;
        return Offer(coreEpoch, program, preview);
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

    private bool Offer(string coreEpoch, TallyBus? program, TallyBus? preview)
    {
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
