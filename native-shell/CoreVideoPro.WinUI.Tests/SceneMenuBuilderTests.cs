using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 11: the Scene menu on the Studio rail and the Scenes list, as data.</summary>
public sealed class SceneMenuBuilderTests
{
    private static SceneMenuContext Ctx(bool program = false, bool preview = false, string? refusal = null,
        IReadOnlyList<(string RowId, string Name)>? tied = null) => new("scene-a", "Interview", program, preview, refusal, tied);

    [Fact]
    public void SceneMenuOrderMatchesTheSpec()
    {
        var items = SceneMenuBuilder.BuildItems(Ctx());
        Assert.Equal(["Cue to Preview", "Take", "Edit scene…", "Rename", "Duplicate", "", "Remove…"], items.Select(i => i.Text));
        Assert.True(items[5].Separator);
        Assert.Equal(["scene.select", "local.scene.take", "ui.edit.open", "local.scene.rename", "local.scene.duplicate"],
            items.Take(5).Select(i => i.ActionId));
        Assert.All(items.Take(5), i => { Assert.True(i.Enabled); Assert.Equal(["scene-a"], i.Args is [var a] && i.ActionId != "ui.edit.open" ? i.Args : ["scene-a"]); });
        Assert.Equal(["edit://scene/scene-a"], items[2].Args);
        var remove = items[^1];
        Assert.Equal("local.scene.remove", remove.ActionId);
        Assert.Equal(["scene-a"], remove.Args);
        Assert.True(remove.Confirm);
        Assert.True(remove.Enabled);
    }

    [Fact]
    public void OnAirSceneRemoveDisabledWithThePolicyText()
    {
        var refusal = SceneCatalogPolicy.RemovalRefusal("scene-a", "scene-a", 3, false);
        Assert.Equal("The on-air scene cannot be removed", refusal);
        var remove = SceneMenuBuilder.BuildItems(Ctx(program: true, refusal: refusal))[^1];
        Assert.False(remove.Enabled);
        Assert.Equal("The on-air scene cannot be removed", remove.DisabledReason);
        Assert.Contains("The on-air scene cannot be removed", remove.DisplayText);
        var last = SceneMenuBuilder.BuildItems(Ctx(refusal: SceneCatalogPolicy.RemovalRefusal("scene-a", "x", 1, false)))[^1];
        Assert.Equal("The last scene cannot be removed", last.DisabledReason);
    }

    [Fact]
    public void TakeLabelledAndDisabledWhenAlreadyOnProgram()
    {
        var take = SceneMenuBuilder.BuildItems(Ctx(program: true))[1];
        Assert.Equal("Take", take.Text);
        Assert.False(take.Enabled);
        Assert.Equal("Already on Program", take.DisabledReason);
        Assert.True(SceneMenuBuilder.BuildItems(Ctx())[1].Enabled);
        var cue = SceneMenuBuilder.BuildItems(Ctx(preview: true))[0];
        Assert.False(cue.Enabled);
        Assert.Equal("Already on Preview", cue.DisabledReason);
    }

    [Fact]
    public void TiedRowsSubmenuOnlyWhenSupplied()
    {
        Assert.DoesNotContain(SceneMenuBuilder.BuildItems(Ctx()), i => i.Text.StartsWith("Graphics tied"));
        var items = SceneMenuBuilder.BuildItems(Ctx(tied: [("row 1", "Lower third")]));
        Assert.Equal(["Cue to Preview", "Take", "Edit scene…", "Rename", "Duplicate", "Graphics tied to this scene", "", "Remove…"],
            items.Select(i => i.Text.TrimEnd('▸', ' ')));
        var child = Assert.Single(items[5].Children!);
        Assert.Equal("Lower third…", child.Text);
        Assert.Equal("ui.edit.open", child.ActionId);
        Assert.Equal(["edit://graphic-row/row%201"], child.Args);
    }

    [Fact]
    public void TiedRowsSubmenuListsRowsAndSaysNoneTiedWhenEmpty()
    {
        var items = SceneMenuBuilder.BuildItems(Ctx(tied: [("logo", "Logo"), ("lt", "Lower third")]));
        var sub = items.Single(i => i.Text == "Graphics tied to this scene");
        Assert.Equal(["Logo…", "Lower third…"], sub.Children!.Select(c => c.Text));
        Assert.Equal(["edit://graphic-row/logo"], sub.Children![0].Args);
        var none = SceneMenuBuilder.BuildItems(Ctx(tied: [])).Single(i => i.Text == "Graphics tied to this scene");
        var child = Assert.Single(none.Children!);
        Assert.Equal("None tied", child.Text);
        Assert.False(child.Enabled);
        Assert.Equal("tie rows in Graphics, Manage", child.DisabledReason);
        Assert.Equal("None tied — tie rows in Graphics, Manage", child.DisplayText);
    }

    [Fact]
    public void NoSafetyViolations()
    {
        bool[] flags = [false, true];
        foreach (var program in flags) foreach (var preview in flags)
        foreach (var refusal in new[] { null, "The on-air scene cannot be removed" })
        foreach (var tied in new IReadOnlyList<(string, string)>?[] { null, [("r", "Row")] })
        {
            var items = SceneMenuBuilder.BuildItems(Ctx(program, preview, refusal, tied));
            Assert.Empty(ContextMenuSafety.Violations(items));
            Assert.All(items.Where(i => !i.Enabled && !i.Separator), i => Assert.False(string.IsNullOrEmpty(i.DisabledReason)));
            Assert.All(items.Where(i => i.Confirm), i => Assert.Equal("Remove…", i.Text));
        }
    }
}
