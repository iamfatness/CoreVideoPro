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
        public bool FailOnce { get; set; }
        /// <summary>The next N sends are answered with the opposite state (not acknowledged).</summary>
        public int RefuseNext { get; set; }
        private bool TakeRefusal()
        {
            if (RefuseNext <= 0) return false;
            RefuseNext--;
            return true;
        }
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
                if (Fail is { } fail) { if (FailOnce) Fail = null; throw fail; }
                var command = Assert.Single(commands);
                Assert.Equal("program-blackout", command.Type);
                var enabled = command.ExtensionData!["enabled"].GetBoolean();
                Assert.Equal(300, command.ExtensionData["durationMs"].GetInt32());
                lock (Sent) Sent.Add(enabled);
                var snapshot = new NativeMediaCoreStateSnapshot
                {
                    ProgramBlackout = Supported ? (Acknowledge && !TakeRefusal() ? enabled : !enabled) : null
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

        Assert.True((await admission.SetAsync(null)).Ok);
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

    // Fix round 1: a snapshot without programBlackout (the first one after the shell restarts the core) is "unknown", not
    // "unsupported". The command is sent and the core's answer decides.
    [Fact]
    public async Task SnapshotWithoutTheFieldIsUnknownSupportAndTheCommandIsSent()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = null } };
        var admission = new ProgramBlackoutAdmission(core, () => true);

        Assert.True((await admission.SetAsync(true)).Ok);
        core.LastSnapshot = new() { ProgramBlackout = null };
        Assert.True((await admission.SetAsync(null)).Ok); // the toggle falls back to the console state (black)
        Assert.Equal([true, false], core.Sent);
        Assert.Null(admission.RefusalNotice);
    }

    [Fact]
    public async Task OnlyACoreThatAnswersWithoutTheFieldIsRefusedAsUnsupported()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = null }, Supported = false };
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var result = await admission.SetAsync(true);

        Assert.Equal([true], core.Sent); // asked, not presumed
        Assert.False(result.Ok);
        Assert.Contains("does not support Fade to Black", result.Error);
    }

    // Fix round 1: presses during a stall overwrite one desired target. At most one follow-up command, matching the last press.
    [Fact]
    public async Task ThirtyRapidPressesDuringAStallSendAtMostOneFollowUpMatchingTheLastPress()
    {
        var core = new BusyCore();
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var first = admission.SetAsync(true);
        var presses = Enumerable.Range(0, 30)
            .Select(i => admission.SetAsync(i % 3 == 0 ? null : i % 2 == 0)) // toggles and sets mixed
            .Append(admission.SetAsync(false))                              // the operator's last press: off
            .ToArray();
        Assert.True(admission.HasFollowUp);
        Assert.All(presses, p => Assert.False(p.IsCompleted));
        core.Slot.Release();
        var results = await Task.WhenAll(presses.Prepend(first)).WaitAsync(TimeSpan.FromSeconds(5));

        Assert.All(results, r => Assert.True(r.Ok, r.Error));
        Assert.Equal([true, false], core.Sent);
        Assert.False(core.LastSnapshot!.ProgramBlackout);
        Assert.False(admission.HasFollowUp);
    }

    [Fact]
    public async Task OddTogglesDuringAStallSendOneFollowUp()
    {
        var core = new BusyCore();
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var presses = Enumerable.Range(0, 30).Select(_ => admission.SetAsync(null)).ToArray(); // 1 in flight + 29 toggles
        core.Slot.Release();
        var results = await Task.WhenAll(presses).WaitAsync(TimeSpan.FromSeconds(5));

        Assert.All(results, r => Assert.True(r.Ok, r.Error));
        Assert.Equal([true, false], core.Sent);
    }

    [Fact]
    public async Task EvenTogglesDuringAStallSendNoFollowUpWhenTheResultAlreadyMatches()
    {
        var core = new BusyCore();
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var first = admission.SetAsync(null); // on, in flight
        var during = Enumerable.Range(0, 30).Select(_ => admission.SetAsync(null)).ToArray(); // even: back to on
        core.Slot.Release();
        var results = await Task.WhenAll(during.Prepend(first)).WaitAsync(TimeSpan.FromSeconds(5));

        Assert.All(results, r => Assert.True(r.Ok, r.Error));
        Assert.Equal([true], core.Sent); // nothing replayed on air
        Assert.True(core.LastSnapshot!.ProgramBlackout);
    }

    [Fact]
    public async Task AFollowUpIsSentWhenTheInFlightPressFailed()
    {
        var core = new BusyCore { Fail = new InvalidOperationException("pipe closed"), FailOnce = true };
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var first = admission.SetAsync(true);
        var second = admission.SetAsync(true); // same intent, but the core state is unknown after the failure
        core.Slot.Release();

        Assert.False((await first.WaitAsync(TimeSpan.FromSeconds(5))).Ok);
        var followUp = await second.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.True(followUp.Ok, followUp.Error);
        Assert.Equal([true], core.Sent); // the failed send recorded nothing; the follow-up applied the intent
        Assert.Null(admission.RefusalNotice);
    }

    // Fix round 2 (R1-1): a press made while the core refuses the previous one never reports Success with nothing sent.
    // Review example: Program clear, A sets on, the core answers off, toggle B arrived during A. B used to resolve to off,
    // match the reported off, and return Success with no command.
    [Fact]
    public async Task ATogglePressedDuringARefusedPressIsSentNotResolvedToSuccess()
    {
        var core = new BusyCore { RefuseNext = 1 };
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var a = admission.SetAsync(true);
        var b = admission.SetAsync(null);
        core.Slot.Release();

        var refused = await a.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.False(refused.Ok);
        Assert.Contains("did not acknowledge", refused.Error);
        var followUp = await b.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.True(followUp.Ok, followUp.Error);
        Assert.Equal([true, false], core.Sent); // B's target went to the core
    }

    [Fact]
    public async Task ARetryPressedDuringARefusedPressIsSent()
    {
        var core = new BusyCore { RefuseNext = 1 };
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var a = admission.SetAsync(true);
        var retry = admission.SetAsync(true);
        core.Slot.Release();

        Assert.False((await a.WaitAsync(TimeSpan.FromSeconds(5))).Ok);
        Assert.True((await retry.WaitAsync(TimeSpan.FromSeconds(5))).Ok);
        Assert.Equal([true, true], core.Sent);
        Assert.True(core.LastSnapshot!.ProgramBlackout);
        Assert.Null(admission.RefusalNotice);
    }

    [Fact]
    public async Task WhenTheFollowUpIsAlsoRefusedEveryWaitingPressGetsTheRefusal()
    {
        var core = new BusyCore { Acknowledge = false };
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false);

        var a = admission.SetAsync(true);
        var waiting = new[] { admission.SetAsync(true), admission.SetAsync(null), admission.SetAsync(null) };
        core.Slot.Release();
        var results = await Task.WhenAll(waiting.Prepend(a)).WaitAsync(TimeSpan.FromSeconds(5));

        Assert.All(results, r => Assert.Contains("did not acknowledge", r.Error));
        Assert.Equal([true, true], core.Sent); // one follow-up, carrying the last intent (true, toggled twice)
    }

    // Fix round 2 (R1-2): an operator-facing handler that throws cannot wedge the admission.
    [Fact]
    public async Task AThrowingNoticeHandlerDoesNotWedgeLaterPresses()
    {
        var core = new BusyCore { Running = false };
        var admission = new ProgramBlackoutAdmission(core, () => false);
        admission.RefusalNoticeChanged += () => throw new InvalidOperationException("handler bug");
        admission.Acknowledged += _ => throw new InvalidOperationException("handler bug");

        var refused = await admission.SetAsync(true).WaitAsync(TimeSpan.FromSeconds(5));
        Assert.False(refused.Ok);
        Assert.Equal(refused.Error, admission.RefusalNotice);

        core.Running = true;
        var next = await admission.SetAsync(true).WaitAsync(TimeSpan.FromSeconds(5));
        Assert.True(next.Ok, next.Error);
        Assert.Equal([true], core.Sent);
        Assert.Null(admission.RefusalNotice);
        Assert.False(admission.HasFollowUp);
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
            case "unsupported": core.Supported = false; break;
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
        core.Supported = true;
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
}
