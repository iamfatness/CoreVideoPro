using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed partial class GraphicsShellVectorTests
{
    // ── motion-style: GraphicsMotionStyleChoice.For + GraphicsBuilder.EffectiveMotion (#1420 Task 10; the Mac replays it in Task 11) ──

    private static JsonObject CatalogRow(NativeGraphicsTemplate t) => new() {
        ["templateId"] = t.TemplateId, ["templateVersion"] = t.TemplateVersion, ["family"] = t.Family, ["runtime"] = t.Runtime, ["tileName"] = t.TileName,
        ["pack"] = t.Pack is null ? null : new JsonObject { ["id"] = t.Pack.Id, ["name"] = t.Pack.Name },
        ["metadataPack"] = t.Definition is { ValueKind: JsonValueKind.Object } d && d.TryGetProperty("metadata", out var m) && m.TryGetProperty("pack", out var p) ? p.GetString() : null,
        ["animations"] = JsonSerializer.SerializeToNode(t.Animations, Web) };

    [Fact]
    public void MotionStyleVectors()
    {
        var catalog = GraphicsMotionStyleChoiceTests.Catalog();
        var studio = GraphicsMotionStyleChoiceTests.StudioHourShow();
        GraphicsPlaylistRow R(string id, string kind, string templateId, NativeGraphicsAnimations? motion = null, double? speed = null) =>
            GraphicsMotionStyleChoiceTests.Row(id, kind, templateId, motion) with { MotionSpeed = speed };
        var tied = new[] { R("a", GraphicsPlaylistRow.Guest, "studio-hour-lower-third"), R("b", GraphicsPlaylistRow.Guest, "studio-hour-lower-third"),
            R("c", GraphicsPlaylistRow.Guest, "news-signal-lower-third"), R("d", GraphicsPlaylistRow.Title, "news-signal-lower-third") };
        var tilesOnly = new[] { R("tiles", GraphicsPlaylistRow.TileNames, "studio-hour-tile-name") };
        var playoutDefault = new NativeGraphicsAnimations { In = new() { Type = "slide", Direction = "left", DurationMs = 350, Easing = "ease-out" },
            Out = new() { Type = "fade", DurationMs = 250, Easing = "ease-in" } };
        var cases = new (string Id, GraphicsPlaylistRow Row, IReadOnlyList<GraphicsPlaylistRow> Show)[] {
            ("pack-look-own", studio[0], studio),
            ("pack-look-row-slide-whole", R("guest-a", GraphicsPlaylistRow.Guest, "studio-hour-lower-third", GraphicsBuilder.MotionFor("slide-right", 300)), studio),
            ("pack-look-speed", R("guest-a", GraphicsPlaylistRow.Guest, "studio-hour-lower-third", speed: 1.5), studio),
            // #1420 Task 15: the Mac replays `animations` too: pack motion at half and double speed, and a Slide row (whole) at a speed.
            ("pack-look-speed-half", R("guest-a", GraphicsPlaylistRow.Guest, "studio-hour-lower-third", speed: .5), studio),
            ("pack-look-speed-double", R("guest-a", GraphicsPlaylistRow.Guest, "studio-hour-lower-third", speed: 2), studio),
            ("pack-look-row-slide-speed", R("guest-a", GraphicsPlaylistRow.Guest, "studio-hour-lower-third", GraphicsBuilder.MotionFor("slide-up", 300), 2), studio),
            ("pack-look-other-pack-in-show", studio[3], studio),
            ("design-from-a-look", R("design", GraphicsPlaylistRow.Title, GraphicsMotionStyleChoiceTests.NewsDesign), studio),
            ("design-look-pack-gone-follows-show", R("design", GraphicsPlaylistRow.Title, GraphicsMotionStyleChoiceTests.GonePackDesign), studio),
            ("blank-design-studio-hour-show", R("design", GraphicsPlaylistRow.Title, GraphicsMotionStyleChoiceTests.BlankDesign), studio),
            ("blank-design-no-show", R("design", GraphicsPlaylistRow.Title, GraphicsMotionStyleChoiceTests.BlankDesign), []),
            ("blank-design-tied-show-smaller-id", R("design", GraphicsPlaylistRow.Title, GraphicsMotionStyleChoiceTests.BlankDesign), tied),
            ("blank-design-tile-names-rows-do-not-count", R("design", GraphicsPlaylistRow.Title, GraphicsMotionStyleChoiceTests.BlankDesign), tilesOnly),
            ("curated-look", R("corp", GraphicsPlaylistRow.Title, "corporate-lower-third"), studio),
        };
        var rows = new JsonArray();
        foreach (var (id, row, show) in cases) {
            var template = catalog.Single(t => t.TemplateId == row.TemplateId);
            var motion = GraphicsBuilder.EffectiveMotion(template, row.Motion, row.MotionSpeed, playoutDefault);
            var style = GraphicsMotionStyleChoice.For(template, show, catalog);
            rows.Add(Row(id, "motionStyle",
                new JsonObject { ["row"] = JsonSerializer.SerializeToNode(row, Web), ["templateId"] = template.TemplateId, ["templateVersion"] = template.TemplateVersion,
                    ["showRows"] = JsonSerializer.SerializeToNode(show, Web), ["playoutDefault"] = JsonSerializer.SerializeToNode(playoutDefault, Web),
                    ["catalog"] = new JsonArray(catalog.Select(t => (JsonNode)CatalogRow(t)).ToArray()) },
                new JsonObject { ["animations"] = JsonSerializer.SerializeToNode(motion, Web), ["motionStyle"] = style,
                    // The row thumbnail names the style only when the row plays its own motion (the request has no animations).
                    ["thumbnailMotionStyle"] = row.Motion is null ? style : null,
                    ["packName"] = GraphicsMotionStyleChoice.PackName(style, catalog) }));
        }
        Check("motion-style", "GraphicsMotionStyleChoice.For (pack look -> its pack; design -> metadata.pack when installed, else the show's pack by the " +
            "Tile names rule; curated -> none), GraphicsBuilder.EffectiveMotion, the thumbnail rule (own rows only) and PackName (#1420 Task 10).", rows);
    }
}
