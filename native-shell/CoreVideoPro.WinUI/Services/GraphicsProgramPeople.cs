using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>W5 Task 5.3: who is on Program, for the thumbnail service. Pure: the shell hands it what the Program scene routes and what the
/// core reports; no I/O, no command to Program (a thumbnail is a private render).</summary>
internal static class GraphicsProgramPeople
{
    /// <summary>Guest entries routed in the Program scene come first, then the Tile names plates whose core tile state is "shown". At most
    /// <see cref="GraphicsRowThumbnails.MaxPeople"/> (16). A person is listed once per row.</summary>
    public static IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)> Compute(IReadOnlyList<GraphicsPlaylistEntry> routedGuests,
        IReadOnlyList<GraphicsPlaylistRow> rows, Func<string, IReadOnlyList<GraphicsTileNamePlate>> platesOf, NativeGraphicsState? state)
    {
        var result = new List<(string, GraphicsPlaylistEntry)>(); var seen = new HashSet<(string, string)>();
        foreach (var entry in routedGuests)
            if (result.Count < GraphicsRowThumbnails.MaxPeople && seen.Add((entry.RowId, entry.SourceId))) result.Add((entry.RowId, entry));
        if (state is null) return result;
        foreach (var row in rows.Where(r => r.Kind == GraphicsPlaylistRow.TileNames))
            foreach (var plate in platesOf(row.Id))
            {
                if (result.Count >= GraphicsRowThumbnails.MaxPeople) return result;
                var shown = state.Instances.FirstOrDefault(i => i.InstanceId == GraphicsPlayoutService.InstanceIdFor(row.Id, plate.SourceId))?.Tile?.State == "shown";
                if (shown && seen.Add((row.Id, plate.SourceId))) result.Add((row.Id, GraphicsTileNames.Entry(row, plate)));
            }
        return result;
    }

    public static string Signature(IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)> people) =>
        string.Join('|', people.Select(p => $"{p.RowId}:{p.Entry.SourceId}:{p.Entry.Label}:{p.Entry.Title}"));
}

/// <summary>Sends the people list to the thumbnail service only when it changed (the service also dedups by body, this keeps the
/// debounce timer quiet), and relays person-picture events to the UI thread.</summary>
internal sealed class GraphicsPeopleFeed(Action<IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)>> sink)
{
    private string? _signature;
    public IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)> Current { get; private set; } = [];

    /// <summary>True when the list differed and the sink was called. An empty list after a cut prunes the departed people.</summary>
    public bool Update(IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)> people)
    {
        var signature = GraphicsProgramPeople.Signature(people);
        if (signature == _signature) return false;
        _signature = signature; Current = people; sink(people);
        return true;
    }

    /// <summary>A new thumbnail service has been told nothing yet: the next update is sent even if unchanged.</summary>
    public void Forget() => _signature = null;

    /// <summary>Wraps a person-picture handler so it always runs through <paramref name="onUi"/>.</summary>
    public static Action<string, string> OnUiThread(Action<Action> onUi, Action<string, string> handler) => (rowId, sourceId) => onUi(() => handler(rowId, sourceId));
}
