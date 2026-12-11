namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Per-scene hold on the hands-driven Tiles membership while the scene is on Program, so
/// the wall does not reshuffle on air. Not on Program: follow the live set. On Program:
/// hold the set taken at the moment of going live (the <c>seed</c> when given, else the live
/// set), filtered to members still present. The held set never grows: a leaver drops and
/// nobody is added in their place. UI-thread only; deliberately not thread-safe.
/// </summary>
public sealed class TilesHandsFreeze
{
    private readonly Dictionary<string, IReadOnlyList<string>> _held = new(StringComparer.Ordinal);

    public IReadOnlyList<string> Members(string sceneId, bool onProgram, IReadOnlyList<string> live, IReadOnlyCollection<string> present,
        IReadOnlyList<string>? seed = null)
    {
        if (!onProgram)
        {
            _held.Remove(sceneId);
            return live;
        }
        if (!_held.TryGetValue(sceneId, out var held))
        {
            held = (seed ?? live).ToList();
            _held[sceneId] = held;
        }
        var here = present as ISet<string> ?? new HashSet<string>(present, StringComparer.Ordinal);
        return held.Where(here.Contains).ToList();
    }
}
