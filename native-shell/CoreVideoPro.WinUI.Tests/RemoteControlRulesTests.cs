using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Remote protocol v0 rules behind audio.strip.set, audio.monitor.source.set, input tally, framing and Q&amp;A,
/// and the #1469 meter fields.</summary>
public sealed class RemoteControlRulesTests
{
    private static IReadOnlyList<object?> Obj(string json) => [json];

    // ---- audio.strip.set ---------------------------------------------------------------------------

    [Fact]
    public void StripRequestIsAPartialUpdateWithCheckedRanges()
    {
        var change = RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\",\"faderDb\":-3.5,\"mute\":true}"), out var error);
        Assert.Null(error);
        Assert.Equal(new AudioStripChange("p1", -3.5, true, null, null), change);

        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\",\"faderDb\":30}"), out error));
        Assert.Equal("faderDb must be -24 to +24.", error);
        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\",\"pan\":-1.5}"), out error));
        Assert.Equal("pan must be -1 to 1.", error);
        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\",\"mute\":\"yes\"}"), out error));
        Assert.Equal("mute must be true or false.", error);
        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"faderDb\":0}"), out error));
        Assert.Equal("sourceId is required.", error);
        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\"}"), out error));
        Assert.StartsWith("Nothing to change", error);
    }

    [Theory]
    [InlineData("{\"sourceId\":\"p1\",\"solo\":true}")]
    [InlineData("{\"sourceId\":\"p1\",\"solo\":false,\"faderDb\":0}")]
    public void RemoteSoloIsRefusedWhole(string json)
    {
        // PR #1471 review: solo-in-place cuts Program and would drop the locked share audio; a remote A1 uses PFL.
        Assert.Null(RemoteControlRules.ParseStrip(Obj(json), out var error));
        Assert.StartsWith("solo is not available remotely", error);
    }

    [Theory]
    [InlineData(true, QaShowStep.UpdateOnAir)]
    [InlineData(false, QaShowStep.Show)]
    public void QaInUpdatesARowAlreadyOnProgram(bool onAir, QaShowStep step) => Assert.Equal(step, RemoteControlRules.QaShowStep(onAir));

    [Fact]
    public void StripMetersAtTheFloorAreNotMeasurements()
    {
        var mix = new ParticipantAudioMix { ParticipantId = "p1", OutputLevel = 0, GainDb = 0, NoiseSuppression = false, Status = "native-pcm",
            MeasuredPeakDbfs = -120, MeasuredRmsDbfs = -120 };
        var meter = RemoteControlRules.StripMeter(mix);
        Assert.Null(meter.PeakDbfs);
        Assert.Null(meter.RmsDbfs);
    }

    [Fact]
    public void AStalledFeedIsLoggedFirstThenAtMostEvery10Seconds()
    {
        var gate = new RemoteControlRules.FeedFailureLogGate();
        var t0 = DateTimeOffset.UnixEpoch;
        Assert.True(gate.ShouldLog(t0));
        Assert.False(gate.ShouldLog(t0.AddSeconds(3)));
        Assert.True(gate.ShouldLog(t0.AddSeconds(10)));
        gate.Reset();
        Assert.True(gate.ShouldLog(t0.AddSeconds(11)));
    }

    [Theory]
    [InlineData(-6.5, -6.5)]
    [InlineData(-120.0, null)]
    [InlineData(double.NaN, null)]
    public void MeterValuesAreMeasurementsOnlyWhenPrimed(double raw, double? expected) => Assert.Equal(expected, RemoteControlRules.PrimedDbfs(raw));

    [Fact]
    public void SourceScopeFramingOnlyReachesStoredRoutesInVisibleScenes()
    {
        var host = new SourceRoute { Id = "h", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 1 };
        var other = new SourceRoute { Id = "o", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 2 };
        var stored = new Dictionary<string, IReadOnlyList<SourceRoute>>
        {
            ["interview"] = [host, other],
            ["panel"] = [new SourceRoute { Id = "p", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 1 }],
            ["multiview-solo-a"] = [new SourceRoute { Id = "s", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 1 }],
        };
        var hits = RemoteControlRules.SameSourceRoutes(stored, "slot:1").Select(h => h.SceneId + "/" + h.Route.Id).ToArray();
        Assert.Equal(["interview/h", "panel/p"], hits);
    }

    [Fact]
    public void TrimIsRefusedWholeBecauseThereIsOneGainStage()
    {
        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\",\"faderDb\":0,\"trimDb\":3}"), out var error));
        Assert.Equal("trimDb is not available: the mixer has one gain stage (faderDb).", error);
    }

    [Fact]
    public void StripStateReportsFaderAndNullTrimAndLocksShareAudio()
    {
        var mix = new ParticipantAudioMix { ParticipantId = "p1", OutputLevel = 40, GainDb = 0, NoiseSuppression = false, Status = "native-pcm", ManualGainDb = -6, Pan = 0.25, Solo = true, Muted = true };
        Assert.Equal(new ControlAudioStripState("p1", "Lena", -6, true, true, 0.25, null, false), RemoteControlRules.Strip(mix, "Lena"));
        Assert.True(RemoteControlRules.IsLockedAudio("share:16778240"));
        Assert.False(RemoteControlRules.IsLockedAudio("16778240"));
        // #1577: a media strip carries its clip's audio status to remote A1 pages.
        var media = new ParticipantAudioMix { ParticipantId = "media", OutputLevel = 0, GainDb = 0, NoiseSuppression = false, Status = "native-pcm" };
        Assert.Equal("converting", RemoteControlRules.Strip(media, "Media", "converting").AudioStatus);
        Assert.Null(RemoteControlRules.Strip(media, "Media").AudioStatus);
    }

    // ---- #1469 -------------------------------------------------------------------------------------

    [Fact]
    public void MetersCarryTheCoresRmsAndPeakAndNullWhenNotMeasured()
    {
        var native = new NativeMediaCoreParticipantAudioChannel { ParticipantId = "p1", Status = "native-pcm", RmsDbfs = -21.5, PeakDbfs = -9.25 };
        var merged = CoreVideoPro.WinUI.ViewModels.StudioViewModel.MergeNativeAudioChannel(native, null, sourceMuted: false);
        var meter = RemoteControlRules.StripMeter(merged);
        Assert.Equal(-21.5, meter.RmsDbfs);
        Assert.Equal(-9.25, meter.PeakDbfs);
        Assert.Null(meter.LufsM);
        Assert.Null(meter.LufsS);
        Assert.Null(meter.TruePeakDbfs);

        var waiting = CoreVideoPro.WinUI.ViewModels.StudioViewModel.BuildWaitingForPcmAudioMixChannel("p2", null);
        var none = RemoteControlRules.StripMeter(waiting);
        Assert.Null(none.RmsDbfs);
        Assert.Null(none.PeakDbfs);
    }

    // ---- audio.monitor.source.set ------------------------------------------------------------------

    [Fact]
    public void MonitorSourceIsProgramAKnownBusAPflOfAStripOrRefused()
    {
        string[] buses = ["master", "mon", "aux-1", "aux-2"];
        string[] strips = ["p1", "media"];
        Assert.Equal(MonitorSourceChoice.Program, RemoteControlRules.ParseMonitorSourceChoice(Obj("{\"source\":\"pgm\"}"), buses, strips, out var error));
        Assert.Null(error);
        Assert.Equal(new MonitorSourceChoice("aux-2", null), RemoteControlRules.ParseMonitorSourceChoice(["aux-2"], buses, strips, out error));
        Assert.Equal(new MonitorSourceChoice(null, "p1"), RemoteControlRules.ParseMonitorSourceChoice(Obj("{\"source\":\"pfl:p1\"}"), buses, strips, out error));
        Assert.Null(error);
        Assert.Null(RemoteControlRules.ParseMonitorSourceChoice(Obj("{\"source\":\"pfl:p9\"}"), buses, strips, out error));
        Assert.Equal("No mixer strip for 'p9'.", error);
        Assert.Null(RemoteControlRules.ParseMonitorSourceChoice(Obj("{\"source\":\"pfl:\"}"), buses, strips, out error));
        Assert.Equal("pfl:<sourceId> needs a source id.", error);
        Assert.Null(RemoteControlRules.ParseMonitorSourceChoice(["aux-9"], buses, strips, out error));
        Assert.Equal("Unknown monitor source 'aux-9'.", error);
        Assert.Equal("pgm", RemoteControlRules.MonitorSource(null));
        Assert.Equal("aux-1", RemoteControlRules.MonitorSource("aux-1"));
        Assert.Equal("pfl:p1", RemoteControlRules.MonitorSource("aux-1", "p1")); // PFL outranks the listened bus
    }

    // (f) A remote pfl:<id> is the engine's monitor-only tap. Solo restricts the whole mix, Program included, so the
    // remote monitor path must never reach it: neither the action handler nor the view-model's monitor methods name it.
    [Fact]
    public void RemotePflGoesToTheEngineTapAndNeverInvokesSolo()
    {
        var surface = ReadShell("Services", "StudioControlSurface.cs");
        var handler = Between(surface, "case \"audio.monitor.source.set\":", "case \"audio.masterLimiter.set\":");
        Assert.Contains("ParseMonitorSourceChoice", handler, StringComparison.Ordinal);
        Assert.Contains("_vm.SetMonitorSource(choice)", handler, StringComparison.Ordinal);
        // Owner ruling 2026-12-19: a remote client drives the remote monitor bus, the local operator the local monitor.
        Assert.Contains("if (IsRemoteClient(client)) _vm.SetRemoteMonitorSource(choice);", handler, StringComparison.Ordinal);
        Assert.DoesNotContain(".Solo", handler, StringComparison.Ordinal);
        Assert.DoesNotContain("ApplyAudioStripChange", handler, StringComparison.Ordinal);

        var vm = ReadShell("ViewModels", "StudioViewModel.RemoteControl.cs");
        var monitor = Between(vm, "// ---- A1 monitor", "// ---- framing");
        Assert.Contains("AudioMonitorPflSourceId = pfl;", monitor, StringComparison.Ordinal);
        Assert.DoesNotContain("Solo", monitor.Replace("Solo is never", "", StringComparison.Ordinal)
            .Replace("never Solo", "", StringComparison.Ordinal), StringComparison.Ordinal);

        // The core command it rides is the routing matrix's monitorPflSourceId, never the mix command's solo flag.
        var studio = ReadShell("ViewModels", "StudioViewModel.cs");
        Assert.Contains("AudioMonitorPflSourceId = AudioMonitorPflSourceId,", studio, StringComparison.Ordinal);
    }

    [Fact]
    public void OnlyARequestWithARemoteClientIsRemote()
    {
        Assert.False(StudioControlSurface.IsRemoteClient(null));
        Assert.False(StudioControlSurface.IsRemoteClient(ControlClient.Local));
        Assert.True(StudioControlSurface.IsRemoteClient(new ControlClient("inv-a1", "A1", "a1")));
    }

    // The remote monitor bus's own selection must never reach the local monitor's fields, and the local path never
    // writes rmon's: the two setters share no state.
    [Fact]
    public void RemoteAndLocalMonitorSelectionsAreSeparateState()
    {
        var vm = ReadShell("ViewModels", "StudioViewModel.RemoteControl.cs");
        var remote = Between(vm, "internal void SetRemoteMonitorSource(", "/// <summary><c>state.remoteMonitor</c>");
        Assert.DoesNotContain("AudioMonitorPflSourceId", remote, StringComparison.Ordinal);
        Assert.DoesNotContain("SetMonitorListenBus", remote, StringComparison.Ordinal);
        Assert.DoesNotContain("AudioRoutingMatrix", remote, StringComparison.Ordinal);
        var local = Between(vm, "internal void SetMonitorSource(", "/// <summary>Null busId = Program");
        Assert.DoesNotContain("_remoteMonitor", local, StringComparison.Ordinal);
        Assert.DoesNotContain("RemoteMonitorSelection", local, StringComparison.Ordinal);
        Assert.Equal("pfl:p1", RemoteControlRules.MonitorSource("aux-1", "p1"));
    }

    // Review item 1: a PFL whose strip has gone is stale only after the grace period (rows churn during rebuilds).
    [Fact]
    public void APflIsStaleOnlyAfterItsStripHasBeenGoneForTheGrace()
    {
        var guard = new PflPresenceGuard();
        string[] strips = ["p1"];
        string[] none = [];
        Assert.False(guard.IsStale("p1", strips, 0));
        Assert.False(guard.IsStale("p1", none, 100));                          // gone: the clock starts
        Assert.False(guard.IsStale("p1", strips, 500));                        // back during a rebuild: reset
        Assert.False(guard.IsStale("p1", none, 1000));
        Assert.False(guard.IsStale("p1", none, 1000 + PflPresenceGuard.GraceMs - 1));
        Assert.True(guard.IsStale("p1", none, 1000 + PflPresenceGuard.GraceMs));
        Assert.False(guard.IsStale(null, none, 9999));                         // no PFL: never stale
    }

    // Review item 5: pflLive pushes state when it settles, never per flap; losing the PFL is reported at once.
    [Fact]
    public void PflLiveIsReportedWhenItSettlesAndNeverPerFlap()
    {
        var live = new PflLiveDebouncer();
        Assert.False(live.Observe("p1", true, 0));
        Assert.False(live.Observe("p1", false, 100));                          // flap: candidate restarts
        Assert.False(live.Observe("p1", true, 150));
        Assert.False(live.Observe("p1", true, 150 + PflLiveDebouncer.SettleMs - 1));
        Assert.True(live.Observe("p1", true, 150 + PflLiveDebouncer.SettleMs));
        Assert.True(live.Reported);
        Assert.False(live.Observe("p1", true, 1000));
        Assert.True(live.Observe(null, null, 1001));                           // PFL cleared: immediate
        Assert.Null(live.Reported);
    }

    // Verification item 3: after a PFL moves from A to B, A's value is never reported for B.
    [Fact]
    public void PflLiveFollowsTheSourceItWasMeasuredFor()
    {
        var live = new PflLiveDebouncer();
        live.Observe("a", true, 0);
        Assert.True(live.Observe("a", true, PflLiveDebouncer.SettleMs));
        Assert.True(live.Reported);
        Assert.True(live.Observe("b", false, 1000));                           // moved: A's value is withdrawn at once
        Assert.Null(live.Reported);
        Assert.Equal("b", live.SourceId);
        Assert.False(live.Observe("b", false, 1000 + PflLiveDebouncer.SettleMs - 1));
        Assert.True(live.Observe("b", false, 1000 + PflLiveDebouncer.SettleMs));
        Assert.False(live.Reported);
        Assert.Null(RemotePflLiveRule.ForState("a", live, meterFramesFresh: true)); // measured for b, not a
        Assert.False(RemotePflLiveRule.ForState("b", live, meterFramesFresh: true));
    }

    // Verification item 2: pflLive is null while no meter frame flows (core died or restarting) and after a Clear.
    [Fact]
    public void PflLiveIsNullWithoutFreshMeterFramesAndAfterReset()
    {
        var live = new PflLiveDebouncer();
        live.Observe("p1", true, 0);
        live.Observe("p1", true, PflLiveDebouncer.SettleMs);
        Assert.True(RemotePflLiveRule.ForState("p1", live, meterFramesFresh: true));
        Assert.Null(RemotePflLiveRule.ForState("p1", live, meterFramesFresh: false));
        Assert.Null(RemotePflLiveRule.ForState(null, live, meterFramesFresh: true));
        Assert.True(live.Reset());
        Assert.Null(RemotePflLiveRule.ForState("p1", live, meterFramesFresh: true));
        var vm = ReadShell("ViewModels", "StudioViewModel.RemoteControl.cs");
        Assert.Contains("_bridge.AudioMeters.Cleared += OnAudioMetersCleared;", vm, StringComparison.Ordinal);
        Assert.Contains("_remotePflLive.ForState(pfl, fresh)", vm, StringComparison.Ordinal);
    }

    // Verification item 2 (behaviour): a remote PFL reported live, then the core's frames STOP without a restart. The
    // feed notices on the timer's clock and the tracker the view-model wires to WentStale forgets: pflLive goes null.
    [Fact]
    public void PflLiveBecomesUnknownWhenMeterFramesStopWithoutARestart()
    {
        var feed = new CoreVideoPro.MediaCore.Services.AudioMeterFeed();
        var tracker = new RemotePflLiveTracker();
        var pushes = 0;
        feed.WentStale += () => { if (tracker.Reset()) pushes++; };   // the view-model's OnAudioMetersCleared
        var t0 = System.Diagnostics.Stopwatch.GetTimestamp();
        long At(double ms) => t0 + (long)(ms * System.Diagnostics.Stopwatch.Frequency / 1000.0);
        CoreAudioMetersEvent Frame(long seq) => new(seq, 38, [], [], "pfl:p1", "p1", true);
        feed.Publish(Frame(1), At(0));
        tracker.OnFrame("p1", true, 0);
        feed.Publish(Frame(2), At(300));
        tracker.OnFrame("p1", true, 300);
        Assert.True(tracker.ForState("p1", meterFramesFresh: feed.Read(TimeSpan.FromMilliseconds(60), At(300)) is not null));
        Assert.False(feed.CheckStale(At(700)));                         // 400 ms since the last frame
        Assert.True(feed.CheckStale(At(900)));                          // 600 ms: stale
        Assert.Equal(1, pushes);                                        // pflLive changed: state is pushed
        Assert.Null(tracker.ForState("p1", meterFramesFresh: true));    // and it reads unknown, not true
    }

    // Verification item 4: the tracker is safe across the stdout reader (frames), ProfileChanged / the timer (resets)
    // and the UI thread (reads): the reported value never appears without the source it was measured for.
    [Fact]
    public async Task PflLiveTrackerIsConsistentAcrossThreads()
    {
        var tracker = new RemotePflLiveTracker();
        var stop = DateTime.UtcNow.AddMilliseconds(400);
        var violations = 0;
        var frames = Task.Run(() =>
        {
            for (long ms = 0; DateTime.UtcNow < stop; ms += 50)
                tracker.OnFrame(ms % 1000 < 500 ? "a" : "b", ms % 300 < 150, ms);
        });
        var resets = Task.Run(() => { while (DateTime.UtcNow < stop) tracker.Reset(); });
        var reads = Task.Run(() =>
        {
            while (DateTime.UtcNow < stop)
            {
                var (source, reported) = tracker.Current;
                if (reported is not null && source is null) Interlocked.Increment(ref violations);
            }
        });
        await Task.WhenAll(frames, resets, reads);
        Assert.Equal(0, violations);
    }

    // Verification item 1: the surface's meter revision follows the fast feed's revision.
    [Fact]
    public void MeterRevisionFollowsTheFastFeed()
    {
        var vm = ReadShell("ViewModels", "StudioViewModel.RemoteControl.cs");
        Assert.Contains("(_bridge.LastSnapshot, _audioMixChannels, _bridge.AudioMeters.Revision)", vm, StringComparison.Ordinal);
        var surface = ReadShell("Services", "StudioControlSurface.cs");
        Assert.Contains("feedRevision != _meterFeedRevision", surface, StringComparison.Ordinal);
        Assert.Contains("return _vm.MeterReading() with { Revision = _meterRevision };", surface, StringComparison.Ordinal);
    }

    // Final verification item 1: the local PFL banner is in a row SHARED by the SHOW, ROUTING and SETUP panels, so it is
    // visible in SHOW (the default mode). The page's XAML is loaded as a tree: the banner's only visibility condition is
    // the PFL itself (no mode flag on it or any ancestor), and every mode panel sits below it.
    [Fact]
    public void TheLocalPflBannerIsVisibleInEveryAudioModeIncludingShow()
    {
        var doc = System.Xml.Linq.XDocument.Parse(ReadShell("Views", "AudioPage.xaml"));
        System.Xml.Linq.XNamespace x = "http://schemas.microsoft.com/winfx/2006/xaml";
        var banner = doc.Descendants().Single(e => (string?)e.Attribute(x + "Name") == "LocalPflBanner");
        foreach (var node in banner.AncestorsAndSelf())
        {
            var visibility = (string?)node.Attribute("Visibility") ?? "";
            foreach (var mode in new[] { "IsAudioShowMode", "IsAudioRoutingSurface", "IsAudioSetupMode" })
                Assert.DoesNotContain(mode, visibility, StringComparison.Ordinal);
        }
        Assert.Contains("ViewModel.IsLocalPflActive", (string?)banner.Attribute("Visibility") ?? "", StringComparison.Ordinal);
        var root = banner.Parent!;
        Assert.Equal("0", (string?)banner.Attribute("Grid.Row"));
        foreach (var mode in new[] { "IsAudioShowMode", "IsAudioRoutingSurface", "IsAudioSetupMode" })
        {
            var panel = root.Elements().Single(e => ((string?)e.Attribute("Visibility") ?? "").Contains(mode, StringComparison.Ordinal));
            Assert.Equal("1", (string?)panel.Attribute("Grid.Row"));   // below the shared banner row, never covering it
        }
        Assert.Contains(banner.Descendants(), e => (string?)e.Attribute("Click") == "OnClearLocalPflClicked");
    }

    // Verification item 6: a local PFL is visible on the Audio page with a Clear (LAN Companion can set it).
    [Fact]
    public void TheAudioPageShowsAndClearsALocalPfl()
    {
        var xaml = ReadShell("Views", "AudioPage.xaml");
        Assert.Contains("Visibility=\"{x:Bind ViewModel.IsLocalPflActive, Mode=OneWay, Converter={StaticResource BoolToVis}}\"", xaml, StringComparison.Ordinal);
        Assert.Contains("Text=\"{x:Bind ViewModel.LocalPflLabel, Mode=OneWay}\"", xaml, StringComparison.Ordinal);
        Assert.Contains("Click=\"OnClearLocalPflClicked\"", xaml, StringComparison.Ordinal);
        Assert.Contains("private void OnClearLocalPflClicked(object sender, RoutedEventArgs e) => ViewModel?.ClearLocalPfl();",
            ReadShell("Views", "AudioPage.xaml.cs"), StringComparison.Ordinal);
        var vm = ReadShell("ViewModels", "StudioViewModel.RemoteControl.cs");
        Assert.Contains("OnPropertyChanged(nameof(IsLocalPflActive));", vm, StringComparison.Ordinal);
    }

    // Review items 1, 5, 6: the wiring the pure rules rely on.
    [Fact]
    public void PflUpkeepAndOneMeterReadAreWired()
    {
        var vm = ReadShell("ViewModels", "StudioViewModel.RemoteControl.cs");
        Assert.Contains("AudioRoutingMatrix.ListeningChanged += OnLocalListenChanged;", vm, StringComparison.Ordinal);
        Assert.Contains("_bridge.AudioMeters.Published += OnAudioMetersPublished;", vm, StringComparison.Ordinal);
        Assert.Contains("RunOnUiThread(() => RemoteMonitorPflLive = reported);", vm, StringComparison.Ordinal);
        var reading = Between(vm, "internal ControlMeterReading MeterReading()", "private IReadOnlyList<ControlBusMeter> SnapshotBusMeters()");
        Assert.Equal(1, reading.Split("_bridge.AudioMeters.Read(").Length - 1);
        var surface = ReadShell("Services", "StudioControlSurface.cs");
        Assert.Equal(1, surface.Split("_vm.MeterReading()").Length - 1); // ReadMeters projects ONE read
        Assert.Contains("nameof(StudioViewModel.RemoteMonitorPflLive)", surface, StringComparison.Ordinal);
        Assert.Contains("InitializeMonitorPflUpkeep();", ReadShell("ViewModels", "StudioViewModel.cs"), StringComparison.Ordinal);
        Assert.Contains("DisposeMonitorPflUpkeep();", ReadShell("ViewModels", "StudioViewModel.SyncOwnership.cs"), StringComparison.Ordinal);
    }

    // Review item 9: each doc comment sits on its own declaration.
    [Fact]
    public void DocCommentsSitOnTheirOwnDeclarations()
    {
        var rules = ReadShell("Services", "RemoteControlRules.cs");
        Assert.Contains("/// <summary>A parsed <c>scene.route.framing.set</c>.</summary>\npublic sealed record RouteFramingRequest(",
            rules.Replace("\r\n", "\n"), StringComparison.Ordinal);
        Assert.DoesNotContain("</summary>\n/// <summary>", rules.Replace("\r\n", "\n"), StringComparison.Ordinal);
        var vm = ReadShell("ViewModels", "StudioViewModel.RemoteControl.cs");
        Assert.DoesNotContain("pre-fader peak, RMS", vm, StringComparison.Ordinal);
    }

    private static string Between(string text, string start, string end)
    {
        var from = text.IndexOf(start, StringComparison.Ordinal);
        Assert.True(from >= 0, $"missing '{start}'");
        var to = text.IndexOf(end, from + start.Length, StringComparison.Ordinal);
        Assert.True(to > from, $"missing '{end}' after '{start}'");
        return text[from..to];
    }

    private static string ReadShell(params string[] parts)
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(new[] { directory.FullName, "native-shell", "CoreVideoPro.WinUI" }.Concat(parts).ToArray());
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }
        throw new FileNotFoundException($"Could not locate {string.Join("/", parts)} from the test output directory.");
    }

    [Fact]
    public void FastStripMetersCarryEveryMeasuredFieldAndNullsForAnUnmeteredStrip()
    {
        var meter = RemoteControlRules.StripMeter("p1", new CoreAudioMeterReading("p1", -12, -15, -23.5, -24, null, -11.75, -6, -9));
        Assert.Equal(new ControlStripMeter("p1", -12, -15, -23.5, -24, -11.75, -6, -9), meter);
        Assert.Equal(new ControlStripMeter("p2", null, null, null, null, null), RemoteControlRules.StripMeter("p2", null));
        Assert.Equal(new ControlBusMeter("master", -10, -13, -14, -14.5, -14.25, -9.5),
            RemoteControlRules.BusMeter(new CoreAudioMeterReading("master", -10, -13, -14, -14.5, -14.25, -9.5)));
    }

    [Theory]
    [InlineData(1.0, 0.0)]
    [InlineData(0.5, -6.0)]
    [InlineData(0.0, null)]
    public void MonitorVolumeIsDbOrNull(double volume, double? db) => Assert.Equal(db, RemoteControlRules.VolumeDb(volume));

    // ---- inputs ------------------------------------------------------------------------------------

    [Fact]
    public void TallyIsProgramBeforePreviewAndMatchesBareZoomIds()
    {
        var program = new HashSet<string> { "16778240", "capture:cam-1" };
        var preview = new HashSet<string> { "16778240", "16779264" };
        Assert.Equal(ControlTally.Program, RemoteControlRules.InputTally("zoom:16778240", program, preview));
        Assert.Equal(ControlTally.Preview, RemoteControlRules.InputTally("zoom:16779264", program, preview));
        Assert.Equal(ControlTally.Program, RemoteControlRules.InputTally("capture:cam-1", program, preview));
        Assert.Equal(ControlTally.None, RemoteControlRules.InputTally("media:clip", program, preview));
        Assert.Equal(ControlTally.None, RemoteControlRules.InputTally(null, program, preview));
    }

    [Fact]
    public void SlotIsAnObjectOrAScalarFrom1To16()
    {
        Assert.Equal(3, RemoteControlRules.ParseSlot(Obj("{\"slot\":3}"), out _));
        Assert.Equal(16, RemoteControlRules.ParseSlot([16L], out _));
        Assert.Null(RemoteControlRules.ParseSlot(Obj("{\"slot\":17}"), out var error));
        Assert.Equal("slot must be 1-16.", error);
        Assert.Null(RemoteControlRules.ParseSlot(Obj("{}"), out error));
    }

    // ---- scene.tiles.crop.set ----------------------------------------------------------------------

    [Fact]
    public void TilesCropRequestChecksTheEditorRange()
    {
        var ok = RemoteControlRules.ParseTilesCrop(Obj("{\"sceneId\":\"wall\",\"sourceId\":\"zoom:42\",\"cropLeft\":12.5,\"cropRight\":4}"), out var error);
        Assert.Null(error);
        Assert.Equal(new TilesCropRequest("wall", "zoom:42", 12.5, 4), ok);
        Assert.Null(RemoteControlRules.ParseTilesCrop(Obj("{\"sceneId\":\"wall\",\"sourceId\":\"zoom:42\",\"cropLeft\":46,\"cropRight\":0}"), out error));
        Assert.Equal("cropLeft and cropRight must each be 0 to 45.", error);
        Assert.Null(RemoteControlRules.ParseTilesCrop(Obj("{\"sceneId\":\"wall\",\"sourceId\":\"zoom:42\",\"cropLeft\":-1,\"cropRight\":0}"), out error));
        Assert.Null(RemoteControlRules.ParseTilesCrop(Obj("{\"sceneId\":\"wall\",\"sourceId\":\"zoom:42\",\"cropLeft\":1}"), out error));
        Assert.Equal("cropLeft and cropRight are required.", error);
        Assert.Null(RemoteControlRules.ParseTilesCrop(Obj("{\"sceneId\":\"wall\",\"cropLeft\":1,\"cropRight\":1}"), out error));
        Assert.Equal("sourceId is required.", error);
        Assert.Null(RemoteControlRules.ParseTilesCrop(Obj("{\"sourceId\":\"zoom:42\",\"cropLeft\":1,\"cropRight\":1}"), out error));
        Assert.Equal("sceneId is required.", error);
    }

    [Fact]
    public void TilesCropKeepsThePinAndOrder()
    {
        var pinned = new TilesMemberOverride { Rect = new NormalizedCanvasRect { X = 0.1, Y = 0, Width = 0.4, Height = 1 }, Z = 3, CropLeftPercent = 1 };
        var cropped = RemoteControlRules.WithCrop(pinned, 10, 5);
        Assert.Equal((10.0, 5.0, 3), (cropped.CropLeftPercent, cropped.CropRightPercent, cropped.Z));
        Assert.Equal(0.4, cropped.Rect!.Width);
        Assert.Equal(1, pinned.CropLeftPercent); // the stored value is replaced, never edited in place
        var fresh = RemoteControlRules.WithCrop(null, 8, 0);
        Assert.Null(fresh.Rect); // a crop never pins an auto-placed member
        Assert.Null(fresh.Z);
    }

    // ---- framing -----------------------------------------------------------------------------------

    [Fact]
    public void FramingRequestChecksTheContractRanges()
    {
        var ok = RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"interview\",\"routeIndex\":1,\"scale\":1.4,\"offsetX\":0.1,\"offsetY\":-0.2,\"glideMs\":800,\"scope\":\"source\"}"), out var error);
        Assert.Null(error);
        Assert.Equal(new RouteFramingRequest("interview", 1, null, 1.4, 0.1, -0.2, 800, true), ok);
        Assert.False(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"routeIndex\":0,\"scale\":1,\"offsetX\":0,\"offsetY\":0}"), out _)!.SourceScope);

        Assert.Null(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"routeIndex\":0,\"scale\":0.5,\"offsetX\":0,\"offsetY\":0}"), out error));
        Assert.Equal("scale must be 1 to 4.", error);
        Assert.Null(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"routeIndex\":0,\"scale\":2,\"offsetX\":1.5,\"offsetY\":0}"), out error));
        Assert.Equal("offsetX and offsetY must be -1 to 1.", error);
        Assert.Null(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"routeIndex\":0,\"scale\":2,\"offsetX\":0,\"offsetY\":0,\"glideMs\":4000}"), out error));
        Assert.Equal("glideMs must be 0-3000.", error);
        Assert.Null(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"scale\":2,\"offsetX\":0,\"offsetY\":0}"), out error));
        Assert.Equal("routeIndex (or routeId) is required.", error);
        Assert.Null(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"routeIndex\":0,\"scale\":2,\"offsetX\":0,\"offsetY\":0,\"scope\":\"show\"}"), out error));
        Assert.Equal("scope must be scene or source.", error);
    }

    [Fact]
    public void ApplyingFramingWritesTheRouteFieldsAndKeepsThemThroughNormalization()
    {
        var route = new SourceRoute { Id = "r", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 2 };
        Assert.True(RemoteControlRules.ApplyFraming(route, 1.5, 0.25, -0.333));
        Assert.Equal((1.5, 0.25, -0.33), (route.SourceScale, route.SourceOffsetX, route.SourceOffsetY));
        Assert.True(route.SourceFramingModified);
        Assert.False(RemoteControlRules.ApplyFraming(route, 1.5, 0.25, -0.33)); // unchanged
        Assert.True(RemoteControlRules.ApplyFraming(route, 1, 0, 0));
        Assert.False(route.SourceFramingModified); // back to the default framing
    }

    [Fact]
    public void RoutesAreFoundByIndexOrIdAndMatchedBySource()
    {
        var a = new SourceRoute { Id = "a", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 3 };
        var b = new SourceRoute { Id = "b", Mode = SourceRouteMode.ActiveSpeaker };
        var routes = new[] { a, b };
        Assert.Same(b, RemoteControlRules.FindRoute(routes, new RouteFramingRequest("s", 1, null, 1, 0, 0, null, false)));
        Assert.Same(a, RemoteControlRules.FindRoute(routes, new RouteFramingRequest("s", null, "a", 1, 0, 0, null, false)));
        Assert.Null(RemoteControlRules.FindRoute(routes, new RouteFramingRequest("s", 5, null, 1, 0, 0, null, false)));
        Assert.Equal("slot:3", RemoteControlRules.RouteSourceKey(a));
        Assert.Null(RemoteControlRules.RouteSourceKey(b)); // follows a speaker: no fixed source
    }

    [Fact]
    public void RouteStateCarriesTheBoxFramingAndSource()
    {
        var route = new SourceRoute { Id = "r", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 2, SourceScale = 1.5, SourceOffsetX = 0.1,
            CanvasRect = new NormalizedCanvasRect { X = 0.5, Y = 0, Width = 0.5, Height = 1 } };
        var state = RemoteControlRules.RouteState(1, route, RemoteControlRules.RouteSourceId(route, slot => slot == 2 ? "zoom:77" : null), 800);
        Assert.Equal(new ControlSceneRouteState(1, "r", "zoom:77", 0.5, 0, 0.5, 1, 1.5, 0.1, 0, 800), state);
        Assert.Equal("zoom:42", RemoteControlRules.RouteSourceId(new SourceRoute { Id = "f", Mode = SourceRouteMode.Fixed, ParticipantId = "42" }, _ => null));
        Assert.Equal("media:clip", RemoteControlRules.RouteSourceId(new SourceRoute { Id = "m", Mode = SourceRouteMode.Fixed, ParticipantId = "media:clip" }, _ => null));
        Assert.Null(RemoteControlRules.RouteSourceId(new SourceRoute { Id = "s", Mode = SourceRouteMode.ActiveSpeaker }, _ => null));
        Assert.Null(RemoteControlRules.RouteState(0, new SourceRoute { Id = "n" }, null, null).X);
    }

    // ---- placement (state.scenes[].placed) -------------------------------------------------------------

    private static NativeMediaCorePlacedBox Drawn(string layerId, string sourceId, int order, double x, double w, double cropLeft = 0, double cropRight = 0) =>
        new() { LayerId = layerId, SourceId = sourceId, Order = order, X = x, Y = 0.25, W = w, H = 0.5, CropLeftPercent = cropLeft, CropRightPercent = cropRight };

    [Fact]
    public void PlacedMapsRouteLayersToTheirRouteIndexAndTilesToMembers()
    {
        var routes = new[] { new SourceRoute { Id = "a" }, new SourceRoute { Id = "b" } };
        var preview = new NativeMediaCorePlacement
        {
            SceneId = "pvw",
            Boxes =
            [
                Drawn("route:b", "zoom:2", 5, 0.5, 0.48),
                Drawn("route:a", "zoom:1", 1, 0.01, 0.48123456),
                Drawn("route:gone", "zoom:9", 2, 0, 1),        // the shell no longer stores it: never framed by a wrong index
                Drawn("tile:zoom:7", "zoom:7", 3, 0.2, 0.3, 12.5, 4),
                Drawn("background:x", "media:bg", 0, 0, 1),     // not a route or a member
            ],
        };
        var placed = RemoteControlRules.Placed("pvw", preview, null, routes)!;
        Assert.Equal(["route:a", "tile:zoom:7", "route:b"], placed.Select(p => p.LayerId)); // draw order, last on top
        Assert.Equal(new ControlPlacedBox("route", 0, "route:a", "zoom:1", 0.01, 0.25, 0.4812, 0.5, 0, 0), placed[0]);
        Assert.Equal(new ControlPlacedBox("tile", null, "tile:zoom:7", "zoom:7", 0.2, 0.25, 0.3, 0.5, 12.5, 4), placed[1]);
        Assert.Equal(1, placed[2].RouteIndex);
    }

    [Fact]
    public void PlacedPrefersPreviewThenProgramAndIsNullOffAir()
    {
        var routes = new[] { new SourceRoute { Id = "a" } };
        var preview = new NativeMediaCorePlacement { SceneId = "s", Boxes = [Drawn("route:a", "zoom:1", 0, 0.1, 0.5)] };
        var program = new NativeMediaCorePlacement { SceneId = "s", Boxes = [Drawn("route:a", "zoom:1", 0, 0.3, 0.5)] };
        Assert.Equal(0.1, RemoteControlRules.Placed("s", preview, program, routes)![0].X);
        Assert.Equal(0.3, RemoteControlRules.Placed("s", null, program, routes)![0].X);
        Assert.Null(RemoteControlRules.Placed("other", preview, program, routes));
        Assert.Null(RemoteControlRules.Placed("s", null, null, routes)); // an older core reports none: never invented
    }

    [Fact]
    public void SamePlacementComparesBoxesByValue()
    {
        ControlSceneSummary Scene(double x) => new("s", "S", "", [], [new ControlPlacedBox("tile", null, "tile:z", "z", x, 0, 0.5, 0.5, 0, 0)]);
        Assert.True(RemoteControlRules.SamePlacement([Scene(0.1)], [Scene(0.1)]));
        Assert.False(RemoteControlRules.SamePlacement([Scene(0.1)], [Scene(0.2)]));
        Assert.False(RemoteControlRules.SamePlacement(null, [Scene(0.1)]));
        Assert.True(RemoteControlRules.SamePlacement([new("s", "S", "")], [new("s", "S", "")]));
    }

    // ---- Q&A ---------------------------------------------------------------------------------------

    private static GraphicsPlaylistRow QaRow(GraphicsQuestionQueue? queue = null, string onRow = "", string asker = "") => new()
    {
        Id = "qa", Kind = "title", Name = "Q&A question", Feed = GraphicsPlaylistRow.QuestionFeed, Questions = queue,
        Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal)
        {
            [GraphicsPlaylistEntry.NameVariable] = JsonSerializer.SerializeToElement(onRow),
            [GraphicsPlayoutService.AskerField] = JsonSerializer.SerializeToElement(asker),
        },
    };

    [Fact]
    public void LocalQueueQuestionsAreApprovedWithCurrentAndNext()
    {
        var (queue, _) = GraphicsQuestionQueue.Empty.Add([new("Ada", "First?"), new(null, "Second?"), new("Bo", "Third?")]);
        queue = queue.Advance().Queue; // pointer on q-1
        var state = RemoteControlRules.Qa(QaRow(queue), usesFeed: false, waiting: null);
        Assert.Equal(["q-1", "q-2", "q-3"], state.Items.Select(i => i.Id));
        Assert.All(state.Items, item => Assert.True(item.Approved));
        Assert.Equal("Ada", state.Items[0].Who);
        Assert.Equal("q-1", state.CurrentId);
        Assert.Equal("q-2", state.NextId);
        Assert.Equal(new ControlQaItem("q-1", "First?", "Ada", true), state.Current);
    }

    [Fact]
    public void AMukanaQuestionWaitsUnapprovedBesideTheRowsQuestion()
    {
        var waiting = GraphicsFeedQuestion.From("Is it live?", "Kim", "Oslo", "");
        var state = RemoteControlRules.Qa(QaRow(onRow: "Earlier question?", asker: "Lee"), usesFeed: true, waiting);
        Assert.Equal(2, state.Items.Count);
        Assert.Equal(new ControlQaItem(RemoteControlRules.RowQuestionId, "Earlier question?", "Lee", true), state.Items[0]);
        Assert.Equal(new ControlQaItem(RemoteControlRules.MukanaQuestionId, "Is it live?", "Kim", false), state.Items[1]);
        Assert.Equal(RemoteControlRules.RowQuestionId, state.CurrentId);
        Assert.Equal(state.Items[0], state.Current);
        Assert.Null(state.NextId);
        Assert.Equal(ControlQaState.Empty, RemoteControlRules.Qa(null, true, waiting));
    }

    [Fact]
    public void QuestionIdIsAnObjectOrAScalar()
    {
        Assert.Equal("q-3", RemoteControlRules.ParseQuestionId(Obj("{\"id\":\"q-3\"}"), true, out _));
        Assert.Equal("q-3", RemoteControlRules.ParseQuestionId(["q-3"], true, out _));
        Assert.Equal("", RemoteControlRules.ParseQuestionId([], false, out var error));
        Assert.Null(error);
        RemoteControlRules.ParseQuestionId([], true, out error);
        Assert.Equal("id is required.", error);
    }
}

/// <summary>Rehearsal 2026-12-20: the TD page drew its own fixed layout over CVP's multiview video, so tap
/// targets, tally and labels did not line up. CVP now reports its multiview geometry in <c>state.multiview</c>.</summary>
public sealed class RemoteMultiviewGeometryTests
{
    private static MultiviewTile Tile(string role, int slot, double x, double y, double w, double h, string sourceId = "", string label = "", string tally = "none") =>
        new() { Role = role, Slot = slot, X = x, Y = y, W = w, H = h, SourceId = sourceId, Label = label, Tally = tally };

    [Fact]
    public void ReportsCanvasSizeAndEveryTileWithShowInputSlots()
    {
        var geometry = RemoteControlRules.MultiviewGeometry(1920, 1080, [
            Tile("pvw", -1, 0.006, 0.006, 0.488, 0.488, label: "Preview", tally: "pvw"),
            Tile("pgm", -2, 0.506, 0.006, 0.488, 0.488, label: "Program", tally: "pgm"),
            Tile("source", 0, 0.006, 0.631, 0.238, 0.238, "zoom:101", "mv1", "pgm"),
            Tile("source", 3, 0.756, 0.631, 0.238, 0.238, "zoom:104", "mv4"),
        ]);
        Assert.NotNull(geometry);
        Assert.Equal(1920, geometry!.Width);
        Assert.Equal(1080, geometry.Height);
        Assert.Equal(4, geometry.Tiles.Count);
        Assert.Equal(new ControlMultiviewTileState("pvw", null, null, "Preview", 0.006, 0.006, 0.488, 0.488, "pvw"), geometry.Tiles[0]);
        Assert.Equal(new ControlMultiviewTileState("source", 1, "zoom:101", "mv1", 0.006, 0.631, 0.238, 0.238, "pgm"), geometry.Tiles[2]);
        Assert.Equal(4, geometry.Tiles[3].Slot);   // core slots are Show Input slot - 1
    }

    [Fact]
    public void NothingRenderedYetIsNullNeverInvented()
    {
        Assert.Null(RemoteControlRules.MultiviewGeometry(0, 0, [Tile("pgm", -2, 0, 0, 0.5, 0.5)]));
        Assert.Null(RemoteControlRules.MultiviewGeometry(1920, 1080, []));
    }

    [Fact]
    public void RectsAreClampedToTheCanvasAndRounded()
    {
        var g = RemoteControlRules.MultiviewGeometry(1920, 1080, [Tile("source", 0, -0.1, 0.12345678, 1.2, 0.5, "zoom:1")])!;
        Assert.Equal(new ControlMultiviewTileState("source", 1, "zoom:1", "", 0, 0.1235, 1, 0.5, "none"), g.Tiles[0]);
    }

    [Fact]
    public void ASourceTileWithoutASlotHasNoSlot()
    {
        var g = RemoteControlRules.MultiviewGeometry(1920, 1080, [Tile("pgm", -2, 0.5, 0, 0.5, 0.5), Tile("source", -1, 0, 0.6, 0.2, 0.2, "zoom:9")])!;
        Assert.Null(g.Tiles[1].Slot);
    }

    [Fact]
    public void AStaleMultiviewIsNullSoPagesFallBackWhenTheCoreStopsDrawing()
    {
        Assert.True(RemoteControlRules.IsMultiviewLive(coreRunning: true, multiviewEnabled: true, textureRestartCount: 2, coreRestartCount: 2));
        Assert.False(RemoteControlRules.IsMultiviewLive(false, true, 2, 2), "core stopped or recovering");
        Assert.False(RemoteControlRules.IsMultiviewLive(true, true, 1, 2), "core restarted: the texture came from the dead core");
        Assert.False(RemoteControlRules.IsMultiviewLive(true, false, 2, 2), "GPU multiview turned off");
        Assert.False(RemoteControlRules.IsMultiviewLive(true, true, -1, 0), "never drawn");
        Assert.Null(RemoteControlRules.MultiviewGeometry(1920, 1080, [Tile("pgm", -2, 0.5, 0, 0.5, 0.5)], live: false));
        Assert.NotNull(RemoteControlRules.MultiviewGeometry(1920, 1080, [Tile("pgm", -2, 0.5, 0, 0.5, 0.5)], live: true));
    }

    [Fact]
    public void FrameRateSurfaceUpdatesNeverRaiseFeedbackOnlyARealGeometryChangeDoes()
    {
        var gate = new MultiviewGeometryGate();
        ControlMultiviewState? Geometry(double x) => RemoteControlRules.MultiviewGeometry(1920, 1080, [Tile("pgm", -2, x, 0, 0.5, 0.5)]);
        Assert.True(gate.Changed(Geometry(0.5)));
        // 60 fps of surface updates for 5 s, each a freshly built but identical geometry: no feedback, so the
        // 150 ms debounce is never restarted and other feedback is never starved.
        for (var i = 0; i < 300; i++) Assert.False(gate.Changed(Geometry(0.5)));
        Assert.False(gate.Changed(Geometry(0.50001)), "a change below the 4-decimal rounding is no change");
        Assert.True(gate.Changed(Geometry(0.506)));
        Assert.True(gate.Changed(null), "the multiview stopped: pages must hear it");
        Assert.False(gate.Changed(null));
    }

    [Fact]
    public void SerializesAsStateMultiviewInCamelCase()
    {
        var state = ControlState.Empty with { Multiview = RemoteControlRules.MultiviewGeometry(1920, 1080, [Tile("pgm", -2, 0.5, 0, 0.5, 0.5, label: "Program", tally: "pgm")]) };
        var json = JsonSerializer.Serialize(state, ControlJson.Options);
        Assert.Contains("\"multiview\":{\"width\":1920,\"height\":1080,\"tiles\":[{\"role\":\"pgm\",\"slot\":null,\"sourceId\":null,\"label\":\"Program\",\"x\":0.5,\"y\":0,\"w\":0.5,\"h\":0.5,\"tally\":\"pgm\"}]}", json);
    }
}
