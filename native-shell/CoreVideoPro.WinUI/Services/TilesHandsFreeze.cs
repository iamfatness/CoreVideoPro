namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Per-scene hold on the hands-driven Tiles membership while the scene is on Program, so
/// the wall does not reshuffle on air. Not on Program: follow the live set. On Program:
/// hold the set taken at the moment of going live, filtered to members still present.
/// UI-thread only; deliberately not thread-safe.
/// </summary>
public sealed class TilesHandsFreeze
{
    private readonly Dictionary<string, IReadOnlyList<string>> _held = new(StringComparer.Ordinal);

    public IReadOnlyList<string> Members(string sceneId, bool onProgram, IReadOnlyList<string> live, IReadOnlyCollection<string> present)
    {
        if (!onProgram)
        {
            _held.Remove(sceneId);
            return live;
        }
        if (!_held.TryGetValue(sceneId, out var held))
        {
            _held[sceneId] = live.ToList();
            return live;
        }
        var here = present as ISet<string> ?? new HashSet<string>(present, StringComparer.Ordinal);
        return held.Where(here.Contains).ToList();
    }
}
