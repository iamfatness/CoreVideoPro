using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class ZoomJoinReconciliationTests
{
    private static RawCaptureSnapshot TimedOut() => new()
    {
        MeetingState = "error", Warnings = ["Timed out waiting for Zoom meeting join result."]
    };

    [Fact]
    public async Task LateNativeJoinedObservationResolvesOriginalTimeout()
    {
        var calls = 0;
        var joined = new RawCaptureSnapshot { MeetingState = "in-meeting", RawMediaActive = true };
        var result = await ZoomJoinReconciliation.ObserveLateJoinAsync(TimedOut(), _ =>
            Task.FromResult(++calls == 1 ? TimedOut() : joined), graceMs: 1000, pollIntervalMs: 1);
        Assert.Same(joined, result);
        Assert.Equal(2, calls);
    }

    [Fact]
    public async Task PersistentTimeoutRemainsFailureAndDoesNotWaitForeverForPoll()
    {
        var initial = TimedOut();
        var never = new TaskCompletionSource<RawCaptureSnapshot>();
        var result = await ZoomJoinReconciliation.ObserveLateJoinAsync(initial, _ => never.Task, graceMs: 30);
        Assert.Same(initial, result);
    }

    [Theory]
    [InlineData("SDK authentication failed")]
    [InlineData("Timed out waiting for Zoom SDK authentication.")]
    public async Task AuthenticationErrorsAreNotRetried(string warning)
    {
        var initial = new RawCaptureSnapshot { MeetingState = "error", Warnings = [warning] };
        var result = await ZoomJoinReconciliation.ObserveLateJoinAsync(initial,
            _ => throw new InvalidOperationException("Poll must not run"));
        Assert.Same(initial, result);
    }

    [Fact]
    public async Task JoiningWithoutJoinedEvidenceCannotBecomeSuccess()
    {
        var initial = TimedOut();
        var result = await ZoomJoinReconciliation.ObserveLateJoinAsync(initial,
            _ => Task.FromResult(new RawCaptureSnapshot { MeetingState = "joining" }), graceMs: 30, pollIntervalMs: 1);
        Assert.Same(initial, result);
    }

    [Theory]
    [InlineData(2, "Disconnected from Zoom.")]
    [InlineData(3, "Joining meeting…")]
    public void CancelledJoinFailureCannotOverwriteLeaveOrANewJoin(int nextGeneration, string nextStatus)
    {
        long generation = 1;
        var status = ZoomMeetingAdmission.WaitingForAdmission;
        Action? posted = null;
        ZoomJoinReconciliation.PostForAttempt(action => posted = action, () => generation == 1,
            () => status = "Could not join Zoom.");
        generation = nextGeneration;
        status = nextStatus;
        Assert.NotNull(posted);
        posted();
        Assert.Equal(nextStatus, status);
        ZoomJoinReconciliation.PostForAttempt(action => action(), () => generation == nextGeneration,
            () => status = "Current answer");
        Assert.Equal("Current answer", status);
    }

    [Fact]
    public async Task WaitingRoomPersistsUntilSdkAdmission()
    {
        var waiting = new RawCaptureSnapshot { MeetingState = "waiting_room" };
        var joined = new RawCaptureSnapshot { MeetingState = "in_meeting" };
        Assert.Equal(ZoomMeetingState.WaitingRoom, ZoomJoinReconciliation.ParseMeetingState(waiting.MeetingState));
        var observations = new Queue<RawCaptureSnapshot>(new[] { waiting, waiting, joined });
        var result = await ZoomMeetingAdmission.ObserveAsync(waiting,
            _ => Task.FromResult(observations.Dequeue()), CancellationToken.None, pollIntervalMs: 0);
        Assert.NotNull(result);
        Assert.Same(joined, result);
        Assert.Equal(ZoomMeetingState.InMeeting, ZoomJoinReconciliation.ParseMeetingState(result.MeetingState));
        Assert.Empty(observations);
    }

    [Fact]
    public async Task AdmissionSurvivesTimedOutObservations()
    {
        var calls = 0;
        var waiting = new RawCaptureSnapshot { MeetingState = ZoomMeetingAdmission.WaitingRoom };
        var joined = new RawCaptureSnapshot { MeetingState = "in_meeting" };
        var result = await ZoomMeetingAdmission.ObserveAsync(waiting, _ => ++calls switch
        {
            1 => Task.FromException<RawCaptureSnapshot>(new TimeoutException()),
            2 => Task.FromException<RawCaptureSnapshot>(new OperationCanceledException()),
            _ => Task.FromResult(joined)
        }, CancellationToken.None, pollIntervalMs: 0);
        Assert.Same(joined, result);
        Assert.Equal(3, calls);
    }

    [Fact]
    public async Task LeaveDiscardsAdmissionFromAnOutstandingPoll()
    {
        using var leave = new CancellationTokenSource();
        var result = ZoomMeetingAdmission.ObserveAsync(
            new RawCaptureSnapshot { MeetingState = "waiting_room" }, _ =>
            {
                leave.Cancel();
                return Task.FromResult(new RawCaptureSnapshot { MeetingState = "in_meeting" });
            }, leave.Token, pollIntervalMs: 0);
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => result);
    }

    [Fact]
    public async Task WaitingRoomRejectionShowsTheCoreSignInInstruction()
    {
        const string signIn = "Zoom requires you to sign in to join this meeting. Use Sign in with Zoom, then join again.";
        var rejected = new RawCaptureSnapshot { MeetingState = "error", Warnings = [signIn] };
        var result = await ZoomMeetingAdmission.ObserveAsync(
            new RawCaptureSnapshot { MeetingState = "waiting_room" }, _ => Task.FromResult(rejected),
            CancellationToken.None, pollIntervalMs: 0);
        Assert.NotNull(result);
        Assert.Equal(signIn, ZoomJoinReconciliation.FailureMessage(result));
        Assert.False(ZoomJoinReconciliation.CanEndOtherSessionAndRetry(result));
    }

    // #475. The takeover retry may only be offered for the ONE failure it
    // answers. Offering "end my other Zoom session" after an unrelated failure
    // would invite the operator to evict their own Zoom client for nothing.
    [Fact]
    public void TheSameAccountCollisionIsOfferedTheTakeoverRetry()
    {
        var snapshot = new RawCaptureSnapshot
        {
            MeetingState = "error",
            Warnings = ["Your Zoom account is already in this meeting, for example in the Zoom app. " +
                        "Leave it there and join again, or choose \"Join and end my other Zoom session\"."]
        };
        Assert.True(ZoomJoinReconciliation.CanEndOtherSessionAndRetry(snapshot));
    }

    [Theory]
    [InlineData("error", "Timed out waiting for Zoom meeting join result.")]
    [InlineData("error", "SDK authentication failed")]
    [InlineData("error", "This webinar requires registration, so CoreVideo cannot join it.")]
    public void EveryOtherFailureIsNotOfferedTheTakeoverRetry(string state, string warning)
    {
        var snapshot = new RawCaptureSnapshot { MeetingState = state, Warnings = [warning] };
        Assert.False(ZoomJoinReconciliation.CanEndOtherSessionAndRetry(snapshot));
    }

    // A successful join that happens to carry the phrase in a stale warning is
    // not a failure, and must never show a takeover button.
    [Fact]
    public void AJoinedMeetingIsNeverOfferedTheTakeoverRetry()
    {
        var snapshot = new RawCaptureSnapshot
        {
            MeetingState = "in-meeting",
            Warnings = ["Your Zoom account is already in this meeting, for example in the Zoom app."]
        };
        Assert.False(ZoomJoinReconciliation.CanEndOtherSessionAndRetry(snapshot));
    }
}
