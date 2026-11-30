using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public sealed record GraphicsShowExportResult(bool Ok, string Message, string? Path, IReadOnlyList<GraphicsShowFontRef> FontsLeftOut, IReadOnlyList<string> Notes)
{
    /// <summary>How many items the written file holds (rows, layouts, designs, datasets and the rest); 0 when nothing was written.</summary>
    public int ItemCount { get; init; }
}

public sealed record GraphicsShowImportResult(bool Ok, string Message, string? BackupPath, GraphicsShowImportPlan? Plan)
{
    /// <summary>A preview's fingerprint of the show it planned against. Pass it to <see cref="GraphicsShowFileService.ApplyAsync"/> so an edit made after the
    /// review is refused instead of silently re-planned.</summary>
    public string? ShowRevision { get; init; }
}

/// <summary>Runs the side effects of show graphics export and import (P5), in one fixed order: re-verify, check the image store, back up,
/// stage images, ONE save, then install designs and refresh the Preview palette. It never sends a trigger, never updates Program and never
/// sends <c>graphics.palette.updateOnAir</c>: a replaced on-air row turns amber (P1) and Program changes only on Update.
/// One operation at a time; the control API and the UI call the same service.</summary>
public sealed class GraphicsShowFileService
{
    /// <summary>The image store's byte limit (512 MiB), beside its 256-file limit.</summary>
    public const long DefaultCacheByteLimit = 512L * 1024 * 1024;
    private readonly long _cacheByteLimit;

    private readonly GraphicsWorkspaceLibrary _library;
    private readonly GraphicsDesignService _designs;
    private readonly GraphicsPlayoutService _playout;
    private readonly Func<string> _assetRoot;
    private readonly Func<NativeGraphicsState?> _observe;
    private readonly Func<IReadOnlyDictionary<string, string>> _scenes;
    private readonly string _appVersion;
    private readonly Func<DateTimeOffset> _now;
    private readonly Func<string> _hex6;
    private readonly Func<TimeSpan, CancellationToken, Task> _delay;
    private int _busy;
    /// <summary>F.0 fix I1: how long export and import wait for the template catalog to finish filling before saying it is still loading.</summary>
    public static readonly TimeSpan CatalogWait = TimeSpan.FromSeconds(2);

    public GraphicsShowFileService(GraphicsWorkspaceLibrary library, GraphicsDesignService designs, GraphicsPlayoutService playout, Func<string> assetRoot,
        Func<NativeGraphicsState?> observe, Func<IReadOnlyDictionary<string, string>> scenes, string appVersion, Func<DateTimeOffset> now, Func<string> hex6,
        long cacheByteLimit = DefaultCacheByteLimit, Func<TimeSpan, CancellationToken, Task>? delay = null)
    {
        (_library, _designs, _playout, _assetRoot, _observe, _scenes, _appVersion, _now, _hex6) = (library, designs, playout, assetRoot, observe, scenes, appVersion, now, hex6);
        _cacheByteLimit = cacheByteLimit;
        _delay = delay ?? ((wait, token) => Task.Delay(wait, token));
    }

    /// <summary>F.0 fix I1: the observed state once its template catalog is complete, waiting at most <see cref="CatalogWait"/> (in 50 ms
    /// steps). Returns the last state seen; the caller says "still loading" when it is still incomplete. No core: returned at once.</summary>
    private async Task<NativeGraphicsState?> CatalogAsync(CancellationToken ct)
    {
        var waited = TimeSpan.Zero;
        var state = _observe();
        while (state is { TemplatesComplete: false } && waited < CatalogWait)
        {
            await _delay(TimeSpan.FromMilliseconds(50), ct);
            waited += TimeSpan.FromMilliseconds(50);
            state = _observe();
        }
        return state;
    }

    /// <summary>The graphics folder's <c>exports</c> folder: where an export with no destination writes, and the only place the control API reads from.</summary>
    public string ExportsFolder => Path.Combine(_library.GraphicsFolder, "exports");

    /// <summary>True while an export, preview or apply runs. A second call is refused, never queued.</summary>
    public bool Busy => Volatile.Read(ref _busy) != 0;
    private bool Enter() => Interlocked.CompareExchange(ref _busy, 1, 0) == 0;
    private void Leave() => Volatile.Write(ref _busy, 0);

    /// <summary>Exceptions no handler should swallow: the process is no longer in a state to report anything.</summary>
    private static bool Fatal(Exception ex) => ex is OutOfMemoryException or StackOverflowException or AccessViolationException or System.Threading.ThreadAbortException;

    private static bool Honest(Exception ex) => ex is IOException or UnauthorizedAccessException or InvalidDataException or NotSupportedException or ArgumentException or GraphicsShowPackageException;

    // ------------------------------------------------------------------ export

    public async Task<GraphicsShowExportPlan> PlanExportAsync(GraphicsShowExportOptions options)
    {
        await _library.LoadAsync();
        return WithRoots(GraphicsShowExport.Select(_library.Document, options, Context(await CatalogAsync(CancellationToken.None))));
    }

    private GraphicsShowExportContext Context(NativeGraphicsState? state) =>
        new(state?.Templates ?? [], state?.TemplatePacks ?? [], _scenes(), _library.EffectivePalette, _appVersion, _now(),
            CatalogLoading: state is { TemplatesComplete: false });

    /// <summary>The export plan carries each image's package root as the design recorded it. A design without one keeps its images in the session image
    /// folder; the writer opens them from there when the file exists. An image that is nowhere stays empty (only the built-in logo resolves without a root).</summary>
    private GraphicsShowExportPlan WithRoots(GraphicsShowExportPlan plan)
    {
        var root = _assetRoot();
        return plan with
        {
            Assets = plan.Assets.Select(a => a.PackageRoot.Length == 0 && File.Exists(Path.Combine(root, a.SourcePath)) ? a with { PackageRoot = root } : a).ToList(),
        };
    }

    public async Task<GraphicsShowExportResult> ExportAsync(GraphicsShowExportOptions options, string? destination, bool overwrite, bool withoutFonts, CancellationToken ct = default)
    {
        if (!Enter()) return new(false, GraphicsShowFileWords.AlreadyRunning, null, [], []);
        try
        {
            var plan = await PlanExportAsync(options);
            if (plan.Refusal is { } refusal) return new(false, refusal, null, [], plan.Notes);
            var leftOut = plan.Manifest.Fonts.Where(f => f.Source == "left-out").ToList();
            if (leftOut.Count > 0 && !withoutFonts)
                return new(false, GraphicsShowFileWords.FontsLeftOut(string.Join(", ", leftOut.Select(f => f.Family))), null, leftOut, plan.Notes);
            try
            {
                if (destination is null)
                {
                    var folder = ExportsFolder;
                    Directory.CreateDirectory(folder);
                    destination = Path.Combine(folder, $"{GraphicsShowFileNames.Safe(options.ShowName)}-{_now().DateTime:yyyyMMdd-HHmmss}{GraphicsShowPackageFormat.Extension}");
                }
                var manifest = await GraphicsShowPackageWriter.WriteAsync(plan, destination, overwrite, ct);
                return new(true, GraphicsShowFileWords.Exported(manifest.Items.Count, Path.GetFileName(destination)), destination, leftOut, plan.Notes) { ItemCount = manifest.Items.Count };
            }
            catch (Exception ex) when (Honest(ex))
            {
                return new(false, ex is InvalidDataException ? ex.Message : GraphicsShowFileWords.CouldNotWrite(ex.Message), null, leftOut, plan.Notes);
            }
        }
        finally { Leave(); }
    }

    // ------------------------------------------------------------------ preview

    public async Task<GraphicsShowImportResult> PreviewAsync(string path, GraphicsShowImportChoices? choices, CancellationToken ct = default)
    {
        if (!Enter()) return new(false, GraphicsShowFileWords.AlreadyRunning, null, null);
        try
        {
            await _library.LoadAsync();
            GraphicsShowPackage package;
            try { package = await GraphicsShowPackageReader.ReadAsync(path, ct); }
            catch (GraphicsShowPackageException ex) { return new(false, ex.Message, null, null); }
            var state = await CatalogAsync(ct);
            if (CoreNeeded(package, state)) return new(false, GraphicsShowFileWords.CoreNeeded, null, null);
            if (state is { TemplatesComplete: false }) return new(false, GraphicsShowFileWords.CatalogLoading, null, null);
            var plan = GraphicsShowImportPlanner.Plan(package, new(_library.Document, state?.Templates ?? [], _scenes(), _hex6, CachedAssets(out _)), choices);
            var revision = ShowRevision(_library.Document);
            return plan.Blocking.Count > 0
                ? new(false, string.Join(" ", plan.Blocking), null, plan) { ShowRevision = revision }
                : new(true, plan.Changes == 0 ? GraphicsShowFileWords.NothingToImport : GraphicsShowFileWords.WouldImport(plan.Changes), null, plan) { ShowRevision = revision };
        }
        finally { Leave(); }
    }

    /// <summary>A fingerprint of the show's graphics content (SHA-256 of its canonical document JSON).</summary>
    public static string ShowRevision(GraphicsShowDocument document) =>
        GraphicsShowPackageHash.Sha256Hex(System.Text.Json.JsonSerializer.SerializeToUtf8Bytes(document, GraphicsDocumentStore.JsonOptions));

    /// <summary>The package names built-in templates and the live catalog holds none (the core is down): its style packs cannot be checked.</summary>
    private static bool CoreNeeded(GraphicsShowPackage package, NativeGraphicsState? state) =>
        package.Manifest.BuiltInTemplates.Count > 0 && (state?.TemplateSummary is not { Count: > 0 });

    private List<string> CachedAssets(out long bytes)
    {
        bytes = 0;
        var directory = Path.Combine(_assetRoot(), "assets");
        if (!Directory.Exists(directory)) return [];
        var names = new List<string>();
        foreach (var file in Directory.EnumerateFiles(directory)) { names.Add("assets/" + Path.GetFileName(file)); bytes += new FileInfo(file).Length; }
        return names;
    }

    // ------------------------------------------------------------------ apply

    public async Task<GraphicsShowImportResult> ApplyAsync(string path, string expectedPackageSha256, GraphicsShowImportChoices choices,
        string? expectedShowRevision = null, CancellationToken ct = default)
    {
        if (!Enter()) return new(false, GraphicsShowFileWords.AlreadyRunning, null, null);
        try { return await Apply(path, expectedPackageSha256, choices, expectedShowRevision, ct); }
        finally { Leave(); }
    }

    private async Task<GraphicsShowImportResult> Apply(string path, string expected, GraphicsShowImportChoices choices, string? expectedShowRevision, CancellationToken ct)
    {
        await _library.LoadAsync();
        if (_library.ReadOnly) return new(false, GraphicsShowFileWords.LibraryReadOnly, null, null);

        // 1. Re-read and re-plan.
        GraphicsShowPackage package;
        try { package = await GraphicsShowPackageReader.ReadAsync(path, ct); }
        catch (GraphicsShowPackageException ex) { return new(false, ex.Message, null, null); }
        if (!string.Equals(package.PackageSha256, expected, StringComparison.OrdinalIgnoreCase)) return new(false, GraphicsShowFileWords.FileChanged, null, null);
        // The core is needed when the package, or the show it is imported into (the backup writes its built-in references), uses built-in templates.
        var original = _library.Document;
        var state = await CatalogAsync(ct);
        if (CoreNeeded(package, state) || (state?.TemplateSummary is not { Count: > 0 } && GraphicsBuiltInTemplates.NeedsCatalog(original))) return new(false, GraphicsShowFileWords.CoreNeeded, null, null);
        if (state is { TemplatesComplete: false }) return new(false, GraphicsShowFileWords.CatalogLoading, null, null);
        if (expectedShowRevision is not null && !string.Equals(ShowRevision(original), expectedShowRevision, StringComparison.Ordinal))
            return new(false, GraphicsShowFileWords.ShowChanged, null, null);
        var cached = CachedAssets(out var cachedBytes);
        var plan = GraphicsShowImportPlanner.Plan(package, new(original, state?.Templates ?? [], _scenes(), _hex6, cached), choices);
        if (plan.Blocking.Count > 0 || plan.Result is null)
            return new(false, plan.Blocking.Count > 0 ? string.Join(" ", plan.Blocking) : GraphicsShowFileWords.Unreadable, null, plan);
        if (plan.Changes == 0) return new(true, GraphicsShowFileWords.NothingToImport, null, plan);

        // 2. The image store: the planner judged the file count; the bytes are judged here.
        var fresh = plan.AssetsToStage.Where(a => !cached.Contains(a, StringComparer.Ordinal)).ToList();
        var freshBytes = package.Manifest.Entries.Where(e => fresh.Contains(e.Path, StringComparer.Ordinal)).Sum(e => e.Bytes);
        if (fresh.Count > 0 && cached.Count + fresh.Count > GraphicsShowImportPlanner.AssetCacheLimit)
            return new(false, GraphicsShowFileWords.CacheFull(cached.Count + fresh.Count), null, plan);
        if (fresh.Count > 0 && cachedBytes + freshBytes > _cacheByteLimit)
            return new(false, GraphicsShowFileWords.CacheBytesFull(_cacheByteLimit, cachedBytes + freshBytes), null, plan);

        // 3. Backup, before anything is written to the show.
        string backupFile;
        string backupPath;
        try
        {
            var whole = WithRoots(GraphicsShowExport.Select(original, new GraphicsShowExportOptions("Before import", null), Context(state)));
            if (whole.Refusal is { } refusal) throw new InvalidDataException(refusal);
            var folder = Path.Combine(_library.GraphicsFolder, "backups");
            Directory.CreateDirectory(folder);
            var stamp = _now().DateTime;
            var stem = Path.Combine(folder, $"before-import-{stamp:yyyyMMdd-HHmmss}");
            backupPath = stem + GraphicsShowPackageFormat.Extension;
            for (var n = 2; File.Exists(backupPath); n++) backupPath = $"{stem}-{n}{GraphicsShowPackageFormat.Extension}";
            await GraphicsShowPackageWriter.WriteAsync(whole, backupPath, false, ct);
            await _library.BackupDocumentAsync(stamp);
            backupFile = Path.GetFileName(backupPath);
        }
        catch (Exception ex) when (Honest(ex)) { return new(false, GraphicsShowFileWords.BackupFailed(ex.Message), null, plan); }

        // 4. Stage the images, content-addressed under the session image folder.
        var root = _assetRoot();
        try { await GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, plan.AssetsToStage, root, ct); }
        catch (GraphicsShowPackageException ex) { return new(false, ex.Message, backupPath, plan); }
        catch (Exception ex) when (Honest(ex)) { return new(false, GraphicsShowFileWords.CouldNotWrite(ex.Message), backupPath, plan); }

        // 5. Every design and pinned template the import added resolves its images from the image folder; then the one save.
        var result = FillPackageRoots(original, plan.Result, root);
        var message = GraphicsShowFileWords.Imported(plan.Changes, backupFile);
        if (!await _library.SaveImportedAsync(original, result, message)) return new(false, _library.Status, backupPath, plan);

        // 6. After the save, never undoing it: install designs, refresh Preview's palette, send slot settings. No trigger, no Program update.
        // The import is saved, so nothing that goes wrong here may escape (the UI awaits this from an event handler): every non-fatal failure is
        // reported after the success line instead.
        var problems = new List<string>();
        try { var installed = await _designs.EnsureInstalledForPlaylistAsync(); if (!installed.Ok) problems.Add(installed.Message); }
        catch (Exception ex) when (!Fatal(ex)) { problems.Add(GraphicsShowFileWords.AfterSave(ex.Message)); }
        try
        {
            if (plan.Palette is { Choice: "replace", Status: "different" })
            {
                var refreshed = await _playout.RefreshPaletteAsync();
                if (!refreshed.Accepted) problems.Add(refreshed.Reason);
            }
            if (plan.SlotSettings is { Choice: "replace", Status: "different" })
            {
                var configured = await _playout.ConfigureSlotsAsync(_library.Document.SlotSettings ?? new GraphicsSlotSettings());
                if (!configured.Accepted) problems.Add(configured.Reason);
            }
        }
        catch (Exception ex) when (!Fatal(ex)) { problems.Add(GraphicsShowFileWords.AfterSave(ex.Message)); }
        return new(true, problems.Count == 0 ? message : message + " " + string.Join(" ", problems), backupPath, plan);
    }

    /// <summary>The planner leaves PackageRoot empty on what it adds. Only the designs and pins that are new to the show (a new template id or
    /// version) get the image folder as their root; existing ones are left exactly as they were.</summary>
    internal static GraphicsShowDocument FillPackageRoots(GraphicsShowDocument original, GraphicsShowDocument planned, string assetRoot)
    {
        var oldDesigns = original.Designs.Select(d => (d.TemplateId, d.TemplateVersion)).ToHashSet();
        var oldPins = original.Templates.Select(t => (t.TemplateId, t.TemplateVersion)).ToHashSet();
        return planned with
        {
            Designs = planned.Designs.Select(d => !oldDesigns.Contains((d.TemplateId, d.TemplateVersion)) && string.IsNullOrEmpty(d.PackageRoot) ? d with { PackageRoot = assetRoot } : d).ToArray(),
            Templates = planned.Templates.Select(t => !oldPins.Contains((t.TemplateId, t.TemplateVersion)) && string.IsNullOrEmpty(t.PackageRoot) ? t with { PackageRoot = assetRoot } : t).ToArray(),
        };
    }
}
