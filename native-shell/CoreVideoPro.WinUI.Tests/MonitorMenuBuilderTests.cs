using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 12: the Program and Preview monitor menu, as data.</summary>
public sealed class MonitorMenuBuilderTests
{
    private static SourceMenuContext Source(string id, string name, int slot = 1) =>
        new(id, name, slot, true, true, true, false, "p" + slot, "scene-a", "route-" + slot);

    private static IReadOnlyList<(string InstanceId, string Label, IReadOnlyList<GraphicsMenuItem> ChipItems)> OnAir(params string[] labels) =>
        [.. labels.Select(l => ("instance-" + l, l, (IReadOnlyList<GraphicsMenuItem>)GraphicsRowMenuBuilder.BuildChipItems(null, false, false, "instance-" + l, inRail: false)))];

    private static MonitorMenuContext Ctx(bool program = true, bool blackout = false, bool canTake = true,
        IReadOnlyList<(string InstanceId, string Label, IReadOnlyList<GraphicsMenuItem> ChipItems)>? onAir = null,
        SourceMenuContext? hit = null, IReadOnlyList<SourceMenuContext>? sources = null) =>
        new(program, "scene-a", blackout, canTake, onAir ?? [], hit, sources ?? []);

    [Fact]
    public void MonitorMenuOrderMatchesTheSpecWithoutSnapshot()
    {
        var alice = Source("zoom:p1", "Alice");
        var items = MonitorMenuBuilder.BuildItems(Ctx(onAir: OnAir("Lower third"), hit: alice, sources: [alice]));
        Assert.Equal(["Take", "Fade to black", "Edit current scene…", "Graphics on Program ▸", "", "Alice ▸", "Sources in this scene ▸"], items.Select(i => i.Text));
        Assert.DoesNotContain(items, i => i.Text.Contains("Snapshot"));
        Assert.Equal(["transport.take", "transport.ftb.toggle", "ui.edit.open"], items.Take(3).Select(i => i.ActionId));
        Assert.Equal(["edit://scene/scene-a"], items[2].Args);
        Assert.All(items.Take(3), i => Assert.True(i.Enabled));
        Assert.False(items[0].IsChecked.HasValue);
        Assert.False(items[1].IsChecked);
        Assert.True(MonitorMenuBuilder.BuildItems(Ctx(blackout: true))[1].IsChecked);
        var onAir = items[3].Children!.Single();
        Assert.Equal("Lower third ▸", onAir.Text);
        Assert.Contains(onAir.Children!, i => i.Text == "Hide Lower third from Program" && i.ActionId == "graphics.playOut" && i.Args![0] as string == "instance-Lower third");
        Assert.Equal("Sources in this scene ▸", items[^1].Text);
        Assert.Equal("Alice ▸", items[^1].Children!.Single().Text);
    }

    [Fact]
    public void TakeDisabledWithReasonWhenUnavailable()
    {
        var take = MonitorMenuBuilder.BuildItems(Ctx(canTake: false))[0];
        Assert.False(take.Enabled);
        Assert.Equal("Take unavailable", take.DisabledReason);
    }

    [Fact]
    public void HitSourceSubmenuOnlyWhenHit()
    {
        var alice = Source("zoom:p1", "Alice");
        var miss = MonitorMenuBuilder.BuildItems(Ctx(sources: [alice]));
        Assert.DoesNotContain(miss, i => i.Text == "Alice ▸" && i != miss[^1].Children!.Single());
        Assert.Equal(["Take", "Fade to black", "Edit current scene…", "Graphics on Program ▸", "", "Sources in this scene ▸"], miss.Select(i => i.Text));
        var hit = MonitorMenuBuilder.BuildItems(Ctx(hit: alice, sources: [alice]));
        var hitItem = hit.Single(i => i.Text == "Alice ▸" && ReferenceEquals(i, hit[5]));
        Assert.Contains(hitItem.Children!, i => i.Text == "Edit source…");
        Assert.Contains(hitItem.Children!, i => i.Text == "Remove from scene…" && i.Args is ["scene-a", "route-1"]);
    }

    [Fact]
    public void GraphicsOnAirDisabledWithReasonWhenEmpty()
    {
        var onAir = MonitorMenuBuilder.BuildItems(Ctx())[3];
        Assert.False(onAir.Enabled);
        Assert.Equal("Nothing on air", onAir.DisabledReason);
        Assert.Empty(onAir.Children!);
        var sources = MonitorMenuBuilder.BuildItems(Ctx())[^1];
        Assert.False(sources.Enabled);
        Assert.Equal("No sources", sources.DisabledReason);
    }

    [Fact]
    public void NoSafetyViolations()
    {
        var alice = Source("zoom:p1", "Alice");
        foreach (var program in new[] { true, false })
            Assert.Empty(ContextMenuSafety.Violations(MonitorMenuBuilder.BuildItems(Ctx(program, onAir: OnAir("A", "B"), hit: alice, sources: [alice]))));
    }
}
