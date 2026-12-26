using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

// #1070: catalog scenes (Intro through Closing) are deletable and restorable.
public sealed class SceneCatalogPolicyTests
{
    private static List<Scene> Catalog() => ProductionCatalog.Scenes.ToList();

    [Theory]
    [InlineData("intro")]
    [InlineData("closing")]
    [InlineData("custom-abc12345")]
    public void AnyIdleSceneIsRemovableWhenAnotherVisibleSceneRemains(string sceneId)
    {
        Assert.Null(SceneCatalogPolicy.RemovalRefusal(sceneId, activeSceneId: "speaker-slides", visibleSceneCount: 5, isInternalScene: false));
    }

    [Fact]
    public void TheOnAirSceneIsNeverRemovable()
    {
        Assert.Equal(SceneCatalogPolicy.OnAirRefusal,
            SceneCatalogPolicy.RemovalRefusal("intro", activeSceneId: "intro", visibleSceneCount: 5, isInternalScene: false));
    }

    [Fact]
    public void TheLastVisibleSceneIsNeverRemovable()
    {
        Assert.Equal(SceneCatalogPolicy.LastSceneRefusal,
            SceneCatalogPolicy.RemovalRefusal("custom-only", activeSceneId: "multiview-solo-a", visibleSceneCount: 1, isInternalScene: false));
        // Hidden multiview-solo scenes do not count and stay removable regardless.
        Assert.Null(SceneCatalogPolicy.RemovalRefusal("multiview-solo-a", activeSceneId: "intro", visibleSceneCount: 1, isInternalScene: true));
    }

    [Fact]
    public void RemovedCatalogIdsAreTheCatalogEntriesMissingFromTheRail()
    {
        var scenes = Catalog();
        scenes.RemoveAll(scene => scene.Id is "intro" or "closing");
        scenes.Add(new Scene { Id = "custom-1", Name = "Mine", Layout = "host-focus" });

        Assert.Equal(["intro", "closing"], SceneCatalogPolicy.RemovedCatalogSceneIds(scenes));
        Assert.Empty(SceneCatalogPolicy.RemovedCatalogSceneIds(Catalog()));
    }

    [Fact]
    public void PersistedRemovalsApplyInCatalogOrderAndIgnoreUnknownIds()
    {
        var removals = SceneCatalogPolicy.RemovalsToApply(Catalog(), ["closing", "nope", "", "intro"], _ => false);
        Assert.Equal(["intro", "closing"], removals);
    }

    [Fact]
    public void PersistedRemovalsNeverEmptyTheVisibleRail()
    {
        var all = ProductionCatalog.Scenes.Select(scene => scene.Id).ToList();
        var removals = SceneCatalogPolicy.RemovalsToApply(Catalog(), all, _ => false);
        Assert.Equal(4, removals.Count);
        Assert.DoesNotContain("closing", removals);

        // A persisted custom scene counts as a survivor, so all five catalog scenes may go.
        var withCustom = Catalog();
        withCustom.Add(new Scene { Id = "custom-1", Name = "Mine", Layout = "host-focus" });
        Assert.Equal(5, SceneCatalogPolicy.RemovalsToApply(withCustom, all, _ => false).Count);

        // Internal scenes are not survivors.
        var withInternal = Catalog();
        withInternal.Add(new Scene { Id = "multiview-solo-a", Name = "Solo", Layout = "host-focus" });
        Assert.Equal(4, SceneCatalogPolicy.RemovalsToApply(withInternal, all, id => id.StartsWith("multiview-solo-", StringComparison.Ordinal)).Count);
    }

    [Fact]
    public void MissingCatalogScenesComeBackAtTheirCatalogPosition()
    {
        var scenes = Catalog();
        scenes.RemoveAll(scene => scene.Id is "interview" or "closing");
        scenes.Add(new Scene { Id = "custom-1", Name = "Mine", Layout = "host-focus" });

        var missing = SceneCatalogPolicy.MissingCatalogScenes(scenes);
        foreach (var (scene, index) in missing)
        {
            scenes.Insert(index, scene);
        }

        Assert.Equal(["intro", "interview", "speaker-slides", "panel", "closing", "custom-1"], scenes.Select(scene => scene.Id));
        Assert.Empty(SceneCatalogPolicy.MissingCatalogScenes(Catalog()));
    }

    [Fact]
    public void RecommendedSceneFallsBackToTheFirstSceneWhenItsCatalogSceneIsGone()
    {
        var scenes = Catalog();
        scenes.RemoveAll(scene => scene.Id == "panel");
        Assert.Equal("intro", SceneCatalogPolicy.ResolveRecommendedSceneId(scenes, "panel"));
        Assert.Equal("interview", SceneCatalogPolicy.ResolveRecommendedSceneId(scenes, "interview"));
        Assert.Equal("panel", SceneCatalogPolicy.ResolveRecommendedSceneId([], "panel"));
    }

    [Fact]
    public void RemovingThePreviewSceneMovesPreviewToProgramOnly()
    {
        Assert.Equal("speaker-slides", SceneCatalogPolicy.PreviewAfterRemoval("intro", previewSceneId: "intro", activeSceneId: "speaker-slides"));
        Assert.Equal("panel", SceneCatalogPolicy.PreviewAfterRemoval("intro", previewSceneId: "panel", activeSceneId: "speaker-slides"));
    }

    [Fact]
    public void LaunchRelocationPicksTheFirstVisibleSurvivorAndMovesOnlyTheRemovedDefaults()
    {
        var scenes = new List<Scene>
        {
            new() { Id = "multiview-solo-a", Name = "Solo", Layout = "host-focus" },
        };
        scenes.AddRange(ProductionCatalog.Scenes);
        var removals = new[] { "intro", "speaker-slides" };
        var internalScene = (string id) => id.StartsWith("multiview-solo-", StringComparison.Ordinal);

        // Internal scenes are never the survivor; the first visible non-removed scene is.
        Assert.Equal("interview", SceneCatalogPolicy.SurvivorAfterRemovals(scenes, removals, internalScene));
        Assert.Null(SceneCatalogPolicy.SurvivorAfterRemovals(scenes, ProductionCatalog.Scenes.Select(scene => scene.Id).ToList(), internalScene));

        // Both construction defaults sit on the removed speaker-slides: both move.
        Assert.Equal(new SceneRelocation("interview", "interview"),
            SceneCatalogPolicy.RelocateAfterRemovals(removals, activeSceneId: "speaker-slides", previewSceneId: "speaker-slides", survivorSceneId: "interview"));
        // Only the removed one moves; a Program/Preview the operator left elsewhere stays put.
        Assert.Equal(new SceneRelocation("panel", "interview"),
            SceneCatalogPolicy.RelocateAfterRemovals(removals, activeSceneId: "panel", previewSceneId: "intro", survivorSceneId: "interview"));
        Assert.Equal(new SceneRelocation("panel", "closing"),
            SceneCatalogPolicy.RelocateAfterRemovals(removals, activeSceneId: "panel", previewSceneId: "closing", survivorSceneId: "interview"));
    }

    [Fact]
    public void SceneListPayloadIsTheRailOnlyWithPreviewAndProgram()
    {
        var scenes = new List<Scene>(ProductionCatalog.Scenes)
        {
            new() { Id = "multiview-solo-a", Name = "Solo", Layout = "host-focus" },
            new() { Id = "custom-1a2b3c4d", Name = "Mine", Layout = "two-up" },
        };

        using var doc = System.Text.Json.JsonDocument.Parse(SceneCatalogPolicy.SceneListJson(scenes, "custom-1a2b3c4d", "intro"));
        var root = doc.RootElement;
        var rows = root.GetProperty("scenes").EnumerateArray().ToList();
        Assert.Equal(["intro", "interview", "speaker-slides", "panel", "closing", "custom-1a2b3c4d"],
            rows.Select(row => row.GetProperty("id").GetString()));
        Assert.DoesNotContain(rows, row => row.GetProperty("id").GetString()!.StartsWith("multiview-solo-", StringComparison.Ordinal));
        Assert.Equal("Speaker + Slides", rows[2].GetProperty("name").GetString());
        Assert.Equal("speaker-slides", rows[2].GetProperty("layout").GetString());
        Assert.Equal("custom-1a2b3c4d", root.GetProperty("previewSceneId").GetString());
        Assert.Equal("intro", root.GetProperty("activeSceneId").GetString());
        Assert.Equal(4, rows[0].EnumerateObject().Count());
        Assert.Equal("", rows[0].GetProperty("key").GetString()); // #1610: no hotkeys handed in = no key
    }
}
