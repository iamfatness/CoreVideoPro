using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 13: the audio strip menu, as data.</summary>
public sealed class AudioStripMenuBuilderTests
{
    private static readonly (string BusId, string Label, bool Routed)[] Buses = [("master", "MASTER", true), ("aux-1", "AUX 1", false)];

    private static AudioStripMenuContext Ctx(bool muted = false, bool solo = false, IReadOnlyList<(string, string, bool)>? buses = null) =>
        new("zoom-7", muted, solo, buses ?? Buses);

    [Fact]
    public void AudioStripMenuOrderMatchesTheSpec()
    {
        var items = AudioStripMenuBuilder.BuildItems(Ctx(muted: true));
        Assert.Equal(["Edit processing…", "Mute (Program audio)", "Solo (Program audio)", "Route ▸"], items.Select(i => i.Text));
        Assert.Equal(["ui.edit.open", "local.audio.mute", "local.audio.solo", null], items.Select(i => i.ActionId));
        Assert.Equal(["edit://audio/zoom-7"], items[0].Args);
        Assert.Equal(["zoom-7"], items[1].Args);
        Assert.Equal(["zoom-7"], items[2].Args);
        Assert.True(items[1].IsChecked);
        Assert.False(items[2].IsChecked);
        Assert.All(items, i => Assert.True(i.Enabled));
        Assert.All(ContextMenuKeys.AssignAccessKeys(items), i => Assert.False(string.IsNullOrEmpty(i.AccessKey)));
    }

    [Fact]
    public void RouteChildrenReflectEachBus()
    {
        var route = AudioStripMenuBuilder.BuildItems(Ctx())[3];
        Assert.Equal(["MASTER", "AUX 1"], route.Children!.Select(c => c.Text));
        Assert.Equal([true, false], route.Children!.Select(c => c.IsChecked == true));
        Assert.All(route.Children!, c => Assert.Equal("local.audio.route", c.ActionId));
        Assert.Equal(["zoom-7", "master", false], route.Children![0].Args);
        Assert.Equal(["zoom-7", "aux-1", true], route.Children![1].Args);
        var none = AudioStripMenuBuilder.BuildItems(Ctx(buses: []))[3];
        Assert.False(none.Enabled);
        Assert.Equal("No buses", none.DisabledReason);
        Assert.Null(none.Children);
    }

    [Fact]
    public void NoSafetyViolations()
    {
        Assert.Empty(ContextMenuSafety.Violations(AudioStripMenuBuilder.BuildItems(Ctx())));
        // Mute and Solo change the mix that feeds Program: their labels say so.
        Assert.All(AudioStripMenuBuilder.BuildItems(Ctx()).Skip(1).Take(2), i => Assert.EndsWith("(Program audio)", i.Text));
    }
}
