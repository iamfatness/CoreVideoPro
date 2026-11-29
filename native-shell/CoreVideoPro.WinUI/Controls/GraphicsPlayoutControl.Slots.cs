using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Graphics operate P2 Task 7: Manage's show slot settings (When replacing, Lower third hides tile names). Both save the
/// show document, then send the settings to the core; neither touches Program. The pickers are written in place by the refresh
/// under a guard, so a refresh never rebuilds them under focus or saves what it just read.</summary>
public sealed partial class GraphicsPlayoutControl
{
    private ComboBox _replaceTiming = null!;
    private CheckBox _lowerThirdHidesTileNames = null!;
    private StackPanel _slotSettings = null!;
    private bool _syncingSlotSettings;
    private static readonly string[] ReplaceTimings = [GraphicsSlots.Overlap, GraphicsSlots.Wait];

    /// <summary>The settings strip under Manage's header. Built once; <see cref="SyncSlotSettings"/> writes the saved values into it.</summary>
    private void BuildSlotSettings()
    {
        _replaceTiming = new ComboBox { MinWidth = 190, FontSize = 12, Tag = "slot-replace-timing", VerticalAlignment = VerticalAlignment.Center };
        foreach (var timing in ReplaceTimings) _replaceTiming.Items.Add(GraphicsOperateWords.ReplaceTimingLabel(timing));
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_replaceTiming, GraphicsOperateWords.WhenReplacing);
        ToolTipService.SetToolTip(_replaceTiming, "Overlap: the new graphic wipes in while the old one wipes out. Wait for exit: it comes in after the old one has left. Applies from the next Show.");
        _lowerThirdHidesTileNames = new CheckBox { Content = GraphicsOperateWords.LowerThirdHidesTileNames, FontSize = 12, MinWidth = 0, Tag = "slot-lt-hides-tile-names", VerticalAlignment = VerticalAlignment.Center };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_lowerThirdHidesTileNames, GraphicsOperateWords.LowerThirdHidesTileNames);
        ToolTipService.SetToolTip(_lowerThirdHidesTileNames, "While a lower third is up, tile names step aside, and they return when it leaves.");
        var label = new TextBlock { Text = GraphicsOperateWords.WhenReplacing, FontSize = 12, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center };
        _slotSettings = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10, Tag = "slot-settings" };
        _slotSettings.Children.Add(label); _slotSettings.Children.Add(_replaceTiming); _slotSettings.Children.Add(_lowerThirdHidesTileNames);
        _replaceTiming.SelectionChanged += (_, _) => { if (!_syncingSlotSettings && _replaceTiming.SelectedIndex >= 0) _ = SaveSlotSettingsGuardedAsync(); };
        _lowerThirdHidesTileNames.Click += (_, _) => { if (!_syncingSlotSettings) _ = SaveSlotSettingsGuardedAsync(); };
    }

    private Task SaveSlotSettingsGuardedAsync() => ContextMenuDispatcher.RunGuardedAsync(SaveSlotSettingsAsync, text => _status.Text = text);

    /// <summary>Save the picked settings in the show, then send them to the core. A refusal shows on the status line and the pickers
    /// go back to what is saved. Program and Preview are unchanged either way.</summary>
    private async Task SaveSlotSettingsAsync()
    {
        _slotSavesPending++;
        await _slotSaves.WaitAsync();
        try
        {
            if (_attached is not { } studio) return;
            // Read the pickers now, inside the gate: the newest choice wins when two follow each other.
            var settings = new GraphicsSlotSettings
            {
                ReplaceTiming = ReplaceTimings[Math.Clamp(_replaceTiming.SelectedIndex, 0, ReplaceTimings.Length - 1)],
                LowerThirdSuspendsTileNames = _lowerThirdHidesTileNames.IsChecked == true,
            };
            if (!await studio.GraphicsLibrary.SaveSlotSettingsAsync(settings)) { _status.Text = studio.GraphicsLibrary.Status; return; }
            var sent = await studio.GraphicsPlayout.ConfigureSlotsAsync(settings);
            if (!sent.Accepted) _status.Text = sent.Reason;
        }
        finally { _slotSaves.Release(); _slotSavesPending--; }
        Refresh();
    }

    /// <summary>Writes the saved settings into the pickers (only when they differ).</summary>
    private void SyncSlotSettings(StudioViewModel studio)
    {
        if (!IsManage || _slotSavesPending > 0) return;
        var saved = studio.GraphicsLibrary.Document.SlotSettings ?? new GraphicsSlotSettings();
        _syncingSlotSettings = true;
        try
        {
            var index = Math.Max(0, Array.IndexOf(ReplaceTimings, saved.ReplaceTiming));
            if (_replaceTiming.SelectedIndex != index) _replaceTiming.SelectedIndex = index;
            if (_lowerThirdHidesTileNames.IsChecked != saved.LowerThirdSuspendsTileNames) _lowerThirdHidesTileNames.IsChecked = saved.LowerThirdSuspendsTileNames;
        }
        finally { _syncingSlotSettings = false; }
    }

    // ---- probe hooks --------------------------------------------------------------------------
    internal ComboBox? SlotPickerForProbe(string rowId) => _rowViews.TryGetValue(rowId, out var view) ? view.SlotBox : null;
    internal CheckBox? StackBoxForProbe(string rowId) => _rowViews.TryGetValue(rowId, out var view) ? view.StackBox : null;
    internal ComboBox ReplaceTimingForProbe => _replaceTiming;
    internal CheckBox LowerThirdHidesTileNamesForProbe => _lowerThirdHidesTileNames;
}
