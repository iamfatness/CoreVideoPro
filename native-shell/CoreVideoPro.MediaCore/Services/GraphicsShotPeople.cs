using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>One person on the Program shot, for the rail's "For this shot" section. <paramref name="TileState"/> is the core's raw plate
/// state ("" when none); <paramref name="PlateDrawn"/> is true only while a plate is up for them (shown or one-up).</summary>
public sealed record GraphicsShotPerson(string SourceId, string Name, string Title, string Origin, string TileState, bool PlateDrawn,
    string? GuestRowId, bool LowerThirdOnAir, IReadOnlyList<string> Flags, string AsideName = "");

/// <summary>W4 Task 4.3: the people on this shot and their name state. Pure; consumes the W2 people list.</summary>
public static class GraphicsShotPeople
{
    public const string NoPlate = "no name plate", NameOnTile = "name on the tile";

    /// <summary>People on Program in slot order: every tile person whose plate is shown, one-up, stepping aside for a lower third or too small
    /// (on screen, but no readable plate), plus anyone a Guest entry routes on Program. "not-in-scene" people are not on the shot.</summary>
    public static IReadOnlyList<GraphicsShotPerson> OnProgram(IReadOnlyList<GraphicsTilePerson> tilePeople,
        IReadOnlyList<GraphicsPlaylistEntry> guestEntriesOnProgram, Func<string, bool> lowerThirdOnAirFor)
    {
        var guests = new Dictionary<string, GraphicsPlaylistEntry>(StringComparer.Ordinal);
        foreach (var g in guestEntriesOnProgram) guests.TryAdd(g.SourceId, g);
        var ordered = new List<(int Slot, GraphicsShotPerson Person)>();
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var t in tilePeople)
        {
            guests.TryGetValue(t.SourceId, out var guest);
            if (t.TileState is not ("shown" or "one-up" or "lower-third" or "too-small") && guest is null) continue;
            if (!seen.Add(t.SourceId)) continue;
            ordered.Add((t.SlotNumber, new(t.SourceId, t.Name.Length > 0 ? t.Name : guest?.Label ?? "", guest?.Title ?? "", t.Origin, t.TileState,
                t.TileState is "shown" or "one-up", guest?.RowId, lowerThirdOnAirFor(t.SourceId), t.Flags, t.AsideName)));
        }
        foreach (var g in guests.Values)
            if (seen.Add(g.SourceId))
                ordered.Add((g.SlotNumber ?? int.MaxValue, new(g.SourceId, g.Label, g.Title, "", "", false, g.RowId, lowerThirdOnAirFor(g.SourceId), [])));
        return [.. ordered.OrderBy(o => o.Slot).Select(o => o.Person)];
    }

    /// <summary>The state of one person's name in words, from the core's tile state; never claims a plate that is not drawn.</summary>
    public static string StateText(GraphicsShotPerson p) => p.TileState switch
    {
        "shown" or "one-up" => NameOnTile,
        "lower-third" => p.AsideName.Length > 0 ? GraphicsOperateWords.StepsAsideFor(p.AsideName) : GraphicsOperateWords.NamedByLowerThird,
        "too-small" => GraphicsOperateWords.TileTooSmall,
        "not-in-scene" => GraphicsOperateWords.NotInThisScene,
        _ => NoPlate,
    };

    public static string Summary(IReadOnlyList<GraphicsShotPerson> people, bool namesOn, bool rowUp)
    {
        if (people.Count == 0) return "No participant names available for this shot.";
        var named = people.Count(p => p.Name.Length > 0 && (p.PlateDrawn || p.LowerThirdOnAir));
        var small = people.Count(p => p.TileState == "too-small" && !p.LowerThirdOnAir);
        if (rowUp && small > 0)
        {
            var fit = $"{GraphicsOperateWords.SmallTiles(small)} for names. Enlarge the tiles to show their names.";
            return named == 0 ? fit : $"{named} named on screen. {fit}";
        }
        if (!namesOn) return "Participant names are off for this scene.";
        if (!rowUp) return "Participant names are on for this scene. Tile names are hidden: press Show names.";
        return $"{named} named on screen.";
    }
}
