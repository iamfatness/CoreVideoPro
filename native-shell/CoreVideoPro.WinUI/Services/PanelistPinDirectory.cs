namespace CoreVideoPro.WinUI.Services;

/// <summary>An input that may carry a panelist PIN. Local to the PC: names and ids never go to the tally service.</summary>
public sealed record PinPerson(string SourceId, string Name);

/// <summary>
/// Maps panelist PINs to the on-air source ids that carry them (#1426). Zoom people match by a 3-8 digit PIN token in
/// their name (<see cref="MukanaNames.PinTokens"/>); a hands-wall link ADDS its input to the PIN (it never replaces name
/// matches, so a laptop named "Dana 1685" and a phone linked to 1685 both count); local inputs get a PIN only through a link. A PIN is "known" only when a source carries it, so a registered PIN with nobody in the
/// meeting stays out of <see cref="SourcesByPin"/> (<c>mukanaPins</c> is accepted for the caller but does not widen it).
/// </summary>
public sealed class PanelistPinDirectory
{
    private const int MaxPin = 99_999_999; // 8 digits; PinTokens already enforces the 3-digit minimum

    private readonly Dictionary<int, List<PinPerson>> _people;

    public IReadOnlyDictionary<int, IReadOnlySet<string>> SourcesByPin { get; }

    private PanelistPinDirectory(Dictionary<int, List<PinPerson>> people)
    {
        _people = people;
        SourcesByPin = people.ToDictionary(p => p.Key,
            p => (IReadOnlySet<string>)p.Value.Select(x => x.SourceId).ToHashSet(StringComparer.Ordinal));
    }

    public IReadOnlyList<PinPerson> PeopleFor(int pin) =>
        _people.TryGetValue(pin, out var l) ? l : Array.Empty<PinPerson>();

    public static PanelistPinDirectory Build(
        IReadOnlyList<PinPerson> zoomPeople,
        IReadOnlyList<PinPerson> localInputs,
        IReadOnlyList<int> mukanaPins,
        IReadOnlyDictionary<int, string> links)
    {
        var people = new Dictionary<int, List<PinPerson>>();
        void Add(int pin, PinPerson p)
        {
            if (!people.TryGetValue(pin, out var l)) people[pin] = l = new List<PinPerson>();
            if (!l.Any(x => x.SourceId == p.SourceId)) l.Add(p);
        }

        var byId = new Dictionary<string, PinPerson>(StringComparer.Ordinal);
        foreach (var p in zoomPeople.Concat(localInputs)) byId.TryAdd(p.SourceId, p);

        foreach (var (pin, sourceId) in links)
            Add(pin, byId.TryGetValue(sourceId, out var p) ? p : new PinPerson(sourceId, ""));

        foreach (var person in zoomPeople)
            foreach (var pin in MukanaNames.PinTokens(person.Name))
            {
                if (pin > MaxPin) continue;
                Add(pin, person);
            }
        return new PanelistPinDirectory(people);
    }
}
