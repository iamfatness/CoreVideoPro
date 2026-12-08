using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The one guard in front of acting on a shot layout card (Cue or Cue and Take), shared by the rail buttons and the card
/// menu. A different prepared layout is cancelled first (that only releases Preview cues, never Program); while a guarded layout
/// Take is pending nothing is cancelled and the action is refused. Returns the refusal text, or null when the caller may go on.</summary>
public static class GraphicsLayoutCueGuard
{
    public static async Task<string?> CancelOtherPreparedAsync(string layoutId, ShotLayout? prepared, bool takePending,
        Func<Task<NativeGraphicsOperationResult>> cancel)
    {
        if (prepared is null || prepared.Id == layoutId) return null;
        // Evaluated at click time by the caller: never cancel a prepared layout whose guarded Take awaits the core.
        if (takePending) return GraphicsLayoutSelection.BlockedReason;
        try
        {
            var cancelled = await cancel();
            return cancelled.Accepted ? null : cancelled.Reason;
        }
        catch (Exception ex) when (ex is InvalidOperationException or IOException or OperationCanceledException) { return ex.Message; }
    }
}
