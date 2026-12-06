using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public static class ZoomMeetingAdmission
{
    public const string WaitingRoom = "waiting_room";
    public const string WaitingForAdmission = "Waiting for the host to admit you.";

    // Only an explicit SDK lobby observation enters this wait. A timed-out
    // observation says nothing about the host's decision. Poll again without
    // issuing another join. Leave, a replacement attempt, or a verdict ends it.
    public static async Task<RawCaptureSnapshot?> ObserveAsync(RawCaptureSnapshot snapshot,
        Func<CancellationToken, Task<RawCaptureSnapshot>> poll, CancellationToken cancellationToken,
        Func<bool>? superseded = null, int pollIntervalMs = 500)
    {
        while (snapshot.MeetingState == WaitingRoom)
        {
            await Task.Delay(pollIntervalMs, cancellationToken).ConfigureAwait(false);
            if (superseded?.Invoke() == true) return null;
            try
            {
                snapshot = await poll(cancellationToken).ConfigureAwait(false);
            }
            catch (TimeoutException) { }
            // A timeout while acquiring the supervisor pipe's write gate or
            // writing the request uses its own linked cancellation token.
            catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested) { }
            cancellationToken.ThrowIfCancellationRequested();
        }
        return superseded?.Invoke() == true ? null : snapshot;
    }
}
