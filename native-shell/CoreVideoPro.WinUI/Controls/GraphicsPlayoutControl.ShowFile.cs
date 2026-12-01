using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Show graphics export and import (P5 Task 7). Manage's header carries Export… and Import… and a status line. The pickers choose a file
/// anywhere on this PC (only the control API is confined to the exports folder); the dialogs choose what travels. Everything the buttons do goes
/// through <see cref="ExportToAsync"/> and <see cref="OpenImportAsync"/>, which take a path: the probe calls those, never a picker. File pickers and
/// ContentDialogs stay on the UI thread, one dialog at a time (docs/reference/winui-crash-class-0xc000027b.md). Program is never touched.</summary>
public sealed partial class GraphicsPlayoutControl
{
    internal const string ExportButtonText = "Export…", ImportButtonText = "Import…", FileTypeName = "CoreVideo Pro show graphics";

    private readonly StackPanel _showFileBar = new() { Spacing = 4, Tag = "show-file-bar" };
    private readonly TextBlock _showFileStatus = new() { Tag = "show-file-status", FontSize = 11, TextWrapping = TextWrapping.Wrap, Foreground = StudioBrushes.Muted, Visibility = Visibility.Collapsed };
    private Button? _exportButton, _importButton;
    private bool _showFileDialogOpen;
    private GraphicsShowExportDialog? _exportDialog;
    private GraphicsShowImportDialog? _importDialog;

    internal Button? ExportButtonForProbe => _exportButton;
    internal Button? ImportButtonForProbe => _importButton;
    internal string ShowFileStatusForProbe => _showFileStatus.Text;
    internal GraphicsShowExportDialog? ExportDialogForProbe => _exportDialog;
    internal GraphicsShowImportDialog? ImportDialogForProbe => _importDialog;

    private FrameworkElement ShowFileBar()
    {
        if (_exportButton is null)
        {
            _exportButton = StudioBrushes.GhostButton(ExportButtonText);
            _importButton = StudioBrushes.GhostButton(ImportButtonText);
            AutomationProperties.SetName(_exportButton, "Export show graphics");
            AutomationProperties.SetName(_importButton, "Import show graphics");
            ToolTipService.SetToolTip(_exportButton, "Save the show's graphics, or the ones you choose, to a .cvpgraphics file. Nothing changes here.");
            ToolTipService.SetToolTip(_importButton, "Preview a .cvpgraphics file, choose what to add, replace or skip, then import. Nothing on Program changes.");
            _exportButton.Click += async (_, _) => await ExportWithPickerAsync(null);
            _importButton.Click += async (_, _) => await ImportWithPickerAsync();
            var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
            buttons.Children.Add(new TextBlock { Text = "Show graphics file", FontSize = 12, VerticalAlignment = VerticalAlignment.Center, Foreground = StudioBrushes.Muted });
            buttons.Children.Add(_exportButton); buttons.Children.Add(_importButton);
            _showFileBar.Children.Add(buttons); _showFileBar.Children.Add(_showFileStatus);
        }
        return _showFileBar;
    }

    private void ReportShowFile(string text)
    {
        _showFileStatus.Text = text; _showFileStatus.Visibility = text.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        if (!IsManage) _status.Text = text; // the rail has no file bar; its status line carries the row menu's Export result
    }

    /// <summary>The probe runs a row menu item through the same dispatcher a click does.</summary>
    internal Task RunRowMenuForProbeAsync(string rowId, CoreVideoPro.WinUI.Views.GraphicsMenuItem item) => RunRowMenuAsync(rowId, item, this);
    /// <summary>This view's own status line (the row menu's refusals land here).</summary>
    internal string StatusForProbe => _status.Text;

    private bool CanOpenShowFileDialog() => _attached is not null && !_showFileDialogOpen && !_offerDialogOpen && XamlRoot is not null;

    /// <summary>Export…: the dialog chooses what travels, then a Save picker chooses where. <paramref name="preselectRowId"/> (the row menu)
    /// opens it on Choose graphics with that row ticked.</summary>
    internal async Task ExportWithPickerAsync(string? preselectRowId)
    {
        if (!CanOpenShowFileDialog() || _attached is not { } studio) return;
        _showFileDialogOpen = true;
        try
        {
            var dialog = new GraphicsShowExportDialog(studio, XamlRoot, preselectRowId); _exportDialog = dialog;
            var chosen = await dialog.ShowAsync();
            _exportDialog = null;
            if (chosen is not { } pick) return;
            var picker = new Windows.Storage.Pickers.FileSavePicker { SuggestedFileName = GraphicsShowFileNames.Safe(pick.Options.ShowName) };
            picker.FileTypeChoices.Add(FileTypeName, new List<string> { GraphicsShowPackageFormat.Extension });
            WinRT.Interop.InitializeWithWindow.Initialize(picker, App.MainWindowHandle);
            var file = await picker.PickSaveFileAsync();
            if (file is null) return;
            await ExportToAsync(file.Path, pick.Options, pick.WithoutFonts);
        }
        catch (Exception ex) when (ex is InvalidOperationException or IOException or UnauthorizedAccessException or System.Runtime.InteropServices.COMException)
        { ReportShowFile("Export unavailable: " + ex.Message); }
        finally { _showFileDialogOpen = false; _exportDialog = null; }
    }

    /// <summary>The probe seam, also called by the Save picker: writes the file (the picker already asked about replacing one) and reports on the status line.</summary>
    internal async Task<GraphicsShowExportResult> ExportToAsync(string path, GraphicsShowExportOptions options, bool withoutFonts)
    {
        if (_attached is not { } studio) return new(false, "Not ready.", null, [], []);
        var result = await studio.GraphicsShowFile.ExportAsync(options, path, overwrite: true, withoutFonts);
        ReportShowFile(result.Message);
        return result;
    }

    private async Task ImportWithPickerAsync()
    {
        if (!CanOpenShowFileDialog()) return;
        try
        {
            var picker = new Windows.Storage.Pickers.FileOpenPicker();
            picker.FileTypeFilter.Add(GraphicsShowPackageFormat.Extension);
            WinRT.Interop.InitializeWithWindow.Initialize(picker, App.MainWindowHandle);
            var file = await picker.PickSingleFileAsync();
            if (file is not null) await OpenImportAsync(file.Path);
        }
        catch (Exception ex) when (ex is InvalidOperationException or IOException or UnauthorizedAccessException or System.Runtime.InteropServices.COMException)
        { ReportShowFile("Import unavailable: " + ex.Message); }
    }

    /// <summary>The probe seam, also called by the Open picker: previews the file and opens the review. A file the reader refuses (damaged, newer
    /// format, core down) never opens the dialog; its exact reason goes to the status line. Completes when the review is closed.</summary>
    internal async Task OpenImportAsync(string path)
    {
        if (_attached is not { } studio) return;
        if (!CanOpenShowFileDialog()) { ReportShowFile("Another dialog is open. Close it first."); return; }
        _showFileDialogOpen = true;
        try
        {
            ReportShowFile("");
            var first = await studio.GraphicsShowFile.PreviewAsync(path, null);
            if (first.Plan is null) { ReportShowFile(first.Message); return; }
            GraphicsShowPackage package;
            try { package = await GraphicsShowPackageReader.ReadAsync(path); }
            catch (GraphicsShowPackageException ex) { ReportShowFile(ex.Message); return; }
            var dialog = new GraphicsShowImportDialog(studio, XamlRoot, path, package.Manifest, first); _importDialog = dialog;
            await dialog.ShowAsync();
            if (dialog.AppliedMessage is { } done) { ReportShowFile(done); Refresh(); }
        }
        catch (Exception ex) when (ex is InvalidOperationException or IOException or UnauthorizedAccessException or System.Runtime.InteropServices.COMException)
        { ReportShowFile("Import unavailable: " + ex.Message); }
        finally { _showFileDialogOpen = false; _importDialog = null; }
    }
}
