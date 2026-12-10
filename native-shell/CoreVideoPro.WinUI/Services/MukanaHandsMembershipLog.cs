namespace CoreVideoPro.WinUI.Services;

/// <summary>The panel's and the log's words for each <see cref="MukanaWallReason"/>.</summary>
public static class MukanaWallReasonText
{
    /// <summary>A Program-held member the current build no longer considers (the wall changes at the next Take).</summary>
    public const string HeldUntilCut = "Held until the cut";

    public static string For(MukanaWallReason reason, string? label) => reason switch
    {
        MukanaWallReason.Pinned => string.IsNullOrWhiteSpace(label) ? "Pinned" : $"Pinned ({label.Trim()})",
        MukanaWallReason.Added => "Added",
        MukanaWallReason.HandQueued => "Hand: queued",
        MukanaWallReason.HandActive => "Hand: active",
        MukanaWallReason.HandCalled => "Hand: answered",
        MukanaWallReason.HandRaised => "Hand: raised",
        MukanaWallReason.AnsweredEarlier => "Answered earlier this question",
        MukanaWallReason.NotInMeeting => "Not in meeting",
        MukanaWallReason.Ambiguous => "Ambiguous name",
        MukanaWallReason.NoVideo => "No video",
        MukanaWallReason.SpeakerDirectorExcluded => "Excluded from the speaker director",
        MukanaWallReason.Excluded => "Excluded in this scene",
        MukanaWallReason.RemovedThisQuestion => "Removed for this question",
        MukanaWallReason.OverTileLimit => "Over the tile limit",
        _ => reason.ToString(),
    };
}

/// <summary>Program-held members the current build no longer considers: a member with no row in People. The panel and
/// tiles.hands.state both list them as "Held until the cut".</summary>
public static class MukanaWallHeld
{
    public static IReadOnlyList<(string SourceId, string Name)> Find(IReadOnlyList<MukanaWallPerson> people, IReadOnlyList<string> members,
        Func<string, string?> nameFor)
    {
        var listed = new HashSet<string>(StringComparer.Ordinal);
        foreach (var p in people) if (p.SourceId is { } id) listed.Add(id);
        var held = new List<(string, string)>();
        foreach (var id in members) if (listed.Add(id)) held.Add((id, nameFor(id) ?? id));
        return held;
    }
}

/// <summary>
/// One launch.log line per hands-wall membership change: <c>mukana-hands: &lt;scene&gt; +/-&lt;name&gt; (&lt;reason&gt;)</c>.
/// It diffs each build's members against the last build of the same scene, so the many callers that build the wall log a
/// change once. Names and reasons only; never question text. UI-thread only.
/// </summary>
public sealed class MukanaHandsMembershipLog
{
    private readonly Dictionary<string, (string? Question, List<string> Members, Dictionary<string, string> Names)> _last = new(StringComparer.Ordinal);

    public void Forget(string sceneId) => _last.Remove(sceneId);

    public IReadOnlyList<string> Observe(string sceneId, string sceneName, string? questionId, IReadOnlyList<string> members,
        IReadOnlyList<MukanaWallPerson> people, Func<string, string?> nameFor)
    {
        var bySource = new Dictionary<string, MukanaWallPerson>(StringComparer.Ordinal);
        foreach (var p in people) if (p.SourceId is { } id) bySource.TryAdd(id, p);
        var had = _last.TryGetValue(sceneId, out var last);
        var before = had ? last.Members : [];
        var names = new Dictionary<string, string>(StringComparer.Ordinal);
        var lines = new List<string>();
        var now = members.ToHashSet(StringComparer.Ordinal);
        var was = before.ToHashSet(StringComparer.Ordinal);

        string NameOf(string id) => bySource.TryGetValue(id, out var p) ? p.Name
            : nameFor(id) ?? (had && last.Names.TryGetValue(id, out var n) ? n : id);

        foreach (var id in before.Where(id => !now.Contains(id)))
        {
            var reason = bySource.TryGetValue(id, out var p) ? MukanaWallReasonText.For(p.Reason, p.Label)
                : had && !string.Equals(last.Question, questionId, StringComparison.Ordinal) ? "Question changed"
                : "Left the wall";
            lines.Add($"mukana-hands: {sceneName} -{NameOf(id)} ({reason})");
        }
        foreach (var id in members.Where(id => !was.Contains(id)))
        {
            var reason = bySource.TryGetValue(id, out var p) ? MukanaWallReasonText.For(p.Reason, p.Label) : MukanaWallReasonText.HeldUntilCut;
            lines.Add($"mukana-hands: {sceneName} +{NameOf(id)} ({reason})");
        }
        foreach (var id in members) names[id] = NameOf(id);
        _last[sceneId] = (questionId, [.. members], names);
        return lines;
    }
}
