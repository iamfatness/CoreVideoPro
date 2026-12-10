using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>One row of the Hands panel: an immutable view of a hand and how it matched a live source.
/// The panel rebuilds its rows wholesale, so nothing here raises PropertyChanged.</summary>
public sealed class MukanaHandRowViewModel
{
    private readonly MukanaHandMatch _match;

    public MukanaHandRowViewModel(MukanaHandMatch match, string? sourceName)
    {
        _match = match;
        MatchedName = sourceName;
    }

    public int? Pin => _match.Hand.Pin;
    public string Name => _match.Hand.Name;
    public string NumberText => _match.Hand.Pin is { } pin ? "#" + pin : "";
    public string Location => _match.Hand.Location;
    public string StatusText => _match.Hand.Status == MukanaHandStatus.Queued ? "Queued" : "Raised";
    public string? MatchedName { get; }
    public MukanaMatchKind Kind => _match.Kind;

    public string BadgeText => _match.Kind switch
    {
        MukanaMatchKind.Linked => "✓ Linked",
        MukanaMatchKind.NumberInName => "# Number",
        MukanaMatchKind.NameGuess => "≈ Guess",
        MukanaMatchKind.NoVideo => "No video",
        MukanaMatchKind.Excluded => "Excluded",
        _ => "Unmatched",
    };

    public bool IsGuess => _match.Kind == MukanaMatchKind.NameGuess;
    public bool IsNotGuess => !IsGuess;
    public bool HasMatchedName => !string.IsNullOrEmpty(MatchedName);
    public bool CanUnlink => _match.Kind == MukanaMatchKind.Linked && _match.Hand.Pin is not null;
    /// <summary>A link is keyed by the hand's number, so a hand without one cannot be linked.</summary>
    public bool CanLink => _match.Hand.Pin is not null;
    public string LinkButtonText => CanUnlink ? "Unlink" : "Link to…";
    public string AutomationName => $"{Name} {NumberText} {StatusText}, {BadgeText}";
    public string LinkAutomationName => $"{LinkButtonText} {Name} {NumberText}".Trim();
}

/// <summary>The Hands panel header, by precedence. Pure so the order is testable.</summary>
public static class MukanaHandsHeader
{
    /// <summary>How many hands the wall really seats: the same resolve the wall uses (exclusions through the roster, MaxTiles cap),
    /// without touching freeze or any other state.</summary>
    public static int WallCount(Models.DynamicGallerySettings settings, IReadOnlyList<MukanaHandMatch> matches,
        IReadOnlyList<TilesIdentityPolicy.Person> roster, string? meetingId) =>
        TilesMembershipPolicy.Resolve(settings, [], null, roster, meetingId, MukanaHandsMatcher.Members(matches)).Count;

    public static string Text(bool frozenOnProgram, bool hasEndpoint, string status, bool handsLive, bool includeRaised, int handCount, int wallCount)
    {
        if (frozenOnProgram) return "Frozen while on Program";
        // No endpoint is checked before "paused": a never-connected source also reports not live.
        if (!hasEndpoint) return "Connect Mukana (MukanaAPI) to use raised hands.";
        if (!handsLive) return "Mukana hands paused: " + status;
        if (!includeRaised) return "Raised hands need the live connection";
        return $"{handCount} hands · {wallCount} on the wall";
    }
}
