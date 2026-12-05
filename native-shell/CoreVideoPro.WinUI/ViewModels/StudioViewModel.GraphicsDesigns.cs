using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Graphics Designer slice 1: the show's designs. One <see cref="GraphicsDesignService"/> and
/// one <see cref="GraphicsDesignWorkflow"/> serve every surface (builder list, start dialog, workspace
/// Save). The decisions live in MediaCore and are unit-tested there; this partial only switches the
/// Graphics tab to the editor when a design opens and wires the core-restart reinstall.</summary>
public sealed partial class StudioViewModel
{
    private GraphicsDesignService? _graphicsDesigns;
    private GraphicsDesignWorkflow? _graphicsDesignWorkflow;
    private GraphicsTileNamesDesigns? _tileNamesDesigns;
    private readonly GraphicsDesignResync _graphicsDesignResync = new();

    public GraphicsDesignService GraphicsDesigns => _graphicsDesigns ??= new(GraphicsLibrary, DesignInvokeAsync, DesignSnapshot);

    /// <summary>Layout probes only: a stand-in core for design installs (the probe host has no media core). Read on every call, so the
    /// probe can set and clear it after the design services exist. Null in the app.</summary>
    internal (Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> Invoke, Func<NativeGraphicsState?> Snapshot)? GraphicsDesignCoreForProbe { get; set; }
    private NativeGraphicsState? DesignSnapshot() => GraphicsDesignCoreForProbe is { } probe ? probe.Snapshot() : _bridge.LastSnapshot?.Graphics;
    private Task<NativeGraphicsOperationResult> DesignInvokeAsync(string action, string request, CancellationToken cancellationToken) =>
        GraphicsDesignCoreForProbe is { } probe ? probe.Invoke(action, request, cancellationToken) : InvokeGraphicsActionAsync(action, request, cancellationToken);

    private GraphicsDesignWorkflow GraphicsDesignWorkflow
    {
        get {
            if (_graphicsDesignWorkflow is not null) return _graphicsDesignWorkflow;
            _graphicsDesignWorkflow = new(GraphicsDesigns, GraphicsWorkspace, GraphicsLibrary, DesignSnapshot);
            _graphicsDesignWorkflow.Opened += (_, _) => OpenCurrentDraftInDesigner();
            return _graphicsDesignWorkflow;
        }
    }

    /// <summary>Raised after a design became the workspace's private draft (Design → the Designer).</summary>
    public event EventHandler? GraphicsDesignOpened;

    internal string? DesignerPlaylistRowId { get; private set; }
    internal string? DesignerPlaylistRowName => GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Id == DesignerPlaylistRowId)?.Name;

    internal void AttachOpenDesignToRow(string rowId)
    {
        if (!GraphicsDesignerOpen) return;
        var row = GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Id == rowId);
        if (row is null || row.TemplateId != GraphicsWorkspace.Draft?.TemplateId)
        {
            GraphicsDesignerOpen = false;
            GraphicsDesignRowId = row?.Id ?? "";
            GraphicsDesignNotice = row is null ? "This row was removed while opening its design." : "The look changed while opening this row. Its current look is open in the builder.";
            return;
        }
        var template = GraphicsWorkspace.State?.Templates.FirstOrDefault(t => t.TemplateId == row.TemplateId && t.TemplateVersion == row.TemplateVersion);
        if (template is null || GraphicsWorkspace.Busy)
        {
            GraphicsDesignerOpen = false;
            RequestedLayerRowId = row.Id;
            GraphicsDesignRowId = row.Id;
            GraphicsDesignNotice = $"Waiting for {row.Name}’s saved look.";
            return;
        }
        DesignerPlaylistRowId = row.Id;
        GraphicsWorkspace.BrowseRow(template, row);
        OnPropertyChanged(nameof(DesignerPlaylistRowId));
    }

    internal void OpenBuilderDraftInDesigner(string rowId)
    {
        DesignerPlaylistRowId = GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Id == rowId && r.Kind != GraphicsPlaylistRow.TileNames)?.Id;
        OpenCurrentDraftInDesigner();
    }

    internal void ReturnFromGraphicsDesigner()
    {
        var rowId = DesignerPlaylistRowId;
        var origin = _rehearsalOrigin;
        GraphicsDesignerOpen = false;
        if (origin is { } returnTo && returnTo.Row == rowId) {
            GraphicsMode = returnTo.Mode;
            ActiveTab = returnTo.Tab;
            return;
        }
        if (rowId is not null) GraphicsDesignRowId = rowId;
    }

    internal void OpenCurrentDraftInDesigner()
    {
        GraphicsMode = GraphicsModeDesign;
        GraphicsDesignerOpen = true;
        GraphicsDesignAdvanced = false;
        GraphicsDesignOpened?.Invoke(this, EventArgs.Empty);
    }

    /// <summary>The design a draft belongs to (by template id), or null for a built-in or package look.</summary>
    public GraphicsDesign? GraphicsDesignFor(NativeGraphicsDraft? draft) => GraphicsDesignWorkflow.DesignFor(draft);

    // A refused library open leaves the previous row draft on screen. Keep its Save destination too.
    private async Task<GraphicsDesignResult> OpenLibraryDraftAsync(Func<Task<GraphicsDesignResult>> open)
    {
        var previous = DesignerPlaylistRowId;
        var previousDraft = GraphicsWorkspace.Draft;
        DesignerPlaylistRowId = null;
        try { return await open(); }
        finally {
            if (previous is not null && GraphicsDesignerOpen && DesignerPlaylistRowId is null &&
                ReferenceEquals(GraphicsWorkspace.Draft, previousDraft) && GraphicsWorkspace.BrowseRowId == previous)
            {
                DesignerPlaylistRowId = previous;
                OnPropertyChanged(nameof(DesignerPlaylistRowId));
            }
        }
    }

    public Task<GraphicsDesignResult> CreateGraphicsDataTableAsync(string name, GraphicsDataSource source, GraphicsDataBinding binding) =>
        OpenLibraryDraftAsync(() => GraphicsDesignWorkflow.CreateDataTableAsync(name, source, binding));

    public Task<GraphicsDesignResult> CreateGraphicsDesignAsync(string? kind, string? lookTemplateId, int lookTemplateVersion, string name, int? durationSeconds = null) =>
        OpenLibraryDraftAsync(() => GraphicsDesignWorkflow.CreateAsync(kind, lookTemplateId, lookTemplateVersion, name, durationSeconds));
    /// <summary>The design a playlist row shows; null for a built-in or imported look.</summary>
    public GraphicsDesign? GraphicsDesignForRow(GraphicsPlaylistRow row) => GraphicsDesignWorkflow.DesignForRow(row);
    /// <summary>"Open in Designer" for a design: show the Designer when the design is already the private draft
    /// (unsaved edits kept), else open it (its Opened event shows the Designer). Program is unchanged.</summary>
    public Task<GraphicsDesignResult> OpenGraphicsDesignInDesignerAsync(GraphicsDesign design) =>
        OpenLibraryDraftAsync(() => GraphicsDesignWorkflow.OpenInDesignerAsync(design));
    /// <summary>A design message raised outside the builder (Operate's "Open in Design" that could not open the
    /// design); the builder shows it in its design status. Session-only.</summary>
    [CommunityToolkit.Mvvm.ComponentModel.ObservableProperty] private string _graphicsDesignNotice = "";
    public Task<GraphicsDesignResult> SaveGraphicsDesignAsync() => DesignerPlaylistRowId is { } rowId
        ? GraphicsDesignWorkflow.SaveToPlaylistAsync(rowId)
        : GraphicsDesignWorkflow.SaveAsync();
    public Task<GraphicsDesignResult> SaveGraphicsDesignToPlaylistAsync() => GraphicsDesignWorkflow.SaveToPlaylistAsync(DesignerPlaylistRowId);
    /// <summary>Save the open design to the first Guest row for the rail, lower-third hotkeys and automation.</summary>
    public Task<GraphicsDesignResult> UseGraphicsDesignForZoomLowerThirdsAsync() => GraphicsDesignWorkflow.UseForZoomLowerThirdsAsync();
    /// <summary>The F-key Save to playlist will use for <paramref name="design"/> ("" when none is free).</summary>
    public string GraphicsDesignPlaylistHotkey(GraphicsDesign design) => GraphicsDesignWorkflow.PlaylistHotkey(design, GraphicsLibrary.Document.Playlist);

    // ---- Tile names plates (W3) ------------------------------------------------------------
    /// <summary>The Tile names plate as a linked full and compact design (W3): Design tile names… opens it, the Designer's Full plate /
    /// Compact plate tabs switch it, and Save to Tile names pins both on the row.</summary>
    public GraphicsTileNamesDesigns TileNamesDesigns => _tileNamesDesigns ??= new(GraphicsDesigns, GraphicsDesignWorkflow, GraphicsWorkspace, GraphicsLibrary, DesignSnapshot);

    /// <summary>"full" or "compact" while the Designer's draft is a linked Tile names plate; null otherwise (the tab strip hides).</summary>
    public string? TileNamesDesignVariant => TileNamesDesigns.CurrentVariant;

    public const string NoTileNamesRow = "There is no Tile names row yet. Add one in Graphics → Manage (＋ Tile names), then Design tile names….";

    /// <summary>Design tile names… (row menu, Manage, the look editor, <c>ui.graphics.tileNames.design</c>): the Tile names row's
    /// <paramref name="variant"/> plate in the Designer, creating the linked pair from the row's current look the first time. The row and
    /// Program are unchanged; the Designer opens through the workflow's Opened event.</summary>
    public async Task<GraphicsDesignResult> OpenTileNamesDesignAsync(string variant = GraphicsTileNamesDesigns.FullVariant)
    {
        await GraphicsLibrary.LoadAsync();
        if (GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames) is not { } row) return new(false, NoTileNamesRow, null, null);
        try { return await OpenLibraryDraftAsync(() => TileNamesDesigns.OpenAsync(row.Id, variant)); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return new(false, "The Tile names plate did not open: " + ex.Message, null, null); }
    }

    /// <summary>The Designer's Full plate / Compact plate tabs: the partner design; the plate left keeps its unsaved edits.</summary>
    public async Task<GraphicsDesignResult> SwitchTileNamesDesignAsync(string variant)
    {
        try { return await TileNamesDesigns.SwitchAsync(variant); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return new(false, "The other plate did not open: " + ex.Message, null, null); }
    }

    /// <summary>The Designer's Save to Tile names: the open plate, checked against the contract and the budget, then both plates pinned on
    /// the Tile names row. The result is the final one only (the Designer shows nothing in between).</summary>
    public async Task<GraphicsDesignResult> SaveTileNamesDesignAsync()
    {
        await GraphicsLibrary.LoadAsync();
        if (GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames) is not { } row) return new(false, NoTileNamesRow, null, null);
        return await TileNamesDesigns.SaveToRowAsync(row.Id);
    }

    public Task<GraphicsDesignResult> DuplicateGraphicsDesignAsync(GraphicsDesign design)
    {
        var name = design.Name + " copy";
        return GraphicsDesigns.DuplicateAsync(design.DesignId, name.Length > GraphicsDesignIds.MaxNameLength ? name[..GraphicsDesignIds.MaxNameLength].TrimEnd() : name);
    }

    public Task<GraphicsDesignResult> DeleteGraphicsDesignAsync(string designId) => GraphicsDesignWorkflow.DeleteAsync(designId);

    // ---- core restart -----------------------------------------------------------------------
    /// <summary>Called from the core-generation hook (OnBridgeProfileChanged, which also fires on the
    /// first handshake): the native registry is in memory, so design versions the playlist or saved
    /// cues pin are installed again once the new core's graphics state arrives.</summary>
    private void ArmGraphicsDesignResync()
    {
        if (_graphicsDesignResync.Arm(_bridge.LastSnapshot?.Graphics)) _ = EnsureGraphicsDesignsInstalledAsync();
    }

    private void ResyncGraphicsDesigns(NativeGraphicsState? state)
    {
        if (_graphicsDesignResync.Observe(state)) _ = EnsureGraphicsDesignsInstalledAsync();
    }

    private async Task EnsureGraphicsDesignsInstalledAsync()
    {
        try {
            var result = await GraphicsDesigns.EnsureInstalledForPlaylistAsync();
            if (!result.Ok) CommandStatus = "Graphics designs: " + result.Message;
        } catch (Exception ex) when (ex is not OutOfMemoryException) { CommandStatus = "Graphics designs could not be reinstalled: " + ex.Message; }
    }
}
