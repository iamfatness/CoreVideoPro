using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Graphics tab mode and the Studio-side graphics chrome (issue #1076, Stage E).
/// <see cref="GraphicsMode"/> is a UI preference persisted with the other operator UI
/// preferences (production output preferences); it never changes Program or Preview.</summary>
public sealed partial class StudioViewModel
{
    public const string GraphicsModeManage = "manage", GraphicsModeDesign = "design";
    private string _graphicsMode = GraphicsModeManage;
    private bool _graphicsFooterBound;

    /// <summary>"manage" (default) or "design". Any other value normalises to manage, including the retired
    /// "playout" an older profile saved. Running the show (Show / Hide / Cue) lives in the Studio rail, not here.</summary>
    public string GraphicsMode
    {
        get => _graphicsMode;
        set { if (ApplyGraphicsMode(value)) SaveProductionOutputPreferences(); }
    }
    public bool IsGraphicsManageMode => _graphicsMode == GraphicsModeManage;
    public bool IsGraphicsDesignMode => _graphicsMode == GraphicsModeDesign;

    /// <summary>Restore from saved preferences without writing them back.</summary>
    internal void RestoreGraphicsMode(string? mode) => ApplyGraphicsMode(mode);

    private bool ApplyGraphicsMode(string? value)
    {
        var next = value == GraphicsModeDesign ? GraphicsModeDesign : GraphicsModeManage;
        if (!SetProperty(ref _graphicsMode, next, nameof(GraphicsMode))) return false;
        OnPropertyChanged(nameof(IsGraphicsManageMode)); OnPropertyChanged(nameof(IsGraphicsDesignMode));
        NotifyGraphicsDesignSurface();
        return true;
    }

    private bool _showGraphicsPanel = true;
    private double _graphicsRailWidth = GraphicsRailLayout.DefaultWidth;

    /// <summary>The Studio graphics rail (the compact playlist column). Expanded by default; the open state is
    /// an operator UI preference persisted with the other production preferences.</summary>
    public bool ShowGraphicsPanel
    {
        get => _showGraphicsPanel;
        set { if (SetProperty(ref _showGraphicsPanel, value)) SaveProductionOutputPreferences(); }
    }

    /// <summary>Width of the Studio graphics rail in device-independent pixels, always within 300..560.
    /// Persisted with the production preferences.</summary>
    public double GraphicsRailWidth
    {
        get => _graphicsRailWidth;
        set { if (SetProperty(ref _graphicsRailWidth, GraphicsRailLayout.ClampWidth(value))) SaveProductionOutputPreferences(); }
    }

    private bool _graphicsRailStepKeyEnabled;

    /// <summary>W4 step key: Ctrl+Space steps through the rail's SHOW tiles (<c>graphics.show.next</c>). Off by default; the rail title menu turns
    /// it on. An operator UI preference persisted with the production preferences. The control action works whether or not the key is on.</summary>
    public bool GraphicsRailStepKeyEnabled
    {
        get => _graphicsRailStepKeyEnabled;
        set { if (SetProperty(ref _graphicsRailStepKeyEnabled, value)) SaveProductionOutputPreferences(); }
    }

    /// <summary>The one step state for the hotkey, the rail and the control API (the next press continues where the last one stopped).</summary>
    internal GraphicsShowStepper GraphicsShowStepper { get; } = new();

    /// <summary>One step through the Show list (<c>graphics.show.next</c>). <paramref name="invoke"/> runs each row toggle on the caller's path.
    /// Refused while the core reconnects; the result line goes to the rail footer.</summary>
    internal Task<ControlInvokeResult> StepGraphicsShowAsync(Func<string, object?[], Task<ControlInvokeResult>> invoke) =>
        GraphicsShowStepper.StepAsync(new GraphicsShowStepContext(GraphicsPlayout.Playlist, rowId => GraphicsPlayout.ToggleUp(rowId).Count > 0,
            GraphicsRailBlockedReason, invoke, GraphicsPlayout.ReportStatus, rowId => GraphicsPlayout.ShowsPending(rowId).Count > 0));

    private string _graphicsRailBlockedReason = "";

    /// <summary>Why every Studio graphics rail control is disabled ("" when the core is healthy). Spec 6.1:
    /// while the core is reconnecting the rail greys out with the reason and nothing is clickable.</summary>
    public string GraphicsRailBlockedReason => _graphicsRailBlockedReason;

    /// <summary>Fed from the bridge health (UI thread) and by the layout probe.</summary>
    internal void ObserveGraphicsRailHealth(MediaCoreHealth health) =>
        SetProperty(ref _graphicsRailBlockedReason, GraphicsRailText.BlockedReason(health.Recovering, health.Stopped, health.RestartCount), nameof(GraphicsRailBlockedReason));

    /// <summary>A core handshake completed (fresh profile): nothing blocks the rail any more.</summary>
    internal void ObserveGraphicsRailCoreReady() => SetProperty(ref _graphicsRailBlockedReason, "", nameof(GraphicsRailBlockedReason));

    /// <summary>Restore the rail from saved preferences without writing them back.</summary>
    internal void RestoreGraphicsRail(bool? show, double? width, bool stepKey = false)
    {
        SetProperty(ref _graphicsRailStepKeyEnabled, stepKey, nameof(GraphicsRailStepKeyEnabled));
        SetProperty(ref _showGraphicsPanel, show ?? true, nameof(ShowGraphicsPanel));
        SetProperty(ref _graphicsRailWidth, GraphicsRailLayout.ClampWidth(width), nameof(GraphicsRailWidth));
    }

    /// <summary>Design mode shows the template-first builder by default; the old workspace
    /// (show templates, saved cues and styles, packages, automation) sits behind "Cues &amp; automation".
    /// Session-only: a new launch always opens on the builder.</summary>
    [ObservableProperty] private bool _graphicsDesignAdvanced;
    /// <summary>Playlist row the builder opens for editing ("" = start a new graphic). Set by
    /// Operate's "Open in Design"; the builder clears it after loading the row.</summary>
    [ObservableProperty] private string _graphicsDesignRowId = "";
    /// <summary>Graphics Designer slice 2: a design is open in the Designer (layers, canvas, inspector). It wins over
    /// the builder and the advanced workspace while Design mode is showing. Session-only.</summary>
    [ObservableProperty] private bool _graphicsDesignerOpen;
    public GraphicsDesignSurface GraphicsDesignSurface => GraphicsDesignSurfaces.For(_graphicsMode, GraphicsDesignerOpen, GraphicsDesignAdvanced);
    public bool IsGraphicsBuilderVisible => GraphicsDesignSurface == GraphicsDesignSurface.Builder;
    public bool IsGraphicsAdvancedVisible => GraphicsDesignSurface == GraphicsDesignSurface.Workspace;
    public bool IsGraphicsDesignerVisible => GraphicsDesignSurface == GraphicsDesignSurface.Designer;
    partial void OnGraphicsDesignAdvancedChanged(bool value) => NotifyGraphicsDesignSurface();
    partial void OnGraphicsDesignerOpenChanged(bool value) => NotifyGraphicsDesignSurface();
    private void NotifyGraphicsDesignSurface()
    {
        OnPropertyChanged(nameof(GraphicsDesignSurface)); OnPropertyChanged(nameof(IsGraphicsBuilderVisible));
        OnPropertyChanged(nameof(IsGraphicsAdvancedVisible)); OnPropertyChanged(nameof(IsGraphicsDesignerVisible));
    }

    /// <summary>Operate → Design for one row. A design's row opens the design in the Designer; any other row
    /// opens in the builder with its look and fields (also the fallback when the design cannot be opened).
    /// Program and Preview are unchanged.</summary>
    public void OpenGraphicInDesign(string rowId)
    {
        GraphicsDesignAdvanced = false; GraphicsMode = GraphicsModeDesign; ActiveTab = StudioTab.Overlays;
        // The Tile names row opens its look editor even with designed plates (W3): Design tile names… is the way into the Designer.
        if (GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Id == rowId) is { } row && row.Kind != GraphicsPlaylistRow.TileNames && GraphicsDesignForRow(row) is not null) {
            _ = OpenRowDesignAsync(row);
            return;
        }
        GraphicsDesignerOpen = false; GraphicsDesignRowId = rowId;
    }

    /// <summary>A design's row: the Designer; when the design cannot be opened the builder opens the row and its
    /// design status says why.</summary>
    private async Task OpenRowDesignAsync(GraphicsPlaylistRow row)
    {
        GraphicsDesignResult? result;
        try { result = await GraphicsDesignWorkflow.OpenForRowAsync(row); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { result = new(false, ex.Message, null, null); }
        if (result is { Ok: true }) return;
        GraphicsDesignerOpen = false; GraphicsDesignRowId = row.Id;
        GraphicsDesignNotice = $"Could not open \"{row.Name}\" in the Designer: {result?.Message} It is open here in the builder instead.";
    }

    /// <summary>Canonical source id of the source currently occupying Program (the Guest-row
    /// subject a bare hotkey or "LT in" plays), or null when Program shows no eligible source.</summary>
    public string? GraphicsProgramSubjectSourceId => ResolveProgramLowerThirdSource(ProgramSceneRoutes)?.SourceId;

    /// <summary>True when a playlist Guest-row instance is on Program per native strip truth.</summary>
    public bool GraphicsStripLowerThirdOnAir =>
        _graphicsPlayout is { } playout && playout.Strip.OnProgram.Any(i => i.RowId.Length > 0 && playout.Row(i.RowId)?.Kind == GraphicsPlaylistRow.Guest);

    /// <summary>Footer / header LT button text, from the Guest row's strip truth only (P1 Task 10: the legacy key is gone).
    /// It says what a press does: a held lower third (P2) reads "LT out", because the toggle hides it.</summary>
    public string GraphicsFooterLowerThirdLabel { get { EnsureGraphicsFooterBound(); return FooterLowerThirdLabelFor(GraphicsPlayout.Strip, GraphicsPlayout.Playlist); } }
    public string GraphicsFooterLowerThirdStatus { get { EnsureGraphicsFooterBound(); return FooterLowerThirdStatusFor(GraphicsPlayout.Strip, GraphicsPlayout.Playlist, HasPlaylistGuestRow, StudioLowerThirdCompactStatus); } }
    /// <summary>The footer LT label: the same rule as the toggle (<see cref="LowerThirdIntentVisible"/>).</summary>
    public static string FooterLowerThirdLabelFor(GraphicsStripState strip, IReadOnlyList<GraphicsPlaylistRow> rows) =>
        FormatStudioLowerThirdActionLabel(GraphicsPlayoutService.GuestLowerThirdUp(strip, rows));
    public static string FooterLowerThirdStatusFor(GraphicsStripState strip, IReadOnlyList<GraphicsPlaylistRow> rows, bool hasGuestRow, string idle) =>
        GraphicsPlayoutService.GuestLowerThirdHeldOnly(strip, rows) ? "Held"
        : GraphicsPlayoutService.GuestLowerThirdUp(strip, rows) ? "On air" : !hasGuestRow ? "No Guest row" : idle;

    private void EnsureGraphicsFooterBound()
    {
        if (_graphicsFooterBound) return;
        _graphicsFooterBound = true;
        _ = GraphicsPlayout; // strip truth needs the service observing native state
        PropertyChanged += OnGraphicsFooterSourceChanged;
    }

    private void OnGraphicsFooterSourceChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(GraphicsStrip) or nameof(GraphicsPlayoutStatus) or nameof(StudioLowerThirdCompactLabel) or nameof(StudioLowerThirdCompactStatus)) {
            OnPropertyChanged(nameof(GraphicsStripLowerThirdOnAir));
            OnPropertyChanged(nameof(GraphicsFooterLowerThirdLabel));
            OnPropertyChanged(nameof(GraphicsFooterLowerThirdStatus));
        }
    }
}
