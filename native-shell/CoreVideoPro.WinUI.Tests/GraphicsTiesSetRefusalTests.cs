using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Graphics operate P3 Task 6: graphics.playlist.ties.set validates in the documented order and builds the ties from the live scene names.</summary>
public sealed class GraphicsTiesSetRefusalTests
{
    private static readonly IReadOnlyDictionary<string, string> Scenes = new Dictionary<string, string> { ["interview"] = "Interview", ["panel"] = "Panel", ["slides"] = "Slides" };
    private static GraphicsPlaylistRow Title => new() { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Show title", TemplateId = "centered-title", TemplateVersion = 1 };
    private static GraphicsPlaylistRow Guest => new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", TemplateId = "compact-solid", TemplateVersion = 1 };

    [Fact] public void TheIdIsSupported() => Assert.Contains("graphics.playlist.ties.set", StudioControlSurface.SupportedActionIds);

    [Fact] public void ABadModeIsRefusedFirst() =>
        Assert.Equal("mode must be blank, only or except.", StudioControlSurface.TiesSetRefusal(null, "sometimes", "nowhere", Scenes, out _)!.Error);

    [Fact] public void AnUnknownRowIsRefused() =>
        Assert.Equal("That playlist row does not exist.", StudioControlSurface.TiesSetRefusal(null, "only", "interview", Scenes, out _)!.Error);

    [Fact] public void AnUnknownSceneIsRefused() =>
        Assert.Equal("scene 'nowhere' is not in this show.", StudioControlSurface.TiesSetRefusal(Title, "only", "interview, nowhere", Scenes, out _)!.Error);

    [Fact] public void MoreThanSixteenScenesAreRefused()
    {
        var many = Enumerable.Range(0, 17).ToDictionary(i => "s" + i, i => "Scene " + i);
        Assert.Equal("Choose at most 16 scenes.", StudioControlSurface.TiesSetRefusal(Title, "except", string.Join(',', many.Keys), many, out _)!.Error);
    }

    [Fact] public void OnlyInNeedsAScene() =>
        Assert.Equal("Only in needs at least one scene.", StudioControlSurface.TiesSetRefusal(Title, "only", " , ", Scenes, out _)!.Error);

    [Fact] public void OnlyOnAGuestRowIsRefusedWithTheRuleText()
    {
        var refusal = StudioControlSurface.TiesSetRefusal(Guest, "only", "interview", Scenes, out var ties);
        Assert.Equal(GraphicsSceneTieRules.Refusal(Guest, "only"), refusal!.Error);
        Assert.Null(ties);
    }

    [Fact] public void ABlankModeUntiesWithoutLookingAtScenes()
    {
        Assert.Null(StudioControlSurface.TiesSetRefusal(Guest, "", "nowhere", Scenes, out var ties));
        Assert.Null(ties);
    }

    [Fact] public void AValidSetKeepsOrderDropsDuplicatesAndTakesLiveNames()
    {
        Assert.Null(StudioControlSurface.TiesSetRefusal(Title, "only", "panel,interview,panel", Scenes, out var ties));
        Assert.Equal("only", ties!.Mode);
        Assert.Equal([new GraphicsSceneTie("panel", "Panel"), new GraphicsSceneTie("interview", "Interview")], ties.Scenes);
        Assert.True(ties.IsValid);
    }

    [Fact] public void ExceptIsAllowedOnAGuestRow()
    {
        Assert.Null(StudioControlSurface.TiesSetRefusal(Guest, "except", "slides", Scenes, out var ties));
        Assert.Equal("except", ties!.Mode);
    }

    private static readonly (string Id, string Name)[] NoRows = [];

    [Fact] public void ASavedSetThatTheCoreRefusedNamesItsOwnRow()
    {
        var refused = StudioControlSurface.TiesArmReply(new NativeGraphicsOperationResult { Reason = GraphicsOperateWords.NotArmed }, "a", [("a", "Show title")]);
        Assert.False(refused.Ok);
        Assert.Equal("Saved, but not armed (Show title): " + GraphicsOperateWords.NotArmed, refused.Error);
        var armed = StudioControlSurface.TiesArmReply(new NativeGraphicsOperationResult { Accepted = true }, "a", NoRows);
        Assert.True(armed.Ok);
        Assert.Contains(StudioControlSurface.TiesSavedNote, armed.Data);
        Assert.DoesNotContain("notArmed", armed.Data);
    }

    [Fact] public void AnotherRowsRefusalIsNotBlamedOnTheSavedRow()
    {
        // Row b could not be armed; row a (just saved) is fine: success for a, and b is named as data.
        var reply = StudioControlSurface.TiesArmReply(new NativeGraphicsOperationResult { Reason = GraphicsOperateWords.NotArmed }, "a", [("b", "Logo")]);
        Assert.True(reply.Ok);
        Assert.Contains(StudioControlSurface.TiesSavedNote, reply.Data);
        Assert.Contains("Logo", reply.Data);
    }

    [Fact] public void TheSavedRowsOwnFailureIsNotHiddenByAnotherRowsCapacityRefusal()
    {
        // Final review T6: row b is capacity-unarmed, and the saved row a failed for another reason. Not "Saved".
        var reply = StudioControlSurface.TiesArmReply(new NativeGraphicsOperationResult { Reason = GraphicsOperateWords.NotArmed }, "a", [("b", "Logo")],
            ("Show title", "graphics-preparation-failed"));
        Assert.False(reply.Ok);
        Assert.Equal("Saved, but not ready: Show title: graphics-preparation-failed", reply.Error);
        // The saved row's own capacity refusal keeps its words.
        var capacity = StudioControlSurface.TiesArmReply(new NativeGraphicsOperationResult { Reason = GraphicsOperateWords.NotArmed }, "a", [("a", "Show title")], null);
        Assert.Equal("Saved, but not armed (Show title): " + GraphicsOperateWords.NotArmed, capacity.Error);
    }

    [Fact] public void ARefusalThatIsNotCapacityIsStillReportedHonestly()
    {
        var reply = StudioControlSurface.TiesArmReply(new NativeGraphicsOperationResult { Reason = "required-field-empty" }, "a", NoRows);
        Assert.False(reply.Ok);
        Assert.Equal("Saved, but not armed: required-field-empty", reply.Error);
    }
}
