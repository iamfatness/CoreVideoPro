using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class OnAirNamesTests
{
    private static readonly Dictionary<int, (string Name, string Location)> Registry = new()
    {
        [1685] = ("Bill Davis", "Austin"),
        [1383] = ("J.J. Mc Kenna", "Santa Venetia, CA"),
        [4242] = ("Bee", "X"),
    };

    private static MukanaPanelist? Reg(int pin) =>
        Registry.TryGetValue(pin, out var r) ? new MukanaPanelist(pin, r.Name, r.Location, true) : null;

    private static MukanaPanelist? NoReg(int pin) => null;

    private static OnAirNameBook Build(IReadOnlyList<MukanaNameCandidate> c, bool enabled = true,
        Func<int, MukanaPanelist?>? reg = null, IReadOnlyDictionary<int, string>? links = null) =>
        OnAirNames.Build(c, MukanaNames.Resolve(c, links ?? new Dictionary<int, string>(), reg ?? Reg), enabled);

    private static MukanaNameCandidate Z(string id, string raw) => new(id, raw, true);
    private static readonly IReadOnlyDictionary<string, string> NoTyped = new Dictionary<string, string>();

    [Fact]
    public void Mukana_name_and_location_are_defaults()
    {
        var b = Build([Z("zoom:a", "bill davis | 1685 | Austin")]);
        Assert.Equal("Bill Davis", b.DefaultName("zoom:a", "raw"));
        Assert.Equal("Austin", b.DefaultLine("zoom:a", "derived"));
        Assert.Equal("Bill Davis", b.Effective(NoTyped)["zoom:a"]);
    }

    [Fact]
    public void Typed_name_wins_and_mukana_line_still_applies()
    {
        var b = Build([Z("zoom:a", "Bill | 1685")]);
        var typed = new Dictionary<string, string> { ["zoom:a"] = "Dr. Bill" };
        Assert.Equal("Dr. Bill", b.Effective(typed)["zoom:a"]);
        Assert.Equal("Austin", b.DefaultLine("zoom:a", "derived"));
    }

    [Fact]
    public void Hidden_line_beats_mukana_location()
    {
        var b = Build([Z("zoom:a", "Bill | 1685")]);
        var overrides = new Dictionary<string, string> { ["zoom:a"] = "" };
        var (title, org) = SourceLowerThirdText.Resolve(overrides, "zoom:a", b.DefaultLine("zoom:a", "Guest"), "");
        Assert.Equal("", title);
        Assert.Equal("", org);
    }

    [Fact]
    public void Unmatched_zoom_name_is_cleaned()
    {
        var b = Build([Z("zoom:a", "J.J. Mc Kenna | 1383 | Santa Venetia, CA")], reg: NoReg);
        Assert.Equal("J.J. Mc Kenna", b.DefaultName("zoom:a", "x"));
        Assert.Equal("derived", b.DefaultLine("zoom:a", "derived"));
        Assert.Empty(b.DefaultLines);
    }

    [Fact]
    public void Plain_name_has_no_entry()
    {
        var b = Build([Z("zoom:a", "Ann Lee")]);
        Assert.Empty(b.DefaultNames);
        Assert.Equal("Ann Lee", b.DefaultName("zoom:a", "Ann Lee"));
    }

    [Fact]
    public void Disabled_uses_cleaned_zoom_and_no_lines()
    {
        var b = Build([Z("zoom:a", "Bill Davis | 1685 | Austin")], enabled: false);
        Assert.Equal("Bill Davis", b.DefaultName("zoom:a", "raw"));
        Assert.Empty(b.DefaultLines);
        Assert.Empty(b.Matches);
    }

    [Fact]
    public void Registry_survives_online_list_loss()
    {
        var c = new[] { Z("zoom:a", "Bill | 1685") };
        var both = Build(c);
        var registryOnly = Build(c, reg: p => Reg(p) is { } r ? r with { Online = false } : null);
        Assert.Equal(both.DefaultNames, registryOnly.DefaultNames);
        Assert.Equal(both.DefaultLines, registryOnly.DefaultLines);
    }

    [Fact]
    public void Book_change_after_disconnect_falls_back_to_cleaned_zoom()
    {
        var c = new[] { Z("zoom:a", "Bill Davis | 1685 | Austin") };
        var gone = Build(c, reg: NoReg);
        Assert.Equal("Bill Davis", gone.DefaultName("zoom:a", "raw"));
        Assert.Equal("none", gone.DefaultLine("zoom:a", "none"));
        Assert.DoesNotContain("Austin", gone.DefaultLines.Values);
    }

    [Fact]
    public void Local_candidate_gets_mukana_name_only_by_link()
    {
        var c = new[] { new MukanaNameCandidate("cam:1", "Camera 1", false) };
        var b = Build(c, links: new Dictionary<int, string> { [1685] = "cam:1" });
        Assert.Equal("Bill Davis", b.DefaultName("cam:1", "Camera 1"));
        var plain = Build(c);
        Assert.Empty(plain.DefaultNames);
    }

    [Fact]
    public void Signature_equal_for_equal_inputs()
    {
        var c = new[] { Z("zoom:a", "Bill | 1685"), Z("zoom:b", "Ann Lee") };
        Assert.Equal(Build(c).Signature, Build(c).Signature);
        Assert.NotEqual(Build(c).Signature, Build(c, enabled: false).Signature);
    }

    [Fact]
    public void Origin_reports_typed_mukana_zoom()
    {
        var b = Build([Z("zoom:a", "Bill | 1685"), Z("zoom:b", "Ann Lee")]);
        var typed = new Dictionary<string, string> { ["zoom:a"] = "Dr. Bill", ["zoom:b"] = "  " };
        Assert.Equal(NameOrigin.Typed, b.Origin("zoom:a", typed));
        Assert.Equal(NameOrigin.Mukana, b.Origin("zoom:a", NoTyped));
        Assert.Equal(NameOrigin.Zoom, b.Origin("zoom:b", typed));
        Assert.Equal(NameOrigin.Zoom, b.Origin(null, typed));
    }

    [Fact]
    public void LogLines_report_gain_change_loss_ambiguous()
    {
        var c = new[] { Z("zoom:a", "Bill | 1685") };
        var empty = Build(c, reg: NoReg);
        var full = Build(c);
        var gain = OnAirNames.LogLines(empty, full, MukanaNames.Resolve(c, new Dictionary<int, string>(), Reg));
        Assert.Equal(["mukana-names: zoom:a -> PIN 1685 (pin-in-name) \"Bill Davis\" / \"Austin\""], gain);

        var lost = OnAirNames.LogLines(full, empty, MukanaNames.Resolve(c, new Dictionary<int, string>(), NoReg));
        Assert.Equal(["mukana-names: zoom:a lost PIN 1685"], lost);

        Assert.Empty(OnAirNames.LogLines(full, full, MukanaNames.Resolve(c, new Dictionary<int, string>(), Reg)));

        MukanaPanelist? Reg2(int p) => p == 1685 ? new MukanaPanelist(1685, "William Davis", "Austin", false) : null;
        var changed = Build(c, reg: Reg2);
        Assert.Single(OnAirNames.LogLines(full, changed, MukanaNames.Resolve(c, new Dictionary<int, string>(), Reg2)));

        var amb = new[] { Z("zoom:a", "x 1383 4242") };
        var ambResult = MukanaNames.Resolve(amb, new Dictionary<int, string>(), Reg);
        var lines = OnAirNames.LogLines(OnAirNameBook.Empty, OnAirNames.Build(amb, ambResult, true), ambResult);
        Assert.Equal(["mukana-names: zoom:a ambiguous PINs 1383,4242"], lines);
    }

    [Fact]
    public void Ambiguity_changes_signature_and_logs_only_on_change()
    {
        var amb = new[] { Z("zoom:a", "x 1383 4242") };
        var plain = new[] { Z("zoom:a", "x") };
        var ambBook = Build(amb);
        Assert.Equal([1383, 4242], ambBook.Ambiguous["zoom:a"]);
        Assert.NotEqual(Build(plain).Signature, ambBook.Signature);
        var r = MukanaNames.Resolve(amb, new Dictionary<int, string>(), Reg);
        Assert.Empty(OnAirNames.LogLines(ambBook, Build(amb), r));
        Assert.Single(OnAirNames.LogLines(Build(plain), ambBook, r));
    }

    [Fact]
    public void Disabled_book_has_no_ambiguity()
    {
        Assert.Empty(Build([Z("zoom:a", "x 1383 4242")], enabled: false).Ambiguous);
    }
}
