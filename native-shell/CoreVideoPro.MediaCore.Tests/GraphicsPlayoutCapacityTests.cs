using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Programme final review I3: a show that fills the core's 32 graphics. An operator Cue or Show first releases hidden, unreferenced
/// row graphics (least recently used first) and retries once; a refusal that remains is in operator words, never the raw core code; and a
/// Hide of an ordinary row releases its graphic after its exit when the core is nearly full.</summary>
public sealed partial class GraphicsPlayoutSceneTiesTests
{
    private static NativeGraphicsInstance Hidden(GraphicsPlaylistRow row) => new() {
        InstanceId = IdOf(row), TemplateId = row.TemplateId, TemplateVersion = 1, Revision = 2, Scope = "global", Slot = GraphicsSlots.Free,
        Animations = GraphicsPlayoutService.Motion, Visibility = "hidden" };

    private void FillTo32(params NativeGraphicsInstance[] rows) =>
        _state = _state with { Instances = [.. Enumerable.Range(0, 32 - rows.Length).Select(Filler), .. rows] };

    private IEnumerable<string> Removed => Commands.Where(c => c.Action == "graphics.instance.remove").Select(c => c.Body.GetProperty("instanceId").GetString()!);

    [Fact] public async Task AShowIntoAFullCoreReleasesTheLeastRecentlyUsedIdleRowGraphicAndSucceeds()
    {
        _capacity = 32;
        var older = Title("older"); var recent = Title("recent"); var logo = Logo();
        FillTo32(Hidden(older), Hidden(recent));
        var (_, service) = await Build(older, recent, logo);
        // The operator used "recent" just now; "older" has not been touched this session.
        Assert.True((await service.EnsureInstanceAsync(GraphicsPlayoutService.EntryFor(recent))).Accepted);
        Clear();
        var shown = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(logo));
        Assert.True(shown.Accepted, shown.Reason);
        Assert.Equal([IdOf(older)], Removed);
        Assert.Contains(_state.Instances, i => i.InstanceId == IdOf(logo));
        Assert.Contains(_state.Instances, i => i.InstanceId == IdOf(recent));
        Assert.Equal(32, _state.Instances.Count);
    }

    [Fact] public async Task NothingOnAirCuedHeldTiedToTheCurrentSceneOrAutomatedIsReleased()
    {
        _capacity = 32;
        var onAir = Title("on-air"); var cued = Title("cued"); var held = Title("held"); var tied = Title("tied", Only("interview")); var auto = Title("auto"); var logo = Logo();
        FillTo32(Hidden(onAir) with { ProgramRevision = 2, Visibility = "visible" }, Hidden(cued) with { CueRevision = 2, Cued = true },
            Hidden(held) with { TieHold = "@scene" }, Hidden(tied) with { SceneIds = ["interview"], Scope = "scene" }, Hidden(auto));
        _state = _state with { Automation = new() { Configuration = new() { Rules = [new() { Id = "r1", InstanceId = IdOf(auto), Enabled = true }] } } };
        var (_, service) = await Build(onAir, cued, held, tied, auto, logo);
        service.CurrentSceneIds = () => ["interview"];
        var shown = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(logo));
        Assert.False(shown.Accepted);
        Assert.Empty(Removed);
        Assert.Equal(GraphicsOperateWords.CapacityFull, shown.Reason);
        Assert.Equal("The show already has 32 graphics loaded. Hide or remove one, then try again.", shown.Reason);
    }

    [Fact] public async Task TheRawCapacityCodeNeverReachesTheRowStatusOrRefusal()
    {
        _capacity = 32;
        var logo = Logo();
        FillTo32();
        var (_, service) = await Build(logo);
        var cued = await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(logo));
        Assert.False(cued.Accepted);
        Assert.DoesNotContain("instance-capacity", cued.Reason);
        Assert.DoesNotContain("instance-capacity", service.Status);
        Assert.Equal(GraphicsOperateWords.CapacityFull, service.Refusal(logo.Id));
        Assert.Equal(GraphicsOperateWords.CapacityFull, GraphicsOperateWords.ForOperator("instance-capacity"));
        Assert.Equal("hide-refused", GraphicsOperateWords.ForOperator("hide-refused"));
    }

    [Fact] public async Task HideOfAnOrdinaryRowReleasesItsGraphicAfterTheExitWhenTheCoreIsNearlyFull()
    {
        _capacity = 32;
        var title = Title("title");
        FillTo32(Hidden(title) with { ProgramRevision = 2, Visibility = "visible" });
        var (_, service) = await Build(title);
        var hidden = await service.PlayOutAsync(IdOf(title));
        Assert.True(hidden.Accepted, hidden.Reason);
        service.Observe(_state); // still exiting: nothing released
        Assert.Empty(Removed);
        _state = _state with { Instances = _state.Instances.Select(i => i.InstanceId == IdOf(title) ? i with { Visibility = "hidden" } : i).ToArray() };
        service.Observe(_state);
        await WaitFor(() => Removed.Contains(IdOf(title)));
        Assert.DoesNotContain(_state.Instances, i => i.InstanceId == IdOf(title));
    }

    [Fact] public async Task HideWithRoomToSpareOrOfATiedRowKeepsTheGraphic()
    {
        _capacity = 32;
        var title = Title("title"); var tied = Title("tied", Except("interview"));
        _state = _state with { Instances = [Hidden(title) with { ProgramRevision = 2, Visibility = "visible" }] };
        var (_, service) = await Build(title, tied);
        Assert.True((await service.PlayOutAsync(IdOf(title))).Accepted);
        _state = _state with { Instances = _state.Instances.Select(i => i with { Visibility = "hidden" }).ToArray() };
        service.Observe(_state);
        // A full core, but the hidden row is tied: its instance carries the ties, so it stays.
        FillTo32(Hidden(tied) with { ProgramRevision = 2, Visibility = "visible", Scope = "global", ExceptSceneIds = ["interview"] });
        Assert.True((await service.PlayOutAsync(IdOf(tied))).Accepted);
        _state = _state with { Instances = _state.Instances.Select(i => i with { Visibility = "hidden" }).ToArray() };
        service.Observe(_state);
        await Task.Delay(100);
        Assert.Empty(Removed);
    }

    private static async Task WaitFor(Func<bool> condition)
    {
        for (var i = 0; i < 200 && !condition(); i++) await Task.Delay(10);
        Assert.True(condition());
    }
}
