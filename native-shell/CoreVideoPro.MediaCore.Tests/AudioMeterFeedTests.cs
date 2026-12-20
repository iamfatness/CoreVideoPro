using System.Diagnostics;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>The core's fast meters event (remote A1) and the shell feed /ws/meters reads it through.</summary>
public sealed class AudioMeterFeedTests
{
    private const string Line =
        """{"buses":[{"busId":"master","lufsI":-23.015625,"lufsM":-22.5,"lufsS":null,"peakDbfs":-20,"rmsDbfs":-23,"truePeakDbfs":-19.75}],"remoteMonitor":{"busId":"rmon","pflLive":true,"pflSourceId":"p1","source":"pfl:p1"},"seq":12,"strips":[{"inputPeakDbfs":-6,"inputRmsDbfs":-9,"lufsM":-30.25,"lufsS":null,"peakDbfs":-12,"rmsDbfs":-15,"sourceId":"p1","truePeakDbfs":-11.5}],"ticks":2,"type":"audio-meters","windowMs":40}""";

    [Fact]
    public void ParsesTheCoresMetersEventWithNullsKept()
    {
        var frame = CoreProtocolParser.TryParseAudioMetersEvent(Line);
        Assert.NotNull(frame);
        Assert.Equal(12, frame!.Seq);
        Assert.Equal(40, frame.WindowMs);
        var strip = Assert.Single(frame.Strips);
        Assert.Equal(new CoreAudioMeterReading("p1", -12, -15, -30.25, null, null, -11.5, -6, -9), strip);
        var master = Assert.Single(frame.Buses);
        Assert.Equal(-23.015625, master.LufsI);
        Assert.Null(master.LufsS);
        Assert.Equal("pfl:p1", frame.MonitorSource);
        Assert.Equal("p1", frame.PflSourceId);
        Assert.True(frame.PflLive);
    }

    [Fact]
    public void IgnoresOtherLinesAndResponses()
    {
        Assert.Null(CoreProtocolParser.TryParseAudioMetersEvent("""{"type":"program-frame-preview"}"""));
        Assert.Null(CoreProtocolParser.TryParseAudioMetersEvent("""{"id":"1","type":"audio-meters","strips":[]}"""));
        Assert.Null(CoreProtocolParser.TryParseAudioMetersEvent("not json \"audio-meters\""));
    }

    private static CoreAudioMetersEvent Frame(long seq, double peak, double rms, double? lufsM, double truePeak) =>
        new(seq, 40, [new CoreAudioMeterReading("p1", peak, rms, lufsM, null, null, truePeak)],
            [new CoreAudioMeterReading("master", peak, rms, lufsM, null, -23, truePeak)], "pgm", null, false);

    private static long Ms(long origin, double ms) => origin + (long)(ms * Stopwatch.Frequency / 1000.0);

    [Fact]
    public void AReadMergesEveryFrameThatArrivedInItsWindowSoNoPeakIsSkipped()
    {
        var feed = new AudioMeterFeed();
        var t0 = Stopwatch.GetTimestamp();
        feed.Publish(Frame(1, -6, -20, -24, -5.5), Ms(t0, 0));     // outside a 60 ms window at t=100
        feed.Publish(Frame(2, -3, -20, -24, -2.5), Ms(t0, 45));    // the loud one a 40 ms reader could skip
        feed.Publish(Frame(3, -18, -20, -25, -17.5), Ms(t0, 85));  // newest
        var read = feed.Read(TimeSpan.FromMilliseconds(60), Ms(t0, 100));
        Assert.NotNull(read);
        Assert.Equal(3, read!.Seq);
        var strip = Assert.Single(read.Strips);
        Assert.Equal(-3, strip.PeakDbfs);
        Assert.Equal(-2.5, strip.TruePeakDbfs);
        Assert.Equal(-20, strip.RmsDbfs!.Value, 3);        // equal energies stay equal
        Assert.Equal(-25, strip.LufsM);                    // loudness: the newest window
        Assert.Equal(80, read.WindowMs);
    }

    [Fact]
    public void RmsMergesAsEnergyNotAsDecibels()
    {
        var merged = AudioMeterFeed.Merge([Frame(2, -10, -10, null, -10), Frame(1, -60, -120, null, -60)]);
        Assert.Equal(10 * Math.Log10((Math.Pow(10, -1) + Math.Pow(10, -12)) / 2), merged.Strips[0].RmsDbfs!.Value, 3);
    }

    // Review item 10: a new core generation forgets the old core's frames, and every publish is announced.
    [Fact]
    public void ClearForgetsEveryFrameAndPublishIsAnnounced()
    {
        var feed = new AudioMeterFeed();
        var announced = 0;
        feed.Published += _ => announced++;
        var t0 = Stopwatch.GetTimestamp();
        feed.Publish(Frame(1, -6, -20, -24, -5.5), t0);
        Assert.Equal(1, announced);
        feed.Clear();
        Assert.Null(feed.Read(TimeSpan.FromMilliseconds(60), t0));
    }

    // Review item 10: the bridge clears the feed on a new core, and the supervisor parses a meter line before the hosted
    // resource cache sees it.
    [Fact]
    public void BridgeClearsOnANewCoreAndMetersAreParsedFirst()
    {
        var bridge = ReadSource("Services", "MediaCoreBridgeService.cs");
        var profile = bridge.IndexOf("_supervisor.ProfileChanged += profile =>", StringComparison.Ordinal);
        Assert.True(bridge.IndexOf("AudioMeters.Clear();", profile, StringComparison.Ordinal) > profile);
        var supervisor = ReadSource("Services", "MediaCoreSupervisor.cs");
        var meters = supervisor.IndexOf("CoreProtocolParser.TryParseAudioMetersEvent(line)", StringComparison.Ordinal);
        var cache = supervisor.IndexOf("if (_options.PublishHostResources) CacheHostedResource(line);", StringComparison.Ordinal);
        Assert.True(meters > 0 && cache > meters, "meter lines must be parsed before the hosted resource cache");
    }

    private static string ReadSource(params string[] parts)
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(new[] { directory.FullName, "native-shell", "CoreVideoPro.MediaCore" }.Concat(parts).ToArray());
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }
        throw new FileNotFoundException(string.Join("/", parts));
    }

    // Verification item 1: /ws/meters sends a frame only when the meter source's revision moved; the feed's revision
    // moves on every core frame (and on Clear), so remote meters run at the core's rate instead of stopping.
    [Fact]
    public void RevisionMovesOnEveryPublishAndOnClear()
    {
        var feed = new AudioMeterFeed();
        var t0 = Stopwatch.GetTimestamp();
        var r0 = feed.Revision;
        feed.Publish(Frame(1, -6, -20, -24, -5.5), t0);
        var r1 = feed.Revision;
        feed.Publish(Frame(2, -6, -20, -24, -5.5), t0);
        var r2 = feed.Revision;
        var cleared = 0;
        feed.Cleared += () => cleared++;
        feed.Clear();
        Assert.True(r0 < r1 && r1 < r2 && r2 < feed.Revision);
        Assert.Equal(1, cleared);
    }

    // Verification item 2: frames that stop WITHOUT a restart are noticed once, after StaleAfter, on an injectable
    // clock: the revision moves (so /ws/meters sends the fallback frame) and WentStale fires; a new frame re-arms it.
    [Fact]
    public void FramesThatStopAreReportedStaleOnceAndMoveTheRevision()
    {
        var feed = new AudioMeterFeed();
        var stale = 0;
        feed.WentStale += () => stale++;
        var t0 = Stopwatch.GetTimestamp();
        Assert.False(feed.CheckStale(t0));                                     // nothing published yet
        feed.Publish(Frame(1, -6, -20, -24, -5.5), t0);
        var r = feed.Revision;
        Assert.False(feed.CheckStale(Ms(t0, 400)));
        Assert.Equal(r, feed.Revision);
        Assert.True(feed.CheckStale(Ms(t0, 600)));
        Assert.True(feed.Revision > r);
        Assert.Equal(1, stale);
        Assert.Null(feed.Read(TimeSpan.FromMilliseconds(60), Ms(t0, 600)));   // readers fall back to the snapshot
        Assert.False(feed.CheckStale(Ms(t0, 900)));                            // once per stall
        Assert.Equal(1, stale);
        feed.Publish(Frame(2, -6, -20, -24, -5.5), Ms(t0, 1000));             // frames resume
        Assert.False(feed.CheckStale(Ms(t0, 1100)));
        Assert.True(feed.CheckStale(Ms(t0, 1600)));
        Assert.Equal(2, stale);
    }

    [Fact]
    public void AStoppedCoreReadsAsNoMetersNotAFrozenFrame()
    {
        var feed = new AudioMeterFeed();
        var t0 = Stopwatch.GetTimestamp();
        Assert.Null(feed.Read(TimeSpan.FromMilliseconds(60), t0));
        feed.Publish(Frame(1, -6, -20, -24, -5.5), t0);
        Assert.NotNull(feed.Read(TimeSpan.FromMilliseconds(60), Ms(t0, 400)));
        Assert.Null(feed.Read(TimeSpan.FromMilliseconds(60), Ms(t0, 600)));
    }
}
