namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Remembers the hands-driven member list last SENT to the core per scene (set only where a sync builds its wire,
/// never by UI reads) and decides when Preview needs a resync. A skipped or failed send leaves the record untouched,
/// so the change is never forgotten. UI-thread only.
/// </summary>
public sealed class MukanaHandsSendTracker
{
    private readonly Dictionary<string, IReadOnlyList<string>> _sent = new(StringComparer.Ordinal);

    public void MarkSent(string sceneId, IReadOnlyList<string> members) => _sent[sceneId] = members.ToList();

    public void Forget(string sceneId) => _sent.Remove(sceneId);

    public bool NeedsSend(string sceneId, IReadOnlyList<string> current) =>
        !(_sent.GetValueOrDefault(sceneId) ?? []).SequenceEqual(current, StringComparer.Ordinal);

    /// <summary>Runs <paramref name="send"/> through single-send backpressure when the members differ from what was last sent.
    /// Returns null when nothing needed sending.</summary>
    public Task<SingleSendOutcome>? ResyncIfNeededAsync(string sceneId, IReadOnlyList<string> current,
        Func<Task> send, Action onSkipped, Action<Exception> onFailed) =>
        NeedsSend(sceneId, current) ? SingleSendBackpressure.RunAsync(send, onSkipped, onFailed) : null;
}
