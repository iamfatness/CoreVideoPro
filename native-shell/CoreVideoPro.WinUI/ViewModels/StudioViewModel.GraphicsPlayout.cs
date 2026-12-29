using System.Collections.Specialized;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Graphics playout (issue #1076), strangler style: the ViewModel only wires the
/// real session/observe hooks into <see cref="GraphicsPlayoutService"/> and projects the
/// roster into guest entries. All playout logic lives in the service.</summary>
public sealed partial class StudioViewModel
{
    private GraphicsPlayoutService? _graphicsPlayout;
    private MukanaQuestionSource? _mukanaQuestions;
    internal MukanaQuestionSource MukanaQuestions => _mukanaQuestions ??= new(question =>
        GraphicsPlayout.OfferQuestion(question?.Fields() ?? GraphicsPlayoutService.FeedFields("", "")),
        () => { OnPropertyChanged(nameof(GraphicsPlayoutStatus)); RunOnUiThread(() => { ObserveMukanaHands(); OnMukanaHandsChanged(); DeferMukanaNamesChanged(); }); });
    /// <summary>True only while a Mukana question source is connected (#1424; never the retired OHG show engine). The Q&amp;A row then keeps its
    /// approval queue; otherwise it runs from its local question queue.</summary>
    internal bool UsesQuestionFeed => ProbeUsesQuestionFeed ?? _mukanaQuestions?.Endpoint is not null;

    private bool? _probeUsesQuestionFeed;
    /// <summary>Layout-probe seam (spec §5.7): when set, <see cref="UsesQuestionFeed"/> returns it, so the approval-queue checks run without a
    /// network source. Null in the product. The rail and the Designer refresh on <see cref="GraphicsPlayoutStatus"/>.</summary>
    internal bool? ProbeUsesQuestionFeed
    {
        get => _probeUsesQuestionFeed;
        set { _probeUsesQuestionFeed = value; OnPropertyChanged(nameof(GraphicsPlayoutStatus)); }
    }

    private string _guestEntriesSignature = "";

    /// <summary>The bridge's last typed core snapshot, for refusal detail only (never for decisions).</summary>
    public CoreVideoPro.MediaCore.Models.NativeMediaCoreStateSnapshot? LastCoreSnapshotForDiagnostics => _bridge.LastSnapshot;

    /// <summary>Live scene id to name for the scenes of this show (internal solo scenes excluded): what a tie may name, and the names it stores.</summary>
    internal IReadOnlyDictionary<string, string> GraphicsTieSceneNames => CaptureSceneNames();
    /// <summary>The scenes a tie can name, in rail order (the picker and the Tie to scene menu).</summary>
    internal IReadOnlyList<(string SceneId, string Name)> GraphicsTieScenes => [.. VisibleScenes.Select(scene => (scene.Id, scene.Name))];

    public GraphicsPlayoutService GraphicsPlayout => _graphicsPlayout ??= CreateGraphicsPlayout();
    public GraphicsStripState GraphicsStrip => GraphicsPlayout.Strip;
    public string GraphicsPlayoutStatus => GraphicsPlayout.Status;
    public bool GraphicsLayoutTakePending => _transportCoordinator?.GuardedTakePending == true;
    public bool GraphicsPlayoutBusy => GraphicsPlayout.Busy || GraphicsLibrary.Busy;
    /// <summary>One entry per bound roster slot of every guest row, with the Sources-page text resolved.</summary>
    public IReadOnlyList<GraphicsPlaylistEntry> GuestEntries { get; private set; } = [];
    public GraphicsPlaylistEntry? GuestEntryFor(string? sourceId) => sourceId is null ? null : GuestEntries.FirstOrDefault(e => e.SourceId == sourceId);

    private GraphicsPlayoutService CreateGraphicsPlayout()
    {
        // Guest plates are dirty against the Sources text projected here (Task 6: name changes wait for Update).
        var service = new GraphicsPlayoutService(GraphicsLibrary, InvokeGraphicsActionAsync, () => _bridge.LastSnapshot?.Graphics, slotsEnabled: true) {
            AirEntries = () => GuestEntries,
            // #1716: a Show or Cue waiting on its cue's preparation reads the core's state now, not at the next 250 ms poll.
            RefreshState = cancellation => _bridge.PollSnapshotAsync(cancellation),
            // P4: a Tile names row tied to the Program or Preview scene is in use (armed); any other idle row releases its hidden plates.
            CurrentSceneIds = () => new[] { ActiveSceneId, PreviewSceneId }.Where(id => !string.IsNullOrEmpty(id)).Select(id => id!).ToArray(),
            // P1 Task 11: Web page and Caption rows reach Program through the existing DSK key set and caption cue path.
            BrowserAir = new BrowserOverlayAirAdapter(this), CaptionAir = new CaptionAirAdapter(this),
            // Task 8.3: without a Mukana source the Q&A row runs from its local question queue (every Show and Cue funnels through it).
            LocalQuestions = () => !UsesQuestionFeed
        };
        service.ProgramShowsZoomWindow = ProgramRoutesAZoomWindow;
        service.RetireLegacyNameLine = RetireLegacyNameLineAsync;
        service.CapacityLog = LaunchLog.Write; // programme final review I3: each idle graphic released to make room is logged
        service.Changed += (_, _) => {
            OnPropertyChanged(nameof(GraphicsPlayoutStatus)); OnPropertyChanged(nameof(GraphicsPlayoutBusy));
            RefreshGuestEntries(service);
            OnPropertyChanged(nameof(CanTake));
            TakeCommand.NotifyCanExecuteChanged();
        };
        PropertyChanged += (_, change) => { if (change.PropertyName == nameof(ActiveSceneId)) RefreshPeopleOnProgram(); }; // a cut changes who is on Program
        service.StripChanged += (_, _) => { OnPropertyChanged(nameof(GraphicsStrip)); ArmTiedRows(service); RefreshTileNames(service); }; // the strip signature carries the core epoch: a respawned core re-arms
        GraphicsLibrary.Changed += (_, _) => { ArmTiedRows(service); RefreshTileNames(service); }; // a save or a reload: ArmTiedRowsAsync is a no-op until the ties or the epoch changed
        // Thumbnails ask again whenever a row, its template, its Sources text or the show palette can have changed.
        GraphicsLibrary.Changed += (_, _) => RequestRowThumbnails();
        _ = GraphicsThumbnails;
        ShowInputEditors.CollectionChanged += OnShowInputEditorsChangedForPlayout;
        _ = GraphicsLibrary.LoadAsync().ContinueWith(_ => ArmTiedRows(service), TaskScheduler.Default); // after the library loads
        service.Observe(_bridge.LastSnapshot?.Graphics);
        RefreshGuestEntries(service);
        return service;
    }

    /// <summary>P3: make the core carry the show's scene ties (hidden instances for "only in" rows, tie metadata for the rest). Quiet and
    /// idempotent per (core epoch, ties); never cues, shows or hides.</summary>
    private static void ArmTiedRows(GraphicsPlayoutService service) =>
        _ = service.ArmTiedRowsAsync().ContinueWith(task => { if (task.IsFaulted) LaunchLog.Write("graphics: arming tied rows failed: " + task.Exception?.GetBaseException().Message); }, TaskScheduler.Default);

    // ---- P2 Task 10: rail and Manage row thumbnails ----------------------------------------------
    private GraphicsRowThumbnails? _graphicsThumbnails;
    /// <summary>The row thumbnails the core rendered for the playlist (one request per content; see <see cref="GraphicsRowThumbnails"/>).</summary>
    public GraphicsRowThumbnails GraphicsThumbnails => _graphicsThumbnails ??= WireThumbnails(new GraphicsRowThumbnails(GraphicsLibrary, InvokeGraphicsActionAsync,
        () => _bridge.LastSnapshot?.Graphics, fetch: FetchGraphicsThumbnailsAsync) { GuestEntries = () => GuestEntries, ProgramSubject = () => ProgramSubjectGuestEntry,
        // A Tile names row thumbnails its full template with its first plate's name (one representative plate, P4 Task 9).
        FirstTilePlate = rowId => GraphicsPlayout.PlatesOf(rowId).FirstOrDefault() });
    /// <summary>The row id whose thumbnail changed; always raised on the UI thread. The rail and Manage write only that row's Image.</summary>
    public event Action<string>? GraphicsThumbnailChanged;
    /// <summary>A person's picture on Program changed (row id, source id); always raised on the UI thread.</summary>
    public event Action<string, string>? GraphicsPersonThumbnailChanged;

    /// <summary>The Guest entries routed in the Program scene, then the Tile names plates the core reports shown; at most 16.</summary>
    public IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)> GraphicsPeopleOnProgram => PeopleFeed.Current;
    private GraphicsPeopleFeed? _peopleFeed;
    private GraphicsPeopleFeed PeopleFeed => _peopleFeed ??= new(people => _graphicsThumbnails?.RequestPeople(people));

    /// <summary>Recomputes who is on Program and asks the thumbnail service only when that changed. Reads Program, never Preview.</summary>
    private void RefreshPeopleOnProgram()
    {
        if (_graphicsPlayout is not { } service) return;
        PeopleFeed.Update(GraphicsProgramPeople.Compute(GuestEntriesRoutedIn(ActiveSceneId ?? ""), GraphicsLibrary.Document.Playlist, service.PlatesOf, _bridge.LastSnapshot?.Graphics));
    }

    private GraphicsRowThumbnails WireThumbnails(GraphicsRowThumbnails thumbnails)
    {
        thumbnails.ThumbnailChanged += rowId => RunOnUiThread(() => GraphicsThumbnailChanged?.Invoke(rowId));
        thumbnails.PersonThumbnailChanged += GraphicsPeopleFeed.OnUiThread(RunOnUiThread, (rowId, sourceId) => GraphicsPersonThumbnailChanged?.Invoke(rowId, sourceId));
        PeopleFeed.Forget(); // a new service has been told nothing yet
        // Loud, once per refused body: the row keeps its placeholder, and this is why.
        thumbnails.Refused += (rowId, reason) => LaunchLog.Write($"graphics: no thumbnail for row '{rowId}': {reason}");
        return thumbnails;
    }

    /// <summary>Probe seam: a thumbnail service that talks to a fake core, so the compiled rail can be judged without one.</summary>
    internal void UseGraphicsThumbnailsForProbe(GraphicsRowThumbnails thumbnails)
    {
        _graphicsThumbnails?.Dispose();
        _graphicsThumbnails = WireThumbnails(thumbnails);
    }

    private void RequestRowThumbnails() => _graphicsThumbnails?.Request(GraphicsLibrary.Document.Playlist);

    private void OnShowInputEditorsChangedForPlayout(object? sender, NotifyCollectionChangedEventArgs e) { RefreshGuestEntries(_graphicsPlayout); RefreshTileNames(_graphicsPlayout); }

    // ---- shot layouts (#1076 slice 2) -----------------------------------------------------
    /// <summary>The scene cue path a shot layout uses: the same SelectScene the Scenes page and
    /// scene.select / scene.cueWithRoutes go through. False when the scene is not in this show
    /// or did not land on Preview, so the layout is refused with a reason instead of skipping it.</summary>
    internal Task<bool> SelectSceneForLayoutAsync(string sceneId, CancellationToken cancellation)
    {
        if (Scenes.All(scene => !string.Equals(scene.Id, sceneId, StringComparison.Ordinal))) return Task.FromResult(false);
        SelectSceneCommand.Execute(sceneId);
        return Task.FromResult(string.Equals(PreviewSceneId, sceneId, StringComparison.Ordinal));
    }

    /// <summary>Guest entries bound to the slots a scene routes (Show Input slot routes and fixed
    /// Zoom participant routes), in route order. Empty when the scene routes nothing the roster
    /// knows; the layout then falls back to the Program subject.</summary>
    internal IReadOnlyList<GraphicsPlaylistEntry> GuestEntriesRoutedIn(string sceneId)
    {
        if (sceneId.Length == 0) return [];
        var result = new List<GraphicsPlaylistEntry>(); var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var route in GetMutableRoutes(sceneId)) {
            if (route.Mode == SourceRouteMode.None || !route.Visible) continue;
            var sourceId = route.ShowInputSlotNumber is { } slot ? ShowInputEditors.FirstOrDefault(e => e.SlotNumber == slot)?.SourceId
                : route.Mode == SourceRouteMode.Fixed && route.ParticipantId is { Length: > 0 } pid ? "zoom:" + pid : null;
            if (sourceId is not { Length: > 0 } || !seen.Add(sourceId)) continue;
            result.AddRange(GuestEntries.Where(e => e.SourceId == sourceId));
        }
        return result;
    }

    /// <summary>graphics.layout.cue: scene to Preview, then the layout's rows to Preview; one Take carries both.</summary>
    public Task<NativeGraphicsOperationResult> CueLayoutAsync(string layoutId, CancellationToken cancellation = default) =>
        GraphicsPlayout.CueLayoutAsync(layoutId, SelectSceneForLayoutAsync, ProgramSubjectGuestEntry, GuestEntriesRoutedIn(GraphicsPlayout.Layout(layoutId)?.SceneId ?? ""), cancellation, CaptureLayoutPreviewStamp);

    /// <summary>graphics.layout.take: CueLayoutAsync then the ordinary Take (TransportCoordinator.TakeAsync).</summary>
    public Task<NativeGraphicsOperationResult> CueAndTakeLayoutAsync(string layoutId, CancellationToken cancellation = default) =>
        GraphicsPlayout.CueAndTakeLayoutAsync(layoutId, SelectSceneForLayoutAsync, ProgramSubjectGuestEntry, GuestEntriesRoutedIn(GraphicsPlayout.Layout(layoutId)?.SceneId ?? ""), async _ => {
            if (!TakeCommand.CanExecute(null)) return "Take is unavailable. Queue a valid Preview scene or a changed draft and wait for any current Take to finish.";
            try { var taken = await TakeForControlAsync(); return taken.Succeeded ? null : taken.Error ?? "Take was not confirmed by the media core."; }
            catch (Exception ex) when (ex is not OutOfMemoryException) { return $"Take failed: {ex.Message}"; }
        }, cancellation, CaptureLayoutPreviewStamp);

    private string CaptureLayoutPreviewStamp() =>
        JsonSerializer.Serialize(new { ActiveSceneId, PreviewSceneId, PreviewScene, Routes = GetPreviewRoutesForSync() });

    /// <summary>Called from ObserveGraphicsState for every native snapshot; cheap when nothing changed.</summary>
    private void ObserveGraphicsPlayout(NativeGraphicsState? state)
    {
        if (_graphicsPlayout is null) return;
        _graphicsPlayout.Observe(state);
        _graphicsThumbnails?.Observe(state);
        RefreshGuestEntries(_graphicsPlayout);
        RefreshTileNames(_graphicsPlayout);
        MaybeMigrateTileNames();
        MaybeMigrateNameEachTile();
        MaybeRepairTileNames();
        MaybeMigrateSoloNames();
        MaybeRepairSoloNames();
        MaybeMigratePackMotion();
        ReconcileLegacyNameLines();
        var tied = GalleryNameEachTile;
        if (tied != _galleryNameTied) { _galleryNameTied = tied; OnPropertyChanged(nameof(GalleryNameEachTile)); }
    }
    private bool _galleryNameTied;

    // ---- P2 Task 8: multi-guest shot layouts move to Tile names, once ----------------------------
    private bool _tileNamesMigrationAttempted;
    private string _tileNamesMigrationNotice = "";
    /// <summary>Manage's dismissible "Tile names: changed layouts ..." notice. Session only: the dismissal is not saved, and the
    /// permanent record is the launch.log lines written when the layouts changed.</summary>
    public string TileNamesMigrationNotice
    {
        get => _tileNamesMigrationNotice;
        set { if (_tileNamesMigrationNotice == value) return; _tileNamesMigrationNotice = value; OnPropertyChanged(); }
    }

    /// <summary>People a scene routes: Show Input slot routes and Fixed participant routes that are visible, without requiring a
    /// current assignment (the filter of <see cref="GuestEntriesRoutedIn"/>). 0 for a scene this show does not have.</summary>
    internal int PersonRoutesInScene(string sceneId)
    {
        if (sceneId.Length == 0 || Scenes.All(scene => !string.Equals(scene.Id, sceneId, StringComparison.Ordinal))) return 0;
        return GetMutableRoutes(sceneId).Count(route => route.Mode != SourceRouteMode.None && route.Visible &&
            (route.ShowInputSlotNumber is not null || route.Mode == SourceRouteMode.Fixed && route.ParticipantId is { Length: > 0 }));
    }

    /// <summary>Runs the migration once per show: after the library has loaded a writable document with a playlist and layouts, and the
    /// scenes are known. One <c>SavePlaylistAsync</c> writes rows, layouts and the flag together; every change is logged and shown in
    /// Manage. A show with no playlist or layouts yet waits (nothing to judge); a failed save is logged and not retried this session.</summary>
    internal void MaybeMigrateTileNames()
    {
        if (_tileNamesMigrationAttempted || _graphicsPlayout is null || !GraphicsLibrary.Loaded || GraphicsLibrary.ReadOnly || GraphicsLibrary.Busy || Scenes.Count == 0) return;
        var document = GraphicsLibrary.Document;
        if (document.TileNamesMigrated || document.Playlist.Count == 0 || document.ShotLayouts.Count == 0) return;
        if (!PreUpgradeBackupReady("graphics: Tile names migration")) { _tileNamesMigrationAttempted = true; return; }
        _tileNamesMigrationAttempted = true;
        _ = MigrateTileNamesAsync(document);
    }

    private async Task MigrateTileNamesAsync(GraphicsShowDocument document)
    {
        _tileNamesMigrationRunning = true;
        try
        {
            // Backs the document up once before it writes a tileNames row (an older build cannot read one), then saves rows, layouts
            // and the flag together; every line, including the backup path, goes to launch.log.
            var notice = await GraphicsTileNamesMigration.ApplyAsync(GraphicsLibrary, PersonRoutesInScene,
                line => LaunchLog.Write("graphics: Tile names migration: " + line), DateTime.Now);
            if (notice.Length > 0) TileNamesMigrationNotice = WithPreUpgradeBackupNote(notice);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            LaunchLog.Write($"graphics: Tile names migration failed: {ex.Message}");
        }
        finally { _tileNamesMigrationRunning = false; }
    }
    private bool _tileNamesMigrationRunning;

    // ---- Tile names repair (owner bug 2026-11-30), once per show ---------------------------------
    private bool _tileNamesRepairAttempted;
    /// <summary>The running (or finished) repair; the solo names step starts only after it completes (never two playlist saves at once).</summary>
    private Task? _tileNamesRepairTask;

    /// <summary>Runs <see cref="GraphicsTileNamesRepair"/> once per show, after the P2 and P4 migrations have finished (all three save the
    /// playlist) and once the template catalog is known (it decides what a tile name style is). Backed up first, logged line by line, never
    /// touching Program (a row on air or cued waits for the next launch). A hosted, read-only console does not run it.</summary>
    internal void MaybeRepairTileNames()
    {
        if (_tileNamesRepairAttempted || _graphicsPlayout is null || !GraphicsLibrary.Loaded || GraphicsLibrary.ReadOnly || GraphicsLibrary.Busy || Scenes.Count == 0) return;
        var document = GraphicsLibrary.Document;
        if (document.TileNamesRepaired && document.TileNamesPlacementNormalized) return;
        var catalog = _bridge.LastSnapshot?.Graphics?.TemplateSummary ?? [];
        // Strictly after P2 and P4 have finished (review I1): never two playlist saves at once.
        if (GraphicsTileNamesRepair.Waits(_tileNamesMigrationRunning, _tileNamesMigrationAttempted, document.TileNamesMigrated, document.NameEachTileMigrated,
                _nameEachTileMigrationTask is { IsCompleted: true }, document.Playlist.Count, document.ShotLayouts.Count, catalog.Count > 0, GraphicsLibrary.Busy)) return;
        if (_bridge.Supervisor.HostedReadOnly)
        {
            _tileNamesRepairAttempted = true;
            LaunchLog.Write("graphics: Tile names repair: not run: this console is a read-only host of a running show. It runs from the first writable console.");
            return;
        }
        _tileNamesRepairAttempted = true;
        if (!PreUpgradeBackupReady("graphics: Tile names repair")) return;
        _tileNamesRepairTask = RepairTileNamesAsync(catalog);
    }

    private async Task RepairTileNamesAsync(IReadOnlyList<NativeGraphicsTemplate> catalog)
    {
        try
        {
            var strip = GraphicsPlayout.Strip;
            bool OnAir(string rowId) => strip.OnProgram.Any(i => i.RowId == rowId) || strip.OnPreview.Any(i => i.RowId == rowId) ||
                strip.Armed.Any(i => i.RowId == rowId) || strip.Held.Any(i => i.RowId == rowId);
            (string, int) Default()
            {
                var id = GraphicsDefaultTileNameTemplate();
                return (id, id.Length == 0 ? 0 : catalog.Where(t => t.TemplateId == id).Select(t => t.TemplateVersion).DefaultIfEmpty(1).Max());
            }
            if (!GraphicsLibrary.Document.TileNamesRepaired) {
                var notice = await GraphicsTileNamesRepair.ApplyAsync(GraphicsLibrary, catalog, Default, OnAir,
                    line => LaunchLog.Write("graphics: Tile names repair: " + line), DateTime.Now);
                if (notice.Length > 0) TileNamesMigrationNotice = TileNamesMigrationNotice.Length == 0 ? WithPreUpgradeBackupNote(notice) : TileNamesMigrationNotice + " " + notice;
            }
            // Then, in the same task (never two playlist saves at once): a legacy frame placement on the Tile names row becomes the plate
            // placement the editor shows (review fix round 1). The core already receives the normalized placement either way.
            await GraphicsTileNamesRepair.ApplyPlacementAsync(GraphicsLibrary, catalog, OnAir,
                line => LaunchLog.Write("graphics: Tile names placement: " + line), DateTime.Now);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            LaunchLog.Write($"graphics: Tile names repair failed: {ex.Message}");
        }
    }

    // ---- P4 Task 10 (ruling 10): "Name each tile" becomes a Tile names scene tie, once ------------
    private bool _nameEachTileMigrationAttempted;
    /// <summary>The running (or finished) Name each tile migration; the Tile names repair starts only after it completes (review I1).</summary>
    private Task? _nameEachTileMigrationTask;

    /// <summary>The template a new Tile names row gets: none, so it follows the show's look (Task 8.1 fix round 1, M5).</summary>
    internal string GraphicsDefaultTileNameTemplate() => TileNamesSceneMigration.NewRowTemplate;

    /// <summary>The Sources "Name each tile" switch: the same tie change as <c>scene.tiles.names.set</c>; a refusal lands in the status line.</summary>
    private async Task SetTilesNamesFromUiAsync(bool enabled)
    {
        try { await SetTilesNames(enabled); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { CommandStatus = ex.Message; OnPropertyChanged(nameof(GalleryNameEachTile)); }
    }

    /// <summary>Runs once per show after the P2 Tile names migration has finished (or has nothing to do), so the two never save the playlist
    /// at the same time and the P3 layout offer (which waits for the P2 flag) sees the ties this adds. One <c>SavePlaylistAsync</c> writes the
    /// rows and <c>NameEachTileMigrated</c>; a failed save or backup is logged, shown in Manage and not retried this session. It never shows
    /// anything and never touches Program: the legacy line is turned off separately (<see cref="ReconcileLegacyNameLines"/>). A hosted,
    /// read-only console (EngineHost) does not run it: a running show owned by another console must not be edited from here.</summary>
    internal void MaybeMigrateNameEachTile()
    {
        if (_nameEachTileMigrationAttempted || _graphicsPlayout is null || !GraphicsLibrary.Loaded || GraphicsLibrary.ReadOnly || GraphicsLibrary.Busy || Scenes.Count == 0) return;
        var document = GraphicsLibrary.Document;
        if (document.NameEachTileMigrated) return;
        if (_bridge.Supervisor.HostedReadOnly)
        {
            _nameEachTileMigrationAttempted = true;
            LaunchLog.Write("graphics: Name each tile migration: not run: this console is a read-only host of a running show. It runs from the first writable console.");
            return;
        }
        if (TileNamesSceneMigration.WaitsForTileNamesMigration(_tileNamesMigrationRunning, _tileNamesMigrationAttempted, document.TileNamesMigrated, document.Playlist.Count, document.ShotLayouts.Count)) return;
        _nameEachTileMigrationAttempted = true;
        if (!PreUpgradeBackupReady("graphics: Name each tile migration")) return;
        _nameEachTileMigrationTask = MigrateNameEachTileAsync();
    }

    private async Task MigrateNameEachTileAsync()
    {
        try
        {
            var scenes = Scenes.Select(s => (s.Id, s.Name, s.DynamicGallery?.NameEachTile ?? false)).ToArray();
            var result = await TileNamesSceneMigrationRunner.RunAsync(GraphicsLibrary, scenes, GraphicsDefaultTileNameTemplate,
                line => LaunchLog.Write("graphics: Name each tile migration: " + line), DateTime.Now);
            if (result.Notice.Length > 0) TileNamesMigrationNotice = TileNamesMigrationNotice.Length == 0 ? WithPreUpgradeBackupNote(result.Notice) : TileNamesMigrationNotice + " " + WithPreUpgradeBackupNote(result.Notice);
            if (result.Saved) ReconcileLegacyNameLines();
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            LaunchLog.Write($"graphics: Name each tile migration failed: {ex.Message}");
        }
    }

    /// <summary>After the migration flag is set, turns the legacy per-tile name line (<c>NameEachTile</c>) off on scenes the Tile names row now
    /// covers. Idempotent and run on every observation, so it also repairs a crash between the document save and the settings save. The scene on
    /// Program keeps its line until Program leaves it or Tile names plates are on Program (the operator's Show), so this never changes Program
    /// by itself; a scene under an All except row keeps its line until the operator uses the Name each tile switch.</summary>
    private void ReconcileLegacyNameLines()
    {
        if (_graphicsPlayout is null || !GraphicsLibrary.Loaded || !GraphicsLibrary.Document.NameEachTileMigrated) return;
        if (_bridge.Supervisor.HostedReadOnly)
        {
            // A read-only host console never edits the saved scenes (round 2, N3); said once.
            if (!_legacyRepairHostedLogged) { _legacyRepairHostedLogged = true; LaunchLog.Write("graphics: Name each tile: old name lines are not repaired from a read-only host console. It runs from the first writable console."); }
            return;
        }
        var rows = _graphicsPlayout.Playlist;
        var tileRowIds = rows.Where(r => r.Kind == GraphicsPlaylistRow.TileNames).Select(r => r.Id).ToHashSet(StringComparer.Ordinal);
        if (tileRowIds.Count == 0) return;
        var scenes = Scenes.Select(s => (s.Id, s.Name, s.DynamicGallery?.NameEachTile ?? false)).ToArray();
        if (!scenes.Any(s => s.Item3)) return;
        var plates = _graphicsPlayout.Strip.OnProgram.Any(i => tileRowIds.Contains(i.RowId));
        var clear = TileNamesSceneMigration.LegacyLinesToClear(rows, scenes, ActiveSceneId, plates);
        if (clear.Count == 0) return;
        foreach (var id in clear)
            if (Scenes.FirstOrDefault(s => s.Id == id) is { DynamicGallery: { } gallery } scene)
            {
                gallery.NameEachTile = false;
                LaunchLog.Write($"graphics: Name each tile: turned off the old name line on scene '{scene.Name}' (Tile names covers it).");
            }
        SaveProductionOutputPreferences();
        OnPropertyChanged(nameof(GalleryNameEachTile));
        // Cleared in the model only is not cleared on air: push it, so a Program or Preview scene never keeps a line the model has dropped.
        if (clear.Contains(ActiveSceneId) || clear.Contains(PreviewSceneId))
            _ = SyncActiveSceneAsync("tile-names-legacy-line").ContinueWith(task => { if (task.IsFaulted) LaunchLog.Write("graphics: Name each tile: scene update failed: " + task.Exception?.GetBaseException().Message); }, TaskScheduler.Default);
    }
    private bool _legacyRepairHostedLogged;

    /// <summary>The operator's Show (Program scene) or Cue (Preview scene) of Tile names: turn the scene's old per-tile name line off and send
    /// the scene to the core BEFORE the plates are triggered, so no frame has both. Null when done (or nothing to do); else why it could not
    /// (Show or Cue is then refused). A read-only host console does not edit scenes.</summary>
    private async Task<string?> RetireLegacyNameLineAsync(string rowId, bool onProgram, CancellationToken cancellation)
    {
        if (_bridge.Supervisor.HostedReadOnly || !_startupBootstrap.AllowMediaCore) return null;
        try
        {
            var retired = await CaptureUiOwnedAsync(() =>
            {
                var sceneId = onProgram ? ActiveSceneId : PreviewSceneId;
                if (Scenes.FirstOrDefault(s => s.Id == sceneId) is not { DynamicGallery: { NameEachTile: true } gallery } scene) return null;
                gallery.NameEachTile = false; SaveProductionOutputPreferences(); OnPropertyChanged(nameof(GalleryNameEachTile));
                return scene.Name;
            }, cancellation).ConfigureAwait(false);
            if (retired is null) return null;
            LaunchLog.Write($"graphics: Name each tile: turned off the old name line on scene '{retired}' with the Tile names {(onProgram ? "Show" : "Cue")}.");
            await SyncActiveSceneAsync("tile-names-show").ConfigureAwait(false);
            return null;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            return $"The old name line could not be turned off before Tile names ({ex.Message}); nothing was shown.";
        }
    }

    // ---- Solo names (owner ruling 2026-11-30, S12): "Name people on screen" on for every scene, once ------------
    private bool _soloNamesMigrationAttempted;

    /// <summary>Runs <see cref="SoloNames.RunAsync"/> once per show (new shows included), strictly after the Name each tile migration and the
    /// Tile names repair have finished (each saves the playlist; never two saves at once). Backed up first, logged line by line, noticed in
    /// Manage. It never shows anything; a tie edit never changes Program before the next cut. A hosted, read-only console does not run it.</summary>
    internal void MaybeMigrateSoloNames()
    {
        if (_soloNamesMigrationAttempted || _graphicsPlayout is null || !GraphicsLibrary.Loaded || GraphicsLibrary.ReadOnly || GraphicsLibrary.Busy || Scenes.Count == 0) return;
        var document = GraphicsLibrary.Document;
        if (!SoloNames.Needed(document)) return; // round 2: SoloNamesMigrated2, so a show that ran the first build's step runs round 1 once more
        if (!document.NameEachTileMigrated || _nameEachTileMigrationTask is { IsCompleted: false }) return;
        if (!(document.TileNamesRepaired && document.TileNamesPlacementNormalized) && _tileNamesRepairTask is not { IsCompleted: true }) return;
        _soloNamesMigrationAttempted = true;
        if (_bridge.Supervisor.HostedReadOnly)
        {
            LaunchLog.Write("graphics: solo names: not run: this console is a read-only host of a running show. It runs from the first writable console.");
            return;
        }
        if (!PreUpgradeBackupReady("graphics: solo names")) return;
        _soloNamesMigrationTask = MigrateSoloNamesAsync(Scenes.Select(scene => (scene.Id, scene.Name, scene.DynamicGallery is not null)).ToArray());
    }
    private Task? _soloNamesMigrationTask;

    // ---- Owner defect 2026-12-02: repair a show the round-1 upgrade turned names off in from an untied row, once ------------------------
    private bool _soloNamesRepairAttempted;

    /// <summary>Runs <see cref="SoloNames.RepairAsync"/> once per show that ran the round-1 upgrade before this fix (SoloNamesMigrated2 set,
    /// SoloNamesUntiedRepaired not), strictly after the solo names upgrade has finished (never two playlist saves at once). Backed up first,
    /// decision logged, scenes turned back on named in Manage. It never shows anything. A hosted, read-only console does not run it.</summary>
    internal void MaybeRepairSoloNames()
    {
        if (_soloNamesRepairAttempted || _graphicsPlayout is null || !GraphicsLibrary.Loaded || GraphicsLibrary.ReadOnly || GraphicsLibrary.Busy || Scenes.Count == 0) return;
        if (!SoloNames.RepairNeeded(GraphicsLibrary.Document) || _soloNamesMigrationTask is { IsCompleted: false }) return;
        _soloNamesRepairAttempted = true;
        if (_bridge.Supervisor.HostedReadOnly)
        {
            LaunchLog.Write("graphics: solo names: repair not run: this console is a read-only host of a running show. It runs from the first writable console.");
            return;
        }
        if (!PreUpgradeBackupReady("graphics: solo names repair")) return;
        _soloNamesRepairTask = RepairSoloNamesAsync(Scenes.Select(scene => (scene.Id, scene.Name, scene.DynamicGallery is not null, scene.DynamicGallery?.NameEachTile ?? false)).ToArray());
    }

    /// <summary>The running (or finished) solo names repair; the pack motion upgrade starts only after it completes.</summary>
    private Task? _soloNamesRepairTask;

    // ---- #1420 O1: rows on built-in pack looks move to the pack motion versions, keeping deliberate choices, once ----------------
    private bool _packMotionMigrationAttempted;
    /// <summary>Started the first time the gate waits for the show's packs (a monotonic clock, review m4); the wait is bounded by
    /// <see cref="GraphicsPackMotionMigration.PackWait"/>.</summary>
    private System.Diagnostics.Stopwatch? _packMotionPackWait;

    /// <summary>Runs <see cref="GraphicsPackMotionMigration"/> once per show, with the guards of <see cref="MaybeMigrateTileNames"/>, strictly
    /// after the Tile names repair and the solo names steps have finished (each saves the playlist; never two saves at once), and only once
    /// the catalog lists the built-in packs at their pack motion versions with full rows (so the save pins the shipped documents) and every
    /// pack the show's rows were saved on (<see cref="GraphicsPackMotionMigration.PacksNotLoaded"/>; at most <see cref="GraphicsPackMotionMigration.PackWait"/>:
    /// the core loads its packs one at a time, and a run after the first one upgraded only that pack's rows in the real-app check). Backed up
    /// first; launch.log gets the backup line and one summary line, every line prefixed <c>"graphics: pack motion upgrade: "</c>. A row on air or
    /// cued waits for the next launch (the flag stays false). A hosted, read-only console does not run it.</summary>
    internal void MaybeMigratePackMotion()
    {
        if (_packMotionMigrationAttempted || _graphicsPlayout is null || !GraphicsLibrary.Loaded || GraphicsLibrary.ReadOnly || GraphicsLibrary.Busy || Scenes.Count == 0) return;
        var document = GraphicsLibrary.Document;
        static bool Running(Task? task) => task is { IsCompleted: false };
        var graphics = _bridge.LastSnapshot?.Graphics;
        var catalog = graphics?.TemplateSummary ?? [];
        // The decision is GraphicsPackMotionMigration.Gate (pure, tested in MediaCore, review I2); this only gathers what it needs.
        var gate = GraphicsPackMotionMigration.Gate(new PackMotionGateInput
        {
            Document = document, TileNamesRepairTaskCompleted = _tileNamesRepairTask is { IsCompleted: true },
            SoloNamesNeeded = SoloNames.Needed(document), SoloNamesAttempted = _soloNamesMigrationAttempted, SoloNamesRunning = Running(_soloNamesMigrationTask),
            SoloNamesRepairNeeded = SoloNames.RepairNeeded(document), SoloNamesRepairAttempted = _soloNamesRepairAttempted, SoloNamesRepairRunning = Running(_soloNamesRepairTask),
            TemplatesComplete = graphics is { TemplatesComplete: true }, Catalog = catalog, WaitedForPacks = _packMotionPackWait?.Elapsed,
            HostedReadOnly = _bridge.Supervisor.HostedReadOnly,
        });
        switch (gate)
        {
            case PackMotionGate.WaitPacks: _packMotionPackWait ??= System.Diagnostics.Stopwatch.StartNew(); return;
            case PackMotionGate.Done or PackMotionGate.WaitEarlierSteps or PackMotionGate.WaitCatalog: return;
            case PackMotionGate.NotRunHostedReadOnly:
                _packMotionMigrationAttempted = true;
                LaunchLog.Write("graphics: pack motion upgrade: not run: this console is a read-only host of a running show. It runs from the first writable console.");
                return;
        }
        _packMotionMigrationAttempted = true;
        if (!PreUpgradeBackupReady("graphics: pack motion upgrade")) return;
        _ = MigratePackMotionAsync(catalog);
    }

    /// <summary>The rows on Program, on Preview, armed or held, read when the upgrade plans (after its backup, review I1).</summary>
    private IReadOnlySet<string> PackMotionOnAirOrCued()
    {
        var strip = GraphicsPlayout.Strip;
        return strip.OnProgram.Concat(strip.OnPreview).Concat(strip.Armed).Concat(strip.Held).Select(i => i.RowId)
            .Where(id => !string.IsNullOrEmpty(id)).ToHashSet(StringComparer.Ordinal);
    }

    private async Task MigratePackMotionAsync(IReadOnlyList<NativeGraphicsTemplate> catalog)
    {
        try
        {
            var notice = await GraphicsPackMotionMigration.ApplyAsync(GraphicsLibrary, catalog, PackMotionOnAirOrCued,
                line => LaunchLog.Write("graphics: pack motion upgrade: " + line), DateTime.Now);
            if (notice.Length > 0) TileNamesMigrationNotice = TileNamesMigrationNotice.Length == 0 ? WithPreUpgradeBackupNote(notice) : TileNamesMigrationNotice + " " + notice;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            LaunchLog.Write($"graphics: pack motion upgrade: failed: {ex.Message}");
        }
    }

    private async Task RepairSoloNamesAsync(IReadOnlyList<(string SceneId, string SceneName, bool TilesWall, bool NameEachTile)> scenes)
    {
        try
        {
            var result = await SoloNames.RepairAsync(GraphicsLibrary, scenes, line => LaunchLog.Write("graphics: solo names: " + line), DateTime.Now);
            if (result.Notice.Length > 0) TileNamesMigrationNotice = TileNamesMigrationNotice.Length == 0 ? result.Notice : TileNamesMigrationNotice + " " + result.Notice;
            if (result.Saved) ReconcileLegacyNameLines();
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            LaunchLog.Write($"graphics: solo names repair failed: {ex.Message}");
        }
    }

    private async Task MigrateSoloNamesAsync(IReadOnlyList<(string SceneId, string SceneName, bool TilesWall)> scenes)
    {
        try
        {
            var result = await SoloNames.RunAsync(GraphicsLibrary, scenes, GraphicsDefaultTileNameTemplate, line => LaunchLog.Write("graphics: solo names: " + line), DateTime.Now);
            if (result.Notice.Length > 0) TileNamesMigrationNotice = TileNamesMigrationNotice.Length == 0 ? result.Notice : TileNamesMigrationNotice + " " + result.Notice;
            if (result.Saved) ReconcileLegacyNameLines();
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            LaunchLog.Write($"graphics: solo names failed: {ex.Message}");
        }
    }

    // ---- P4 Task 7: Tile names people ------------------------------------------------------------
    private string _tileNamesSignature = "";

    /// <summary>The routed people a Tile names row may name: assigned Show Input slots of a person kind (Zoom participant, UVC, Blackmagic,
    /// AJA, NDI, SRT, RTMP) in slot order, then Fixed-route Zoom participants in the Program and Preview scenes, then (solo names ruling S4)
    /// the people an Active speaker or Spotlight route of those scenes can show (<see cref="SoloNames.FollowRoutePeople"/>), so their plates
    /// are ready before a speaker change. People the Program scene shows now carry <see cref="GraphicsTileNameCandidate.Priority"/> (S15):
    /// past the 16-plate cap they always get a plate. The Sources name is
    /// only what the operator typed (<c>_sourceDisplayNames</c>); the registered name is the Mukana registration (#1425, switch on); the title
    /// is the stored secondary line, else the Mukana location; the Zoom name is the participant's own. Screen, Media and Browser
    /// inputs never qualify. The CoreVideo user's own Zoom video is marked <c>IsSelf</c> and the resolver never names it (final review M1).</summary>
    internal IReadOnlyList<GraphicsTileNameCandidate> TileNameCandidates()
    {
        var people = new List<GraphicsTileNameCandidate>(); var seen = new HashSet<string>(StringComparer.Ordinal);
        string? Zoom(string sourceId) => RoomVideoParticipants.FirstOrDefault(p => "zoom:" + p.Id == sourceId)?.Name;
        bool Self(string sourceId) => RoomVideoParticipants.Any(p => p.IsMe && "zoom:" + p.Id == sourceId);
        string? SourcesName(string sourceId) => _sourceDisplayNames.TryGetValue(sourceId, out var name) && !string.IsNullOrWhiteSpace(name) ? name : null;
        string Title(string sourceId) => _sourceSecondaryLines.TryGetValue(sourceId, out var title) ? title : DefaultSourceSecondaryLine(sourceId, "");
        foreach (var editor in ShowInputEditors.OrderBy(e => e.SlotNumber)) {
            if (!editor.IsAssigned || editor.SourceId is not { Length: > 0 } sourceId || !seen.Add(sourceId)) continue;
            var person = editor.Kind is ShowInputKind.ZoomParticipant or ShowInputKind.UvcWebcam or ShowInputKind.Blackmagic or ShowInputKind.Aja or ShowInputKind.Ndi or ShowInputKind.SrtIngest or ShowInputKind.RtmpIngest;
            if (!person) continue;
            people.Add(new(sourceId, editor.SlotNumber, true, editor.Kind != ShowInputKind.ZoomParticipant, SourcesName(sourceId), Title(sourceId), Zoom(sourceId),
                IsSelf: editor.Kind == ShowInputKind.ZoomParticipant && Self(sourceId), RegisteredName: RegisteredSourceName(sourceId)));
        }
        var next = 1000; // Fixed routes follow the numbered slots
        foreach (var sceneId in new[] { ActiveSceneId, PreviewSceneId }.Where(id => !string.IsNullOrEmpty(id)).Distinct(StringComparer.Ordinal))
            foreach (var route in GetMutableRoutes(sceneId!)) {
                if (route.Mode != SourceRouteMode.Fixed || !route.Visible || route.ParticipantId is not { Length: > 0 } pid) continue;
                var sourceId = "zoom:" + pid;
                if (!seen.Add(sourceId)) continue;
                people.Add(new(sourceId, next++, true, false, SourcesName(sourceId), Title(sourceId), Zoom(sourceId), IsSelf: Self(sourceId),
                    RegisteredName: RegisteredSourceName(sourceId)));
            }
        var routes = new[] { ActiveSceneId, PreviewSceneId }.Where(id => !string.IsNullOrEmpty(id)).Distinct(StringComparer.Ordinal).SelectMany(id => GetMutableRoutes(id!)).ToArray();
        foreach (var participant in SoloNames.FollowRoutePeople(routes, RoomVideoParticipants))
        {
            var sourceId = "zoom:" + participant.Id;
            if (!seen.Add(sourceId)) continue;
            people.Add(new(sourceId, next++, true, false, SourcesName(sourceId), Title(sourceId), participant.Name, IsSelf: participant.IsMe,
                RegisteredName: RegisteredSourceName(sourceId)));
        }
        var onProgram = string.IsNullOrEmpty(ActiveSceneId) ? (IReadOnlySet<string>)new HashSet<string>() : SoloNames.OnProgramSourceIds(GetMutableRoutes(ActiveSceneId), RoomVideoParticipants,
            slot => ShowInputEditors.FirstOrDefault(e => e.SlotNumber == slot) is { IsAssigned: true, SourceId: { Length: > 0 } source } ? source : null);
        return onProgram.Count == 0 ? people : [.. people.Select(p => onProgram.Contains(p.SourceId) ? p with { Priority = true } : p)];
    }

    /// <summary>What the Source menu's tile name items need for <paramref name="sourceId"/> (P4 Task 9): whether the show has a Tile names row
    /// and the source is a person it can name, that row's id, whether it hides this person, and why the items are off for a source that
    /// is not a person. Read when a menu opens; no I/O.</summary>
    internal (bool Row, string? RowId, bool Hidden, string? Reason) TileNameMenuState(string? sourceId)
    {
        var row = GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
        if (row is null || sourceId is not { Length: > 0 }) return (false, null, false, null);
        if (!TileNameCandidates().Any(c => c.SourceId == sourceId)) return (false, row.Id, false, "Not a person with a tile name");
        return (true, row.Id, row.HiddenSourceIds?.Contains(sourceId, StringComparer.Ordinal) == true, null);
    }

    /// <summary>The name Fix name… starts from: the on-air name (#1425): the Sources name the operator typed, else the registered
    /// Mukana name, else the cleaned Zoom name, else empty.</summary>
    internal string TileNameCurrent(string sourceId) =>
        TileNameCandidates().FirstOrDefault(c => c.SourceId == sourceId) is { } c
            ? c.SourcesName is { Length: > 0 } sources ? sources
              : c.RegisteredName is { Length: > 0 } registered ? registered
              : c.ZoomName is { } zoom ? GraphicsTileNames.NameOnly(GraphicsTileNames.Clean(zoom)) : ""
            : "";

    /// <summary>Ruling 12 (best effort): does Program route a screen capture whose name contains "Zoom"? Raw SDK feeds carry no Zoom name
    /// overlays, so a window capture is the only way Zoom's own names get burned in.</summary>
    private bool ProgramRoutesAZoomWindow()
    {
        var sources = new List<(bool IsScreen, string Name)>();
        foreach (var route in ProgramSceneRoutes)
        {
            if (route.Mode == SourceRouteMode.None || !route.Visible || route.ShowInputSlotNumber is not { } slot) continue;
            if (ShowInputEditors.FirstOrDefault(e => e.SlotNumber == slot) is { } editor) sources.Add((editor.Kind == ShowInputKind.Screen, editor.DisplayName ?? ""));
        }
        return GraphicsTileNames.ProgramShowsZoomWindow(sources);
    }

    /// <summary>After <see cref="RefreshGuestEntries"/>: hand the service the routed people and let it keep its plates in step. Signature-gated
    /// (people, hidden people, and what the strip shows of the plates), and the sync runs off the press path.</summary>
    private void RefreshTileNames(GraphicsPlayoutService? service)
    {
        if (service is null) return;
        RefreshPeopleOnProgram();
        var rows = GraphicsLibrary.Document.Playlist.Where(r => r.Kind == GraphicsPlaylistRow.TileNames).ToArray();
        if (rows.Length == 0) {
            // No Tile names row (never had one, or it was deleted or replaced): one sweep removes any plates it left in the core.
            if (_tileNamesSignature != "none") { _tileNamesSignature = "none"; service.ObserveTileNames([]); _ = service.SyncTileNamesAsync().ContinueWith(task => { if (task.IsFaulted) LaunchLog.Write("graphics: Tile names sweep failed: " + task.Exception?.GetBaseException().Message); }, TaskScheduler.Default); }
            return;
        }
        var people = TileNameCandidates();
        var strip = service.Strip;
        var signature = string.Join('|', people.Select(p => $"{p.SourceId}:{p.SlotNumber}:{p.SourcesName}:{p.SourcesTitle}:{p.ZoomName}:{p.RegisteredName}:{(p.IsSelf ? "me" : "")}:{(p.Priority ? "on" : "")}")) + "#" +
            string.Join('|', rows.Select(r => r.Id + ":" + GraphicsTileNamesLook.Signature(r) + ":" + string.Join(',', r.HiddenSourceIds ?? []) + ":" + (r.SceneTies is null ? "" : r.SceneTies.Mode + string.Join(',', r.SceneTies.Scenes.Select(t => t.SceneId))))) + "#" +
            GraphicsTileNamesLook.ShowSignature(GraphicsLibrary.Document.Playlist) + "#" +
            // Fix round 1 (M3): the look resolves from the catalog, whose summary rows lack a family until fetched, so a new catalog revision
            // or its completion re-resolves the plates.
            (_bridge.LastSnapshot?.Graphics?.TemplatesRevision ?? 0) + ":" + (_bridge.LastSnapshot?.Graphics?.TemplatesComplete ?? true) + "#" + ActiveSceneId + ":" + PreviewSceneId + "#" +
            strip.OnProgram.Count + ":" + strip.Armed.Count + ":" + strip.Held.Count + ":" + (_bridge.LastSnapshot?.Graphics?.Instances.Count ?? 0) + ":" + (_bridge.LastSnapshot?.Graphics?.CoreEpoch ?? "");
        if (signature == _tileNamesSignature) return;
        _tileNamesSignature = signature;
        service.ObserveTileNames(people);
        RequestRowThumbnails(); // the first plate's name is on the Tile names row's thumbnail
        _ = service.SyncTileNamesAsync().ContinueWith(task => { if (task.IsFaulted) LaunchLog.Write("graphics: Tile names sync failed: " + task.Exception?.GetBaseException().Message); }, TaskScheduler.Default);
    }

    private void RefreshGuestEntries(GraphicsPlayoutService? service)
    {
        if (service is null) return;
        var slots = ShowInputEditors.Select(e => new GraphicsRosterSlot(e.SlotNumber, e.SourceId, e.DefaultDisplayName)).ToArray();
        var entries = service.GuestEntries(slots, GraphicsSourceText);
        var signature = string.Join('|', entries.Select(e => $"{e.RowId}:{e.SourceId}:{e.SlotNumber}:{e.Label}:{e.Title}"));
        if (signature == _guestEntriesSignature) { RefreshPeopleOnProgram(); return; }
        _guestEntriesSignature = signature; GuestEntries = entries;
        OnPropertyChanged(nameof(GuestEntries));
        RequestRowThumbnails();
        RefreshPeopleOnProgram();
    }

    private sealed class BrowserOverlayAirAdapter(StudioViewModel owner) : IBrowserOverlayAir
    {
        public void SetOnAir(string browserSourceId, bool onAir) => owner.ApplyBrowserOverlayOnAir(browserSourceId, onAir);
        public bool IsOnAir(string browserSourceId) => owner.IsBrowserOverlayOnAir(browserSourceId);
        public void SetPreview(string browserSourceId, bool inPreview) => owner.ApplyBrowserOverlayPreview(browserSourceId, inPreview);
        public bool IsPreview(string browserSourceId) => owner.IsBrowserOverlayInPreview(browserSourceId);
    }

    /// <summary>Pushes a Caption row through <see cref="CaptionText"/>, which the production sync sends as push-caption-cue
    /// (empty text sends an explicit clear, P1 final review C1), and syncs at once. Clear only clears the text this adapter
    /// pushed: a caption another writer put there since (Magic Scene automation) is not the row's. ProgramText is the core's
    /// reported caption cue, the row's on-air truth.</summary>
    private sealed class CaptionAirAdapter(StudioViewModel owner) : ICaptionAir
    {
        private string? _pushed;
        public void Push(string text, string? speaker)
        {
            owner.CaptionText = text; owner.CaptionSpeaker = speaker ?? string.Empty; _pushed = text;
            owner.SyncBrowserOverlayKeyChange("caption-row-show");
        }
        public void Clear()
        {
            if (_pushed is not null && string.Equals(owner.CaptionText, _pushed, StringComparison.Ordinal))
            {
                owner.CaptionText = string.Empty; owner.CaptionSpeaker = string.Empty;
                owner.SyncBrowserOverlayKeyChange("caption-row-hide");
            }
            _pushed = null;
        }
        public string ProgramText => owner._bridge.LastSnapshot?.CaptionTrack?.CurrentCue?.Text ?? string.Empty;
    }
}
