using System.Text.Json;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>OH2 Plan 2 Task 1: a question's location picks a shipped flag asset, or none. A trailing US state code after a comma is the
/// US flag (the OH2 US-state bug), and an unshipped country gives no flag so the layer collapses.</summary>
public sealed class GraphicsQuestionFlagsTests
{
    [Theory]
    // US and Canada.
    [InlineData("Santa Venetia, CA", "flag-us")]
    [InlineData("Henderson, TX", "flag-us")]
    [InlineData("Washington, D.C. USA", "flag-us")]
    [InlineData("San Juan, PR", "flag-us")]
    [InlineData("Wilmington, DE", "flag-us")]
    [InlineData("Toronto, ON", "flag-ca")]
    // Ruling 2026-12-08: state and province full names come before country names; a US state code with no comma is the US.
    [InlineData("Atlanta, Georgia", "flag-us")]
    [InlineData("Tbilisi, Georgia", "flag-us")]
    [InlineData("San Juan, Puerto Rico", "flag-us")]
    [InlineData("Seattle, Washington", "flag-us")]
    [InlineData("Washington, District of Columbia", "flag-us")]
    [InlineData("Santa Fe, New Mexico", "flag-us")]
    [InlineData("Halifax, Nova Scotia", "flag-ca")]
    [InlineData("Montreal, Québec", "flag-ca")]
    [InlineData("Austin TX", "flag-us")]
    [InlineData("Austin CA", "flag-ca")]
    [InlineData("Indianapolis IN", "flag-in")]
    // Final fix wave M1: "D.C." after a comma is the US. M2: with no comma, a state or province name as the last one or two words
    // is checked before country names.
    [InlineData("Washington, D.C.", "flag-us")]
    [InlineData("Washington D.C.", "flag-us")]
    [InlineData("Atlanta Georgia", "flag-us")]
    [InlineData("Portland Oregon", "flag-us")]
    [InlineData("Brooklyn New York", "flag-us")]
    [InlineData("Santa Fe New Mexico", "flag-us")]
    [InlineData("Halifax Nova Scotia", "flag-ca")]
    [InlineData("London Ontario", "flag-ca")]
    [InlineData("Mexico City Mexico", "flag-mx")]
    [InlineData("Cape Town South Africa", "")]
    // Codes and names.
    [InlineData("Helsinki FI", "flag-fi")]
    [InlineData("Helsinki, Finland", "flag-fi")]
    [InlineData("London, UK", "flag-gb")]
    [InlineData("Manchester, England", "flag-gb")]
    [InlineData("Berlin, Germany", "flag-de")]
    [InlineData("Bern, CH", "flag-ch")]
    [InlineData("Lagos NG", "flag-ng")]
    [InlineData("tokyo jp", "flag-jp")]
    [InlineData("Paris, France.", "flag-fr")]
    [InlineData("São Paulo, Brasil", "flag-br")]
    [InlineData("Oslo, NOR", "flag-no")]
    [InlineData("Reykjavik IS", "flag-is")]
    // No flag.
    [InlineData("Nuuk GL", "")]
    [InlineData("Mars", "")]
    [InlineData("", "")]
    [InlineData(null, "")]
    [InlineData("Earth 123", "")]
    public void LocationPicksTheFlag(string? location, string expected) =>
        Assert.Equal(expected, GraphicsQuestionFlags.AssetId(location));

    [Fact]
    public void ShippedCodesAreThe125()
    {
        var codes = GraphicsQuestionFlags.ShippedCodes;
        Assert.Equal(125, codes.Count);
        Assert.Equal(codes.Count, codes.Distinct(StringComparer.Ordinal).Count());
        Assert.All(codes, code => Assert.Matches("^[a-z]{2}$", code));
        Assert.Equal("flag-us", GraphicsQuestionFlags.AssetIdFor("us"));
    }

    /// <summary>Country names that are also US state / territory names: after a comma the state wins (ruling 2026-12-08), so these two
    /// map back through their alpha-3 code instead.</summary>
    private static readonly Dictionary<string, string> ShadowedByAState = new() { ["ge"] = "GEO", ["pr"] = "PRI" };

    [Fact]
    public void EveryShippedCodeHasANameEntry() =>
        Assert.All(GraphicsQuestionFlags.ShippedCodes, code => {
            var name = GraphicsQuestionFlags.EnglishName(code);
            Assert.False(string.IsNullOrWhiteSpace(name), code);
            if (ShadowedByAState.TryGetValue(code, out var alpha3)) {
                Assert.Equal("flag-us", GraphicsQuestionFlags.AssetId("Somewhere, " + name));
                Assert.Equal(GraphicsQuestionFlags.AssetIdFor(code), GraphicsQuestionFlags.AssetId("Somewhere, " + alpha3));
            }
            else Assert.Equal(GraphicsQuestionFlags.AssetIdFor(code), GraphicsQuestionFlags.AssetId("Somewhere, " + name));
        });

    /// <summary>Plan 2 Task 2: the oh2 question template declares exactly one <c>flag-xx</c> asset per shipped code, so every id the shell
    /// writes into the flag field has a PNG to draw, and no PNG ships that the shell can never ask for.</summary>
    [Fact]
    public void PackFlagsMatchTheShellTable()
    {
        using var document = JsonDocument.Parse(File.ReadAllText(FindRepoFile(Path.Combine(
            "native", "resources", "graphics-packs", "oh2", "templates", "qa-question.json"))));
        Assert.True(document.RootElement.TryGetProperty("assets", out var assets), "qa-question.json declares no assets");
        var declared = assets.EnumerateArray().Select(asset => asset.GetProperty("id").GetString()!).ToList();
        var flags = declared.Where(id => id.StartsWith("flag-", StringComparison.Ordinal)).ToList();
        Assert.Equal(flags.Count, flags.Distinct(StringComparer.Ordinal).Count());
        Assert.Equal(GraphicsQuestionFlags.ShippedCodes.Select(GraphicsQuestionFlags.AssetIdFor).OrderBy(id => id, StringComparer.Ordinal),
            flags.OrderBy(id => id, StringComparer.Ordinal));
    }

    /// <summary>Final fix wave M3: the oh2 flag never shows before the location it belongs to. Since #1420 Task 12 the motion is the
    /// oh2 pack style (pack.json <c>motion</c>): the flag's role builds after the location's role, so it starts later.</summary>
    [Fact]
    public void PackFlagFadesInWithTheLocation()
    {
        using var document = JsonDocument.Parse(File.ReadAllText(FindRepoFile(Path.Combine(
            "native", "resources", "graphics-packs", "oh2", "templates", "qa-question.json"))));
        using var pack = JsonDocument.Parse(File.ReadAllText(FindRepoFile(Path.Combine(
            "native", "resources", "graphics-packs", "oh2", "pack.json"))));
        JsonElement? Layer(JsonElement layers, string id)
        {
            foreach (var layer in layers.EnumerateArray()) {
                if (layer.GetProperty("id").GetString() == id) return layer;
                if (layer.TryGetProperty("children", out var children) && Layer(children, id) is { } found) return found;
            }
            return null;
        }
        var layers = document.RootElement.GetProperty("layers");
        var flagRole = Layer(layers, "flag-image")!.Value.GetProperty("role").GetString()!;
        var locationRole = Layer(layers, "location-text")!.Value.GetProperty("role").GetString()!;
        var styleIn = pack.RootElement.GetProperty("motion").GetProperty("in");
        var order = styleIn.GetProperty("order").EnumerateArray().Select(role => role.GetString()).ToList();
        var roles = styleIn.GetProperty("roles");
        Assert.True(roles.TryGetProperty(flagRole, out var flagMove), "the flag's role has no move");
        Assert.True(roles.TryGetProperty(locationRole, out _), "the location's role has no move");
        Assert.Equal("fade", flagMove.GetProperty("type").GetString());
        Assert.True(order.IndexOf(flagRole) > order.IndexOf(locationRole), "the flag builds before its location");
    }

    private static string FindRepoFile(string relativePath)
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            var candidate = Path.Combine(dir.FullName, relativePath);
            if (File.Exists(candidate)) return candidate;
        }
        throw new FileNotFoundException($"Could not locate {relativePath} above {AppContext.BaseDirectory}.");
    }
}
