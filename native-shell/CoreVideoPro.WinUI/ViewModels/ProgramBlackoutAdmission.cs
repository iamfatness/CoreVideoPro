using System.Diagnostics;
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
/// (#668, Task 6.6). A press is never dropped or refused for load.
/// <list type="bullet">
/// <item>The current state comes from the last published snapshot, never a coalescible poll (a poll is refused whenever any
/// sync is in flight). <c>program-blackout</c> goes on the reserved stop lane, so it waits its turn behind the in-flight
/// sync.</item>
/// <item>One command is in flight at a time. Presses that arrive meanwhile overwrite a single desired target (a toggle flips
/// the latest intent, a set replaces it). When the in-flight command finishes, the desired target is sent once, and only if
/// it differs from what the core now reports; after a refused or failed in-flight press it is always sent, so a press made
/// during a refusal never reports Success with nothing sent. A long stall therefore never replays a series of fades on air, and the
/// result is the operator's last intent.</item>
/// <item>Support is judged from the core's answer: a snapshot without <c>programBlackout</c> before the press (for example
/// the first one after the shell restarts the core) means unknown, and the command is sent anyway. Only an
/// acknowledgement without the field is refused as unsupported.</item>
/// <item>A genuine refusal is returned to the caller and kept in <see cref="RefusalNotice"/> for the Studio console until a
/// press succeeds.</item>
/// </list>
/// </summary>
internal sealed class ProgramBlackoutAdmission
{
    internal const int FadeDurationMs = 300;

    private readonly IProgramBlackoutCore _core;
    private readonly Func<bool> _lastKnownBlackout;
    private readonly object _gate = new();
    private bool _driving;
    private bool _inFlightTarget;
    private bool? _desired;
    private TaskCompletionSource<ControlInvokeResult>? _followUp;

    /// <param name="lastKnownBlackout">The console's own state, used for a toggle when the core has not reported its
    /// blackout state.</param>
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

    /// <summary>Presses are waiting behind the in-flight command (they share one follow-up).</summary>
    public bool HasFollowUp { get { lock (_gate) return _followUp is not null; } }

    /// <param name="enabled">The target; null toggles the latest intent.</param>
    public Task<ControlInvokeResult> SetAsync(bool? enabled)
    {
        TaskCompletionSource<ControlInvokeResult> batch;
        lock (_gate)
        {
            if (_driving)
            {
                _desired = enabled ?? !(_desired ?? _inFlightTarget);
                return (_followUp ??= NewBatch()).Task;
            }
            _driving = true;
            _inFlightTarget = enabled ?? !(_core.LastSnapshot?.ProgramBlackout ?? _lastKnownBlackout());
            batch = NewBatch();
        }
        _ = DriveAsync(batch);
        return batch.Task;
    }

    private static TaskCompletionSource<ControlInvokeResult> NewBatch() =>
        new(TaskCreationOptions.RunContinuationsAsynchronously);

    private async Task DriveAsync(TaskCompletionSource<ControlInvokeResult> batch)
    {
        try
        {
            while (true)
            {
                bool target;
                lock (_gate) target = _inFlightTarget;
                var (result, reported) = await SendAsync(target);
                batch.TrySetResult(result);
                lock (_gate)
                {
                    var next = _followUp;
                    var desired = _desired;
                    _followUp = null;
                    _desired = null;
                    if (next is null)
                    {
                        _driving = false;
                        return;
                    }
                    var wanted = desired ?? _inFlightTarget;
                    // Skip the follow-up only when the in-flight press succeeded and the core already shows the last
                    // intent. After a refusal or failure the applied state is not what was asked, so the pending target
                    // is always sent and its own result (Success or the refusal) goes to every waiting press.
                    if (result.Ok && wanted == reported)
                    {
                        _driving = false;
                        next.TrySetResult(ControlInvokeResult.Success);
                        return;
                    }
                    _inFlightTarget = wanted;
                    batch = next;
                }
            }
        }
        catch (Exception ex)
        {
            // Release the gate and every waiter before anything that runs operator-facing handlers, so nothing raised
            // here can leave a batch that no one drives.
            var reason = $"FTB unavailable: {ex.Message}";
            var failure = ControlInvokeResult.Fail(reason);
            TaskCompletionSource<ControlInvokeResult>? next;
            lock (_gate)
            {
                next = _followUp;
                _followUp = null;
                _desired = null;
                _driving = false;
            }
            batch.TrySetResult(failure);
            next?.TrySetResult(failure);
            SetNotice(reason);
        }
    }

    /// <returns>The result, and the blackout state the core reported afterwards (null when unknown).</returns>
    private async Task<(ControlInvokeResult Result, bool? Reported)> SendAsync(bool target)
    {
        if (!_core.Running) return (Refuse("FTB unavailable: media core is offline."), null);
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
            return (Refuse($"FTB unavailable: {ex.Message}"), null);
        }
        try { Acknowledged?.Invoke(snapshot); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { Debug.WriteLine($"[ftb] acknowledged handler threw: {ex}"); }
        if (snapshot.ProgramBlackout is not bool reported)
            return (Refuse("FTB unavailable: this media core does not support Fade to Black."), null);
        if (reported != target)
            return (Refuse("FTB refused: the media core did not acknowledge Fade to Black."), reported);
        SetNotice(null);
        return (ControlInvokeResult.Success, reported);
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
        // A throwing handler must not stop the press that raised it, or wedge the admission for later presses.
        try { RefusalNoticeChanged?.Invoke(); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { Debug.WriteLine($"[ftb] notice handler threw: {ex}"); }
    }
}
