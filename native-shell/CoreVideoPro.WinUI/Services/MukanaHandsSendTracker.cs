namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Remembers the hands-driven member list last SENT to the compositor for the Preview scene, and decides when Preview
/// needs a resync. The record is set only by <see cref="TrackAsync{T}"/>, which StudioViewModel calls from
/// SyncActiveSceneAsync, after BuildSyncCommands, with the members actually placed in the Preview tiles layer wire. The
/// 500 ms spine and the probe build the same context but never record: the spine does not change the compositor's
/// Preview wall, so a spine build between a hands change and its resync must not hide the change (final review I1).
/// One record at a time: a sync for another Preview scene replaces it, so Take never seeds from a stale record.
/// A failed send forgets its own record (never a newer one), so the next hands change or retry resends.
/// Thread-safe: the failure continuation runs off the UI thread.
/// </summary>
public sealed class MukanaHandsSendTracker
{
    private readonly object _gate = new();
    private string? _sceneId;
    private IReadOnlyList<string>? _members;
    private object? _token;

    public void MarkSent(string sceneId, IReadOnlyList<string> members) => Note(sceneId, members);

    /// <summary>Drops the record when it belongs to <paramref name="sceneId"/>.</summary>
    public void Forget(string sceneId)
    {
        lock (_gate)
        {
            if (string.Equals(_sceneId, sceneId, StringComparison.Ordinal)) Clear();
        }
    }

    /// <summary>The members last sent for <paramref name="sceneId"/>'s Preview wall, or null when there is no record.</summary>
    public IReadOnlyList<string>? LastSent(string sceneId)
    {
        lock (_gate) return string.Equals(_sceneId, sceneId, StringComparison.Ordinal) ? _members : null;
    }

    public bool NeedsSend(string sceneId, IReadOnlyList<string> current) =>
        !(LastSent(sceneId) ?? []).SequenceEqual(current, StringComparer.Ordinal);

    /// <summary>
    /// Records <paramref name="members"/> as sent for <paramref name="previewSceneId"/> (null members: Preview is not a hands
    /// wall, so the record is cleared) and returns <paramref name="response"/>, wrapped so a failure forgets this record.
    /// Any failure forgets, a backpressure skip included: that command was not delivered either, and its retry records again.
    /// </summary>
    public Task<T> TrackAsync<T>(string? previewSceneId, IReadOnlyList<string>? members, Task<T> response)
    {
        var token = Note(previewSceneId, members);
        return token is null ? response : ForgetOnFailureAsync(token, response);
    }

    /// <summary>Runs <paramref name="send"/> through single-send backpressure when the members differ from what was last sent.
    /// Returns null when nothing needed sending.</summary>
    public Task<SingleSendOutcome>? ResyncIfNeededAsync(string sceneId, IReadOnlyList<string> current,
        Func<Task> send, Action onSkipped, Action<Exception> onFailed) =>
        NeedsSend(sceneId, current) ? SingleSendBackpressure.RunAsync(send, onSkipped, onFailed) : null;

    private object? Note(string? sceneId, IReadOnlyList<string>? members)
    {
        lock (_gate)
        {
            if (sceneId is null || members is null) { Clear(); return null; }
            _sceneId = sceneId;
            _members = members.ToList();
            return _token = new object();
        }
    }

    private async Task<T> ForgetOnFailureAsync<T>(object token, Task<T> response)
    {
        try
        {
            return await response.ConfigureAwait(false);
        }
        catch
        {
            lock (_gate)
            {
                if (ReferenceEquals(_token, token)) Clear();
            }
            throw;
        }
    }

    private void Clear()
    {
        _sceneId = null;
        _members = null;
        _token = null;
    }
}
