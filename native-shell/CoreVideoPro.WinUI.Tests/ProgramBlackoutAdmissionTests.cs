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
        public readonly List<int> Durations = [];
        public int PollCalls;
        public int Generation { get; set; } = 1;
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
                lock (Sent) { Sent.Add(enabled); Durations.Add(command.ExtensionData["durationMs"].GetInt32()); }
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
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

        var press = admission.SetAsync(true);
        Assert.False(press.IsCompleted); // waiting its turn, not refused
        core.Slot.Release();
        var result = await press.WaitAsync(TimeSpan.FromSeconds(5));

        Assert.True(result.Ok, result.Error);
        Assert.Equal([true], core.Sent);
        Assert.Equal([300], core.Durations);
        Assert.Equal(1, core.PollCalls); // only the test's own probe of the poll; FTB never polls
        Assert.Null(admission.RefusalNotice);
    }

    [Fact]
    public async Task ToggleReadsTheLastPublishedSnapshot()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = true } };
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

        Assert.True((await admission.SetAsync(null)).Ok);
        Assert.Equal([false], core.Sent);
        Assert.Equal(0, core.PollCalls);
    }

    [Fact]
    public async Task ToggleBeforeAnySnapshotUsesTheConsoleState()
    {
        var core = new BusyCore { LastSnapshot = null };
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

        Assert.True((await admission.SetAsync(null)).Ok);
        Assert.Equal([true], core.Sent);
    }

    // Fix round 1: a snapshot without programBlackout (the first one after the shell restarts the core) is "unknown", not
    // "unsupported". The command is sent and the core's answer decides.
    [Fact]
    public async Task SnapshotWithoutTheFieldIsUnknownSupportAndTheCommandIsSent()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = null } };
        var admission = new ProgramBlackoutAdmission(core, () => true, _ => { });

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
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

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
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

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
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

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
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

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
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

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
    // Final review I1 (ruling R2-1): a toggle is computed against the core-confirmed state the button shows. Program clear, A sets
    // on, the core answers off, toggle B arrived during A because nothing went black. B means "go black" (a retry), never "clear".
    [Fact]
    public async Task ATogglePressedDuringARefusedPressIsARetryAgainstTheConfirmedState()
    {
        var core = new BusyCore { RefuseNext = 1 };
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

        var a = admission.SetAsync(true);
        var b = admission.SetAsync(null);
        core.Slot.Release();

        var refused = await a.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.False(refused.Ok);
        Assert.Contains("did not acknowledge", refused.Error);
        var followUp = await b.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.True(followUp.Ok, followUp.Error);
        Assert.Equal([true, true], core.Sent); // B retried the black; Program went black
        Assert.True(core.LastSnapshot!.ProgramBlackout);
    }

    [Fact]
    public async Task ATogglePressedDuringAFailedPressIsComputedAgainstTheLastSnapshot()
    {
        var core = new BusyCore { Fail = new InvalidOperationException("pipe closed"), FailOnce = true };
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

        var a = admission.SetAsync(true);
        var b = admission.SetAsync(null);
        core.Slot.Release();

        Assert.False((await a.WaitAsync(TimeSpan.FromSeconds(5))).Ok);
        Assert.True((await b.WaitAsync(TimeSpan.FromSeconds(5))).Ok);
        Assert.Equal([true], core.Sent); // the failed send recorded nothing; the toggle against "clear" means black
    }

    [Fact]
    public async Task TogglesAfterASetDuringARefusalCountFromTheSet()
    {
        var core = new BusyCore { RefuseNext = 1 };
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

        var a = admission.SetAsync(true);
        var waiting = new[] { admission.SetAsync(null), admission.SetAsync(false), admission.SetAsync(null) };
        core.Slot.Release();
        await Task.WhenAll(waiting.Prepend(a)).WaitAsync(TimeSpan.FromSeconds(5));

        Assert.Equal([true, true], core.Sent); // set off, then one toggle: on
    }

    // ---- Final review I5: a respawned core is given back the black the operator chose ----------------------------------------

    [Fact]
    public async Task BlackBeforeARespawnIsReassertedOnTheNewCoreAsACut()
    {
        var log = new List<string>();
        var core = new BusyCore();
        var admission = new ProgramBlackoutAdmission(core, () => false, log.Add);
        Assert.True((await admission.SetAsync(true)).Ok);
        admission.ObserveCore(core.LastSnapshot);

        core.Generation = 2;
        core.LastSnapshot = new() { ProgramBlackout = false };
        admission.ObserveCore(core.LastSnapshot); // the new core's first snapshot: clear
        await WaitUntil(() => core.Sent.Count == 2 && !admission.ReassertOwed);

        Assert.Equal([true, true], core.Sent);
        Assert.Equal([300, 0], core.Durations);
        Assert.Contains(log, l => l.Contains("re-asserting Fade to black"));
        admission.ObserveCore(core.LastSnapshot);
        Assert.Equal(2, core.Sent.Count); // confirmed: nothing more
    }

    [Fact]
    public async Task TheHandshakeWithoutAProgramBlackoutFieldStillReasserts()
    {
        var core = new BusyCore();
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });
        Assert.True((await admission.SetAsync(true)).Ok);
        admission.ObserveCore(core.LastSnapshot);

        core.Generation = 2;
        admission.ObserveCore(new() { ProgramBlackout = null }); // handshake: the new core has not reported yet
        await WaitUntil(() => core.Sent.Count == 2);
        Assert.Equal([true, true], core.Sent);
    }

    [Fact]
    public void ClearBeforeARespawnAndTheFirstCoreReassertNothing()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = true } };
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });
        admission.ObserveCore(core.LastSnapshot); // the first core of the session: remembered, never re-asserted
        Assert.False(admission.ReassertOwed);
        admission.ObserveCore(new() { ProgramBlackout = false });

        core.Generation = 2;
        admission.ObserveCore(new() { ProgramBlackout = false });

        Assert.Empty(core.Sent);
        Assert.False(admission.ReassertOwed);
    }

    [Fact]
    public async Task AnOperatorPressBeforeTheReassertLandsSupersedesIt()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = true } };
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });
        admission.ObserveCore(core.LastSnapshot);
        await core.Slot.WaitAsync(); // the new core's first sync holds the slot

        core.Generation = 2;
        core.LastSnapshot = new() { ProgramBlackout = false };
        admission.ObserveCore(core.LastSnapshot); // re-assert queued behind the sync
        var press = admission.SetAsync(false);   // the operator restores the picture meanwhile
        core.Slot.Release();

        Assert.True((await press.WaitAsync(TimeSpan.FromSeconds(5))).Ok);
        Assert.Equal([true, false], core.Sent);  // the operator's press is last and wins
        Assert.False(core.LastSnapshot!.ProgramBlackout);
        admission.ObserveCore(core.LastSnapshot);
        Assert.Equal(2, core.Sent.Count);        // never re-asserted over the operator
    }

    [Fact]
    public void AnOperatorPressBeforeTheRespawnIsObservedDropsTheOwedBlack()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = true }, Running = false };
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });
        admission.ObserveCore(core.LastSnapshot);

        core.Generation = 2;
        admission.ObserveCore(new() { ProgramBlackout = false }); // owed, but the core is not up yet
        Assert.True(admission.ReassertOwed);
        _ = admission.SetAsync(false); // the operator's own press (refused: offline) still decides
        Assert.False(admission.ReassertOwed);
        core.Running = true;
        admission.ObserveCore(new() { ProgramBlackout = false });
        Assert.Empty(core.Sent);
    }

    [Fact]
    public async Task AnOperatorPressInFlightAcrossTheRespawnDecidesOnItsOwn()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = true } };
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });
        admission.ObserveCore(core.LastSnapshot);
        await core.Slot.WaitAsync();

        var press = admission.SetAsync(false); // restore, in flight while the core dies
        core.Generation = 2;
        admission.ObserveCore(new() { ProgramBlackout = false });
        core.Slot.Release();

        Assert.True((await press.WaitAsync(TimeSpan.FromSeconds(5))).Ok);
        admission.ObserveCore(core.LastSnapshot);
        Assert.Equal([false], core.Sent);
        Assert.False(admission.ReassertOwed);
    }

    [Fact]
    public async Task ARefusedReassertIsLoudAndBoundedPerCore()
    {
        var log = new List<string>();
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = true } };
        var admission = new ProgramBlackoutAdmission(core, () => false, log.Add);
        admission.ObserveCore(core.LastSnapshot);
        core.Acknowledge = false;

        core.Generation = 2;
        for (var i = 0; i < 10; i++)
        {
            admission.ObserveCore(new() { ProgramBlackout = false });
            await Task.Delay(30);
        }

        Assert.Equal(ProgramBlackoutAdmission.ReassertAttempts, core.Sent.Count);
        Assert.Contains("not restored after the media core restarted", admission.RefusalNotice);
        Assert.Contains(log, l => l.Contains("re-assert after the media core restart refused"));
    }

    [Fact]
    public void ASecondRespawnBeforeTheReassertLandsKeepsItOwed()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = true }, Running = false };
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });
        admission.ObserveCore(core.LastSnapshot);

        core.Generation = 2;
        admission.ObserveCore(new() { ProgramBlackout = false });
        core.Generation = 3;
        admission.ObserveCore(new() { ProgramBlackout = false });

        Assert.True(admission.ReassertOwed);
        Assert.Empty(core.Sent);
    }

    [Fact]
    public void AReadOnlyShellNeverReasserts()
    {
        var core = new BusyCore { LastSnapshot = new() { ProgramBlackout = true } };
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });
        admission.ObserveCore(core.LastSnapshot, mayReassert: false);

        core.Generation = 2;
        admission.ObserveCore(new() { ProgramBlackout = false }, mayReassert: false);

        Assert.Empty(core.Sent);
    }

    // R2-2: handler faults are loud in a Release build.
    [Fact]
    public async Task HandlerFaultsGoToTheLaunchLogNotDebugOutput()
    {
        var log = new List<string>();
        var core = new BusyCore { Acknowledge = false };
        var admission = new ProgramBlackoutAdmission(core, () => false, log.Add);
        admission.Acknowledged += _ => throw new InvalidOperationException("ack bug");
        admission.RefusalNoticeChanged += () => throw new InvalidOperationException("notice bug");

        await admission.SetAsync(true);

        Assert.Contains(log, l => l.Contains("acknowledged handler threw") && l.Contains("ack bug"));
        Assert.Contains(log, l => l.Contains("notice handler threw") && l.Contains("notice bug"));
    }

    private static async Task WaitUntil(Func<bool> condition)
    {
        var deadline = DateTime.UtcNow.AddSeconds(5);
        while (!condition())
        {
            Assert.True(DateTime.UtcNow < deadline, "timed out");
            await Task.Delay(5);
        }
    }

    [Fact]
    public async Task ARetryPressedDuringARefusedPressIsSent()
    {
        var core = new BusyCore { RefuseNext = 1 };
        await core.Slot.WaitAsync();
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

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
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });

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
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });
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
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });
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
        var admission = new ProgramBlackoutAdmission(core, () => false, _ => { });
        await admission.SetAsync(true);
        Assert.NotNull(admission.RefusalNotice);

        admission.DismissNotice();

        Assert.Null(admission.RefusalNotice);
    }
}
