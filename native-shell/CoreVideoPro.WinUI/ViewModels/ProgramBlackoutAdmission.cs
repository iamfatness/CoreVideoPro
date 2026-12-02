using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>The media-core seam Fade to black needs: is the core up, its last published snapshot, and the reserved stop lane
/// (<c>MediaCoreBridgeService.SyncWithStopIntentAsync(..., stopIntent: true)</c>), which waits for the sync slot instead of
/// being skipped for backpressure the way a poll is.</summary>
internal interface IProgramBlackoutCore
{
    bool Running { get; }
    NativeMediaCoreStateSnapshot? LastSnapshot { get; }
    Task<NativeMediaCoreStateSnapshot> SendOnStopLaneAsync(IReadOnlyList<NativeMediaCoreCommand> commands);
}

/// <summary>
/// Admission for every Fade to black press: the Studio button, Ctrl+Shift+B, the monitor menu, Companion/HTTP and OSC
/// (#668, Task 6.6). A press is never dropped. It reads the current state from the last published snapshot (never a
/// coalescible poll, which is refused whenever any sync is in flight), queues behind any earlier press, and sends
/// <c>program-blackout</c> on the reserved stop lane, so it waits its turn behind the in-flight sync. Presses apply in the
/// order they arrived, so the result is the operator's last intent. A genuine refusal (core down, not supported, not
/// acknowledged) is returned to the caller and kept in <see cref="RefusalNotice"/> for the Studio console until the next
/// press succeeds.
/// </summary>
internal sealed class ProgramBlackoutAdmission
{
    /// <summary>Queued presses beyond this are refused loudly. An operator cannot reach it by hand; a runaway remote can.</summary>
    internal const int MaxQueuedPresses = 16;
    internal const int FadeDurationMs = 300;

    private readonly IProgramBlackoutCore _core;
    private readonly Func<bool> _lastKnownBlackout;
    private readonly SemaphoreSlim _turn = new(1, 1);
    private int _queued;

    /// <param name="lastKnownBlackout">The console's own state, used only for a toggle before the core has published any
    /// snapshot.</param>
    public ProgramBlackoutAdmission(IProgramBlackoutCore core, Func<bool> lastKnownBlackout)
    {
        _core = core;
        _lastKnownBlackout = lastKnownBlackout;
    }

    /// <summary>The last refusal, for the Studio console. Null after a press succeeds.</summary>
    public string? RefusalNotice { get; private set; }
    public event Action? RefusalNoticeChanged;
    /// <summary>Raised with each acknowledged snapshot so the console's FTB key follows at once.</summary>
    public event Action<NativeMediaCoreStateSnapshot>? Acknowledged;

    /// <summary>Presses accepted and not yet finished, including the one being sent.</summary>
    public int Pending => Volatile.Read(ref _queued);

    /// <param name="enabled">The target; null toggles relative to the state left by every earlier press.</param>
    public async Task<ControlInvokeResult> SetAsync(bool? enabled)
    {
        if (Interlocked.Increment(ref _queued) > MaxQueuedPresses)
        {
            Interlocked.Decrement(ref _queued);
            return Refuse($"FTB refused: {MaxQueuedPresses} Fade to Black requests are already waiting for the media core.");
        }
        try
        {
            await _turn.WaitAsync();
            try { return await ApplyAsync(enabled); }
            finally { _turn.Release(); }
        }
        finally { Interlocked.Decrement(ref _queued); }
    }

    private async Task<ControlInvokeResult> ApplyAsync(bool? enabled)
    {
        if (!_core.Running) return Refuse("FTB unavailable: media core is offline.");
        var last = _core.LastSnapshot;
        if (last is not null && last.ProgramBlackout is null)
            return Refuse("FTB unavailable: this media core does not support Fade to Black.");
        // Every earlier press has been acknowledged by now, and its snapshot published, so a toggle reverses the latest intent.
        var target = enabled ?? !(last?.ProgramBlackout ?? _lastKnownBlackout());
        NativeMediaCoreStateSnapshot snapshot;
        try
        {
            snapshot = await _core.SendOnStopLaneAsync([new NativeMediaCoreCommand
            {
                Type = "program-blackout",
                ExtensionData = new()
                {
                    ["enabled"] = JsonSerializer.SerializeToElement(target),
                    ["durationMs"] = JsonSerializer.SerializeToElement(FadeDurationMs)
                }
            }]);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            return Refuse($"FTB unavailable: {ex.Message}");
        }
        Acknowledged?.Invoke(snapshot);
        if (snapshot.ProgramBlackout != target)
            return Refuse("FTB refused: the media core did not acknowledge Fade to Black.");
        SetNotice(null);
        return ControlInvokeResult.Success;
    }

    private ControlInvokeResult Refuse(string reason)
    {
        SetNotice(reason);
        return ControlInvokeResult.Fail(reason);
    }

    /// <summary>The operator closed the notice.</summary>
    public void DismissNotice() => SetNotice(null);

    private void SetNotice(string? notice)
    {
        if (RefusalNotice == notice) return;
        RefusalNotice = notice;
        RefusalNoticeChanged?.Invoke();
    }
}
