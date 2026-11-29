using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Views;

/// <summary>One entry of a context menu, as plain data (P1 Task 13). The item model is UI-free so it can be tested
/// and reused for app-wide menus (P6). A disabled item carries its reason: WinUI shows no tooltip on a disabled
/// <see cref="MenuFlyoutItem"/>, so <see cref="GraphicsRowMenuBuilder.Populate"/> writes the reason into the text.</summary>
/// <param name="Text">The label, without any disabled reason.</param>
/// <param name="ActionId">A control-surface action id (<see cref="GraphicsPlayoutActions"/>) or a local <c>menu.*</c> id; null for a separator.</param>
/// <param name="Enabled">False renders the item disabled.</param>
/// <param name="DisabledReason">Why it is disabled; appended to the text as " — reason".</param>
/// <param name="Separator">True for a separator line (all other fields ignored).</param>
/// <param name="AccessKey">Access key; every non-separator item has one.</param>
/// <param name="Argument">The one extra argument the action takes after the row or instance id (a hotkey, say).</param>
/// <param name="Children">Submenu items (Hotkey); null for a plain item.</param>
public sealed record GraphicsMenuItem(string Text, string? ActionId, bool Enabled, string? DisabledReason, bool Separator,
    string? AccessKey = null, string? Argument = null, IReadOnlyList<GraphicsMenuItem>? Children = null)
{
    /// <summary>What the menu shows: the label, plus the reason when the item is disabled.</summary>
    public string DisplayText => !Enabled && DisabledReason is { Length: > 0 } ? $"{Text} — {DisabledReason}" : Text;
}

/// <summary>Builds the right-click / Menu-key menus of a graphics row and of an on-air chip. <see cref="BuildItems"/> and
/// <see cref="BuildChipItems"/> are the pure seams; <see cref="Populate"/> turns items into a <see cref="MenuFlyout"/> and is
/// called on every flyout Opening (the state changes between opens), like <c>OverlayLayerMenuBuilder.Populate</c>. An on-demand
/// rebuild of a transient menu, not a bound-collection churn, so it is outside the 0xc000027b snapshot-rate rules.</summary>
internal static class GraphicsRowMenuBuilder
{
    public const string EditText = "menu.editText", EditDesign = "menu.editDesign", Duplicate = "menu.duplicate", Remove = "menu.remove",
        StopAutoHide = "menu.stopAutoHide", HotkeyParent = "menu.hotkey";
    public const string OnAirReason = "On air: hide it first";
    /// <summary>Why Duplicate is disabled on a Web page or Caption row: one row drives one key or the caption track (P1 final review I1).</summary>
    public const string OneRowReason = GraphicsPlaylistRow.OneRowDrivesThisGraphic;
    public static readonly IReadOnlyList<string> HotkeyChoices = ["F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12"];

    /// <summary>The row menu, in spec order: Show or Hide, Cue, Update on air, Edit text, Edit design, Hotkey, separator, Duplicate, Remove.</summary>
    public static IReadOnlyList<GraphicsMenuItem> BuildItems(GraphicsPlaylistRow row, bool onProgram, bool onPreview, bool dirty)
    {
        var cue = row.Kind == GraphicsPlaylistRow.Caption ? Off(GraphicsOperateWords.Cue, GraphicsPlayoutActions.ToPreview, "C", "a caption has no Preview")
            : onProgram ? Off(GraphicsOperateWords.Cue, GraphicsPlayoutActions.ToPreview, "C", "already on Program")
            : onPreview ? Off(GraphicsOperateWords.Cue, GraphicsPlayoutActions.ToPreview, "C", "already cued")
            : On(GraphicsOperateWords.Cue, GraphicsPlayoutActions.ToPreview, "C");
        var update = dirty ? On(GraphicsOperateWords.UpdateOnAir, GraphicsPlayoutActions.RowUpdate, "U")
            : Off(GraphicsOperateWords.UpdateOnAir, GraphicsPlayoutActions.RowUpdate, "U", onProgram ? "no edits to send" : "not on air");
        var hotkeys = HotkeyChoices.Select((k, i) => new GraphicsMenuItem(k + (row.Hotkey == k ? "  ✓" : ""), GraphicsPlayoutActions.HotkeySet, true, null, false, i < 9 ? (i + 1).ToString() : new[] { "A", "B", "C" }[i - 9], k)).ToList();
        hotkeys.Add(new GraphicsMenuItem("None" + (row.Hotkey.Length == 0 ? "  ✓" : ""), GraphicsPlayoutActions.HotkeySet, true, null, false, "N", ""));
        return
        [
            On(onProgram ? GraphicsOperateWords.Hide : GraphicsOperateWords.Show, GraphicsPlayoutActions.RowToggle, onProgram ? "H" : "S") with
                { Argument = onProgram ? GraphicsRowToggle.DirectionHide : GraphicsRowToggle.DirectionShow },
            cue,
            update,
            On("Edit text…", EditText, "T"),
            DesignItem(row),
            new GraphicsMenuItem("Hotkey", HotkeyParent, true, null, false, "K", null, hotkeys),
            new GraphicsMenuItem("", null, true, null, true),
            row.IsNonInstance ? Off("Duplicate", Duplicate, "P", OneRowReason) : On("Duplicate", Duplicate, "P"),
            onProgram ? Off("Remove…", Remove, "R", OnAirReason)
                : onPreview ? Off("Remove…", Remove, "R", "Cued: remove the cue first")
                : On("Remove…", Remove, "R")
        ];
    }

    /// <summary>The on-air chip menu: Hide, Update, Edit text, Edit design, Stop auto-hide. <paramref name="row"/> is null for a
    /// chip with no playlist row (a Design workspace cue): it can still be hidden.</summary>
    public static IReadOnlyList<GraphicsMenuItem> BuildChipItems(GraphicsPlaylistRow? row, bool dirty, bool autoHideArmed) =>
    [
        On(GraphicsOperateWords.Hide, GraphicsPlayoutActions.PlayOut, "H"),
        row is not null && dirty ? On(GraphicsOperateWords.Update, GraphicsPlayoutActions.RowUpdate, "U")
            : Off(GraphicsOperateWords.Update, GraphicsPlayoutActions.RowUpdate, "U", row is null ? "not a playlist row" : "no edits to send"),
        row is not null ? On("Edit text…", EditText, "T") : Off("Edit text…", EditText, "T", "not a playlist row"),
        row is null ? Off("Edit design…", EditDesign, "D", "not a playlist row") : DesignItem(row),
        autoHideArmed ? On("Stop auto-hide", StopAutoHide, "A") : Off("Stop auto-hide", StopAutoHide, "A", "no auto-hide is set")
    ];

    private static GraphicsMenuItem DesignItem(GraphicsPlaylistRow row) => row.IsNonInstance
        ? Off("Edit design…", EditDesign, "D", row.Kind == GraphicsPlaylistRow.Caption ? "a caption has no design" : "a web page has no design")
        : On("Edit design…", EditDesign, "D");

    private static GraphicsMenuItem On(string text, string actionId, string key) => new(text, actionId, true, null, false, key);
    private static GraphicsMenuItem Off(string text, string actionId, string key, string reason) => new(text, actionId, false, reason, false, key);

    /// <summary>Fills <paramref name="flyout"/> from <paramref name="items"/>; each click calls <paramref name="run"/>. A disabled item has
    /// its reason in its text. Escape closing the flyout and returning focus is the framework's own behaviour.</summary>
    public static void Populate(MenuFlyout flyout, IReadOnlyList<GraphicsMenuItem> items, Func<GraphicsMenuItem, Task> run)
    {
        flyout.Items.Clear();
        AddAll(flyout.Items, items, run);
    }

    /// <summary>Gives <paramref name="element"/> a context menu that opens on right-click and the Menu key only. The items are rebuilt on
    /// every Opening. Shift+F10 is shot layout 10, never a menu key: a keyboard-invoked request with Shift held is swallowed here.
    /// The element must be focusable for the Menu key to reach it.</summary>
    public static MenuFlyout Attach(Microsoft.UI.Xaml.FrameworkElement element, Func<IReadOnlyList<GraphicsMenuItem>> items, Func<GraphicsMenuItem, Task> run)
    {
        var flyout = new MenuFlyout();
        flyout.Opening += (_, _) => Populate(flyout, items(), run);
        element.ContextFlyout = flyout;
        element.IsTabStop = true;
        element.ContextRequested += (_, e) => { if (IsShiftF10(element, e)) e.Handled = true; };
        return flyout;
    }

    /// <summary>True for a keyboard-invoked context request with Shift down: that is Shift+F10, which belongs to shot layout 10.</summary>
    internal static bool IsShiftF10(Microsoft.UI.Xaml.FrameworkElement element, Microsoft.UI.Xaml.Input.ContextRequestedEventArgs e) =>
        !e.TryGetPosition(element, out _) &&
        Microsoft.UI.Input.InputKeyboardSource.GetKeyStateForCurrentThread(Windows.System.VirtualKey.Shift).HasFlag(Windows.UI.Core.CoreVirtualKeyStates.Down);

    private static void AddAll(IList<MenuFlyoutItemBase> target, IReadOnlyList<GraphicsMenuItem> items, Func<GraphicsMenuItem, Task> run)
    {
        foreach (var item in items)
        {
            if (item.Separator) { target.Add(new MenuFlyoutSeparator()); continue; }
            if (item.Children is { } children)
            {
                var sub = new MenuFlyoutSubItem { Text = item.Text, IsEnabled = item.Enabled };
                if (item.AccessKey is { Length: > 0 } subKey) sub.AccessKey = subKey;
                AddAll(sub.Items, children, run);
                target.Add(sub);
                continue;
            }
            var entry = new MenuFlyoutItem { Text = item.DisplayText, IsEnabled = item.Enabled };
            if (item.AccessKey is { Length: > 0 } key) entry.AccessKey = key;
            var captured = item;
            entry.Click += async (_, _) => { if (captured.Enabled) await run(captured); };
            target.Add(entry);
        }
    }
}
