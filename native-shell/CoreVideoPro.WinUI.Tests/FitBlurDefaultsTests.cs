using System.Buffers.Binary;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1383: "Fit + blur" as a fit mode, the media/image default rule, the explicit-choice guard and the Studio
/// (Preview monitor) layer menu.</summary>
public sealed class FitBlurDefaultsTests
{
    private static SourceRoute MediaRoute(string id = "clip-layer", NormalizedCanvasRect? rect = null) => new()
    {
        Id = id,
        Mode = SourceRouteMode.Fixed,
        ParticipantId = "media:clip",
        CanvasRect = rect ?? new NormalizedCanvasRect { X = 0, Y = 0, Width = 1, Height = 1 },
    };

    [Fact]
    public void NormalizeFitModeKeepsFitBlurAndCoercesUnknownToFill()
    {
        Assert.Equal("fit-blur", SceneRoutingService.NormalizeFitMode("fit-blur"));
        Assert.Equal("fit", SceneRoutingService.NormalizeFitMode("fit"));
        Assert.Equal("stretch", SceneRoutingService.NormalizeFitMode("stretch"));
        Assert.Equal("fill", SceneRoutingService.NormalizeFitMode("blur"));
        Assert.Equal("fill", SceneRoutingService.NormalizeFitMode(null));
        Assert.True(SceneRoutingService.HasModifiedSourceFraming("fit-blur", 1, 0, 0));
    }

    [Fact]
    public void FitBlurSurvivesNormalizationCloneAndPersistence()
    {
        var route = MediaRoute();
        route.FitMode = "fit-blur";
        route.SourceFramingModified = true;
        route.FitModeExplicit = true;
        Assert.Equal("fit-blur", SceneRoutingService.NormalizeRouteUpdate(route, []).FitMode);
        Assert.True(SceneRoutingService.NormalizeRouteUpdate(route, []).FitModeExplicit);
        Assert.Equal("fit-blur", route.Clone().FitMode);
        Assert.True(route.Clone().FitModeExplicit);
        var target = MediaRoute("other");
        SceneRoutingService.ApplyRouteValues(target, route);
        Assert.Equal("fit-blur", target.FitMode);
        Assert.True(target.FitModeExplicit);
        var restored = ScenePersistenceService.FromPersisted(ScenePersistenceService.ToPersisted(route));
        Assert.Equal("fit-blur", restored.FitMode);
        Assert.True(restored.SourceFramingModified);
        Assert.True(restored.FitModeExplicit);
    }

    [Fact]
    public void ExplicitFillSurvivesNormalizationAndPersistence()
    {
        var route = MediaRoute();
        route.FitModeExplicit = true;  // the operator chose Fill: fill is the default value, so only this flag says so
        Assert.True(SceneRoutingService.NormalizeRouteUpdate(route, []).FitModeExplicit);
        var restored = ScenePersistenceService.FromPersisted(ScenePersistenceService.ToPersisted(route));
        Assert.Equal("fill", restored.FitMode);
        Assert.True(restored.FitModeExplicit);
    }

    [Fact]
    public void PortraitClipInA16By9BoxDefaultsToFitBlur()
    {
        var route = MediaRoute();
        Assert.True(SourceFitDefaults.Apply(route, 576, 1024));
        Assert.Equal("fit-blur", route.FitMode);
        Assert.True(route.SourceFramingModified);  // or normalization would reset it to the fill default
        Assert.False(route.FitModeExplicit);       // chosen by the rule, not the operator
        Assert.Equal("fit-blur", SceneRoutingService.NormalizeRouteUpdate(route, []).FitMode);
    }

    [Fact]
    public void MatchingAspectIsLeftUnchanged()
    {
        var full = MediaRoute();
        Assert.False(SourceFitDefaults.Apply(full, 1920, 1080));
        Assert.Equal("fill", full.FitMode);
        Assert.False(full.SourceFramingModified);
        // Within the tolerance (1920x1088 decode, 0.7 % off): unchanged.
        Assert.False(SourceFitDefaults.Apply(full, 1920, 1088));
        // A half-width, full-height box is 8:9: a 16:9 clip differs from it.
        var half = MediaRoute(rect: new NormalizedCanvasRect { X = 0, Y = 0, Width = 0.5, Height = 1 });
        Assert.True(SourceFitDefaults.Apply(half, 1920, 1080));
        Assert.Equal("fit-blur", half.FitMode);
        // A 9:16 box holding a 9:16 clip matches.
        var tall = MediaRoute(rect: new NormalizedCanvasRect { X = 0, Y = 0, Width = 0.31640625, Height = 1 });
        Assert.False(SourceFitDefaults.Apply(tall, 576, 1024));
    }

    [Fact]
    public void ExplicitChoicesAndTouchedFramingAreKept()
    {
        var explicitFill = MediaRoute();
        explicitFill.FitModeExplicit = true;
        Assert.False(SourceFitDefaults.Apply(explicitFill, 576, 1024));
        Assert.Equal("fill", explicitFill.FitMode);

        var savedFit = MediaRoute();
        savedFit.FitMode = "fit";
        savedFit.SourceFramingModified = true;  // a saved show's persisted non-default choice
        Assert.False(SourceFitDefaults.Apply(savedFit, 576, 1024));
        Assert.Equal("fit", savedFit.FitMode);

        var zoomed = MediaRoute();
        zoomed.SourceScale = 1.5;
        zoomed.SourceFramingModified = true;
        Assert.False(SourceFitDefaults.Apply(zoomed, 576, 1024));
        Assert.Equal("fill", zoomed.FitMode);
    }

    [Fact]
    public void UnknownAspectWaitsAndAppliesWhenFirstKnown()
    {
        var route = MediaRoute();
        Assert.False(SourceFitDefaults.Apply(route, null, null));
        Assert.Equal("fill", route.FitMode);
        Assert.False(route.SourceFramingModified);
        Assert.True(SourceFitDefaults.Apply(route, 576, 1024));
        Assert.Equal("fit-blur", route.FitMode);
        // Applied once; a later pass leaves it alone.
        Assert.False(SourceFitDefaults.Apply(route, 576, 1024));
    }

    [Fact]
    public void OnlyMediaLayersTakeTheRule()
    {
        var camera = new SourceRoute { Id = "cam", Mode = SourceRouteMode.CaptureDevice, CaptureDeviceId = "cam-a" };
        var graphic = MediaRoute("text");
        graphic.Graphic = new SceneGraphic("text", "Hello", "#FFFFFF");
        var routes = new List<SourceRoute> { camera, graphic, MediaRoute() };
        Assert.False(SourceFitDefaults.IsMediaRoute(camera));
        Assert.False(SourceFitDefaults.IsMediaRoute(graphic));
        Assert.True(SourceFitDefaults.IsMediaRoute(routes[2]));
        // The Studio's resolver answers a size only for media; a graphic is skipped even if asked.
        var changed = SourceFitDefaults.ApplyAll(routes, r => r.ParticipantId?.StartsWith("media:") == true ? (576, 1024) : null);
        Assert.Equal(1, changed);
        Assert.Equal("fill", camera.FitMode);
        Assert.Equal("fill", graphic.FitMode);
        Assert.Equal("fit-blur", routes[2].FitMode);
    }

    [Fact]
    public void InspectorChoiceMarksTheModeExplicitAndResetReturnsItToTheRule()
    {
        var route = MediaRoute();
        var layer = new SceneCanvasLayerViewModel(0, route, [], [], [], [], _ => { });
        Assert.Contains(layer.FitModeOptions, o => o.Value == "fit-blur" && o.Label == "Fit + blur");
        layer.FitMode = "fit-blur";
        Assert.Equal("fit-blur", route.FitMode);
        Assert.True(route.FitModeExplicit);
        layer.FitMode = "fill";
        Assert.Equal("fill", route.FitMode);
        Assert.True(route.FitModeExplicit);  // an explicit Fill is kept even though fill is the default value
        Assert.False(SourceFitDefaults.Apply(route, 576, 1024));
        layer.ResetFramingCommand.Execute(null);
        Assert.False(route.FitModeExplicit);
        Assert.True(SourceFitDefaults.Apply(route, 576, 1024));
    }

    [Fact]
    public void SyncFromRouteIsNotAnOperatorChoice()
    {
        var route = MediaRoute();
        var layer = new SceneCanvasLayerViewModel(0, route, [], [], [], [], _ => { });
        var updated = route.Clone();
        updated.FitMode = "fit-blur";
        updated.SourceFramingModified = true;
        layer.SyncFromRoute(updated, [], [], [], []);
        Assert.Equal("fit-blur", layer.FitMode);
        Assert.False(updated.FitModeExplicit);
    }

    private static SourceMenuContext Layer(string fit) =>
        new("media:clip", "Clip", null, false, false, false, false, null, "scene-a", "clip-layer", FitMode: fit);

    private static MonitorMenuContext Monitor(bool program, SourceMenuContext layer) =>
        new(program, "scene-a", false, true, [], layer, [layer]);

    [Fact]
    public void PreviewLayerMenuOffersTheFourFitModesWithTheCurrentOneChecked()
    {
        var items = MonitorMenuBuilder.BuildItems(Monitor(program: false, Layer("fit-blur")));
        var hit = items.Single(i => i.Text == "Clip ▸" && ReferenceEquals(i, items[5]));
        var fit = hit.Children!.Single(i => i.Text == MonitorMenuBuilder.FitMenuText);
        Assert.Equal(["Fill", "Fit", "Fit + blur", "Stretch"], fit.Children!.Select(i => i.Text));
        Assert.All(fit.Children!, i => Assert.Equal(MonitorMenuBuilder.LayerFitAction, i.ActionId));
        Assert.Equal([false, false, true, false], fit.Children!.Select(i => i.IsChecked == true));
        Assert.Equal(["scene-a", "clip-layer", "fit-blur"], fit.Children![2].Args);
        Assert.Equal(["scene-a", "clip-layer", "stretch"], fit.Children![3].Args);
        // The same submenu in Sources in this scene ▸.
        Assert.Contains(items[^1].Children!.Single().Children!, i => i.Text == MonitorMenuBuilder.FitMenuText);
        Assert.Empty(ContextMenuSafety.Violations(items));
    }

    [Fact]
    public void ProgramMonitorMenuNeverEditsFit()
    {
        var items = MonitorMenuBuilder.BuildItems(Monitor(program: true, Layer("fill")));
        static IEnumerable<GraphicsMenuItem> All(IEnumerable<GraphicsMenuItem> list) =>
            list.SelectMany(i => new[] { i }.Concat(All(i.Children ?? [])));
        Assert.DoesNotContain(All(items), i => i.ActionId == MonitorMenuBuilder.LayerFitAction || i.Text == MonitorMenuBuilder.FitMenuText);
    }

    [Fact]
    public void LayerWithoutARouteHasNoFitMenu()
    {
        var noRoute = new SourceMenuContext("zoom:p1", "Alice", 1, true, true, true, false, null);
        var items = MonitorMenuBuilder.BuildItems(new MonitorMenuContext(false, "scene-a", false, true, [], noRoute, [noRoute]));
        Assert.DoesNotContain(items[5].Children!, i => i.Text == MonitorMenuBuilder.FitMenuText);
    }

    [Fact]
    public void Mp4AndMovTrackHeadersGiveTheDisplaySize()
    {
        Assert.Equal((576, 1024), IsoBmffDimensions.TryRead(new MemoryStream(Mp4(576, 1024, rotate90: false))));
        // A phone clip stored landscape with a 90-degree display matrix shows portrait.
        Assert.Equal((1080, 1920), IsoBmffDimensions.TryRead(new MemoryStream(Mp4(1920, 1080, rotate90: true))));
        Assert.Equal((1920, 1080), IsoBmffDimensions.TryRead(new MemoryStream(Mp4(1920, 1080, rotate90: false, version1: true))));
        Assert.Null(IsoBmffDimensions.TryRead(new MemoryStream([1, 2, 3, 4, 5, 6, 7, 8, 9])));
        Assert.Null(IsoBmffDimensions.TryRead(new MemoryStream(Mp4(0, 0, rotate90: false))));
    }

    // ftyp + mdat (moov last, like an unoptimised camera file) + moov/trak(audio, no size)/trak(video)/tkhd.
    private static byte[] Mp4(int width, int height, bool rotate90, bool version1 = false)
    {
        static byte[] Box(string type, params byte[][] children)
        {
            var body = children.SelectMany(c => c).ToArray();
            var box = new byte[8 + body.Length];
            BinaryPrimitives.WriteUInt32BigEndian(box, (uint)box.Length);
            System.Text.Encoding.ASCII.GetBytes(type).CopyTo(box, 4);
            body.CopyTo(box, 8);
            return box;
        }
        static byte[] Tkhd(int w, int h, bool rotate, bool v1)
        {
            var body = new byte[v1 ? 96 : 84];
            body[0] = (byte)(v1 ? 1 : 0);
            var matrixAt = v1 ? 4 + 8 + 8 + 4 + 4 + 8 + 8 + 2 + 2 + 2 + 2 : 4 + 4 + 4 + 4 + 4 + 4 + 8 + 2 + 2 + 2 + 2;
            int[] matrix = rotate ? [0, 0x10000, 0, -0x10000, 0, 0, 0, 0, 0x40000000] : [0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000];
            for (var i = 0; i < 9; i++) BinaryPrimitives.WriteInt32BigEndian(body.AsSpan(matrixAt + i * 4), matrix[i]);
            BinaryPrimitives.WriteUInt32BigEndian(body.AsSpan(matrixAt + 36), (uint)(w << 16));
            BinaryPrimitives.WriteUInt32BigEndian(body.AsSpan(matrixAt + 40), (uint)(h << 16));
            return Box("tkhd", body);
        }
        var ftyp = Box("ftyp", System.Text.Encoding.ASCII.GetBytes("isom"), new byte[4]);
        var mdat = Box("mdat", new byte[4096]);
        var moov = Box("moov", Box("mvhd", new byte[100]),
            Box("trak", Tkhd(0, 0, false, version1)),
            Box("trak", Tkhd(width, height, rotate90, version1), Box("mdia", new byte[16])));
        return [.. ftyp, .. mdat, .. moov];
    }
}
