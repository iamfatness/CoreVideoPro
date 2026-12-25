using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>How qa.in puts the Q&amp;A row's question on Program.</summary>
public enum QaShowStep { Show, UpdateOnAir }

/// <summary>A parsed <c>audio.strip.set</c>: a partial update (null = leave as is).</summary>
public sealed record AudioStripChange(string SourceId, double? FaderDb, bool? Mute, bool? Solo, double? Pan);

/// <summary>A parsed <c>audio.monitor.source.set</c>: listen to <paramref name="BusId"/> (null = Program), or pre-fader
/// listen to <paramref name="PflSourceId"/> (then the listened bus is kept for when PFL is cleared).</summary>
public sealed record MonitorSourceChoice(string? BusId, string? PflSourceId)
{
    public static MonitorSourceChoice Program { get; } = new(null, null);
}

/// <summary>Review item 1: a PFL whose strip has gone (the guest left, the clip was removed) must not stay selected
/// silently. The strip list churns during row rebuilds, so a PFL is stale only after its strip has been absent for
/// <see cref="GraceMs"/>. One guard per PFL (local, remote).</summary>
public sealed class PflPresenceGuard
{
    public const long GraceMs = 2000;
    private string? _watched;
    private long _absentSinceMs = -1;

    /// <summary>True once <paramref name="pflSourceId"/> has been missing from <paramref name="stripIds"/> for the grace
    /// period (the caller clears the PFL, which returns that monitor to its selected bus, and logs it).</summary>
    public bool IsStale(string? pflSourceId, IReadOnlyCollection<string> stripIds, long nowMs)
    {
        if (!string.Equals(_watched, pflSourceId, StringComparison.Ordinal)) { _watched = pflSourceId; _absentSinceMs = -1; }
        if (pflSourceId is null || stripIds.Contains(pflSourceId)) { _absentSinceMs = -1; return false; }
        if (_absentSinceMs < 0) _absentSinceMs = nowMs;
        return nowMs - _absentSinceMs >= GraceMs;
    }
}

/// <summary>Review item 5: <c>state.remoteMonitor.pflLive</c> follows the meter frames, but a Zoom stream gated between
/// talk bursts flaps every few hundred ms; a state push per flap would flood /ws. The reported value changes only after
/// the new value has held for <see cref="SettleMs"/>.</summary>
public sealed class PflLiveDebouncer
{
    public const long SettleMs = 250;
    private bool? _candidate;
    private long _candidateSinceMs;
    private string? _sourceId;

    public bool? Reported { get; private set; }

    /// <summary>The PFL source <see cref="Reported"/> describes (null = none).</summary>
    public string? SourceId => _sourceId;

    /// <summary>Forget everything (a new core, no meter frames): returns true when a value was being reported.</summary>
    public bool Reset()
    {
        var had = Reported is not null;
        Reported = null;
        _candidate = null;
        _sourceId = null;
        return had;
    }

    /// <summary>Feed the newest observation for PFL source <paramref name="sourceId"/>; returns true when
    /// <see cref="Reported"/> changed (push state). A different source starts over (verification item 3): source A's
    /// value is never reported for source B, which is unknown (null) until its own value settles.</summary>
    public bool Observe(string? sourceId, bool? live, long nowMs)
    {
        if (!string.Equals(sourceId, _sourceId, StringComparison.Ordinal))
        {
            var changed = Reset();
            _sourceId = sourceId;
            if (sourceId is null) return changed;
            _candidate = live;
            _candidateSinceMs = nowMs;
            return changed;
        }
        if (live == Reported) { _candidate = live; return false; }
        if (live != _candidate) { _candidate = live; _candidateSinceMs = nowMs; }
        // Losing the PFL selection (null) is reported at once: there is nothing to debounce.
        if (live is not null && nowMs - _candidateSinceMs < SettleMs) return false;
        Reported = live;
        return true;
    }
}

/// <summary>The remote monitor's pflLive, thread-safe (verification item 4): frames arrive on the core's stdout reader,
/// resets come from a new core (ProfileChanged) and the staleness timer, and state reads from the UI thread. One lock
/// guards the debouncer, so the reported value and its source always change together.</summary>
public sealed class RemotePflLiveTracker
{
    private readonly object _gate = new();
    private readonly PflLiveDebouncer _debouncer = new();

    /// <summary>A meter frame for PFL source <paramref name="pflSourceId"/> (null = no PFL); true when the reported value changed.</summary>
    public bool OnFrame(string? pflSourceId, bool? live, long nowMs)
    {
        lock (_gate) return _debouncer.Observe(pflSourceId, live, nowMs);
    }

    /// <summary>A new core or frames stopped: forget; true when a value was being reported.</summary>
    public bool Reset()
    {
        lock (_gate) return _debouncer.Reset();
    }

    /// <summary>The reported value and the source it describes, read together.</summary>
    public (string? SourceId, bool? Reported) Current
    {
        get { lock (_gate) return (_debouncer.SourceId, _debouncer.Reported); }
    }

    /// <summary><c>state.remoteMonitor.pflLive</c>: see <see cref="RemotePflLiveRule"/>.</summary>
    public bool? ForState(string? pflSourceId, bool meterFramesFresh)
    {
        lock (_gate) return RemotePflLiveRule.ForState(pflSourceId, _debouncer, meterFramesFresh);
    }
}

/// <summary><c>state.remoteMonitor.pflLive</c> (verification item 2): the settled report, but only for the PFL source it
/// was measured for, and only while meter frames flow (null when the core died, is restarting, is hung, or is hosted).
/// Callers hold the tracker's lock (<see cref="RemotePflLiveTracker.ForState"/>).</summary>
public static class RemotePflLiveRule
{
    public static bool? ForState(string? pflSourceId, PflLiveDebouncer debouncer, bool meterFramesFresh) =>
        pflSourceId is null || !meterFramesFresh || !string.Equals(debouncer.SourceId, pflSourceId, StringComparison.Ordinal)
            ? null
            : debouncer.Reported;
}

/// <summary>A parsed <c>scene.tiles.crop.set</c>: one Tiles member's left/right source crop, in percent.</summary>
public sealed record TilesCropRequest(string SceneId, string SourceId, double CropLeft, double CropRight);

/// <summary>A parsed <c>scene.route.framing.set</c>.</summary>
public sealed record RouteFramingRequest(string SceneId, int? RouteIndex, string? RouteId, double Scale, double OffsetX, double OffsetY, int? GlideMs, bool SourceScope);

/// <summary>Pure rules behind the remote protocol v0 actions (parsing, ranges, projections), kept off the view-model
/// so they are unit-tested without WinUI. The view-model applies the results on the UI thread.</summary>
public static class RemoteControlRules
{
    /// <summary><c>state.multiview</c>: the core's multiview canvas size and tile rects, clamped to the canvas and
    /// rounded to 4 decimals (a stable value, so an unchanged layout never looks like a change). Null until the core
    /// has drawn a multiview. Core tile slots are Show Input slot - 1; Program and Preview carry no slot.</summary>
    public static ControlMultiviewState? MultiviewGeometry(int width, int height, IReadOnlyList<MultiviewTile>? tiles, bool live = true)
    {
        if (!live || width <= 0 || height <= 0 || tiles is not { Count: > 0 }) return null;
        static double Unit(double v) => Math.Round(Math.Clamp(double.IsFinite(v) ? v : 0, 0, 1), 4);
        var mapped = tiles.Select(tile =>
        {
            var source = tile.Role == "source";
            return new ControlMultiviewTileState(
                tile.Role,
                source && tile.Slot >= 0 ? tile.Slot + 1 : null,
                source && !string.IsNullOrEmpty(tile.SourceId) ? tile.SourceId : null,
                tile.Label ?? string.Empty,
                Unit(tile.X), Unit(tile.Y), Unit(tile.W), Unit(tile.H),
                string.IsNullOrEmpty(tile.Tally) ? "none" : tile.Tally);
        }).ToArray();
        return new ControlMultiviewState(width, height, mapped);
    }

    /// <summary>Whether the multiview geometry the shell holds describes a multiview the core is drawing NOW. The core
    /// announces its multiview texture (and tiles) only on a structural change, so the shell keeps the last one after
    /// the core stops; it stands only while the core runs (not stopped or recovering), the GPU multiview is on, and the
    /// texture came from the CURRENT core (its restart count), never a dead core's.</summary>
    public static bool IsMultiviewLive(bool coreRunning, bool multiviewEnabled, int textureRestartCount, int coreRestartCount) =>
        coreRunning && multiviewEnabled && textureRestartCount >= 0 && textureRestartCount == coreRestartCount;

    /// <summary>Value equality of two multiview geometries (records with a list compare by reference otherwise).</summary>
    public static bool SameGeometry(ControlMultiviewState? a, ControlMultiviewState? b) =>
        ReferenceEquals(a, b) ||
        (a is not null && b is not null && a.Width == b.Width && a.Height == b.Height && a.Tiles.SequenceEqual(b.Tiles));

    public const double MinFaderDb = -24, MaxFaderDb = 24;
    public const double MinFramingScale = 1, MaxFramingScale = 4;
    public const int MaxGlideMs = 3000;
    public const string ProgramMonitor = "pgm";
    public const string PflPrefix = "pfl:";

    // ---- audio.strip.set ---------------------------------------------------------------------------

    /// <summary>Validates the whole request before anything changes. trimDb is refused (one gain stage today).</summary>
    public static AudioStripChange? ParseStrip(IReadOnlyList<object?> args, out string? error)
    {
        if (!ControlRequestObject.TryParse(args, out var r, out error)) return null;
        if (!r.TryString("sourceId", out var sourceId, out error)) return null;
        if (string.IsNullOrWhiteSpace(sourceId)) { error = "sourceId is required."; return null; }
        if (r.Has("trimDb")) { error = "trimDb is not available: the mixer has one gain stage (faderDb)."; return null; }
        // PR #1471 review: Solo is solo-in-place (it restricts the whole mix, Program included, and would drop the locked
        // screen-share audio, owner ruling 2026-12-16). A remote A1 listens with PFL instead; solo is local-only.
        if (r.Has("solo")) { error = "solo is not available remotely: it cuts Program. Use the monitor (PFL) to listen to one source."; return null; }
        if (!r.TryDouble("faderDb", out var fader, out error) || !r.TryBool("mute", out var mute, out error) ||
            !r.TryDouble("pan", out var pan, out error)) return null;
        if (fader is < MinFaderDb or > MaxFaderDb) { error = "faderDb must be -24 to +24."; return null; }
        if (pan is < -1 or > 1) { error = "pan must be -1 to 1."; return null; }
        if (fader is null && mute is null && pan is null) { error = "Nothing to change: give faderDb, mute or pan."; return null; }
        return new AudioStripChange(sourceId.Trim(), fader, mute, null, pan);
    }

    /// <summary>Screen-share audio is always in the mix (owner ruling 2026-12-16), so its strip is locked.</summary>
    public static bool IsLockedAudio(string sourceId) =>
        sourceId.StartsWith("share:", StringComparison.Ordinal) || sourceId.StartsWith("zoom-share", StringComparison.Ordinal);

    /// <summary>The strip a remote A1 sees. Fader is the mixer gain, trim is null (no second stage).</summary>
    public static ControlAudioStripState Strip(ParticipantAudioMix mix, string name, string? audioStatus = null) =>
        new(mix.ParticipantId, name, mix.ManualGainDb, mix.Muted, mix.Solo, mix.Pan, null, IsLockedAudio(mix.ParticipantId), audioStatus);

    /// <summary>#1469: a meter value only when the core measured it (never the -60 default, never LUFS).</summary>
    public static ControlStripMeter StripMeter(ParticipantAudioMix mix) =>
        new(mix.ParticipantId, Primed(mix.MeasuredPeakDbfs), Primed(mix.MeasuredRmsDbfs), null, null, null);

    private static double? Primed(double? value) => value is { } v ? PrimedDbfs(v) : null;

    /// <summary>Rate limit for the stalled-feed log line: the first failure of a stall, then at most every 10 s.</summary>
    public sealed class FeedFailureLogGate
    {
        public static readonly TimeSpan Interval = TimeSpan.FromSeconds(10);
        private readonly object _gate = new();
        private DateTimeOffset? _last;

        public bool ShouldLog(DateTimeOffset now)
        {
            lock (_gate)
            {
                if (_last is { } last && now - last < Interval) return false;
                _last = now;
                return true;
            }
        }

        public void Reset()
        {
            lock (_gate) _last = null;
        }
    }

    /// <summary>A strip from the core's fast meter frame (remote A1): POST-fader peak, RMS, LUFS-M/S and true peak (what
    /// the channel contributes, owner ruling 2026-12-19), plus the pre-fader input peak and RMS as input*. Each null when the
    /// core did not measure it; a strip absent from the frame had no audio in the window: all null.</summary>
    public static ControlStripMeter StripMeter(string sourceId, CoreAudioMeterReading? fast) =>
        fast is null ? new(sourceId, null, null, null, null, null)
            : new(sourceId, fast.PeakDbfs, fast.RmsDbfs, fast.LufsM, fast.LufsS, fast.TruePeakDbfs, fast.InputPeakDbfs, fast.InputRmsDbfs);

    /// <summary>A bus from the core's fast meter frame.</summary>
    public static ControlBusMeter BusMeter(CoreAudioMeterReading fast) =>
        new(fast.Id, fast.PeakDbfs, fast.RmsDbfs, fast.LufsM, fast.LufsS, fast.LufsI, fast.TruePeakDbfs);

    // ---- audio.monitor.source.set ------------------------------------------------------------------

    /// <summary>What the A1 monitor should carry: Program, a matrix bus (<paramref name="busIds"/>), or the pre-fader listen
    /// of one mixer strip (<paramref name="stripIds"/>). Null with an error when refused; nothing is applied then.</summary>
    public static MonitorSourceChoice? ParseMonitorSourceChoice(IReadOnlyList<object?> args, IReadOnlyCollection<string> busIds,
        IReadOnlyCollection<string> stripIds, out string? error)
    {
        if (!ControlRequestObject.TryParseOrScalar(args, "source", out var r, out error)) return null;
        if (!r.TryString("source", out var source, out error)) return null;
        source = source?.Trim() ?? "";
        if (source.Length == 0) { error = "source is required: pgm, pfl:<sourceId>, aux-1, aux-2 or a bus id."; return null; }
        if (source == ProgramMonitor) return MonitorSourceChoice.Program;
        if (source.StartsWith(PflPrefix, StringComparison.Ordinal))
        {
            // Pre-fader listen: the engine's monitor-only tap (never Solo, which would change the mix on air).
            var sourceId = source[PflPrefix.Length..].Trim();
            if (sourceId.Length == 0) { error = "pfl:<sourceId> needs a source id."; return null; }
            if (!stripIds.Contains(sourceId)) { error = $"No mixer strip for '{sourceId}'."; return null; }
            return new MonitorSourceChoice(null, sourceId);
        }
        if (!busIds.Contains(source)) { error = $"Unknown monitor source '{source}'."; return null; }
        return new MonitorSourceChoice(source, null);
    }

    /// <summary><c>state.audioMonitor.source</c>: <c>pfl:&lt;id&gt;</c> while a pre-fader listen is selected (it outranks the
    /// listened bus), else the listened bus, else <c>pgm</c>.</summary>
    public static string MonitorSource(string? listenBusId, string? pflSourceId = null) =>
        !string.IsNullOrEmpty(pflSourceId) ? PflPrefix + pflSourceId
        : string.IsNullOrEmpty(listenBusId) ? ProgramMonitor : listenBusId;

    /// <summary>Linear monitor volume (0..1) as dB; null for 0, which has no dB value.</summary>
    public static double? VolumeDb(double volume) =>
        double.IsFinite(volume) && volume > 0 ? Math.Round(20 * Math.Log10(Math.Min(volume, 1)), 1) : null;

    // ---- inputs ------------------------------------------------------------------------------------

    /// <summary>pgm when the core rendered the source on Program, pvw when on Preview, else none. The tally fact
    /// carries engine ids; a Show Input carries canonical ids (zoom:&lt;pid&gt;), so both forms match.</summary>
    public static string InputTally(string? sourceId, IReadOnlySet<string> program, IReadOnlySet<string> preview)
    {
        if (string.IsNullOrEmpty(sourceId)) return ControlTally.None;
        var bare = sourceId.StartsWith("zoom:", StringComparison.Ordinal) ? sourceId["zoom:".Length..] : sourceId;
        if (program.Contains(sourceId) || program.Contains(bare)) return ControlTally.Program;
        if (preview.Contains(sourceId) || preview.Contains(bare)) return ControlTally.Preview;
        return ControlTally.None;
    }

    /// <summary>The slot an input.preview / input.program request names (1-16).</summary>
    public static int? ParseSlot(IReadOnlyList<object?> args, out string? error)
    {
        if (!ControlRequestObject.TryParseOrScalar(args, "slot", out var r, out error)) return null;
        if (!r.TryInt("slot", out var slot, out error)) return null;
        if (slot is not (>= 1 and <= 16)) { error = "slot must be 1-16."; return null; }
        return slot;
    }

    // ---- scene.route.framing.set -------------------------------------------------------------------

    public static RouteFramingRequest? ParseFraming(IReadOnlyList<object?> args, out string? error)
    {
        if (!ControlRequestObject.TryParse(args, out var r, out error)) return null;
        if (!r.TryString("sceneId", out var sceneId, out error) || !r.TryInt("routeIndex", out var index, out error) ||
            !r.TryString("routeId", out var routeId, out error) || !r.TryDouble("scale", out var scale, out error) ||
            !r.TryDouble("offsetX", out var x, out error) || !r.TryDouble("offsetY", out var y, out error) ||
            !r.TryInt("glideMs", out var glide, out error) || !r.TryString("scope", out var scope, out error)) return null;
        if (string.IsNullOrWhiteSpace(sceneId)) { error = "sceneId is required."; return null; }
        if (index is null && string.IsNullOrWhiteSpace(routeId)) { error = "routeIndex (or routeId) is required."; return null; }
        if (index is < 0) { error = "routeIndex must be 0 or more."; return null; }
        if (scale is null || x is null || y is null) { error = "scale, offsetX and offsetY are required."; return null; }
        if (scale is < MinFramingScale or > MaxFramingScale) { error = "scale must be 1 to 4."; return null; }
        if (x is < -1 or > 1 || y is < -1 or > 1) { error = "offsetX and offsetY must be -1 to 1."; return null; }
        if (glide is < 0 or > MaxGlideMs) { error = "glideMs must be 0-3000."; return null; }
        if (scope is not (null or "scene" or "source")) { error = "scope must be scene or source."; return null; }
        return new RouteFramingRequest(sceneId!, index, routeId, scale.Value, x.Value, y.Value, glide, scope == "source");
    }

    public const double MaxTilesCropPercent = 45;

    /// <summary><c>scene.tiles.crop.set</c>: the whole request validated before anything changes (the Tiles editor's 0-45 % range).</summary>
    public static TilesCropRequest? ParseTilesCrop(IReadOnlyList<object?> args, out string? error)
    {
        if (!ControlRequestObject.TryParse(args, out var r, out error)) return null;
        if (!r.TryString("sceneId", out var sceneId, out error) || !r.TryString("sourceId", out var sourceId, out error) ||
            !r.TryDouble("cropLeft", out var left, out error) || !r.TryDouble("cropRight", out var right, out error)) return null;
        if (string.IsNullOrWhiteSpace(sceneId)) { error = "sceneId is required."; return null; }
        if (string.IsNullOrWhiteSpace(sourceId)) { error = "sourceId is required."; return null; }
        if (left is null || right is null) { error = "cropLeft and cropRight are required."; return null; }
        if (left is < 0 or > MaxTilesCropPercent || right is < 0 or > MaxTilesCropPercent) { error = "cropLeft and cropRight must each be 0 to 45."; return null; }
        return new TilesCropRequest(sceneId!, sourceId!, left.Value, right.Value);
    }

    /// <summary>The member's override with the new crop; its pin rectangle and order are kept (a crop never pins a tile).</summary>
    public static TilesMemberOverride WithCrop(TilesMemberOverride? current, double left, double right)
    {
        var value = current?.Clone() ?? new TilesMemberOverride();
        value.CropLeftPercent = left;
        value.CropRightPercent = right;
        return value;
    }

    /// <summary>The route a request names in <paramref name="routes"/> (by index, else by id), or null.</summary>
    public static SourceRoute? FindRoute(IReadOnlyList<SourceRoute> routes, RouteFramingRequest request) =>
        request.RouteIndex is { } index
            ? index < routes.Count ? routes[index] : null
            : routes.FirstOrDefault(route => string.Equals(route.Id, request.RouteId, StringComparison.Ordinal));

    /// <summary>Writes the framing the way the canvas editor does: normalized values, and the modified flag that keeps
    /// them through route normalization. Returns whether anything changed.</summary>
    public static bool ApplyFraming(SourceRoute route, double scale, double offsetX, double offsetY)
    {
        var s = SceneRoutingService.NormalizeSourceScale(scale);
        var x = SceneRoutingService.NormalizeSourceOffset(offsetX);
        var y = SceneRoutingService.NormalizeSourceOffset(offsetY);
        if (Math.Abs(route.SourceScale - s) < 0.0001 && Math.Abs(route.SourceOffsetX - x) < 0.0001 && Math.Abs(route.SourceOffsetY - y) < 0.0001)
            return false;
        route.SourceScale = s;
        route.SourceOffsetX = x;
        route.SourceOffsetY = y;
        route.SourceFramingModified = SceneRoutingService.HasModifiedSourceFraming(route.FitMode, s, x, y);
        return true;
    }

    /// <summary>A dBFS meter value only when primed: the core reports -120 (or lower) for a meter that has not measured.</summary>
    public static double? PrimedDbfs(double value) => double.IsFinite(value) && value > -119.0 ? value : null;

    /// <summary>scope "source": every route showing <paramref name="sourceKey"/> in the given scenes (those with stored
    /// routes), never in an internal (hidden multiview one-up) scene.</summary>
    public static IEnumerable<(string SceneId, SourceRoute Route)> SameSourceRoutes(IReadOnlyDictionary<string, IReadOnlyList<SourceRoute>> storedRoutesByScene, string sourceKey) =>
        storedRoutesByScene.Where(pair => !SceneCatalogPolicy.IsInternalScene(pair.Key))
            .SelectMany(pair => pair.Value.Where(route => RouteSourceKey(route) == sourceKey).Select(route => (pair.Key, route)));

    /// <summary>The source a route shows, for scope "source": its Show Input slot, else its fixed participant or
    /// capture device. Null for routes that follow someone (active speaker, spotlight, share) or show nothing.</summary>
    public static string? RouteSourceKey(SourceRoute route) =>
        route.ShowInputSlotNumber is { } slot ? "slot:" + slot
        : route.Mode == SourceRouteMode.Fixed && !string.IsNullOrEmpty(route.ParticipantId) ? "p:" + route.ParticipantId
        : route.Mode == SourceRouteMode.CaptureDevice && !string.IsNullOrEmpty(route.CaptureDeviceId) ? "c:" + route.CaptureDeviceId
        : null;

    /// <summary>The source id a route shows now: its Show Input's source, a fixed participant (zoom:&lt;pid&gt; unless it
    /// already names its kind), a capture device; null when it follows a speaker or share, or is empty.</summary>
    public static string? RouteSourceId(SourceRoute route, Func<int, string?> slotSource) =>
        route.ShowInputSlotNumber is { } slot ? slotSource(slot)
        : route.Mode == SourceRouteMode.Fixed && !string.IsNullOrEmpty(route.ParticipantId)
            ? route.ParticipantId.Contains(':') ? route.ParticipantId : "zoom:" + route.ParticipantId
        : route.Mode == SourceRouteMode.CaptureDevice && !string.IsNullOrEmpty(route.CaptureDeviceId) ? "capture:" + route.CaptureDeviceId
        : null;

    /// <summary><c>state.scenes[].placed[]</c> for <paramref name="sceneId"/>: the boxes the core drew for it on Preview, else
    /// on Program (the snapshot's previewPlacement / programPlacement), in draw order. A <c>route:</c> layer maps to its index in
    /// <paramref name="routes"/>; a <c>tile:</c> layer is a Tiles member. Null when neither bus shows the scene.</summary>
    public static IReadOnlyList<ControlPlacedBox>? Placed(string sceneId, NativeMediaCorePlacement? preview, NativeMediaCorePlacement? program,
        IReadOnlyList<SourceRoute> routes)
    {
        var placement = preview?.SceneId == sceneId ? preview : program?.SceneId == sceneId ? program : null;
        if (placement?.Boxes is not { } boxes || string.IsNullOrEmpty(sceneId)) return null;
        static double Unit(double v) => Math.Round(Math.Clamp(double.IsFinite(v) ? v : 0, 0, 1), 4);
        static double Percent(double v) => Math.Round(Math.Clamp(double.IsFinite(v) ? v : 0, 0, 100), 2);
        var placed = new List<ControlPlacedBox>();
        foreach (var box in boxes.OrderBy(b => b.Order))   // stable: plan order breaks ties, as the compositor draws
        {
            string kind;
            int? routeIndex = null;
            if (box.LayerId.StartsWith(RouteLayerPrefix, StringComparison.Ordinal))
            {
                var routeId = box.LayerId[RouteLayerPrefix.Length..];
                var index = IndexOfRoute(routes, routeId);
                if (index < 0) continue;   // a route the shell no longer stores: never a box that frames the wrong route
                kind = "route";
                routeIndex = index;
            }
            else if (box.LayerId.StartsWith(TileLayerPrefix, StringComparison.Ordinal)) kind = "tile";
            else continue;
            placed.Add(new ControlPlacedBox(kind, routeIndex, box.LayerId, box.SourceId,
                Unit(box.X), Unit(box.Y), Unit(box.W), Unit(box.H), Percent(box.CropLeftPercent), Percent(box.CropRightPercent)));
        }
        return placed;
    }

    public const string RouteLayerPrefix = "route:", TileLayerPrefix = "tile:";

    private static int IndexOfRoute(IReadOnlyList<SourceRoute> routes, string routeId)
    {
        for (var i = 0; i < routes.Count; i++) if (routes[i].Id == routeId) return i;
        return -1;
    }

    /// <summary>Whether two state.scenes lists carry the same placement (the slow-timer push gate).</summary>
    public static bool SamePlacement(IReadOnlyList<ControlSceneSummary>? a, IReadOnlyList<ControlSceneSummary>? b)
    {
        if (ReferenceEquals(a, b)) return true;
        if (a is null || b is null || a.Count != b.Count) return false;
        for (var i = 0; i < a.Count; i++)
        {
            if (a[i].Id != b[i].Id) return false;
            var pa = a[i].Placed; var pb = b[i].Placed;
            if (ReferenceEquals(pa, pb)) continue;
            if (pa is null || pb is null || !pa.SequenceEqual(pb)) return false;
        }
        return true;
    }

    /// <summary>One route for <c>state.scenes[].routes[]</c>.</summary>
    public static ControlSceneRouteState RouteState(int index, SourceRoute route, string? sourceId, int? glideMs) =>
        new(index, route.Id, sourceId, route.CanvasRect?.X, route.CanvasRect?.Y, route.CanvasRect?.Width, route.CanvasRect?.Height,
            route.SourceScale, route.SourceOffsetX, route.SourceOffsetY, glideMs);

    // ---- Q&A ---------------------------------------------------------------------------------------

    public const string MukanaQuestionId = "mukana-waiting";
    public const string RowQuestionId = "row";

    /// <summary><c>state.qa</c>. Local queue: every unanswered question (all approved: the operator typed them), the
    /// pointer and the next one Next reaches. Mukana: the question on the row (approved) and the one waiting for
    /// approval (not approved); no next until it is approved, because approval loads it onto the row.</summary>
    public static ControlQaState Qa(GraphicsPlaylistRow? row, bool usesFeed, GraphicsFeedQuestion? waiting)
    {
        if (row is null) return ControlQaState.Empty;
        if (!usesFeed)
        {
            var queue = row.Questions ?? GraphicsQuestionQueue.Empty;
            var items = queue.Items.Where(q => !q.Answered || q.Id == queue.CurrentId)
                .Select(q => new ControlQaItem(q.Id, q.Text, q.Asker ?? "", true)).ToArray();
            var current = queue.Current is { } q ? new ControlQaItem(q.Id, q.Text, q.Asker ?? "", true) : null;
            return new ControlQaState(items, queue.CurrentId, queue.Upcoming.FirstOrDefault()?.Id, current);
        }

        var list = new List<ControlQaItem>();
        var onRow = Field(row, GraphicsPlaylistEntry.NameVariable);
        if (onRow.Length > 0) list.Add(new ControlQaItem(RowQuestionId, onRow, Asker(row), true));
        if (waiting is not null) list.Add(new ControlQaItem(MukanaQuestionId, waiting.Text, waiting.Asker.Length > 0 ? waiting.Asker : waiting.Title, false));
        return new ControlQaState(list, onRow.Length > 0 ? RowQuestionId : null, null, onRow.Length > 0 ? list[0] : null);
    }

    /// <summary>qa.in: a row on Program takes its (new) question through Update; a row off air is shown.</summary>
    public static QaShowStep QaShowStep(bool rowOnAir) => rowOnAir ? Services.QaShowStep.UpdateOnAir : Services.QaShowStep.Show;

    /// <summary>The id a qa.approve / qa.in request names ("" when absent).</summary>
    public static string ParseQuestionId(IReadOnlyList<object?> args, bool required, out string? error)
    {
        if (!ControlRequestObject.TryParseOrScalar(args, "id", out var r, out error)) return "";
        if (!r.TryString("id", out var id, out error)) return "";
        if (required && string.IsNullOrWhiteSpace(id)) { error = "id is required."; return ""; }
        return id?.Trim() ?? "";
    }

    private static string Field(GraphicsPlaylistRow row, string key) =>
        row.Fields.TryGetValue(key, out var value) && value.ValueKind == System.Text.Json.JsonValueKind.String ? value.GetString() ?? "" : "";

    private static string Asker(GraphicsPlaylistRow row) =>
        Field(row, GraphicsPlayoutService.AskerField) is { Length: > 0 } asker ? asker : Field(row, GraphicsPlaylistEntry.TitleVariable);
}
