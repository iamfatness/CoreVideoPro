using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>W4 Task 4.5: the shell side of the key preview lease. The lease is a continuous GPU cost in the core, so it renews only while
/// the picture can be seen, stops at once on every other condition, and never does its work on the UI thread.</summary>
public sealed class GraphicsKeyPreviewLeaseTests
{
    private static readonly GraphicsKeyPreviewConditions Visible = new(true, true, true, true);

    private sealed class Rig : IDisposable
    {
        public List<int> Sent { get; } = [];
        public List<int> SentOnThread { get; } = [];
        public List<TimeSpan> Intervals { get; } = [];
        public List<FakeTimer> Timers { get; } = [];
        public GraphicsKeyPreviewLease Lease { get; }
        public Rig()
        {
            Lease = new GraphicsKeyPreviewLease(ms => { lock (Sent) { Sent.Add(ms); SentOnThread.Add(Environment.CurrentManagedThreadId); } return Task.CompletedTask; },
                (every, tick) => { Intervals.Add(every); var timer = new FakeTimer(tick); Timers.Add(timer); return timer; });
        }
        public async Task<int[]> SettledAsync() { await Lease.Idle; lock (Sent) return [.. Sent]; }
        public void Tick() { foreach (var timer in Timers.Where(t => !t.Stopped)) timer.Tick(); }
        public void Dispose() => Lease.Dispose();
    }

    private sealed class FakeTimer(Action tick) : IDisposable
    {
        public bool Stopped { get; private set; }
        public void Tick() { if (!Stopped) tick(); }
        public void Dispose() => Stopped = true;
    }

    [Fact]
    public async Task KeyPreviewLeaseRenewsOncePerSecondWhileActive()
    {
        using var rig = new Rig();
        rig.Lease.Update(Visible);
        rig.Lease.Update(Visible); // the same answer twice is not a second start
        Assert.Equal(new[] {3000}, await rig.SettledAsync());
        Assert.Equal(new[] {TimeSpan.FromSeconds(1)}, rig.Intervals);
        rig.Tick(); rig.Tick();
        Assert.Equal(new[] {3000, 3000, 3000}, await rig.SettledAsync());
    }

    [Theory]
    [InlineData("studio")]
    [InlineData("rail")]
    [InlineData("tab")]
    [InlineData("window")]
    public async Task KeyPreviewLeaseStopsWhenRailCollapsesOrTabLeaves(string condition)
    {
        using var rig = new Rig();
        rig.Lease.Update(Visible);
        var lost = condition switch
        {
            "studio" => Visible with { StudioPresent = false },
            "rail" => Visible with { RailExpanded = false },
            "tab" => Visible with { StudioTabActive = false },
            _ => Visible with { WindowVisible = false },
        };
        rig.Lease.Update(lost);
        Assert.Equal(new[] {3000, 0}, await rig.SettledAsync());
        rig.Tick(); rig.Lease.Update(lost); rig.Tick();
        Assert.Equal(new[] {3000, 0}, await rig.SettledAsync()); // zero once, then nothing
        Assert.All(rig.Timers, t => Assert.True(t.Stopped));
        rig.Lease.Update(Visible); // coming back starts a fresh lease
        Assert.Equal(new[] {3000, 0, 3000}, await rig.SettledAsync());
    }

    [Fact]
    public async Task KeyPreviewLeaseNeverStartsWhileAnyConditionIsMissing()
    {
        using var rig = new Rig();
        rig.Lease.Update(Visible with { RailExpanded = false });
        rig.Lease.Update(Visible with { StudioTabActive = false });
        Assert.Empty(await rig.SettledAsync());
        Assert.Empty(rig.Timers);
    }

    [Fact]
    public async Task KeyPreviewLeaseRestartsOnANewEpochOnlyIfStillActive()
    {
        using var rig = new Rig();
        rig.Lease.CoreEpochChanged("a");
        rig.Lease.Update(Visible);
        rig.Lease.CoreEpochChanged("a"); // the same epoch again is nothing
        Assert.Equal(new[] {3000}, await rig.SettledAsync());
        rig.Lease.CoreEpochChanged("b"); // a respawned core: stop, then start again on the new core
        Assert.Equal(new[] {3000, 0, 3000}, await rig.SettledAsync());
        rig.Lease.Update(Visible with { RailExpanded = false });
        rig.Lease.CoreEpochChanged("c"); // inactive: a new epoch must not start anything
        Assert.Equal(new[] {3000, 0, 3000, 0}, await rig.SettledAsync());
        rig.Tick();
        Assert.Equal(new[] {3000, 0, 3000, 0}, await rig.SettledAsync());
    }

    [Fact]
    public async Task KeyPreviewLeaseNeverRunsOnTheUiThread()
    {
        using var rig = new Rig();
        var caller = Environment.CurrentManagedThreadId;
        rig.Lease.Update(Visible);
        rig.Tick();
        rig.Lease.Update(Visible with { RailExpanded = false });
        Assert.Equal(3, (await rig.SettledAsync()).Length);
        lock (rig.Sent) Assert.DoesNotContain(caller, rig.SentOnThread);
    }

    [Fact]
    public async Task KeyPreviewLeaseKeepsRenewingAfterASendFails()
    {
        var sent = new List<int>();
        FakeTimer? timer = null;
        using var lease = new GraphicsKeyPreviewLease(ms => { sent.Add(ms); return sent.Count == 1 ? Task.FromException(new IOException("core gone")) : Task.CompletedTask; },
            (_, tick) => timer = new FakeTimer(tick));
        lease.Update(Visible);
        await lease.Idle;
        timer!.Tick();
        await lease.Idle;
        Assert.Equal(new[] {3000, 3000}, sent);
    }

    [Fact]
    public void DisposeStopsTheTimerWithoutSendingAnything()
    {
        var rig = new Rig();
        rig.Lease.Update(Visible);
        rig.Dispose();
        Assert.All(rig.Timers, t => Assert.True(t.Stopped));
    }
}

/// <summary>The honest words the key preview shows in place of a picture.</summary>
public sealed class GraphicsKeyPreviewWordsTests
{
    [Fact]
    public void UnsupportedSaysSoBeforeAnythingElse() =>
        Assert.Equal("Live key preview is not available on this computer.", GraphicsKeyPreviewWords.Message("unsupported", hasPicture: false, nothingOnAir: true));

    [Fact]
    public void NothingOnProgramShowsTheCheckerboardWords() =>
        Assert.Equal("Nothing on air", GraphicsKeyPreviewWords.Message("live", hasPicture: true, nothingOnAir: true));

    [Fact]
    public void NoPictureYetSaysStarting() =>
        Assert.Equal("Starting the key preview…", GraphicsKeyPreviewWords.Message("starting", hasPicture: false, nothingOnAir: false));

    [Fact]
    public void ALivePictureWithGraphicsOnAirNeedsNoWords() =>
        Assert.Equal("", GraphicsKeyPreviewWords.Message("live", hasPicture: true, nothingOnAir: false));
}
