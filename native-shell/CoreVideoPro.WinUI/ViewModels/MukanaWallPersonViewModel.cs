using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>One row of the hands panel's "On the wall" list: a person the wall considered, or a Program-held member the
/// current build no longer considers ("Held until the cut"). Immutable; the panel rebuilds its rows wholesale.</summary>
public sealed class MukanaWallPersonViewModel
{
    public MukanaWallPersonViewModel(MukanaWallPerson person, bool pinned = false)
    {
        Key = person.Key;
        Name = person.Name;
        Label = string.IsNullOrWhiteSpace(person.Label) ? null : person.Label.Trim();
        SourceId = person.SourceId;
        Seated = person.Seated;
        Reason = person.Reason;
        IsPinned = pinned || person.Reason == MukanaWallReason.Pinned;
        ReasonText = MukanaWallReasonText.For(person.Reason, person.Label);
    }

    private MukanaWallPersonViewModel(string sourceId, string name)
    {
        Key = "";
        Name = name;
        SourceId = sourceId;
        Seated = true;
        IsHeld = true;
        ReasonText = MukanaWallReasonText.HeldUntilCut;
    }

    /// <summary>A member Program holds from the last Take who has no row in the current build.</summary>
    public static MukanaWallPersonViewModel Held(string sourceId, string name) => new(sourceId, name);

    public string Key { get; }
    public string Name { get; }
    public string? Label { get; }
    public string? SourceId { get; }
    public bool Seated { get; }
    public bool IsHeld { get; }
    public bool IsPinned { get; }
    public MukanaWallReason? Reason { get; }
    public string ReasonText { get; }
    public string SeatText => Seated ? "On the wall" : "Not seated";

    /// <summary>Pinned people are unpinned from the Pinned list; a removed person stays out until the question changes.</summary>
    public bool CanUnpin => IsPinned && !IsHeld;
    public bool CanRemove => !IsHeld && !IsPinned && Key.Length > 0 && Reason != MukanaWallReason.RemovedThisQuestion;
    public bool CanAct => CanUnpin || CanRemove;
    public string ActionText => CanUnpin ? "Unpin" : "Remove";
    public string AutomationName => $"{Name}, {ReasonText}, {SeatText}";
}

/// <summary>One saved pinned person, for the Pinned list.</summary>
public sealed class MukanaPinnedRowViewModel(PinnedPerson person)
{
    public string DisplayName { get; } = person.DisplayName ?? "";
    public string LabelText { get; } = string.IsNullOrWhiteSpace(person.Label) ? "Pinned" : person.Label.Trim();
    public string AutomationName => $"{LabelText}: {DisplayName}";
    public string MoveUpName => $"Move {DisplayName} up";
    public string MoveDownName => $"Move {DisplayName} down";
}

/// <summary>Builds the "On the wall" rows. Pure so the held-until-the-cut rule is testable.</summary>
public static class MukanaWallPanelRows
{
    /// <param name="people">The wall's last per-person view of the scene (<see cref="MukanaHandsWall.People"/>).</param>
    /// <param name="members">What the same build returned (on Program: the held list).</param>
    /// <param name="nameFor">Source id to display name, for held members without a row.</param>
    /// <param name="pinnedKeys">"name:&lt;normalised&gt;" keys of the scene's pinned people, so a pinned person who is not
    /// in the meeting offers Unpin, not Remove.</param>
    public static IReadOnlyList<MukanaWallPersonViewModel> Build(IReadOnlyList<MukanaWallPerson> people, IReadOnlyList<string> members,
        Func<string, string?> nameFor, IReadOnlySet<string>? pinnedKeys = null)
    {
        var rows = new List<MukanaWallPersonViewModel>(people.Count + 2);
        var listed = new HashSet<string>(StringComparer.Ordinal);
        foreach (var p in people)
        {
            rows.Add(new MukanaWallPersonViewModel(p, pinnedKeys?.Contains(p.Key) == true));
            if (p.SourceId is { } id) listed.Add(id);
        }
        foreach (var id in members)
            if (listed.Add(id)) rows.Add(MukanaWallPersonViewModel.Held(id, nameFor(id) ?? id));
        return rows;
    }
}
