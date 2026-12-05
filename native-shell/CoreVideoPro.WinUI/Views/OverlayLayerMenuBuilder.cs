using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Views;

/// <summary>
/// POS-2: builds the "Add overlay" flyout — pick a source, then a placement preset
/// (corners w/ safe-area margin, center, free). Shared by the Studio preview header
/// and the Scenes tab so both surfaces stay identical. Rebuilt on every flyout
/// Opening (media assets and options change between opens; a one-shot build like the
/// Add-source flyout would go stale) — an on-demand rebuild of a transient menu, NOT
/// a bound-collection churn, so it is outside the 0xc000027b snapshot-rate rules.
/// </summary>
internal static class OverlayLayerMenuBuilder
{
    public const string AddAction = "local.overlay.add";
    public const string EmptyMediaText = "No media assets - import logos on the Media tab";

    public static void Populate(MenuFlyout flyout, StudioViewModel? viewModel)
    {
        flyout.Items.Clear();
        if (viewModel is null)
        {
            return;
        }

        var items = BuildItems(
            [.. viewModel.BrowserCaptureDevices.Select(b => (b.Name, $"capture:{b.Id}"))],
            [.. viewModel.OverlayMediaAssets.Select(a => (a.Name, ShowInputRosterService.ToMediaSourceId(a.Id)))],
            [.. SceneRoutingService.AddSourceOptions.Select(o => (o.Label, o.Value))],
            [.. OverlayLayerService.PlacementOptions.Select(p => (p.Label, p.Value))]);
        ContextMenuRenderer.Render(flyout, items, item =>
        {
            if (item.ActionId == AddAction && item.Args is [string parameter] && viewModel.AddOverlayLayerCommand.CanExecute(parameter))
            {
                viewModel.AddOverlayLayerCommand.Execute(parameter);
            }

            return Task.CompletedTask;
        }, message => viewModel.CommandStatus = message);
    }

    /// <summary>The pure menu: Browser overlays (when any), separator, media assets (or the disabled import hint), separator, then
    /// Show inputs, Live sources and Roles. The <c>media</c> add-source option is skipped (the per-asset entries cover it). Leaves
    /// are <c>local.overlay.add</c> with <c>Args = ["placement|option"]</c>. Browsers and media are (Name, Option) pairs.</summary>
    internal static IReadOnlyList<GraphicsMenuItem> BuildItems(
        IReadOnlyList<(string Name, string Option)> browsers,
        IReadOnlyList<(string Name, string Option)> media,
        IReadOnlyList<(string Label, string Value)> addSourceOptions,
        IReadOnlyList<(string Label, string Value)> placements)
    {
        var items = new List<GraphicsMenuItem>();
        if (browsers.Count > 0)
        {
            items.Add(Group("Browser overlays", [.. browsers.Select(b => SourceSubMenu(b.Name, b.Option, placements))]));
            items.Add(Separator());
        }

        if (media.Count == 0)
        {
            items.Add(new GraphicsMenuItem(EmptyMediaText, null, false, null, false));
        }
        else
        {
            items.AddRange(media.Select(m => SourceSubMenu(m.Name, m.Option, placements)));
        }

        items.Add(Separator());

        var inputs = new List<GraphicsMenuItem>();
        var live = new List<GraphicsMenuItem>();
        var roles = new List<GraphicsMenuItem>();
        foreach (var option in addSourceOptions)
        {
            if (string.Equals(option.Value, "media", StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            var group = option.Value.StartsWith("input-", StringComparison.OrdinalIgnoreCase)
                ? inputs
                : ProductionRoleService.IsRoleOption(option.Value) ? roles : live;
            group.Add(SourceSubMenu(option.Label, option.Value, placements));
        }

        items.Add(Group("Show inputs", inputs));
        items.Add(Group("Live sources", live));
        items.Add(Group("Roles", roles));
        return items;
    }

    private static GraphicsMenuItem Separator() => new("", null, true, null, true);

    private static GraphicsMenuItem Group(string text, IReadOnlyList<GraphicsMenuItem> children) =>
        new(text, null, true, null, false, Children: children);

    private static GraphicsMenuItem SourceSubMenu(string label, string option, IReadOnlyList<(string Label, string Value)> placements) =>
        Group(label, [.. placements.Select(p => new GraphicsMenuItem(p.Label, AddAction, true, null, false, Args: [$"{p.Value}|{option}"]))]);
}
