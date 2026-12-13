using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>PanelistTallyService (#1426): the fact reaches the publisher on the same call, core and meeting states map to their
/// wire statuses, a disabled tally sends one "off" and then nothing, and the Studio warning appears after 10 s not sending.</summary>
public sealed class PanelistTallyServiceTests
{
    private sealed class ManualClock : TimeProvider
    {
        private sealed class NoTimer : ITimer
        {
            public bool Change(TimeSpan dueTime, TimeSpan period) => true;
            public void Dispose() { }
            public ValueTask DisposeAsync() => ValueTask.CompletedTask;
        }

        private DateTimeOffset _now = new(2026, 12, 13, 19, 0, 0, TimeSpan.Zero);
        public override DateTimeOffset GetUtcNow() => _now;
        public void Advance(TimeSpan by) => _now += by;
        // The service's 1 s tick: tests call Tick() themselves so the clock is the only thing that moves.
        public override ITimer CreateTimer(TimerCallback callback, object? state, TimeSpan dueTime, TimeSpan period) => new NoTimer();
    }

    private sealed record Sent(string Status, int[] Program, int[] Preview, int[] Known);

    private sealed class FakePublisher : ITallyPublisher
    {
        private readonly object _lock = new();
        public List<Sent> Published { get; } = [];
        public List<(string Show, string Key)> Configured { get; } = [];
        public List<bool> Stops { get; } = [];
        public TallyPublisherStatus Status { get; set; } = new(TallyPublisherKind.Off);
        public event Action? StatusChanged;
        public Action<string>? Log { get; set; }

        public void Configure(Uri? baseUri, string show, string key) { lock (_lock) Configured.Add((show, key)); }

        public void Publish(string status, IReadOnlyList<int> program, IReadOnlyList<int> preview, IReadOnlyList<int> known)
        {
            lock (_lock) Published.Add(new Sent(status, [.. program], [.. preview], [.. known]));
        }

        public Task StopAsync(bool sendOff) { lock (_lock) Stops.Add(sendOff); return Task.CompletedTask; }
        public void SetStatus(TallyPublisherStatus s) { Status = s; StatusChanged?.Invoke(); }
        public void Dispose() { }
    }

    private static readonly IReadOnlyList<int> NoPins = [];

    private static PanelistPinDirectory Directory() => PanelistPinDirectory.Build(
        [new PinPerson("zoom:16778240", "Lee 1685"), new PinPerson("zoom:16779264", "Sam 2201")], [], NoPins, new Dictionary<int, string>());

    private static (PanelistTallyService S, ProgramTallyInput I, FakePublisher P, ManualClock C) Make()
    {
        var input = new ProgramTallyInput();
        var publisher = new FakePublisher();
        var clock = new ManualClock();
        var service = new PanelistTallyService(input, publisher, clock, log: _ => { }, baseUri: new Uri("https://tally.iamfatness.us/"));
        service.SetDirectory(Directory(), NoPins);
        service.SetCoreRunning(true);
        service.SetInMeeting(true);
        return (service, input, publisher, clock);
    }

    private static ProgramTallyFact Fact(long revision, string[] program, string[] preview) =>
        new("epoch-1", new TallyBus(revision, "two-up", program), new TallyBus(revision, "tiles", preview));

    [Fact]
    public async Task ServicePublishesOnFactWithinOneDispatch()
    {
        var (s, input, p, _) = Make();
        await s.ApplySettingsAsync(true, "officehours", "secret-key");
        var before = p.Published.Count;

        input.OfferFact(Fact(1, ["zoom:16778240"], ["zoom:16779264"]));

        // No UI hop and no timer: the publish happened inside OfferFact.
        Assert.True(p.Published.Count > before);
        var last = p.Published[^1];
        Assert.Equal("live", last.Status);
        Assert.Equal([1685], last.Program);
        Assert.Equal([2201], last.Preview);
        Assert.Equal([1685, 2201], last.Known);
        Assert.Equal(("officehours", "secret-key"), Assert.Single(p.Configured));

        // An identical list is not resent by the service (the publisher's heartbeat repeats it).
        var count = p.Published.Count;
        input.OfferFact(Fact(2, ["zoom:16778240"], ["zoom:16779264"]));
        Assert.Equal(count, p.Published.Count);
    }

    [Fact]
    public async Task EachPublishedChangeLogsOneFactReceiptLineWithItsQpcTime()
    {
        var input = new ProgramTallyInput();
        var publisher = new FakePublisher();
        var lines = new List<string>();
        var s = new PanelistTallyService(input, publisher, new ManualClock(), log: l => { lock (lines) lines.Add(l); },
            baseUri: new Uri("https://tally.iamfatness.us/"));
        s.SetDirectory(Directory(), NoPins);
        s.SetCoreRunning(true);
        s.SetInMeeting(true);
        await s.ApplySettingsAsync(true, "officehours", "secret-key");
        lock (lines) lines.Clear();

        var before = System.Diagnostics.Stopwatch.GetTimestamp();
        input.OfferFact(Fact(7, ["zoom:16778240"], ["zoom:16779264"]) with { CoreStagedQpcMs = 1.5, ProgramDeliveredQpcMs = 1.25 });
        var after = System.Diagnostics.Stopwatch.GetTimestamp();

        var line = Assert.Single(lines, l => l.StartsWith("tally: fact received ", StringComparison.Ordinal));
        Assert.Contains("rev=7 ", line);
        Assert.Contains(" via=fact ", line);
        Assert.Contains(" status=live program=1685 preview=2201", line);
        var at = double.Parse(System.Text.RegularExpressions.Regex.Match(line, @" at=([0-9.]+) ").Groups[1].Value,
            System.Globalization.CultureInfo.InvariantCulture);
        Assert.InRange(at, TallyInputChange.ToQpcMs(before) - 0.001, TallyInputChange.ToQpcMs(after) + 0.001);

        // No change, no publish, no line.
        lock (lines) lines.Clear();
        input.OfferFact(Fact(8, ["zoom:16778240"], ["zoom:16779264"]));
        Assert.DoesNotContain(lines, l => l.StartsWith("tally: fact received ", StringComparison.Ordinal));
        // A publish the input did not cause (core stopped) is never attributed to the old fact: via=none, at = the publish time.
        lock (lines) lines.Clear();
        s.SetCoreRunning(false);
        var status = Assert.Single(lines, l => l.StartsWith("tally: fact received ", StringComparison.Ordinal));
        Assert.Contains(" via=none status=no-core ", status);
        Assert.Contains(" coreStagedAt=- programDeliveredAt=-", status); // never the old fact's core stamps
        var m = System.Text.RegularExpressions.Regex.Match(status, @" at=([0-9.]+) .* publishAt=([0-9.]+)$");
        Assert.Equal(m.Groups[2].Value, m.Groups[1].Value);
    }

    [Fact]
    public void PublishLogLineCarriesTheCoreStampsOrDashes()
    {
        var lists = new TallyLists([1685], [2201], [1685, 2201]);
        var withStamps = PanelistTallyService.PublishLogLine(new TallyInputChange("fact", 5, 2, 10_000_000, 1234.5, 1220.25), "live", lists, 10_000_000);
        Assert.Contains(" coreStagedAt=1234.500 programDeliveredAt=1220.250", withStamps);
        var without = PanelistTallyService.PublishLogLine(new TallyInputChange("snapshot", 5, 2, 10_000_000), "live", lists, 10_000_000);
        Assert.Contains(" coreStagedAt=- programDeliveredAt=-", without);
    }

    [Fact]
    public async Task ConcurrentPublishesNeverLoseALogLine()
    {
        // Fix round 2: the pending log line was one slot; two recomputes before a flush lost one. Every publish logs.
        var input = new ProgramTallyInput();
        var publisher = new FakePublisher();
        var lines = new System.Collections.Concurrent.ConcurrentQueue<string>();
        var s = new PanelistTallyService(input, publisher, new ManualClock(), log: lines.Enqueue, baseUri: new Uri("https://tally.iamfatness.us/"));
        s.SetDirectory(Directory(), NoPins);
        s.SetCoreRunning(true);
        s.SetInMeeting(true);
        await s.ApplySettingsAsync(true, "officehours", "secret-key");
        var before = publisher.Published.Count;
        lines.Clear(); // the enable publish is before the count
        var tasks = Enumerable.Range(1, 200).Select(i => Task.Run(() =>
            input.OfferFact(Fact(i, i % 2 == 0 ? ["zoom:16778240"] : ["zoom:16779264"], [])))).ToArray();
        await Task.WhenAll(tasks);
        var published = publisher.Published.Count - before;
        Assert.True(published > 0);
        Assert.Equal(published, lines.Count(l => l.StartsWith("tally: fact received ", StringComparison.Ordinal)));
    }

    [Fact]
    public async Task ServiceSendsNoCoreWhenCoreStops()
    {
        var (s, input, p, _) = Make();
        await s.ApplySettingsAsync(true, "officehours", "secret-key");
        input.OfferFact(Fact(1, ["zoom:16778240"], []));

        s.SetCoreRunning(false);

        var last = p.Published[^1];
        Assert.Equal("no-core", last.Status);
        Assert.Empty(last.Program);
        Assert.Empty(last.Preview);
        Assert.Equal("no-core", s.View.SentStatus);

        s.SetCoreRunning(true);
        Assert.Equal("live", p.Published[^1].Status);
    }

    [Fact]
    public async Task ServiceSendsNoMeetingWhenLeftMeeting()
    {
        var (s, input, p, _) = Make();
        await s.ApplySettingsAsync(true, "officehours", "secret-key");
        input.OfferFact(Fact(1, ["zoom:16778240"], []));

        s.SetInMeeting(false);

        var last = p.Published[^1];
        Assert.Equal("no-meeting", last.Status);
        Assert.Empty(last.Program);
        // Core stopped outranks the meeting: the core owns the meeting.
        s.SetCoreRunning(false);
        Assert.Equal("no-core", p.Published[^1].Status);
    }

    [Fact]
    public async Task DisabledSendsOffOnceThenNothing()
    {
        var (s, input, p, _) = Make();
        await s.ApplySettingsAsync(true, "officehours", "secret-key");
        input.OfferFact(Fact(1, ["zoom:16778240"], []));

        await s.ApplySettingsAsync(false, "officehours", "secret-key");
        Assert.Equal([true], p.Stops);
        var count = p.Published.Count;

        input.OfferFact(Fact(2, ["zoom:16779264"], []));
        s.SetInMeeting(false);
        s.SetCoreRunning(false);
        await s.ApplySettingsAsync(false, "officehours", "secret-key");

        Assert.Equal(count, p.Published.Count);
        Assert.Equal([true], p.Stops);
        Assert.False(s.View.Enabled);
        Assert.Equal("Off", s.View.StatusLine);
    }

    [Fact]
    public void NotConfiguredServerReadsAsNotSetUpNotUnreachable()
    {
        var line = PanelistTallyService.StatusLine(true,
            new TallyPublisherStatus(TallyPublisherKind.Misconfigured, Detail: TallyPublisher.NotConfiguredDetail),
            DateTimeOffset.UnixEpoch, "tally.iamfatness.us");
        Assert.Equal("The tally server (tally.iamfatness.us) is not set up yet: it has no publish keys", line);
        Assert.DoesNotContain("Can't reach", line);
    }

    [Fact]
    public async Task StudioWarningAfterTenSecondsNotSending()
    {
        var (s, _, p, clock) = Make();
        await s.ApplySettingsAsync(true, "officehours", "secret-key");
        p.SetStatus(new TallyPublisherStatus(TallyPublisherKind.Sending, Viewers: 6, LastSentUtc: clock.GetUtcNow()));
        Assert.False(s.View.Warning);
        Assert.StartsWith("Sending · 6 screens watching · updated", s.View.StatusLine);

        p.SetStatus(new TallyPublisherStatus(TallyPublisherKind.Unreachable, LastSentUtc: clock.GetUtcNow()));
        clock.Advance(TimeSpan.FromSeconds(9.5));
        s.Tick();
        Assert.False(s.View.Warning);

        clock.Advance(TimeSpan.FromSeconds(0.5));
        s.Tick();
        Assert.True(s.View.Warning);
        Assert.Contains("Can't reach tally.iamfatness.us, retrying (last sent 10 s ago)", s.View.WarningText);

        // Sending again clears it at once.
        p.SetStatus(new TallyPublisherStatus(TallyPublisherKind.Sending, Viewers: 1, LastSentUtc: clock.GetUtcNow()));
        Assert.False(s.View.Warning);

        // Off (no reply yet) counts as not sending too.
        p.SetStatus(new TallyPublisherStatus(TallyPublisherKind.Off));
        clock.Advance(TimeSpan.FromSeconds(10));
        s.Tick();
        Assert.True(s.View.Warning);

        // Turning tally off clears the warning.
        await s.ApplySettingsAsync(false, "officehours", "secret-key");
        Assert.False(s.View.Warning);
    }

    [Fact]
    public async Task NotInMeetingRowsComeFromMukanaPinsWithNobody()
    {
        var (s, input, _, _) = Make();
        s.SetDirectory(Directory(), [1685, 3310]);
        await s.ApplySettingsAsync(true, "officehours", "secret-key");
        input.OfferFact(Fact(1, ["zoom:16778240"], ["zoom:16779264"]));

        var rows = s.View.Rows;
        Assert.Equal([1685, 2201, 3310], rows.Select(r => r.Pin));
        Assert.Equal(["On air", "Preview", "Not in meeting"], rows.Select(r => r.State));
        Assert.Equal("Lee 1685", rows[0].Names);
    }

    [Fact]
    public async Task StatusChangesAreLoggedOncePerChange()
    {
        var lines = new List<string>();
        var input = new ProgramTallyInput();
        var p = new FakePublisher();
        var s = new PanelistTallyService(input, p, new ManualClock(), log: lines.Add, baseUri: new Uri("https://tally.iamfatness.us/"));
        await s.ApplySettingsAsync(true, "officehours", "secret-key");
        p.SetStatus(new TallyPublisherStatus(TallyPublisherKind.Sending, Viewers: 1));
        p.SetStatus(new TallyPublisherStatus(TallyPublisherKind.Sending, Viewers: 2));
        p.SetStatus(new TallyPublisherStatus(TallyPublisherKind.Sending, Viewers: 3));
        p.SetStatus(new TallyPublisherStatus(TallyPublisherKind.KeyRejected));

        Assert.Single(lines, l => l.Contains("status sending", StringComparison.Ordinal));
        Assert.Single(lines, l => l.Contains("status key-rejected", StringComparison.Ordinal));
        Assert.DoesNotContain(lines, l => l.Contains("secret-key", StringComparison.Ordinal));
    }
}
