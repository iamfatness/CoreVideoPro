using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Flyout content of Manage's "Scenes" column (graphics operate P3): All scenes / Only in / All except, one check box per scene
/// in the show, scenes that were removed listed checked with "(scene removed)", Save and Cancel, and the refusal text inline. It only
/// builds the ties and hands them to <c>save</c>; nothing here touches Program (ties apply from the next cut).</summary>
internal sealed class GraphicsSceneTiePicker : StackPanel
{
    public const string RemovedSuffix = " (scene removed)";
    private readonly GraphicsPlaylistRow _row;
    private readonly IReadOnlyList<(string SceneId, string Name)> _scenes;
    private readonly Func<GraphicsSceneTies?, Task<string?>> _save;
    private readonly RadioButton[] _modes = new RadioButton[3];
    private readonly List<(CheckBox Box, string SceneId, string Name)> _boxes = [];
    private readonly TextBlock _error = new() { FontSize = 11, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed, Tag = "tie-error" };
    private readonly Button _saveButton = StudioBrushes.AccentButton("Save");
    private static readonly string[] ModeIds = ["", GraphicsSceneTies.Only, GraphicsSceneTies.Except];

    public GraphicsSceneTiePicker(GraphicsPlaylistRow row, IReadOnlyList<(string SceneId, string Name)> scenes, Func<GraphicsSceneTies?, Task<string?>> save, Action close)
    {
        _row = row; _scenes = scenes; _save = save;
        Spacing = 8; MinWidth = 260; MaxWidth = 340;
        Children.Add(new TextBlock { Text = GraphicsOperateWords.Scenes + " · " + row.Name, FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text });
        var labels = new[] { GraphicsOperateWords.AllScenes, GraphicsOperateWords.OnlyIn, GraphicsOperateWords.AllExcept };
        var group = new StackPanel { Spacing = 2 };
        var current = row.SceneTies?.Mode ?? "";
        for (var i = 0; i < _modes.Length; i++)
        {
            var mode = ModeIds[i];
            var radio = new RadioButton { Content = labels[i], GroupName = "tie-mode-" + row.Id, Tag = "tie-mode:" + (mode.Length == 0 ? "all" : mode), IsChecked = mode == current, MinWidth = 0, FontSize = 12 };
            var refusal = mode.Length == 0 ? null : GraphicsSceneTieRules.Refusal(row, mode);
            radio.IsEnabled = refusal is null;
            if (refusal is not null) ToolTipService.SetToolTip(radio, refusal);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(radio, labels[i] + " " + row.Name);
            radio.Checked += (_, _) => SyncBoxes();
            _modes[i] = radio; group.Children.Add(radio);
        }
        Children.Add(group);
        // The refusal text sits inline under the choices: why a choice above is greyed.
        var why = ModeIds.Skip(1).Select(m => GraphicsSceneTieRules.Refusal(row, m)).Where(r => r is not null).Distinct().ToArray();
        if (why.Length > 0) Children.Add(new TextBlock { Text = string.Join(" ", why), FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap, Tag = "tie-refusal" });

        var list = new StackPanel { Spacing = 0 };
        var ticked = row.SceneTies?.Scenes.Select(s => s.SceneId).ToHashSet(StringComparer.Ordinal) ?? [];
        foreach (var (id, name) in scenes) list.Children.Add(Box(id, name, ticked.Contains(id)));
        // A scene that is gone keeps its tie: listed checked so the operator can see it and untick it.
        foreach (var tie in row.SceneTies?.Scenes ?? [])
            if (scenes.All(s => s.SceneId != tie.SceneId))
                list.Children.Add(Box(tie.SceneId, (tie.SceneName.Length > 0 ? tie.SceneName : tie.SceneId) + RemovedSuffix, true, tie.SceneName.Length > 0 ? tie.SceneName : tie.SceneId));
        Children.Add(new ScrollViewer { Content = list, MaxHeight = 240, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled });
        Children.Add(_error);
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        _saveButton.Tag = "tie-save";
        var cancel = StudioBrushes.GhostButton("Cancel"); cancel.Tag = "tie-cancel";
        cancel.Click += (_, _) => close();
        _saveButton.Click += async (_, _) =>
        {
            _saveButton.IsEnabled = false; ShowError("");
            try
            {
                var (ties, error) = Resolve(_row, SelectedMode(), CheckedIds(), _scenes);
                if (error is not null) { ShowError(error); return; }
                if (await _save(ties) is { Length: > 0 } failed) { ShowError(failed); return; }
                close();
            }
            finally { _saveButton.IsEnabled = true; }
        };
        buttons.Children.Add(_saveButton); buttons.Children.Add(cancel);
        Children.Add(buttons);
        SyncBoxes();
    }

    private CheckBox Box(string id, string label, bool isChecked, string? storedName = null)
    {
        var box = new CheckBox { Content = label, IsChecked = isChecked, Tag = "tie-scene:" + id, MinWidth = 0, FontSize = 12 };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(box, label);
        _boxes.Add((box, id, storedName ?? label));
        return box;
    }

    private string SelectedMode() => ModeIds[Math.Max(0, Array.FindIndex(_modes, m => m.IsChecked == true))];
    private HashSet<string> CheckedIds() => _boxes.Where(b => b.Box.IsChecked == true).Select(b => b.SceneId).ToHashSet(StringComparer.Ordinal);
    private void SyncBoxes() { var on = SelectedMode().Length > 0; foreach (var (box, _, _) in _boxes) box.IsEnabled = on; }
    private void ShowError(string message) { _error.Text = message; _error.Visibility = message.Length == 0 ? Visibility.Collapsed : Visibility.Visible; }

    /// <summary>The picker's choice as ties: null for All scenes. An error (never a partial result) when the row refuses the mode or no scene is
    /// ticked. Scenes keep the show's order, then the removed scenes that stay ticked keep their stored names.</summary>
    internal static (GraphicsSceneTies? Ties, string? Error) Resolve(GraphicsPlaylistRow row, string mode, IReadOnlyCollection<string> checkedIds,
        IReadOnlyList<(string SceneId, string Name)> scenes)
    {
        if (mode.Length == 0) return (null, null);
        if (GraphicsSceneTieRules.Refusal(row, mode) is { } refusal) return (null, refusal);
        var chosen = scenes.Where(s => checkedIds.Contains(s.SceneId)).Select(s => new GraphicsSceneTie(s.SceneId, s.Name)).ToList();
        foreach (var tie in row.SceneTies?.Scenes ?? [])
            if (checkedIds.Contains(tie.SceneId) && scenes.All(s => s.SceneId != tie.SceneId)) chosen.Add(tie);
        // W2 solo names: the Tile names row "All except" nothing is names in every scene (the one-time upgrade writes it); it saves as is.
        if (chosen.Count == 0 && mode == GraphicsSceneTies.Except && row.Kind == GraphicsPlaylistRow.TileNames) return (new GraphicsSceneTies { Mode = mode, Scenes = [] }, null);
        if (chosen.Count == 0) return (null, mode == GraphicsSceneTies.Only ? "Only in needs at least one scene." : "All except needs at least one scene.");
        if (chosen.Count > GraphicsSceneTies.MaxScenes) return (null, $"Choose at most {GraphicsSceneTies.MaxScenes} scenes.");
        return (new GraphicsSceneTies { Mode = mode, Scenes = chosen }, null);
    }

    // ---- probe hooks ----------------------------------------------------------------------------
    internal RadioButton ModeForProbe(string mode) => _modes[Array.IndexOf(ModeIds, mode)];
    internal CheckBox? SceneBoxForProbe(string sceneId) => _boxes.FirstOrDefault(b => b.SceneId == sceneId).Box;
    internal Button SaveForProbe => _saveButton;
    internal string ErrorForProbe => _error.Text;
}
