using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Pure rule for a hands-driven wall: no trustworthy hands data keeps the last members; known hands resolve through the matcher.</summary>
public static class MukanaHandsMembership
{
    public static IReadOnlyList<string> Resolve(
        MukanaHands? hands,
        bool handsKnown,
        IReadOnlyList<string> lastMembers,
        IReadOnlyDictionary<int, string> links,
        IReadOnlyList<MukanaHandCandidate> candidates,
        IReadOnlySet<string> excluded)
    {
        // Unknown data reuses the last list, but never seats someone who is excluded now (host, self, reserved).
        if (hands is null || !handsKnown) return lastMembers.Where(id => !excluded.Contains(id)).ToList();
        return MukanaHandsMatcher.Members(MukanaHandsMatcher.Match(hands.Panelists, links, candidates, excluded));
    }
}
