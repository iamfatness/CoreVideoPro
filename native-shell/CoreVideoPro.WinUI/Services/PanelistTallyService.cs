using System.Globalization;
using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Panelist tally settings rules (#1426).</summary>
public static class PanelistTallySettings
{
    public const string QuestionsHost = "questions.iamfatness.us";
    private static readonly Regex ShowRule = new("^[A-Za-z0-9_-]{1,64}$", RegexOptions.Compiled);

    public static bool IsValidShowName(string? show) => ShowRule.IsMatch(show ?? "");

    /// <summary>The show name a new setup starts with: the first path segment of the Mukana source when that source is a
    /// <c>questions.iamfatness.us</c> address (for example "officehours"); otherwise empty, and the operator fills it in.</summary>
    public static string DefaultShowName(Uri? mukanaSource)
    {
        if (mukanaSource is not { IsAbsoluteUri: true } u || !string.Equals(u.Host, QuestionsHost, StringComparison.OrdinalIgnoreCase))
            return "";
        var first = u.AbsolutePath.Split('/', StringSplitOptions.RemoveEmptyEntries).FirstOrDefault() ?? "";
        return IsValidShowName(first) ? first : "";
    }

    /// <summary>In a meeting from the snapshot's <c>meetingState</c>: true for <c>in_meeting</c>, false for any other value, and null
    /// (unknown: keep the previous value) when it is empty or missing.</summary>
    public static bool? InMeetingFrom(string? meetingState) =>
        string.IsNullOrEmpty(meetingState) ? null : string.Equals(meetingState, "in_meeting", StringComparison.Ordinal);

    /// <summary>What the Settings "Show name" box writes back. The box shows the effective name (the Mukana default when nothing is
    /// stored), so a write-back of that default with nothing stored is not an edit. Returns the new stored name, or null for no change.
    /// Clearing the box stores "" (follow the Mukana source again).</summary>
    public static string? ShowNameEdit(string stored, string defaultName, string? incoming)
    {
        var trimmed = (incoming ?? "").Trim();
        if (trimmed == stored) return null;
        if (stored.Length == 0 && trimmed == defaultName) return null;
        return trimmed;
    }

    /// <summary>The link panelists open: <c>https://tally.iamfatness.us/&lt;show&gt;/</c>, then they type their number.</summary>
    public static string PanelistLink(Uri baseUri, string? show)
    {
        var root = baseUri.AbsoluteUri.EndsWith('/') ? baseUri.AbsoluteUri : baseUri.AbsoluteUri + "/";
        return IsValidShowName(show) ? root + show!.Trim() + "/" : "";
    }
}

/// <summary>One row of the Settings "Matched panelists" table. Local only: the names never leave the PC.</summary>
public sealed record TallyPanelistRow(int Pin, string Names, string State)
{
    public string PinText => Pin.ToString(CultureInfo.InvariantCulture);
    /// <summary>What a screen reader announces for the row.</summary>
    public string AccessibleName => Names.Length > 0 ? $"Panelist {PinText}, {Names}, {State}" : $"Panelist {PinText}, {State}";
}

/// <summary>What the operator and the control API see. <see cref="StatusKey"/> is the publisher's measured link state;
/// <see cref="SentStatus"/> and the lists are what the service last handed to the publisher.</summary>
public sealed record PanelistTallyView(
    bool Enabled,
    string StatusKey,
    string StatusLine,
    int? Viewers,
    long? LastSentAgeMs,
    string SentStatus,
    IReadOnlyList<int> Program,
    IReadOnlyList<int> Preview,
    IReadOnlyList<int> Known,
    bool Warning,
    string WarningText,
    IReadOnlyList<TallyPanelistRow> Rows);

/// <summary>
/// Joins the panelist tally parts (#1426, spec 5.2-5.4): the PIN directory (rebuilt by the view model on the UI thread), the
/// revision-gated <see cref="ProgramTallyInput"/> (its Changed is raised off the UI thread) and the <see cref="ITallyPublisher"/>.
/// On every input change it reduces and, when the lists or the wire status changed, publishes on the same call: no UI hop between
/// the core's fact and the POST. Core stopped is <c>no-core</c>, not in a meeting is <c>no-meeting</c>.
/// Configure and Stop run on one background chain (Configure can block about 8 s behind a stop), never on the caller's thread.
/// <see cref="Changed"/> is raised on any thread; the view model marshals it. One log line per status change, never per publish.
/// </summary>
public sealed class PanelistTallyService : IDisposable
{
    public static readonly TimeSpan WarningAfter = TimeSpan.FromSeconds(10);
    private static readonly IReadOnlyList<int> NoPins = [];

    private readonly object _gate = new();
    private readonly ProgramTallyInput _input;
    private readonly ITallyPublisher _publisher;
    private readonly TimeProvider _time;
    private readonly Action<string> _log;
    private readonly Uri _baseUri;
    private readonly Uri? _configuredBase;
    private readonly ITimer _tick;

    private PanelistPinDirectory _directory = PanelistPinDirectory.Build([], [], NoPins, new Dictionary<int, string>());
    private IReadOnlyList<int> _mukanaPins = NoPins;
    private bool _coreRunning;
    private bool _inMeeting;
    private bool _enabled;
    private (string Show, string Key)? _applied;
    private TallyLists _lists = new(NoPins, NoPins, NoPins);
    private string _sentStatus = "off";
    private string? _sentSignature;
    private DateTimeOffset? _notSendingSince;
    private bool _warning;
    private string _loggedStatus = "";
    private Task _configChain = Task.CompletedTask;
    private bool _disposed;
    // One line per publish, queued under _gate and written after it is released (never one slot: two recomputes before a
    // flush would lose a line).
    private readonly Queue<string> _publishLogs = new();

    public PanelistTallyService(ProgramTallyInput input, ITallyPublisher publisher, TimeProvider? time = null, Action<string>? log = null,
        Uri? baseUri = null)
    {
        _input = input;
        _publisher = publisher;
        _time = time ?? TimeProvider.System;
        _log = log ?? (_ => { });
        _configuredBase = baseUri;
        _baseUri = baseUri ?? TallyPublisher.ResolveBaseUri(Environment.GetEnvironmentVariable(TallyPublisher.BaseUrlEnvironmentVariable));
        _input.Changed += OnInputChanged;
        _publisher.StatusChanged += OnPublisherStatusChanged;
        _tick = _time.CreateTimer(_ => Tick(), null, TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(1));
    }

    /// <summary>Raised on any thread when the view changed (lists, status, warning, or each second while on for the age text).</summary>
    public event Action? Changed;

    public Uri BaseUri => _baseUri;

    // ---- inputs ---------------------------------------------------------------------------------------------------

    /// <summary>The directory and the Mukana panelist PINs (for "Not in meeting" rows). Built on the UI thread from LIVE sources only.</summary>
    public void SetDirectory(PanelistPinDirectory directory, IReadOnlyList<int> mukanaPins)
    {
        lock (_gate)
        {
            _directory = directory;
            _mukanaPins = mukanaPins.Distinct().Order().ToList();
            RecomputeLocked(force: false);
        }
        FlushPublishLog();
        RaiseChanged();
    }

    public void SetCoreRunning(bool running)
    {
        lock (_gate)
        {
            if (_coreRunning == running) return;
            _coreRunning = running;
            RecomputeLocked(force: false);
        }
        FlushPublishLog();
        RaiseChanged();
    }

    public void SetInMeeting(bool inMeeting)
    {
        lock (_gate)
        {
            if (_inMeeting == inMeeting) return;
            _inMeeting = inMeeting;
            RecomputeLocked(force: false);
        }
        FlushPublishLog();
        RaiseChanged();
    }

    /// <summary>Applies the Settings toggle, show name and key. Enabling (or a changed show or key) configures the publisher and then
    /// publishes the current state; disabling stops it with one "off" publish. Runs on a background chain; the task completes when
    /// the publisher has taken the change. Never call it from a publisher StatusChanged handler.</summary>
    public Task ApplySettingsAsync(bool enabled, string? show, string? key)
    {
        var wanted = (Show: (show ?? "").Trim(), Key: (key ?? "").Trim());
        Func<Task>? work = null;
        lock (_gate)
        {
            if (_disposed) return Task.CompletedTask;
            if (enabled)
            {
                if (_enabled && _applied == wanted) return _configChain;
                var wasEnabled = _enabled;
                _enabled = true;
                _applied = wanted;
                _sentSignature = null; // the new session sends the current state at once
                _loggedStatus = "";
                LogStatusLocked(wasEnabled ? "tally: settings changed; reconnecting" : "tally: turned on for show " + wanted.Show);
                work = () =>
                {
                    _publisher.Configure(_configuredBase, wanted.Show, wanted.Key);
                    lock (_gate) if (_enabled && _applied == wanted) RecomputeLocked(force: true);
                    FlushPublishLog();
                    return Task.CompletedTask;
                };
            }
            else
            {
                if (!_enabled) return _configChain;
                _enabled = false;
                _applied = null;
                _sentSignature = null;
                _notSendingSince = null;
                _warning = false;
                LogStatusLocked("tally: turned off");
                work = () => _publisher.StopAsync(sendOff: true);
            }
            var previous = _configChain;
            _configChain = Task.Run(async () =>
            {
                try { await previous.ConfigureAwait(false); } catch { /* reported when it ran */ }
                try { await work().ConfigureAwait(false); }
                catch (Exception ex) { _log("tally: publisher " + (enabled ? "configure" : "stop") + " failed: " + ex.GetType().Name); }
            });
            UpdateWarningLocked();
        }
        RaiseChanged();
        return WaitChainAsync();
    }

    private async Task WaitChainAsync()
    {
        Task chain;
        lock (_gate) chain = _configChain;
        await chain.ConfigureAwait(false);
        RaiseChanged();
    }

    /// <summary>Clean app exit: one "off" publish, best effort; the caller bounds the wait (1 s).</summary>
    public async Task StopForShutdownAsync()
    {
        bool wasEnabled;
        Task previous;
        lock (_gate)
        {
            wasEnabled = _enabled;
            _enabled = false;
            previous = _configChain;
        }
        try { await previous.ConfigureAwait(false); } catch { }
        if (wasEnabled) await _publisher.StopAsync(sendOff: true).ConfigureAwait(false);
    }

    /// <summary>The 1 s tick: ages the status line and raises the Studio warning when due. Public so tests drive the clock.</summary>
    public void Tick()
    {
        bool raise;
        lock (_gate)
        {
            if (_disposed) return;
            var before = _warning;
            UpdateWarningLocked();
            raise = _enabled || before != _warning;
        }
        if (raise) RaiseChanged();
    }

    // ---- view -----------------------------------------------------------------------------------------------------

    public PanelistTallyView View
    {
        get
        {
            var status = _publisher.Status;
            lock (_gate)
            {
                var now = _time.GetUtcNow();
                var line = StatusLine(_enabled, status, now, _baseUri.Host);
                long? age = status.LastSentUtc is { } sent ? Math.Max(0, (long)(now - sent).TotalMilliseconds) : null;
                return new PanelistTallyView(_enabled, StatusKey(_enabled, status), line, status.Kind == TallyPublisherKind.Sending ? status.Viewers : null,
                    age, _enabled ? _sentStatus : "off", _lists.Program, _lists.Preview, _lists.Known,
                    _warning, _warning ? "Panelist tally is not sending: " + line : "", RowsLocked());
            }
        }
    }

    /// <summary>The operator's status line (spec 5.2). Measured values only.</summary>
    public static string StatusLine(bool enabled, TallyPublisherStatus s, DateTimeOffset now, string host)
    {
        if (!enabled) return "Off";
        string Ago(DateTimeOffset at, string format) => Math.Max(0, (now - at).TotalSeconds).ToString(format, CultureInfo.InvariantCulture);
        return s.Kind switch
        {
            TallyPublisherKind.Sending => $"Sending · {s.Viewers ?? 0} {(s.Viewers == 1 ? "screen" : "screens")} watching"
                + (s.LastSentUtc is { } at ? $" · updated {Ago(at, "0.0")} s ago" : ""),
            TallyPublisherKind.Unreachable => s.LastSentUtc is { } last
                ? $"Can't reach {host}, retrying (last sent {Ago(last, "0")} s ago)"
                : $"Can't reach {host}, retrying",
            TallyPublisherKind.KeyRejected => "Tally key rejected: check the key",
            TallyPublisherKind.TakenOver => s.TakenOverAtUtc is { } over
                ? $"Another CoreVideo took over this show at {over.ToLocalTime().ToString("HH:mm", CultureInfo.InvariantCulture)}"
                : "Another CoreVideo took over this show",
            TallyPublisherKind.Misconfigured => s.Detail is { } d && d.StartsWith("show name or key", StringComparison.Ordinal)
                ? "Fill in a show name (letters, numbers, - and _) and the tally key"
                : s.Detail == TallyPublisher.NotConfiguredDetail
                    ? $"The tally server ({host}) is not set up yet: it has no publish keys"
                    : "Tally could not send: " + (s.Detail ?? "check the settings"),
            _ => $"Connecting to {host}…",
        };
    }

    public static string StatusKey(bool enabled, TallyPublisherStatus s) => !enabled ? "off" : s.Kind switch
    {
        TallyPublisherKind.Sending => "sending",
        TallyPublisherKind.Unreachable => "unreachable",
        TallyPublisherKind.KeyRejected => "key-rejected",
        TallyPublisherKind.TakenOver => "taken-over",
        TallyPublisherKind.Misconfigured => "misconfigured",
        _ => "connecting",
    };

    // ---- internals ------------------------------------------------------------------------------------------------

    private void OnInputChanged()
    {
        bool changed;
        lock (_gate)
        {
            if (_disposed) return;
            changed = RecomputeLocked(force: false, fromInput: true);
        }
        FlushPublishLog();
        if (changed) RaiseChanged();
    }

    // Raised while the publisher holds its configuration gate: record, log and notify only. Never Configure/Stop/Dispose here.
    private void OnPublisherStatusChanged()
    {
        lock (_gate)
        {
            if (_disposed) return;
            UpdateWarningLocked();
            if (_enabled)
            {
                var status = _publisher.Status;
                var key = StatusKey(true, status);
                var line = key + (status.Kind is TallyPublisherKind.Misconfigured && status.Detail is { } d ? " (" + d + ")" : "");
                if (line != _loggedStatus) LogStatusLocked("tally: status " + line);
                _loggedStatus = line;
            }
        }
        RaiseChanged();
    }

    // Caller holds _gate. Returns true when the lists or the wire status changed. fromInput: an input change caused this recompute,
    // so the publish log line carries that change's receipt time; otherwise (status, directory, settings) via=none.
    private bool RecomputeLocked(bool force, bool fromInput = false)
    {
        var status = !_coreRunning ? "no-core" : !_inMeeting ? "no-meeting" : "live";
        var (program, preview) = _input.Current;
        var lists = status == "live" ? PanelistTallyReducer.Reduce(_directory, program, preview) : new TallyLists(NoPins, NoPins, NoPins);
        var signature = status + "|" + string.Join(',', lists.Program) + "|" + string.Join(',', lists.Preview) + "|" + string.Join(',', lists.Known);
        var changed = !Same(lists, _lists) || status != _sentStatus;
        _lists = lists;
        _sentStatus = status;
        if (!_enabled) return changed;
        if (!force && signature == _sentSignature) return changed;
        _sentSignature = signature;
        _publisher.Publish(status, lists.Program, lists.Preview, lists.Known); // non-blocking: latest wins inside the publisher
        var change = _input.LastChange;
        if (!fromInput) change = change with { Via = "none", ReceivedTimestamp = 0, CoreStagedQpcMs = null, ProgramDeliveredQpcMs = null };
        _publishLogs.Enqueue(PublishLogLine(change, status, lists, System.Diagnostics.Stopwatch.GetTimestamp()));
        return true;
    }

    /// <summary>One line per published change (never per heartbeat), for the end-to-end latency probe
    /// (<c>scripts/probe-tally.mjs</c>): <c>at</c> is when the input change that led here arrived, in QPC milliseconds (the same
    /// clock as Node's <c>process.hrtime</c> on Windows); <c>via</c> is fact, snapshot, hold, or none (a status or directory change
    /// with no list change yet). PINs only, never names.</summary>
    public static string PublishLogLine(TallyInputChange change, string status, TallyLists lists, long publishedTimestamp)
    {
        static string Ms(long t) => TallyInputChange.ToQpcMs(t).ToString("0.000", CultureInfo.InvariantCulture);
        static string Pins(IReadOnlyList<int> pins) => pins.Count == 0 ? "-" : string.Join(',', pins);
        static string Stamp(double? ms) => ms is { } v ? v.ToString("0.000", CultureInfo.InvariantCulture) : "-";
        return $"tally: fact received rev={change.ProgramRevision} at={(change.ReceivedTimestamp == 0 ? Ms(publishedTimestamp) : Ms(change.ReceivedTimestamp))} " +
            $"previewRev={change.PreviewRevision} via={change.Via} status={status} program={Pins(lists.Program)} preview={Pins(lists.Preview)} " +
            $"known={Pins(lists.Known)} publishAt={Ms(publishedTimestamp)} coreStagedAt={Stamp(change.CoreStagedQpcMs)} " +
            $"programDeliveredAt={Stamp(change.ProgramDeliveredQpcMs)}";
    }

    private void FlushPublishLog()
    {
        string[] lines;
        lock (_gate)
        {
            if (_publishLogs.Count == 0) return;
            lines = _publishLogs.ToArray();
            _publishLogs.Clear();
        }
        foreach (var line in lines) LogStatusLocked(line);
    }

    private static bool Same(TallyLists a, TallyLists b) =>
        a.Program.SequenceEqual(b.Program) && a.Preview.SequenceEqual(b.Preview) && a.Known.SequenceEqual(b.Known);

    // Caller holds _gate. Off (no reply yet) counts as not sending.
    private void UpdateWarningLocked()
    {
        var now = _time.GetUtcNow();
        if (_enabled && _publisher.Status.Kind != TallyPublisherKind.Sending) _notSendingSince ??= now;
        else _notSendingSince = null;
        _warning = _notSendingSince is { } since && now - since >= WarningAfter;
    }

    private IReadOnlyList<TallyPanelistRow> RowsLocked()
    {
        var program = _lists.Program.ToHashSet();
        var preview = _lists.Preview.ToHashSet();
        var rows = new List<TallyPanelistRow>();
        foreach (var pin in _directory.SourcesByPin.Keys.Order())
        {
            var names = string.Join(", ", _directory.PeopleFor(pin).Select(p => p.Name.Length > 0 ? p.Name : p.SourceId).Distinct(StringComparer.Ordinal));
            var state = program.Contains(pin) ? "On air" : preview.Contains(pin) ? "Preview" : "Off air";
            rows.Add(new TallyPanelistRow(pin, names, state));
        }
        foreach (var pin in _mukanaPins)
            if (_directory.PeopleFor(pin).Count == 0) rows.Add(new TallyPanelistRow(pin, "", "Not in meeting"));
        rows.Sort((a, b) => a.Pin.CompareTo(b.Pin));
        return rows;
    }

    private void LogStatusLocked(string line)
    {
        try { _log(line); } catch { /* a failing logger never stops tally */ }
    }

    private void RaiseChanged()
    {
        try { Changed?.Invoke(); } catch { }
    }

    public void Dispose()
    {
        lock (_gate)
        {
            if (_disposed) return;
            _disposed = true;
        }
        _input.Changed -= OnInputChanged;
        _publisher.StatusChanged -= OnPublisherStatusChanged;
        _tick.Dispose();
        _publisher.Dispose();
    }
}
