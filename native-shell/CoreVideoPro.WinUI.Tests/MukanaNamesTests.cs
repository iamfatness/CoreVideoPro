using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class MukanaNamesTests
{
    private static readonly Dictionary<int, (string Name, string Location)> Registry = new()
    {
        [1685] = ("Bill Davis", "Austin"),
        [1383] = ("J.J. Mc Kenna", "Santa Venetia, CA"),
        [4242] = ("Bee", "X"),
        [1234] = ("Unknown", ""),
    };

    private static MukanaPanelist? Reg(int pin) =>
        Registry.TryGetValue(pin, out var r) ? new MukanaPanelist(pin, r.Name, r.Location, true) : null;

    private static MukanaNameCandidate Zoom(string id, string raw) => new(id, raw, true);

    private static MukanaNameResult Run(IReadOnlyList<MukanaNameCandidate> c, IReadOnlyDictionary<int, string>? links = null) =>
        MukanaNames.Resolve(c, links ?? new Dictionary<int, string>(), Reg);

    [Theory]
    [InlineData("Bill Davis | 1685 | Austin", new[] { 1685 })]
    [InlineData("#1685", new[] { 1685 })]
    [InlineData("Room 12", new int[0])]
    [InlineData("12345", new[] { 12345 })]
    [InlineData("Ann1685", new[] { 1685 })]
    [InlineData("1685 | 1685", new[] { 1685 })]
    [InlineData("١٦٨٥", new int[0])]
    public void PinTokens_finds_standalone_runs(string raw, int[] expected) =>
        Assert.Equal(expected, MukanaNames.PinTokens(raw));

    [Fact]
    public void Pin_in_name_matches_registered_pin()
    {
        var r = Run([Zoom("zoom:a", "Bill Davis | 1685 | Austin")]);
        var m = Assert.Single(r.Matches).Value;
        Assert.Equal(new MukanaNameMatch("zoom:a", 1685, "Bill Davis", "Austin", MukanaNameHow.PinInName), m);
    }

    [Fact]
    public void Pin_only_name_matches() =>
        Assert.Equal(1685, Run([Zoom("zoom:a", "1685")]).Matches["zoom:a"].Pin);

    [Fact]
    public void Unregistered_pin_does_not_match() =>
        Assert.Empty(Run([Zoom("zoom:a", "J.J. | 9999 | Town")]).Matches);

    [Fact]
    public void Two_registered_pins_are_ambiguous()
    {
        var r = Run([Zoom("zoom:a", "Ann 1383 Bee 4242")]);
        Assert.Empty(r.Matches);
        Assert.Equal(new[] { 1383, 4242 }, r.Ambiguous["zoom:a"]);
    }

    [Fact]
    public void Unregistered_extra_number_does_not_make_ambiguous()
    {
        var r = Run([Zoom("zoom:a", "Bill 1685 | 555")]);
        Assert.Equal(1685, r.Matches["zoom:a"].Pin);
        Assert.Empty(r.Ambiguous);
    }

    [Fact]
    public void Link_beats_pin_in_name()
    {
        var r = Run([Zoom("zoom:a", "Someone 4242")], new Dictionary<int, string> { [1685] = "zoom:a" });
        var m = r.Matches["zoom:a"];
        Assert.Equal(1685, m.Pin);
        Assert.Equal(MukanaNameHow.Linked, m.How);
    }

    [Fact]
    public void Linked_pin_belongs_only_to_its_input()
    {
        var r = Run([Zoom("zoom:a", "Ann"), Zoom("zoom:b", "Bill | 1685")], new Dictionary<int, string> { [1685] = "zoom:a" });
        Assert.True(r.Matches.ContainsKey("zoom:a"));
        Assert.False(r.Matches.ContainsKey("zoom:b"));
    }

    [Fact]
    public void Same_pin_on_two_inputs_both_match()
    {
        var r = Run([Zoom("zoom:a", "Bill 1685"), Zoom("zoom:b", "Bill 1685")]);
        Assert.Equal(1685, r.Matches["zoom:a"].Pin);
        Assert.Equal(1685, r.Matches["zoom:b"].Pin);
    }

    [Fact]
    public void Local_input_matches_by_link_only()
    {
        var local = new MukanaNameCandidate("capture:x", "Cam 1685", false);
        Assert.Empty(Run([local]).Matches);
        var linked = Run([local], new Dictionary<int, string> { [1685] = "capture:x" });
        Assert.Equal(MukanaNameHow.Linked, linked.Matches["capture:x"].How);
    }

    [Fact]
    public void Unknown_registry_name_counts_as_blank() =>
        Assert.Equal("", Run([Zoom("zoom:a", "x 1234")]).Matches["zoom:a"].Name);

    [Fact]
    public void Two_links_to_one_input_lowest_pin_wins()
    {
        var r = Run([Zoom("zoom:a", "Ann")], new Dictionary<int, string> { [4242] = "zoom:a", [1685] = "zoom:a" });
        Assert.Equal(1685, r.Matches["zoom:a"].Pin);
    }
}
