using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

public static class ZoomJoinReconciliation
{
    // Leave or a new Join can supersede the reply while its UI update is queued.
    public static void PostForAttempt(Action<Action> dispatch, Func<bool> isCurrent, Action update) =>
        dispatch(() => { if (isCurrent()) update(); });

    private const string JoinTimeout = "Timed out waiting for Zoom meeting join result.";

    // Zoom may emit Joined just after the core's join wait expires. Observe that
    // existing attempt briefly; never issue another join or reinterpret auth errors.
    public static async Task<RawCaptureSnapshot> ObserveLateJoinAsync(
        RawCaptureSnapshot initial, Func<CancellationToken, Task<RawCaptureSnapshot>> poll,
        CancellationToken cancellationToken = default, int graceMs = 5000, int pollIntervalMs = 250)
    {
        if (!IsJoinTimeout(initial)) return initial;
        using var deadline = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        deadline.CancelAfter(Math.Max(1, graceMs));
        try
        {
            while (true)
            {
                var observed = await poll(deadline.Token).WaitAsync(deadline.Token).ConfigureAwait(false);
                if (observed.MeetingState is "in-meeting" or "in_meeting") return observed;
                if (observed.MeetingState == "error" && !IsJoinTimeout(observed)) return observed;
                await Task.Delay(Math.Max(1, pollIntervalMs), deadline.Token).ConfigureAwait(false);
            }
        }
        catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested) { return initial; }
        catch (Exception) when (!cancellationToken.IsCancellationRequested) { return initial; }
    }

    public static ZoomMeetingState ParseMeetingState(string? meetingState) =>
        meetingState?.Trim().ToLowerInvariant() switch
        {
            "in_meeting" or "in-meeting" or "joining" => ZoomMeetingState.InMeeting,
            "idle" or "leaving" => ZoomMeetingState.Idle,
            "reconnecting" => ZoomMeetingState.Reconnecting,
            ZoomMeetingAdmission.WaitingRoom => ZoomMeetingState.WaitingRoom,
            "error" => ZoomMeetingState.Error,
            _ => ZoomMeetingState.Idle
        };

    public static string FailureMessage(RawCaptureSnapshot snapshot) =>
        (CanEndOtherSessionAndRetry(snapshot)
            ? snapshot.Warnings?.First(warning => warning.Contains(AccountBusyElsewhere, StringComparison.Ordinal))
            : snapshot.Warnings?.LastOrDefault(warning => !string.IsNullOrWhiteSpace(warning)))
        ?? "Could not join Zoom. Open Health for details.";

    // #475. The one failure the takeover retry answers: the operator's own Zoom
    // account is already in the meeting, the engine cancelled the SDK's prompt,
    // and re-joining with endOtherMeeting:true would end their other session.
    // Matched on the phrase the core's single mapping produces
    // (modules/ZoomJoinFailureMessage.h), NOT on the wire reason, which never
    // reaches the shell. Deliberately narrow: offering this after any other
    // failure would invite an operator to evict their own client for nothing.
    private const string AccountBusyElsewhere = "already in this meeting";

    public static bool CanEndOtherSessionAndRetry(RawCaptureSnapshot snapshot) =>
        snapshot.MeetingState == "error" && snapshot.Warnings?.Any(warning =>
            warning.Contains(AccountBusyElsewhere, StringComparison.Ordinal)) == true;

    private static bool IsJoinTimeout(RawCaptureSnapshot snapshot) =>
        snapshot.MeetingState == "error" && snapshot.Warnings?.Any(warning =>
            warning.Contains(JoinTimeout, StringComparison.Ordinal)) == true;
}
