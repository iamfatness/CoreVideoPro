using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 8: the Add overlay menu expressed in the shared menu model, plus the click-handler safety net.</summary>
public sealed class OverlayLayerMenuBuilderTests
{
    private static readonly (string, string)[] Browsers = [("Bug page", "capture:b1")];
    private static readonly (string, string)[] Media = [("Logo", "media:m1")];
    private static readonly (string, string)[] Options =
    [
        ("Input 1", "input-01"), ("Media", "media"), ("Active speaker", "active-speaker"), ("Host role", "role:host"),
    ];
    private static readonly (string, string)[] Placements = [("Full canvas (transparent overlay)", "full-canvas"), ("Top left", "top-left")];

    [Fact]
    public void EmptyMediaShowsTheDisabledImportHint()
    {
        var items = OverlayLayerMenuBuilder.BuildItems([], [], Options, Placements);
        var hint = items[0];
        Assert.Equal("No media assets - import logos on the Media tab", hint.Text);
        Assert.False(hint.Enabled);
    }

    [Fact]
    public void GroupOrderIsBrowserOverlaysThenAssetsThenShowInputsLiveSourcesRoles()
    {
        var items = OverlayLayerMenuBuilder.BuildItems(Browsers, Media, Options, Placements);
        Assert.Equal(["Browser overlays", "", "Logo", "", "Show inputs", "Live sources", "Roles"], items.Select(i => i.Text));
        Assert.True(items[1].Separator);
        Assert.True(items[3].Separator);
        Assert.Equal(["Input 1"], items[4].Children!.Select(i => i.Text));
        Assert.Equal(["Active speaker"], items[5].Children!.Select(i => i.Text));
        Assert.Equal(["Host role"], items[6].Children!.Select(i => i.Text));
    }

    [Fact]
    public void MediaOptionIsSkippedFromTheGroupedOptions()
    {
        var items = OverlayLayerMenuBuilder.BuildItems([], Media, Options, Placements);
        var grouped = items.Where(i => i.Children is not null && i.Text is "Show inputs" or "Live sources" or "Roles")
            .SelectMany(g => g.Children!).Select(i => i.Text);
        Assert.DoesNotContain("Media", grouped);
        Assert.Equal(["Logo", "", "Show inputs", "Live sources", "Roles"], items.Select(i => i.Text));
    }

    [Fact]
    public void LeafArgsArePlacementPipeOption()
    {
        var items = OverlayLayerMenuBuilder.BuildItems(Browsers, Media, Options, Placements);
        var leaves = items[0].Children![0].Children!;
        Assert.Equal(["Full canvas (transparent overlay)", "Top left"], leaves.Select(l => l.Text));
        Assert.All(leaves, l => Assert.Equal("local.overlay.add", l.ActionId));
        Assert.Equal(new object?[] { "full-canvas|capture:b1" }, leaves[0].Args);
        Assert.Equal(new object?[] { "top-left|capture:b1" }, leaves[1].Args);
    }

    [Fact]
    public async Task AClickHandlerExceptionOfAnyTypeIsLoggedAndReportedNeverThrown()
    {
        string? reported = null;
        await ContextMenuDispatcher.RunGuardedAsync(() => throw new NullReferenceException("boom"), m => reported = m);
        Assert.Equal("boom", reported);
        // A throwing reporter must not escape either.
        await ContextMenuDispatcher.RunGuardedAsync(() => throw new ArgumentException("x"), _ => throw new InvalidCastException());
        await ContextMenuDispatcher.RunGuardedAsync(() => Task.FromException(new FormatException("y")), null);
    }
}
