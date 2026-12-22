using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Task 8.1 (owner, 2026-12-03): after the Tile names fix the owner's names drew on their Tiles wall as bare white text. Their
/// Tile names row has no look (<c>templateId ""</c>) and fell back to minimal-line, which had no plate. Ruling: the row's own look, else
/// the show's (the pack of its guest or lower third row), else the row's saved style, and only last minimal-line; a plate always has a
/// visible band. The fixture is the sanitized owner-shaped show (Fixtures/owner-shaped-show); the catalog is built from the shipped
/// packs the core installs (native/resources/graphics-packs), each template as the core publishes its pack and tileName.</summary>
public sealed class TileNamesOwnerLookTests
{
    private static string Fixture(string name) => Path.Combine(AppContext.BaseDirectory, "Fixtures", "owner-shaped-show", name);

    private static string PacksRoot()
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
            if (Directory.Exists(Path.Combine(directory.FullName, "native", "resources", "graphics-packs"))) return Path.Combine(directory.FullName, "native", "resources", "graphics-packs");
        throw new DirectoryNotFoundException("native/resources/graphics-packs not found above " + AppContext.BaseDirectory);
    }

    private static JsonNode TemplateNode(string pack, string file) => JsonNode.Parse(File.ReadAllText(Path.Combine(PacksRoot(), pack, "templates", file + ".json")))!;

    /// <summary>Every shipped pack template as a catalog row: id, version, family, tileName and pack, as the core publishes them.</summary>
    private static NativeGraphicsTemplate[] ShippedCatalog() =>
        [.. Directory.GetDirectories(PacksRoot()).Where(d => File.Exists(Path.Combine(d, "pack.json"))).SelectMany(dir => {
            var pack = JsonNode.Parse(File.ReadAllText(Path.Combine(dir, "pack.json")))!;
            var packInfo = new NativeGraphicsTemplatePack { Id = (string)pack["id"]!, Name = (string)pack["name"]! };
            return pack["templates"]!.AsArray().Select(t => JsonNode.Parse(File.ReadAllText(Path.Combine(dir, (string)t!)))!).Select(t => new NativeGraphicsTemplate {
                TemplateId = (string)t["templateId"]!, TemplateVersion = (int)t["templateVersion"]!, Name = (string)t["name"]!, Family = (string)t["family"]!,
                Runtime = "declarative", BuiltIn = true, Pack = packInfo, TileName = (string?)t["metadata"]?["tileName"] ?? "" });
        })];

    /// <summary>The layers in drawing order with their place on the plate: a group without flow offsets its children by its x / y (plus
    /// padding); only the first child of a flow group has a known place (the others follow measured widths), the rest are skipped. A width
    /// "auto" rect (a plate that hugs its text, Talk Studio since version 3) counts at its maxWidth, as the pack lint judges it.</summary>
    private static List<(JsonNode Node, double X, double Y, double Width, double Height)> Placed(JsonArray layers)
    {
        var placed = new List<(JsonNode, double, double, double, double)>();
        void Walk(JsonArray list, double ox, double oy)
        {
            foreach (var layer in list)
            {
                var x = ox + (double)layer!["x"]!; var y = oy + (double)layer["y"]!;
                var width = layer["width"] is JsonValue w && w.TryGetValue<double>(out var fixedWidth) ? fixedWidth : (double?)layer["maxWidth"] ?? 0;
                placed.Add((layer, x, y, width, (double)layer["height"]!));
                if (layer["children"] is JsonArray children)
                {
                    var padding = (double?)layer["padding"] ?? 0;
                    if ((string?)layer["flow"] is null or "none") Walk(children, x + padding, y + padding);
                    else if (children.Count > 0) Walk(new JsonArray(children[0]!.DeepClone()), x + padding, y + padding);
                }
            }
        }
        Walk(layers, 0, 0);
        return placed;
    }

    private static GraphicsShowDocument OwnerShow() =>
        JsonSerializer.Deserialize<GraphicsShowDocument>(File.ReadAllText(Fixture("graphics-default.pre-solo-names.json")), GraphicsDocumentStore.JsonOptions)!;

    [Fact]
    public void TheOwnersTileNamesRowResolvesToTalkStudioPlatesWithABand()
    {
        var show = OwnerShow();
        var row = show.Playlist.Single(r => r.Kind == GraphicsPlaylistRow.TileNames);
        Assert.Equal("", row.TemplateId); // the owner's row has no look of its own
        Assert.Equal("talk-studio-lower-third", show.Playlist.Single(r => r.Kind == GraphicsPlaylistRow.Guest).TemplateId);
        var catalog = ShippedCatalog();
        var pair = GraphicsTileNames.Templates(row, catalog, show.Playlist);
        Assert.Equal(("talk-studio-tile-name", "talk-studio-tile-name-compact", false, "talk-studio", GraphicsTileNames.LookShow),
            (pair.Full, pair.Compact, pair.Chosen, pair.Pack, pair.Look));
        Assert.Equal("Following the show's look: Talk: Studio", GraphicsTileNames.LookText(pair.Look, catalog.First(t => t.Pack?.Id == pair.Pack).Pack!.Name));
        // The plates' colours come from the show palette (the row's style does not repaint a show look), and both plates draw their name on
        // a band in brand.primary that the palette makes visible.
        var overrides = GraphicsTileNames.Overrides(row, catalog, show.Playlist);
        Assert.Null(overrides);
        var palette = (show.Palette ?? GraphicsPalette.Default).Resolve(overrides);
        foreach (var file in new[] { "tile-name", "tile-name-compact" })
        {
            // Talk Studio's plates hug the name (version 3): the name sits first in a flow group beside a width "auto" pill.
            var placed = Placed(TemplateNode("talk-studio", file)["layers"]!.AsArray());
            var nameIndex = placed.FindIndex(l => (string?)l.Node["type"] == "text" && (string?)l.Node["text"]?["field"] == "name");
            Assert.True(nameIndex >= 0, file + ": no placed name text");
            var name = placed[nameIndex];
            var band = placed.Take(nameIndex).Where(l => (string?)l.Node["type"] == "rect" && l.Node["fill"]?["token"] is not null &&
                l.X <= name.X && l.Y <= name.Y && l.X + l.Width >= name.X + name.Width && l.Y + l.Height >= name.Y + name.Height).Select(l => l.Node).FirstOrDefault();
            Assert.True(band is not null, file + ": no band under the name");
            var token = (string)band!["fill"]!["token"]!;
            Assert.Equal(GraphicsPalette.Primary, token);
            Assert.True(Convert.ToInt32(palette[token][7..9], 16) >= 0x40, $"{file}: the band ({palette[token]}) is not visible");
        }
    }

    /// <summary>Which packs' compact plates fit the owner's wall (273.8 x 486.7 px tiles at the 1080 reference) above the 16 px name floor
    /// once shrunk to fit (scale 154/256 for the 400 px plates; a plate that fits with its insets is drawn as designed, never upscaled):
    /// the shell's view of the native rule, from the shipped templates.</summary>
    [Fact]
    public void OnTheOwnersWallEveryPackButCorporateClarityClearsTheNameFloor()
    {
        const double tileWidth = 273.77, inset = 16, floor = 16;
        var verdicts = new SortedDictionary<string, double>(StringComparer.Ordinal);
        foreach (var dir in Directory.GetDirectories(PacksRoot()).Where(d => File.Exists(Path.Combine(d, "templates", "tile-name-compact.json"))))
        {
            var compact = TemplateNode(Path.GetFileName(dir), "tile-name-compact");
            var width = (double)compact["bounds"]!["width"]!;
            var scale = Math.Min(1, Math.Floor((tileWidth - 2 * inset) / width * 256) / 256);
            var namePx = (double)Placed(compact["layers"]!.AsArray()).First(l => (string?)l.Node["type"] == "text" && (string?)l.Node["text"]?["field"] == "name").Node["fontSize"]! * scale;
            verdicts[Path.GetFileName(dir)] = namePx;
        }
        Assert.Equal(["corporate-clarity"], verdicts.Where(v => v.Value < floor).Select(v => v.Key).ToArray());
        Assert.True(verdicts["talk-studio"] >= floor, $"talk-studio {verdicts["talk-studio"]} px");
        Assert.Equal(16.84, verdicts["talk-studio"], 2);
        // Task 8.2: Studio Hour's 240 px compact plate fits this wall at its designed size, a 34 px name.
        Assert.Equal(34, verdicts["studio-hour"], 2);
    }

    /// <summary>Task 8.2: a show whose guest and lower third rows use Studio Hour gets Studio Hour tile name plates (the show's look,
    /// <see cref="GraphicsTileNames.ShowPack"/>), on the shipped catalog; both plates draw the name on a band.</summary>
    [Fact]
    public void AShowOnStudioHourLowerThirdsGetsStudioHourTilePlates()
    {
        var show = OwnerShow();
        var playlist = show.Playlist.Select(r => r.Kind == GraphicsPlaylistRow.Guest ? r with { TemplateId = "studio-hour-lower-third-2-line", TemplateVersion = 1 } : r).ToArray();
        var row = playlist.Single(r => r.Kind == GraphicsPlaylistRow.TileNames);
        var catalog = ShippedCatalog();
        var pair = GraphicsTileNames.Templates(row, catalog, playlist);
        Assert.Equal(("studio-hour-tile-name", "studio-hour-tile-name-compact", "studio-hour", GraphicsTileNames.LookShow), (pair.Full, pair.Compact, pair.Pack, pair.Look));
        Assert.Equal("Following the show's look: Studio Hour", GraphicsTileNames.LookText(pair.Look, catalog.First(t => t.Pack?.Id == pair.Pack).Pack!.Name));
        foreach (var file in new[] { "tile-name", "tile-name-compact" })
        {
            var layers = TemplateNode("studio-hour", file)["layers"]!.AsArray();
            var nameIndex = layers.ToList().FindIndex(l => (string?)l!["type"] == "text" && (string?)l["text"]?["field"] == "name");
            var name = layers[nameIndex]!;
            Assert.Contains(layers.Take(nameIndex), l => (string?)l!["type"] == "rect" && (string?)l["fill"]?["token"] == GraphicsPalette.Surface &&
                (double)l["x"]! <= (double)name["x"]! && (double)l["x"]! + (double)l["width"]! >= (double)name["x"]! + (double)name["width"]! &&
                (double)l["y"]! <= (double)name["y"]! && (double)l["y"]! + (double)l["height"]! >= (double)name["y"]! + (double)name["height"]!);
        }
    }
}
