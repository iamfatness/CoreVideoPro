using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Task 6.6 P2: a Fade to black press is never dropped. It used to pre-read state through a coalescible poll, which
/// is refused whenever any sync is in flight, so the press was never sent and the refusal went to an unbound status.</summary>
public sealed class ProgramBlackoutAdmissionTests
{
    /// <summary>A core whose sync slot can be held by "another sync". The poll is refused while the slot is busy, exactly like
    /// <c>MediaCoreSyncScheduler.TryPollAsync</c>; the stop lane waits for the slot.</summary>
    private sealed class BusyCore : IProgramBlackoutCore
    {
        public readonly SemaphoreSlim Slot = new(1, 1);
        public readonly List<bool> Sent = [];
        public int PollCalls;
        public bool Running { get; set; } = true;
        public bool Supported { get; set; } = true;
        public bool Acknowledge { get; set; } = true;
        public Exception? Fail { get; set; }
        public NativeMediaCoreStateSnapshot? LastSnapshot { get; set; } = new() { ProgramBlackout = false };

        public Task<NativeMediaCoreStateSnapshot> PollSnapshotAsync()
        {
            Interlocked.Increment(ref PollCalls);
            if (!Slot.Wait(0)) throw new MediaCoreSyncInFlightException();
            Slot.Release();
            return Task.FromResult(LastSnapshot!);
        }

        public async Task<NativeMediaCoreStateSnapshot> SendOnStopLaneAsync(IReadOnlyList<NativeMediaCoreCommand> commands)
        {
            await Slot.WaitAsync();
            try
            {
                if (Fail is not null) throw Fail;
                var command = Assert.Single(commands);
                Assert.Equal("program-blackout", command.Type);
                var enabled = command.ExtensionData!["enabled"].GetBoolean();
                Assert.Equal(300, command.ExtensionData["durationMs"].GetInt32());
                lock (Sent) Sent.Add(enabled);
                var snapshot = new NativeMediaCoreStateSnapshot
                {
                    ProgramBlackout = Supported ? (Acknowledge ? enabled : !enabled) : null
                };
                LastSnapshot = snapshot;
                return snapshot;
            }
            finally { Slot.Release(); }
        }
    }

    [Fact]
    public async Task FtbAppliesWhileThePollIsAlwaysRefusedAsInFlight()
    {
        var core = new BusyCore();
        await core.Slot.WaitAsync(); // a production sync is in flight for the whole press
        await Assert.ThrowsAsync<MediaCoreSyncInFlightException>(core.PollSnapshotAsync);
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var press = admission.SetAsync(true);
        await Task.Delay(50);
        Assert.False(press.IsCompleted); // waiting its turn, not refused
        core.Slot.Release();
        var result = await press.WaitAsync(TimeSpan.FromSeconds(5));

        Assert.True(result.Ok, result.Error);
        Assert.Equal([true], core.Sent);
        Assert.Equal(1, core.PollCalls); // only the test's own probe of the poll; FTB never polls
        Assert.Null(admission.RefusalNotice);
    }

    [Fact]
    public async Task ToggleReadsTheLastPublishedSnapshot()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = true } };
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var result = await admission.SetAsync(null);

        Assert.True(result.Ok, result.Error);
        Assert.Equal([false], core.Sent);
        Assert.Equal(0, core.PollCalls);
    }

    [Fact]
    public async Task ToggleBeforeAnySnapshotUsesTheConsoleState()
    {
        var core = new BusyCore { LastSnapshot = null };
        var admission = new ProgramBlackoutAdmission(core, () => false);

        Assert.True((await admission.SetAsync(null)).Ok);
        Assert.Equal([true], core.Sent);
    }

    [Fact]
    public async Task SecondPressWhileTheFirstIsInFlightIsQueuedAndResolvesToTheLastIntent()
    {
        var core = new BusyCore();
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false);
        var acknowledged = new List<bool?>();
        admission.Acknowledged += s => acknowledged.Add(s.ProgramBlackout);

        var first = admission.SetAsync(null);  // FTB on
        var second = admission.SetAsync(null); // quick second press: back off
        await Task.Delay(50);
        Assert.Equal(2, admission.Pending);
        Assert.False(first.IsCompleted);
        Assert.False(second.IsCompleted);
        core.Slot.Release();
        var results = await Task.WhenAll(first, second).WaitAsync(TimeSpan.FromSeconds(5));

        Assert.All(results, r => Assert.True(r.Ok, r.Error));
        Assert.Equal([true, false], core.Sent);
        Assert.Equal([true, false], acknowledged);
        Assert.False(core.LastSnapshot!.ProgramBlackout);
        Assert.Equal(0, admission.Pending);
    }

    [Fact]
    public async Task ExplicitSetsAppliedInPressOrder()
    {
        var core = new BusyCore();
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var presses = new[] { admission.SetAsync(true), admission.SetAsync(true), admission.SetAsync(false) };
        core.Slot.Release();
        var results = await Task.WhenAll(presses).WaitAsync(TimeSpan.FromSeconds(5));

        Assert.All(results, r => Assert.True(r.Ok, r.Error));
        Assert.Equal([true, true, false], core.Sent);
        Assert.False(core.LastSnapshot!.ProgramBlackout);
    }

    [Theory]
    [InlineData("offline", "media core is offline")]
    [InlineData("unsupported", "does not support Fade to Black")]
    [InlineData("throws", "pipe closed")]
    [InlineData("unacknowledged", "did not acknowledge")]
    public async Task GenuineRefusalIsVisibleUntilTheNextPressSucceeds(string fault, string expected)
    {
        var core = new BusyCore();
        switch (fault)
        {
            case "offline": core.Running = false; break;
            case "unsupported": core.LastSnapshot = new() { ProgramBlackout = null }; break;
            case "throws": core.Fail = new InvalidOperationException("pipe closed"); break;
            case "unacknowledged": core.Acknowledge = false; break;
        }
        var admission = new ProgramBlackoutAdmission(core, () => false);
        var noticeChanges = 0;
        admission.RefusalNoticeChanged += () => noticeChanges++;

        var refused = await admission.SetAsync(true);

        Assert.False(refused.Ok);
        Assert.Contains(expected, refused.Error);
        Assert.Equal(refused.Error, admission.RefusalNotice);
        Assert.Equal(1, noticeChanges);

        core.Running = true;
        core.Fail = null;
        core.Acknowledge = true;
        core.LastSnapshot = new() { ProgramBlackout = false };
        Assert.True((await admission.SetAsync(true)).Ok);
        Assert.Null(admission.RefusalNotice);
        Assert.Equal(2, noticeChanges);
    }

    [Fact]
    public async Task OperatorCanDismissTheRefusal()
    {
        var core = new BusyCore { Running = false };
        var admission = new ProgramBlackoutAdmission(core, () => false);
        await admission.SetAsync(true);
        Assert.NotNull(admission.RefusalNotice);

        admission.DismissNotice();

        Assert.Null(admission.RefusalNotice);
    }

    [Fact]
    public async Task ARunawayQueueIsRefusedLoudlyNotSilently()
    {
        var core = new BusyCore();
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false);
        var accepted = Enumerable.Range(0, ProgramBlackoutAdmission.MaxQueuedPresses).Select(_ => admission.SetAsync(true)).ToArray();

        var overflow = await admission.SetAsync(false);

        Assert.False(overflow.Ok);
        Assert.Contains("already waiting", overflow.Error);
        core.Slot.Release();
        Assert.All(await Task.WhenAll(accepted).WaitAsync(TimeSpan.FromSeconds(5)), r => Assert.True(r.Ok, r.Error));
    }
}
