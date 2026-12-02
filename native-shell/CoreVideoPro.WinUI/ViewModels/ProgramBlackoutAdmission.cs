using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>The media-core seam Fade to black needs: is the core up, which core process it is, its last published snapshot,
/// and the reserved stop lane (<c>MediaCoreBridgeService.SyncWithStopIntentAsync(..., stopIntent: true)</c>), which waits for
/// the sync slot instead of being skipped for backpressure the way a poll is.</summary>
internal interface IProgramBlackoutCore
{
    bool Running { get; }
    /// <summary>Which core process is running (the supervisor's generation; a respawn raises it). 0 before any core.</summary>
    int Generation { get; }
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
/// <item>One command is in flight at a time. Presses that arrive meanwhile collapse into one follow-up: the last set, then the
/// parity of the toggles after it. A toggle is computed against the core-confirmed state the button shows (ruling R2-1): when
/// the in-flight press succeeds, that is its target; when it is refused or fails, it is what the core reports, so a toggle
/// pressed because nothing went black means "go black" (a retry), never "clear". When the in-flight command finishes, the
/// follow-up is sent once, and only if it differs from what the core now reports; after a refused or failed in-flight press it
/// is always sent, so a press made during a refusal never reports Success with nothing sent. A long stall therefore never
/// replays a series of fades on air, and the result is the operator's last intent.</item>
/// <item>A media-core respawn (final review I5): the new core starts clear. If the old core's confirmed state was black, the
/// blackout is re-asserted on the new core (<c>durationMs: 0</c>) through this same admission, at the handshake and then from
/// each snapshot until the core confirms it, at most <see cref="ReassertAttempts"/> sends per core. It is ordered with operator
/// presses: an operator press made before it lands supersedes it, and an operator press in flight across the respawn decides
/// on its own.</item>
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
    internal const int ReassertAttempts = 3;

    private readonly IProgramBlackoutCore _core;
    private readonly Func<bool> _lastKnownBlackout;
    private readonly Action<string> _log;
    private readonly object _gate = new();
    private bool _driving;
    private bool _inFlightTarget;
    private bool _inFlightReassert;
    // The follow-up collapsed from presses made while a command is in flight: the last set (null: none), then whether an odd
    // number of toggles came after it.
    private bool? _pendingSet;
    private bool _pendingFlip;
    private TaskCompletionSource<ControlInvokeResult>? _followUp;
    // Respawn re-assert: the core generation last seen, the blackout the current core confirmed, whether the previous core's
    // black is owed to this core, and the sends made for it on this core.
    private int _generation;
    private bool _confirmedBlack;
    private bool _reassertOwed;
    private int _reassertSends;

    /// <param name="lastKnownBlackout">The console's own state, used for a toggle when the core has not reported its
    /// blackout state.</param>
    /// <param name="log">Where handler faults and re-asserts are written; launch.log by default.</param>
    public ProgramBlackoutAdmission(IProgramBlackoutCore core, Func<bool> lastKnownBlackout, Action<string>? log = null)
    {
        _core = core;
        _lastKnownBlackout = lastKnownBlackout;
        _log = log ?? LaunchLog.Write;
    }

    /// <summary>The last refusal, for the Studio console. Null after a press succeeds.</summary>
    public string? RefusalNotice { get; private set; }
    public event Action? RefusalNoticeChanged;
    /// <summary>Raised with each acknowledged snapshot so the console's FTB key follows at once.</summary>
    public event Action<NativeMediaCoreStateSnapshot>? Acknowledged;

    /// <summary>Presses are waiting behind the in-flight command (they share one follow-up).</summary>
    public bool HasFollowUp { get { lock (_gate) return _followUp is not null; } }

    /// <summary>Tests: the previous core's black is still owed to the current core.</summary>
    internal bool ReassertOwed { get { lock (_gate) return _reassertOwed; } }

    /// <param name="enabled">The target; null toggles the core-confirmed state.</param>
    public Task<ControlInvokeResult> SetAsync(bool? enabled)
    {
        TaskCompletionSource<ControlInvokeResult> batch;
        lock (_gate)
        {
            // The operator's own press decides from here: an owed respawn re-assert is dropped, before or while it is queued.
            _reassertOwed = false;
            if (_driving)
            {
                if (enabled is bool set) { _pendingSet = set; _pendingFlip = false; }
                else _pendingFlip = !_pendingFlip;
                return (_followUp ??= NewBatch()).Task;
            }
            _driving = true;
            _inFlightReassert = false;
            _inFlightTarget = enabled ?? !ConfirmedState(null);
            batch = NewBatch();
        }
        _ = DriveAsync(batch);
        return batch.Task;
    }

    /// <summary>The blackout the core has confirmed: its answer to the last command, else its last published snapshot, else the
    /// console's own state.</summary>
    private bool ConfirmedState(bool? reported) => reported ?? _core.LastSnapshot?.ProgramBlackout ?? _lastKnownBlackout();

    /// <summary>Called at each core handshake and with each published snapshot. A new generation means the core respawned: if
    /// the previous core's confirmed state was black, that black is owed to the new core and re-asserted through the admission
    /// (ordered with presses; an operator press supersedes it). Within one generation it follows the core's confirmed state.</summary>
    /// <param name="mayReassert">False for a read-only hosted shell, which never sends.</param>
    public void ObserveCore(NativeMediaCoreStateSnapshot? snapshot, bool mayReassert = true)
    {
        var generation = _core.Generation;
        var reported = snapshot?.ProgramBlackout;
        TaskCompletionSource<ControlInvokeResult>? batch = null;
        lock (_gate)
        {
            if (generation <= 0) return;
            if (generation != _generation)
            {
                var respawn = _generation > 0;
                _generation = generation;
                _reassertSends = 0;
                // An operator press in flight or queued across the respawn decides on its own; otherwise the old core's black
                // is owed to the new core.
                var operatorPressPending = (_driving && !_inFlightReassert) || _followUp is not null;
                _reassertOwed = respawn && (_reassertOwed || _confirmedBlack) && !operatorPressPending;
                if (respawn) _confirmedBlack = false;
                else if (reported is bool first) _confirmedBlack = first;
            }
            if (_reassertOwed)
            {
                if (reported == true) { _reassertOwed = false; _confirmedBlack = true; }
                else if (mayReassert && !_driving && _core.Running && _reassertSends < ReassertAttempts)
                {
                    _reassertSends++;
                    _driving = true;
                    _inFlightReassert = true;
                    _inFlightTarget = true;
                    batch = NewBatch();
                }
            }
            else if (!_driving && reported is bool confirmed) _confirmedBlack = confirmed;
        }
        if (batch is null) return;
        Log("ftb: re-asserting Fade to black on the restarted media core (the previous core was black)");
        _ = DriveAsync(batch);
    }

    private static TaskCompletionSource<ControlInvokeResult> NewBatch() =>
        new(TaskCreationOptions.RunContinuationsAsynchronously);

    private async Task DriveAsync(TaskCompletionSource<ControlInvokeResult> batch)
    {
        try
        {
            while (true)
            {
                bool target, reassert;
                lock (_gate) { target = _inFlightTarget; reassert = _inFlightReassert; }
                var (result, reported) = await SendAsync(target, reassert);
                batch.TrySetResult(result);
                if (reassert && !result.Ok) Log($"ftb: re-assert after the media core restart refused: {result.Error}");
                lock (_gate)
                {
                    if (reported is bool confirmed) _confirmedBlack = confirmed;
                    if (reassert && result.Ok) _reassertOwed = false;
                    var next = _followUp;
                    var pendingSet = _pendingSet;
                    var pendingFlip = _pendingFlip;
                    _followUp = null;
                    _pendingSet = null;
                    _pendingFlip = false;
                    if (next is null)
                    {
                        _driving = false;
                        return;
                    }
                    // Toggles count from the last set; with no set, from the core-confirmed state: the in-flight target
                    // when it succeeded, what the core reports when it was refused or failed (R2-1).
                    var wanted = (pendingSet ?? (result.Ok ? target : ConfirmedState(reported))) ^ pendingFlip;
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
                    _inFlightReassert = false;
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
                _pendingSet = null;
                _pendingFlip = false;
                _driving = false;
            }
            batch.TrySetResult(failure);
            next?.TrySetResult(failure);
            SetNotice(reason);
        }
    }

    /// <returns>The result, and the blackout state the core reported afterwards (null when unknown).</returns>
    private async Task<(ControlInvokeResult Result, bool? Reported)> SendAsync(bool target, bool reassert)
    {
        if (!_core.Running) return (Refuse(Prefix(reassert) + "FTB unavailable: media core is offline."), null);
        NativeMediaCoreStateSnapshot snapshot;
        try
        {
            snapshot = await _core.SendOnStopLaneAsync([new NativeMediaCoreCommand
            {
                Type = "program-blackout",
                ExtensionData = new()
                {
                    ["enabled"] = JsonSerializer.SerializeToElement(target),
                    // A re-assert restores a black the operator already chose: a cut, so the new core never fades up first.
                    ["durationMs"] = JsonSerializer.SerializeToElement(reassert ? 0 : FadeDurationMs)
                }
            }]);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            return (Refuse(Prefix(reassert) + $"FTB unavailable: {ex.Message}"), null);
        }
        try { Acknowledged?.Invoke(snapshot); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { Log($"ftb: acknowledged handler threw: {ex}"); }
        if (snapshot.ProgramBlackout is not bool reported)
            return (Refuse(Prefix(reassert) + "FTB unavailable: this media core does not support Fade to Black."), null);
        if (reported != target)
            return (Refuse(Prefix(reassert) + "FTB refused: the media core did not acknowledge Fade to Black."), reported);
        SetNotice(null);
        return (ControlInvokeResult.Success, reported);
    }

    private static string Prefix(bool reassert) => reassert ? "Fade to black was not restored after the media core restarted. " : "";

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
        catch (Exception ex) when (ex is not OutOfMemoryException) { Log($"ftb: notice handler threw: {ex}"); }
    }

    /// <summary>Loud failures (R2-2): handler faults and re-asserts go to launch.log, which a Release build keeps.</summary>
    private void Log(string line)
    {
        try { _log(line); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { }
    }
}
