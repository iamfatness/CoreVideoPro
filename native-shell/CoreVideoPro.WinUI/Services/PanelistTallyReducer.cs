namespace CoreVideoPro.WinUI.Services;

/// <summary>PIN lists sent to the tally service. Sorted, so equality is structural.</summary>
public sealed record TallyLists(IReadOnlyList<int> Program, IReadOnlyList<int> Preview, IReadOnlyList<int> Known);

public static class PanelistTallyReducer
{
    /// <summary>A PIN is on Program when any carrying source is on Program; Preview only when none is, so Program wins.</summary>
    public static TallyLists Reduce(PanelistPinDirectory d, IReadOnlySet<string> program, IReadOnlySet<string> preview)
    {
        var prog = new SortedSet<int>();
        var prev = new SortedSet<int>();
        foreach (var (pin, sources) in d.SourcesByPin)
        {
            if (sources.Any(program.Contains)) prog.Add(pin);
            else if (sources.Any(preview.Contains)) prev.Add(pin);
        }
        return new TallyLists(prog.ToList(), prev.ToList(), d.SourcesByPin.Keys.Order().ToList());
    }
}
