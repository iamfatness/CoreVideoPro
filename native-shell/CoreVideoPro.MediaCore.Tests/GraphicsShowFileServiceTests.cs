using System.Security.Cryptography;
using System.Text.Json;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>P5 Task 5: the show graphics file service. Everything runs in a temp directory: the document, the graphics folder and the image folder are all
/// injected, so no test reads or writes the owner's data. The fake core records every command, so "Program untouched" is checked on the wire.</summary>
public sealed class GraphicsShowFileServiceTests : IDisposable
{
    private readonly string _dir = Path.Combine(Path.GetTempPath(), "cvp-showfile-" + Guid.NewGuid().ToString("N"));
    private string Folder => Path.Combine(_dir, "graphics");
    private string Doc => Path.Combine(Folder, "show.json");
    private string AssetRoot => Path.Combine(_dir, "assetroot");
    private string Src => Path.Combine(_dir, "src");
    private static readonly JsonSerializerOptions Web = new(JsonSerializerDefaults.Web);
    private readonly List<(string Action, JsonElement Body)> _commands = [];
    private DateTime _utc = new(2026, 11, 29, 12, 0, 0, DateTimeKind.Utc);
    private DateTimeOffset _clock = new(2026, 11, 29, 14, 5, 6, TimeSpan.Zero);
    private int _hex;
    private int _packages;
    private GraphicsShowFileService _service = null!;
    private Func<NativeGraphicsState?>? _observeHook;
    private int _catalogWaits;
    private Action? _nowHook;

    public GraphicsShowFileServiceTests() { Directory.CreateDirectory(_dir); Directory.CreateDirectory(Folder); }
    public void Dispose() { try { Directory.Delete(_dir, true); } catch { } }

    private static readonly byte[] PngA = [137, 80, 78, 71, 1, 2, 3, 4, 5, 6, 7, 8];
    private static readonly byte[] PngB = [137, 80, 78, 71, 9, 9, 9, 9, 9, 9, 9, 9];
    private static string Sha(byte[] bytes) => Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
    private static JsonElement Json(string text) => JsonDocument.Parse(text).RootElement.Clone();

    private static NativeGraphicsTemplate Template(string id, int version = 1) => new()
    {
        TemplateId = id, TemplateVersion = version, Name = id, Family = "title", Runtime = "declarative", ManifestHash = new string('a', 64),
        Definition = JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = version }),
        Fields = [new() { Id = "heading", Type = "string", Default = JsonSerializer.SerializeToElement("") }, new() { Id = "subtitle", Type = "string", Default = JsonSerializer.SerializeToElement("") }],
    };

    private NativeGraphicsState _state = new()
    {
        CoreEpoch = "core-a", SchemaVersion = 1,
        // The built-ins exactly as a real core lists them (final review C2), plus the design the source show uses.
        Templates = [.. GraphicsWireCatalog.Core(), Template("design-title-aaaaaa")],
    };

    /// <summary>The fake core's image pool: like the real core, an install with no package root resolves images only from here (the curated logo ships in it).</summary>
    private readonly HashSet<string> _corePool = new(StringComparer.Ordinal) { GraphicsWireCatalog.LogoSha };

    private Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken _)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone();
        lock (_commands) _commands.Add((action, input));
        if (_throwOn?.Invoke(action, body) is { } thrown) throw thrown;
        var id = input.TryGetProperty("instanceId", out var raw) ? raw.GetString()! : ""; long revision = 1;
        NativeGraphicsInstance[] Map(Func<NativeGraphicsInstance, NativeGraphicsInstance> change) => _state.Instances.Select(i => i.InstanceId == id ? change(i) : i).ToArray();
        switch (action)
        {
            case "graphics.instance.create":
                _state = _state with { Instances = [.. _state.Instances, new() { InstanceId = id, Revision = 1, TemplateId = input.GetProperty("templateId").GetString()!, TemplateVersion = input.GetProperty("templateVersion").GetInt32(),
                    Animations = JsonSerializer.Deserialize<NativeGraphicsAnimations>(input.GetProperty("animations"), Web)!,
                    Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Web)!,
                    Palette = input.TryGetProperty("palette", out var created) && created.ValueKind == JsonValueKind.Object ? created.Clone() : null }] };
                break;
            case "graphics.instance.update":
                revision = _state.Instances.Single(i => i.InstanceId == id).Revision + 1;
                _state = _state with { Instances = Map(i => i with { Revision = revision, Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Web)!,
                    Palette = input.TryGetProperty("palette", out var p) ? (p.ValueKind == JsonValueKind.Object ? p.Clone() : null) : i.Palette }) };
                break;
            case "graphics.instance.cue":
                _state = _state with { Instances = Map(i => i with { CueRevision = input.GetProperty("expectedRevision").GetInt64(), Cued = true, CueFields = i.Fields, CuePalette = i.Palette }) };
                break;
            case "graphics.instance.trigger":
                if (input.GetProperty("action").GetString() == "show")
                    _state = _state with { Instances = Map(i => i with { ProgramRevision = i.CueRevision, ProgramFields = i.CueFields, ProgramPalette = i.CuePalette, Visibility = "visible",
                        ProgramTemplateVersion = i.TemplateVersion, ProgramAnimations = i.Animations, ProgramStyle = i.Style, ProgramPlacement = i.Placement, ProgramImage = i.Image,
                        CueRevision = 0, Cued = false, CueFields = null, CuePalette = null }) };
                break;
            case "graphics.template.install":
            {
                // The real core's rule (GraphicsTemplateRegistry::prepare): with an empty package root every required image must already be in the
                // asset pool, else graphics-package-root-required; with a root, every image is read from it.
                var manifest = JsonDocument.Parse(input.GetProperty("manifest").GetString()!).RootElement;
                var root = input.TryGetProperty("packageRoot", out var r) ? r.GetString() ?? "" : "";
                var requestId = input.GetProperty("requestId").GetString()!;
                string? failure = null; var shas = new List<string>();
                if (manifest.TryGetProperty("assets", out var assets))
                    foreach (var asset in assets.EnumerateArray())
                    {
                        var sha = asset.GetProperty("sha256").GetString()!;
                        var optional = asset.TryGetProperty("optional", out var o) && o.GetBoolean();
                        if (root.Length == 0) { if (!_corePool.Contains(sha) && !optional) { failure = "graphics-package-root-required"; break; } }
                        else if (!File.Exists(Path.Combine(root, asset.GetProperty("file").GetString()!))) { failure = "graphics-asset-read-failed"; break; }
                        shas.Add(sha);
                    }
                if (failure is not null)
                    _state = _state with { TemplateInstalls = [.. _state.TemplateInstalls, new() { ClientId = "x", RequestId = requestId, State = "failed", Reason = failure }] };
                else
                {
                    foreach (var sha in shas) _corePool.Add(sha);
                    _state = _state with { Templates = [.. _state.Templates, Template(manifest.GetProperty("templateId").GetString()!, manifest.GetProperty("templateVersion").GetInt32())] };
                }
                break;
            }
        }
        return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "accepted" });
    }

    private long _cacheByteLimit = GraphicsShowFileService.DefaultCacheByteLimit;
    private Func<string, string, Exception?>? _throwOn;

    private (GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Playout) Build(Dictionary<string, string>? scenes = null)
    {
        var session = new GraphicsWorkspaceSession(Invoke, () => _state, AssetRoot); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Doc), session);
        Func<NativeGraphicsState?> observe = () => _observeHook is { } hook ? hook() : _state;
        var designs = new GraphicsDesignService(library, Invoke, observe, (_, _) => Task.CompletedTask, () => _utc, () => "abc123");
        var playout = new GraphicsPlayoutService(library, Invoke, observe, (span, _) => { _utc += span; return Task.CompletedTask; }, () => _utc);
        _service = new GraphicsShowFileService(library, designs, playout, () => AssetRoot, observe, () => scenes ?? new Dictionary<string, string>(),
            "1.2.3", () => { _nowHook?.Invoke(); return _clock; }, () => (++_hex).ToString("x6"), _cacheByteLimit,
            (_, _) => { _catalogWaits++; return Task.CompletedTask; });
        return (library, playout);
    }

    private async Task SaveTarget(GraphicsShowDocument document) => await new GraphicsDocumentStore(Doc).SaveAsync(document);

    private static GraphicsPlaylistRow Row(string id, string name, string template = "centered-title", string heading = "Hello") => new()
    {
        Id = id, Kind = GraphicsPlaylistRow.Title, Name = name, TemplateId = template, TemplateVersion = 1,
        Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement(heading) },
    };

    private GraphicsDesign SourceDesign(string marker, byte[] png, string font = "Segoe UI")
    {
        var sha = Sha(png); var file = $"assets/{sha}.png";
        Directory.CreateDirectory(Path.Combine(Src, "assets")); File.WriteAllBytes(Path.Combine(Src, file), png);
        return new GraphicsDesign("d-look", "Title look", "title", "design-title-aaaaaa", 1,
            Json("{\"templateId\":\"design-title-aaaaaa\",\"templateVersion\":1,\"marker\":\"" + marker + "\",\"layers\":[{\"font\":\"" + font + "\"}],\"assets\":[{\"id\":\"logo\",\"file\":\"" + file + "\",\"sha256\":\"" + sha + "\"}]}"),
            [new GraphicsDesignAsset("image-1", sha, file)], DateTimeOffset.UnixEpoch) { PackageRoot = Src };
    }

    /// <summary>A source show: one title row that uses a design with one image, a new palette and new slot settings.</summary>
    private GraphicsShowDocument SourceShow(string heading = "New text", string marker = "b", byte[]? png = null) => new()
    {
        Playlist = [Row("title", "Show title", "design-title-aaaaaa", heading)],
        Designs = [SourceDesign(marker, png ?? PngA)],
        Palette = GraphicsPalette.Default.With(GraphicsPalette.Primary, "#102030FF"),
        SlotSettings = new GraphicsSlotSettings { LowerThirdSuspendsTileNames = false },
    };

    private async Task<(string Path, string Sha)> Package(GraphicsShowDocument source, GraphicsShowExportOptions? options = null)
    {
        var context = new GraphicsShowExportContext(GraphicsWireCatalog.Core(), [], new Dictionary<string, string>(), GraphicsPalette.Default, "1.2.3", _clock);
        var plan = GraphicsShowExport.Select(source, options ?? new GraphicsShowExportOptions("Test show", null), context);
        Assert.Null(plan.Refusal);
        var path = Path.Combine(_dir, $"pkg-{++_packages}.cvpgraphics");
        await GraphicsShowPackageWriter.WriteAsync(plan, path, false);
        return (path, (await GraphicsShowPackageReader.ReadAsync(path)).PackageSha256);
    }

    private string[] Listing() => Directory.Exists(_dir)
        ? Directory.GetFiles(_dir, "*", SearchOption.AllDirectories).Where(f => !f.StartsWith(Src, StringComparison.Ordinal) && !Path.GetFileName(f).StartsWith("pkg-", StringComparison.Ordinal))
            .Select(f => f + ":" + new FileInfo(f).Length).Order(StringComparer.Ordinal).ToArray() : [];
    private (string Action, JsonElement Body)[] Commands { get { lock (_commands) return [.. _commands]; } }

    // ------------------------------------------------------------------ F.0 fix I1: the catalog still filling

    /// <summary>What an opted-in core's state looks like while the shell is still fetching rows: the summary lists every template, the
    /// full rows published so far are only <paramref name="visible"/>, and the catalog is not complete.</summary>
    private NativeGraphicsState Filling(params string[] visible) =>
        _state with { Templates = _state.Templates.Where(t => visible.Contains(t.TemplateId)).ToArray(), TemplateSummary = _state.Templates, TemplatesComplete = false };

    private static GraphicsShowDocument PinnedBuiltInShow() => new()
    {
        Playlist = [Row("a", "Alpha")],
        // An ordinary playlist save pins every installed template it sees, the curated centered-title included.
        Templates = [new GraphicsSavedTemplate("centered-title", 1, new string('c', 64), Json("{\"templateId\":\"centered-title\",\"templateVersion\":1}"))],
    };

    [Fact]
    public async Task ExportWhileTheCatalogFillsWaitsThenReferencesTheBuiltInNeverCopiesItsPin()
    {
        await SaveTarget(PinnedBuiltInShow());
        Build();
        _observeHook = () => _catalogWaits < 3 ? Filling("compact-solid") : _state;
        var plan = await _service.PlanExportAsync(new GraphicsShowExportOptions("Filling", null));
        Assert.Null(plan.Refusal);
        Assert.Equal(3, _catalogWaits);
        Assert.Contains(plan.Manifest.BuiltInTemplates, t => t.TemplateId == "centered-title");
        Assert.DoesNotContain(plan.Content.Templates, t => t.TemplateId == "centered-title");
    }

    [Fact]
    public async Task ExportWhileTheCatalogIsStillFillingAfterTheWaitSaysSoNeverTemplateGoneOrAPinCopy()
    {
        await SaveTarget(PinnedBuiltInShow());
        Build();
        _observeHook = () => Filling("compact-solid");
        var result = await _service.ExportAsync(new GraphicsShowExportOptions("Filling", null), null, false, false);
        Assert.False(result.Ok);
        Assert.Equal(GraphicsShowFileWords.CatalogLoading, result.Message);
        Assert.Equal(40, _catalogWaits);  // 2 s in 50 ms steps, then the honest refusal
        Assert.False(Directory.Exists(_service.ExportsFolder) && Directory.EnumerateFiles(_service.ExportsFolder).Any());
        var noPins = new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] };
        await SaveTarget(noPins);
        Build();
        _observeHook = () => Filling("compact-solid");
        Assert.Equal(GraphicsShowFileWords.CatalogLoading, (await _service.ExportAsync(new GraphicsShowExportOptions("Filling", null), null, false, false)).Message);
    }

    [Fact]
    public async Task ImportPreviewWhileTheCatalogFillsNeverReportsAFalseNeedsPack()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        var (path, _) = await Package(new GraphicsShowDocument { Playlist = [Row("n", "New")] }); // references the built-in centered-title
        _observeHook = () => Filling("compact-solid");
        var loading = await _service.PreviewAsync(path, null);
        Assert.False(loading.Ok);
        Assert.Equal(GraphicsShowFileWords.CatalogLoading, loading.Message);
        Assert.Null(loading.Plan);
        _catalogWaits = 0;
        _observeHook = () => _catalogWaits < 2 ? Filling("compact-solid") : _state;
        var ready = await _service.PreviewAsync(path, null);
        Assert.True(ready.Ok, ready.Message);
        Assert.Empty(ready.Plan!.Blocking);
    }

    // ------------------------------------------------------------------ export

    [Fact]
    public async Task ExportWritesToTheGraphicsFolderExportsByDefault()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        var result = await _service.ExportAsync(new GraphicsShowExportOptions("My Show", null), null, false, false);
        Assert.True(result.Ok, result.Message);
        Assert.Equal(Path.Combine(Folder, "exports", "My Show-20261129-140506.cvpgraphics"), result.Path);
        // The temp dir itself lives under %LOCALAPPDATA%\Temp on Windows, so the check is against the app's own data folder.
        Assert.False(result.Path!.StartsWith(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "CoreVideoPro"), StringComparison.OrdinalIgnoreCase));
        Assert.StartsWith(_dir, result.Path, StringComparison.OrdinalIgnoreCase);
        Assert.True(File.Exists(result.Path));
        Assert.Equal(GraphicsShowFileWords.Exported((await GraphicsShowPackageReader.ReadAsync(result.Path)).Manifest.Items.Count, "My Show-20261129-140506.cvpgraphics"), result.Message);
        Assert.False(_service.Busy);
    }

    [Fact]
    public async Task ExportWithLeftOutFontRefusesUntilWithoutFonts()
    {
        await SaveTarget(SourceShow() with { Playlist = [Row("title", "Show title", "design-title-aaaaaa")], Designs = [SourceDesign("b", PngA, "Zapfino Custom")] });
        Build();
        var refused = await _service.ExportAsync(new GraphicsShowExportOptions("Fonts", null), null, false, false);
        Assert.False(refused.Ok);
        Assert.Equal(GraphicsShowFileWords.FontsLeftOut("Zapfino Custom"), refused.Message);
        Assert.Equal("Zapfino Custom", Assert.Single(refused.FontsLeftOut).Family);
        Assert.False(Directory.Exists(Path.Combine(Folder, "exports")) && Directory.GetFiles(Path.Combine(Folder, "exports")).Length > 0);
        var ok = await _service.ExportAsync(new GraphicsShowExportOptions("Fonts", null), null, false, true);
        Assert.True(ok.Ok, ok.Message);
        Assert.True(File.Exists(ok.Path));
        Assert.Contains(ok.FontsLeftOut, f => f.Family == "Zapfino Custom");
    }

    [Fact]
    public async Task ExportFailuresAreHonestMessagesNotExceptions()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        var first = await _service.ExportAsync(new GraphicsShowExportOptions("X", null), Path.Combine(_dir, "x.cvpgraphics"), false, false);
        Assert.True(first.Ok, first.Message);
        var clash = await _service.ExportAsync(new GraphicsShowExportOptions("X", null), Path.Combine(_dir, "x.cvpgraphics"), false, false);
        Assert.False(clash.Ok);
        Assert.NotEmpty(clash.Message);
        var blocked = await _service.ExportAsync(new GraphicsShowExportOptions("X", null), Path.Combine(_dir, "x.cvpgraphics", "inside.cvpgraphics"), false, false);
        Assert.False(blocked.Ok);
        var missingRow = await _service.ExportAsync(new GraphicsShowExportOptions("X", ["nope"]), null, false, false);
        Assert.False(missingRow.Ok);
        Assert.Equal(GraphicsShowFileWords.RowMissing("nope"), missingRow.Message);
        Assert.False(_service.Busy);
    }

    // ------------------------------------------------------------------ preview

    [Fact]
    public async Task PreviewNeverWrites()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        var (path, _) = await Package(SourceShow());
        var before = Listing(); var bytes = File.ReadAllBytes(Doc);
        var preview = await _service.PreviewAsync(path, null);
        Assert.True(preview.Ok, preview.Message);
        Assert.NotNull(preview.Plan);
        Assert.Null(preview.BackupPath);
        Assert.Equal(before, Listing());
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
        Assert.False(Directory.Exists(AssetRoot));
        Assert.Empty(Commands);
    }

    [Fact]
    public async Task PreviewWithoutCatalogRefusesWhenPacksAreReferenced()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        var (path, _) = await Package(new GraphicsShowDocument { Playlist = [Row("n", "New")] }); // references the built-in centered-title
        _observeHook = () => null;
        var down = await _service.PreviewAsync(path, null);
        Assert.False(down.Ok);
        Assert.Equal(GraphicsShowFileWords.CoreNeeded, down.Message);
        Assert.Null(down.Plan);
        _observeHook = () => _state with { Templates = [] };
        Assert.Equal(GraphicsShowFileWords.CoreNeeded, (await _service.PreviewAsync(path, null)).Message);
        _observeHook = null;
        Assert.True((await _service.PreviewAsync(path, null)).Ok);
    }

    [Fact]
    public async Task PreviewOfDamagedFileIsRefusedByName()
    {
        Build();
        var bad = Path.Combine(_dir, "bad.cvpgraphics"); File.WriteAllText(bad, "not a zip");
        var result = await _service.PreviewAsync(bad, null);
        Assert.False(result.Ok);
        Assert.Null(result.Plan);
        Assert.NotEmpty(result.Message);
    }

    // ------------------------------------------------------------------ apply

    [Fact]
    public async Task ApplyWritesBackupFirstThenSavesOnce()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        var original = File.ReadAllBytes(Doc);
        var (library, _) = Build();
        var (path, hash) = await Package(SourceShow());
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.True(result.Ok, result.Message);

        var backup = Assert.Single(Directory.GetFiles(Path.Combine(Folder, "backups"), "before-import-*.cvpgraphics"));
        Assert.Equal(result.BackupPath, backup);
        Assert.Equal("before-import-20261129-140506.cvpgraphics", Path.GetFileName(backup));
        var backedUp = await GraphicsShowPackageReader.ReadAsync(backup);
        Assert.Equal(["Alpha"], backedUp.Content.Rows.Select(r => r.Name));
        var raw = Assert.Single(Directory.GetFiles(Folder, "show.json.import-*.bak"));
        Assert.Equal(original, File.ReadAllBytes(raw));
        // One save: the document's own .bak (File.Replace) still holds the pre-import bytes.
        Assert.Equal(original, File.ReadAllBytes(Doc + ".bak"));

        Assert.Equal(["Alpha", "Show title"], library.Document.Playlist.Select(r => r.Name).Order());
        var reloaded = (await new GraphicsDocumentStore(Doc).LoadAsync()).Document;
        Assert.Equal(["Alpha", "Show title"], reloaded.Playlist.Select(r => r.Name).Order());
        Assert.Equal(GraphicsShowFileWords.Imported(result.Plan!.Changes, "before-import-20261129-140506.cvpgraphics"), result.Message.Split(" graphics on air")[0] + " graphics on air keep their content until you press Update.");
        Assert.Contains("Backup saved as before-import-20261129-140506.cvpgraphics. Nothing on Program changed; graphics on air keep their content until you press Update.", result.Message);
    }

    [Fact]
    public async Task EveryAddedDesignAndTemplateResolvesItsAssetsAfterApply()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        var (library, _) = Build();
        var pinSha = Sha(PngB); var pinFile = $"assets/{pinSha}.png";
        Directory.CreateDirectory(Path.Combine(Src, "assets")); File.WriteAllBytes(Path.Combine(Src, pinFile), PngB);
        var pinDefinition = Json("{\"templateId\":\"custom-badge\",\"templateVersion\":1,\"assets\":[{\"id\":\"b\",\"file\":\"" + pinFile + "\",\"sha256\":\"" + pinSha + "\"}]}");
        var source = SourceShow() with
        {
            Playlist = [Row("title", "Show title", "design-title-aaaaaa"), Row("badge", "Badge", "custom-badge")],
            Templates = [new GraphicsSavedTemplate("custom-badge", 1, new string('c', 64), pinDefinition, Src)],
        };
        var (path, hash) = await Package(source);
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.True(result.Ok, result.Message);

        var design = Assert.Single(library.Document.Designs);
        var pin = Assert.Single(library.Document.Templates);
        Assert.Equal(AssetRoot, design.PackageRoot);
        Assert.Equal(AssetRoot, pin.PackageRoot);
        foreach (var (definition, root) in new[] { (design.Definition, design.PackageRoot!), (pin.Definition, pin.PackageRoot) })
            foreach (var asset in definition.GetProperty("assets").EnumerateArray())
                Assert.True(File.Exists(Path.Combine(root, asset.GetProperty("file").GetString()!)), asset.GetProperty("file").GetString());
        foreach (var asset in design.Assets) Assert.True(File.Exists(Path.Combine(design.PackageRoot!, asset.RelativePath)));
        Assert.Equal(2, Directory.GetFiles(Path.Combine(AssetRoot, "assets")).Length);
    }

    [Fact]
    public async Task ImportWhileOnAirChangesNothingOnProgram()
    {
        var targetRow = Row("title", "Show title", "design-title-aaaaaa", "Hello");
        await SaveTarget(new GraphicsShowDocument
        {
            Playlist = [targetRow],
            Designs = [new GraphicsDesign("d-look", "Title look", "title", "design-title-aaaaaa", 1,
                Json("{\"templateId\":\"design-title-aaaaaa\",\"templateVersion\":1,\"marker\":\"a\",\"layers\":[]}"), [], DateTimeOffset.UnixEpoch)],
        });
        var (library, playout) = Build();
        await library.LoadAsync();
        Assert.True((await playout.PlayInAsync(GraphicsPlayoutService.EntryFor(library.Document.Playlist.Single()))).Accepted);
        Assert.Contains(_state.Instances, i => i.Visibility == "visible" && i.ProgramRevision > 0);
        Assert.False(playout.RowDirtyOnAir("title"));

        var (path, hash) = await Package(SourceShow("Replaced text"));
        var choices = new GraphicsShowImportChoices
        {
            Items = new Dictionary<string, string> { ["row:title"] = "replace", ["design:d-look"] = "replace" },
            Palette = "replace",
        };
        var preview = await _service.PreviewAsync(path, choices);
        Assert.True(preview.Ok, preview.Message);
        lock (_commands) _commands.Clear();
        var result = await _service.ApplyAsync(path, hash, choices);
        Assert.True(result.Ok, result.Message);

        Assert.Equal("Replaced text", library.Document.Playlist.Single().Fields!["heading"].GetString());
        Assert.Equal(2, library.Document.Designs.Single().TemplateVersion);
        Assert.Equal(2, library.Document.Playlist.Single().TemplateVersion);
        Assert.Equal("#102030FF", library.Document.Palette!.Colors[GraphicsPalette.Primary], ignoreCase: true);
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.trigger");
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.palette.updateOnAir");
        Assert.DoesNotContain(Commands, c => c.Body.GetRawText().Replace(" ", "").Contains("\"target\":\"program\"", StringComparison.Ordinal));
        Assert.True(playout.RowDirtyOnAir("title") || playout.RowDesignChangedOnAir("title"));
        // Program still shows what it showed.
        var instance = _state.Instances.Single();
        Assert.Equal("Hello", instance.ProgramFields!.AdditionalFields!["heading"].GetString());
    }

    [Fact]
    public async Task SecondApplyOfSameFileAddsNothing()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        var (path, hash) = await Package(SourceShow());
        Assert.True((await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices())).Ok);
        var documentAfterFirst = File.ReadAllBytes(Doc);
        var assetsAfterFirst = Directory.GetFiles(Path.Combine(AssetRoot, "assets")).Select(f => f + ":" + new FileInfo(f).Length).Order().ToArray();
        var backupsAfterFirst = Directory.GetFiles(Path.Combine(Folder, "backups")).Length;

        var preview = await _service.PreviewAsync(path, null);
        Assert.True(preview.Ok, preview.Message);
        Assert.All(preview.Plan!.Items, i => { Assert.Equal("same-content", i.Status); Assert.Equal("skip", i.Choice); });
        Assert.Equal(0, preview.Plan.Changes);
        var second = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.True(second.Ok, second.Message);
        Assert.Equal(documentAfterFirst, File.ReadAllBytes(Doc));
        Assert.Equal(assetsAfterFirst, Directory.GetFiles(Path.Combine(AssetRoot, "assets")).Select(f => f + ":" + new FileInfo(f).Length).Order().ToArray());
        Assert.Equal(backupsAfterFirst, Directory.GetFiles(Path.Combine(Folder, "backups")).Length);
    }

    [Fact]
    public async Task FileSwappedAfterPreviewIsRefusedAndNothingWritten()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        var (path, hash) = await Package(SourceShow());
        var preview = await _service.PreviewAsync(path, null);
        Assert.True(preview.Ok);
        var (other, _) = await Package(SourceShow("Different text", "c", PngB));
        File.Copy(other, path, true);
        var before = Listing(); var bytes = File.ReadAllBytes(Doc);
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.False(result.Ok);
        Assert.Equal(GraphicsShowFileWords.FileChanged, result.Message);
        Assert.Null(result.BackupPath);
        Assert.Equal(before, Listing());
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
        Assert.False(Directory.Exists(Path.Combine(Folder, "backups")));
        Assert.False(Directory.Exists(AssetRoot));
    }

    [Fact]
    public async Task DamagedAfterPreviewIsRefusedWhole()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        var (path, hash) = await Package(SourceShow());
        Assert.True((await _service.PreviewAsync(path, null)).Ok);
        var damaged = File.ReadAllBytes(path); damaged[damaged.Length / 2] ^= 0xFF; File.WriteAllBytes(path, damaged);
        var before = Listing(); var bytes = File.ReadAllBytes(Doc);
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.False(result.Ok);
        Assert.NotEmpty(result.Message);
        Assert.Equal(before, Listing());
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
        Assert.False(Directory.Exists(Path.Combine(Folder, "backups")));
        Assert.False(Directory.Exists(AssetRoot));
    }

    [Fact]
    public async Task FullAssetCacheRefusesBeforeBackup()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        Directory.CreateDirectory(Path.Combine(AssetRoot, "assets"));
        for (var i = 0; i < 256; i++) File.WriteAllBytes(Path.Combine(AssetRoot, "assets", $"old-{i}.bin"), [1]);
        var (path, hash) = await Package(SourceShow());
        var before = Listing(); var bytes = File.ReadAllBytes(Doc);
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.False(result.Ok);
        Assert.Contains("The image store holds 256 files; this import needs 257.", result.Message);
        Assert.Equal(GraphicsShowFileWords.CacheFull(257), "The image store holds 256 files; this import needs 257.");
        Assert.NotNull(result.Plan);
        Assert.False(Directory.Exists(Path.Combine(Folder, "backups")));
        Assert.Equal(before, Listing());
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
    }

    [Fact]
    public async Task BackupFailureImportsNothing()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        File.WriteAllText(Path.Combine(Folder, "backups"), "a file where the folder should be");
        var (path, hash) = await Package(SourceShow());
        var bytes = File.ReadAllBytes(Doc);
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.False(result.Ok);
        Assert.StartsWith("Couldn't save a backup (", result.Message);
        Assert.EndsWith("). Nothing was imported.", result.Message);
        Assert.Null(result.BackupPath);
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
        Assert.Empty(Directory.GetFiles(Folder).Select(f => Path.GetFileName(f)).Where(n => n != "show.json" && n != "backups"));
        Assert.False(Directory.Exists(AssetRoot));
    }

    [Fact]
    public async Task CleanProfileImportBacksUpTheEmptyShowFirst()
    {
        var (library, _) = Build();
        Assert.False(File.Exists(Doc));
        var (path, hash) = await Package(new GraphicsShowDocument { Playlist = [Row("n", "New")] });
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.True(result.Ok, result.Message);
        var raw = Assert.Single(Directory.GetFiles(Folder, "show.json.import-*.bak"));
        Assert.Empty((await new GraphicsDocumentStore(raw).LoadAsync()).Document.Playlist);
        Assert.Empty((await GraphicsShowPackageReader.ReadAsync(result.BackupPath!)).Content.Rows);
        Assert.Equal(["New"], library.Document.Playlist.Select(r => r.Name));
    }

    [Fact]
    public async Task ImportedFeedsArriveDisabledWithAddressNeededAndSignInNote()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        var (library, _) = Build();
        var feed = new GraphicsFeedDefinition("scores", "Scores", "custom-json", "https://api.example.com/scores?token=abc", "id", true, 15, 3) { CredentialReference = "0123456789abcdef0123456789abcdef" };
        var source = new GraphicsShowDocument
        {
            Playlist = [Row("d", "Delta") with { DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1) }],
            DataSources = [new GraphicsDataSource("scores", "Scores", 1, DateTimeOffset.UnixEpoch, new GraphicsLocalData([new("id", "text")], [new("a", ["a"])]))],
            Feeds = [feed],
        };
        var (path, hash) = await Package(source);
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.True(result.Ok, result.Message);
        Assert.Contains(GraphicsShowFileWords.AuthorizeFeed("Scores"), result.Plan!.Notes);
        Assert.Contains("Scores: " + GraphicsShowFileWords.AddressNeeded + ".", result.Plan.Notes);
        var imported = Assert.Single(library.Document.Feeds);
        Assert.False(imported.Enabled);
        Assert.Null(imported.CredentialReference);
        Assert.True(imported.AddressNeeded);
        Assert.DoesNotContain("0123456789abcdef", File.ReadAllText(Doc));
    }

    // ------------------------------------------------------------------ fix round 1

    [Fact]
    public async Task EditBetweenPreviewAndApplyIsRefused()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        var (library, _) = Build();
        var (path, hash) = await Package(SourceShow());
        var preview = await _service.PreviewAsync(path, null);
        Assert.True(preview.Ok, preview.Message);
        Assert.NotNull(preview.ShowRevision);
        Assert.True(await library.SavePlaylistAsync([Row("a", "Alpha renamed")]), library.Status);
        var bytes = File.ReadAllBytes(Doc);
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices(), preview.ShowRevision);
        Assert.False(result.Ok);
        Assert.Equal(GraphicsShowFileWords.ShowChanged, result.Message);
        Assert.Equal("The show changed while you were reviewing this import. Preview again.", result.Message);
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
        Assert.False(Directory.Exists(Path.Combine(Folder, "backups")));
        Assert.False(Directory.Exists(AssetRoot));
        // An unchanged show still applies with a fresh fingerprint.
        var fresh = await _service.PreviewAsync(path, null);
        Assert.True((await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices(), fresh.ShowRevision)).Ok);
    }

    [Fact]
    public async Task EditDuringApplyIsRefusedAndTheEditIsKept()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        var (library, _) = Build();
        var (path, hash) = await Package(SourceShow());
        var edited = false;
        // The backup stamp is read after the backups folder exists: an operator edit lands in the middle of the file awaits of apply.
        _nowHook = () =>
        {
            if (edited || !Directory.Exists(Path.Combine(Folder, "backups"))) return;
            edited = true;
            Assert.True(library.SavePlaylistAsync([Row("edit", "Edited during import")]).GetAwaiter().GetResult(), library.Status);
        };
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.True(edited);
        Assert.False(result.Ok);
        Assert.Equal(GraphicsShowFileWords.ShowChanged, result.Message);
        Assert.Equal(["Edited during import"], library.Document.Playlist.Select(r => r.Name));
        var reloaded = (await new GraphicsDocumentStore(Doc).LoadAsync()).Document;
        Assert.Equal(["Edited during import"], reloaded.Playlist.Select(r => r.Name));
    }

    [Fact]
    public async Task ImportReplacingOnlyTheDesignOfAnOnAirRowTurnsItAmberAndProgramWaits()
    {
        await SaveTarget(new GraphicsShowDocument
        {
            Playlist = [Row("title", "Show title", "design-title-aaaaaa", "Hello")],
            Designs = [new GraphicsDesign("d-look", "Title look", "title", "design-title-aaaaaa", 1,
                Json("{\"templateId\":\"design-title-aaaaaa\",\"templateVersion\":1,\"marker\":\"a\",\"layers\":[]}"), [], DateTimeOffset.UnixEpoch)],
        });
        var (library, playout) = Build();
        await library.LoadAsync();
        Assert.True((await playout.PlayInAsync(GraphicsPlayoutService.EntryFor(library.Document.Playlist.Single()))).Accepted);
        Assert.False(playout.RowDirtyOnAir("title"));
        Assert.False(playout.RowDesignChangedOnAir("title"));

        var (path, hash) = await Package(SourceShow("Hello"));   // same text; only the design differs
        var choices = new GraphicsShowImportChoices { Items = new Dictionary<string, string> { ["design:d-look"] = "replace", ["row:title"] = "skip" }, Palette = "keep", SlotSettings = "keep" };
        lock (_commands) _commands.Clear();
        var result = await _service.ApplyAsync(path, hash, choices);
        Assert.True(result.Ok, result.Message);

        Assert.Equal(2, library.Document.Playlist.Single().TemplateVersion);
        Assert.Equal("Hello", library.Document.Playlist.Single().Fields!["heading"].GetString());
        Assert.False(playout.RowDirtyOnAir("title"));              // no text or palette change
        Assert.True(playout.RowDesignChangedOnAir("title"));       // amber: Program still shows the old design
        Assert.Equal(1, _state.Instances.Single().ProgramTemplateVersion);
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.trigger");
        Assert.DoesNotContain(Commands, c => c.Body.GetRawText().Replace(" ", "").Contains("\"target\":\"program\"", StringComparison.Ordinal));
        // The existing Update path does not carry a design change to air silently: it says so and sends nothing to Program.
        var update = await playout.UpdateRowOnAirAsync("title");
        Assert.False(update.Accepted);
        Assert.Contains(GraphicsOperateWords.DesignChangedShowAgain, update.Reason);
        Assert.DoesNotContain(Commands, c => c.Body.GetRawText().Replace(" ", "").Contains("\"target\":\"program\"", StringComparison.Ordinal));
        Assert.Equal(1, _state.Instances.Single().ProgramTemplateVersion);
    }

    [Fact]
    public async Task CoreDownRefusesBeforeTheBackupWithTheHonestReason()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });   // a starter-style row on a built-in template
        Build();
        var (path, hash) = await Package(SourceShow());                                    // the package holds a design only
        var bytes = File.ReadAllBytes(Doc);
        foreach (var down in new Func<NativeGraphicsState?>[] { () => null, () => _state with { Templates = [] } })
        {
            _observeHook = down;
            var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
            Assert.False(result.Ok);
            Assert.Equal(GraphicsShowFileWords.CoreNeeded, result.Message);
            Assert.DoesNotContain("gone", result.Message, StringComparison.OrdinalIgnoreCase);
            Assert.DoesNotContain("backup", result.Message, StringComparison.OrdinalIgnoreCase);
        }
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
        Assert.False(Directory.Exists(Path.Combine(Folder, "backups")));
        Assert.False(Directory.Exists(AssetRoot));
        // A show with no built-in rows is not held up by a down core in the gate (designs and pins carry their own definitions).
        File.Delete(Doc); File.Delete(Doc + ".bak");
        await SaveTarget(new GraphicsShowDocument
        {
            Playlist = [Row("title", "Mine", "design-title-aaaaaa")],
            Designs = [new GraphicsDesign("d-mine", "Mine", "title", "design-title-aaaaaa", 1, Json("{\"templateId\":\"design-title-aaaaaa\",\"templateVersion\":1,\"layers\":[]}"), [], DateTimeOffset.UnixEpoch)],
        });
        Build(); _observeHook = () => null;
        Assert.NotEqual(GraphicsShowFileWords.CoreNeeded, (await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices())).Message);
    }

    // ------------------------------------------------------------------ concurrency

    [Fact]
    public async Task ConcurrentOperationsAreRefused()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        var (path, hash) = await Package(SourceShow());
        GraphicsShowImportResult? inner = null; GraphicsShowExportResult? innerExport = null; var busyDuring = false;
        _observeHook = () =>
        {
            _observeHook = null; // only the first call of the outer operation re-enters
            busyDuring = _service.Busy;
            inner = _service.ApplyAsync(path, hash, new GraphicsShowImportChoices()).GetAwaiter().GetResult();
            innerExport = _service.ExportAsync(new GraphicsShowExportOptions("X", null), null, false, false).GetAwaiter().GetResult();
            return _state;
        };
        var outer = await _service.ExportAsync(new GraphicsShowExportOptions("Outer", null), null, false, false);
        Assert.True(outer.Ok, outer.Message);
        Assert.True(busyDuring);
        Assert.False(inner!.Ok);
        Assert.Equal("A show graphics export or import is already running.", inner.Message);
        Assert.False(innerExport!.Ok);
        Assert.Equal(GraphicsShowFileWords.AlreadyRunning, innerExport.Message);
        Assert.False(_service.Busy);
        Assert.False(Directory.Exists(Path.Combine(Folder, "backups")));
        Assert.True((await _service.PreviewAsync(path, null)).Ok); // free again
    }

    // ------------------------------------------------------------------ the pieces under the service

    [Fact]
    public async Task BackupCopyNeverOverwritesAndNumbersCollisions()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        var store = new GraphicsDocumentStore(Doc);
        var now = new DateTime(2026, 11, 29, 14, 5, 6);
        var first = await store.BackupCopyAsync("import", now);
        var second = await store.BackupCopyAsync("import", now);
        var third = await store.BackupCopyAsync("import", now);
        Assert.Equal(Doc + ".import-20261129140506.bak", first);
        Assert.Equal(Doc + ".import-20261129140506-2.bak", second);
        Assert.Equal(Doc + ".import-20261129140506-3.bak", third);
        Assert.All(new[] { first, second, third }, f => Assert.Equal(File.ReadAllBytes(Doc), File.ReadAllBytes(f)));
        await Assert.ThrowsAsync<ArgumentException>(() => store.BackupCopyAsync("a/b", now));
        var blocker = Path.Combine(_dir, "blocker"); File.WriteAllText(blocker, "x");   // a file where the document's folder should be: the copy cannot be written
        await Assert.ThrowsAnyAsync<IOException>(() => new GraphicsDocumentStore(Path.Combine(blocker, "show.json")).BackupCopyAsync("import", now));
    }

    [Fact]
    public async Task GraphicsFolderIsTheDocumentsFolder()
    {
        var (library, _) = Build();
        Assert.Equal(Folder, library.GraphicsFolder);
        await library.LoadAsync();
        var session = new GraphicsWorkspaceSession(Invoke, () => _state, AssetRoot);
        Assert.Equal(AssetRoot, session.AssetRootPath);
    }

    // ------------------------------------------------------------------ final review fixes

    [Fact]
    public async Task CleanPcImportOfADesignWithImagesInstallsItFromTheImageFolder()
    {
        // A clean PC: the core has never seen the design or its image (only the curated logo is in its pool).
        _state = _state with { Templates = GraphicsWireCatalog.Core() };
        var (library, _) = Build();
        var (path, hash) = await Package(SourceShow());
        Assert.DoesNotContain(Sha(PngA), _corePool);
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.True(result.Ok, result.Message);
        Assert.DoesNotContain("graphics-package-root-required", result.Message);
        Assert.DoesNotContain("could not be installed", result.Message);
        var install = Assert.Single(Commands, c => c.Action == "graphics.template.install");
        Assert.Equal(AssetRoot, install.Body.GetProperty("packageRoot").GetString());
        Assert.Contains(_state.Templates, t => t.TemplateId == "design-title-aaaaaa" && t.TemplateVersion == 1);
        Assert.Equal(AssetRoot, Assert.Single(library.Document.Designs).PackageRoot);
    }

    [Fact]
    public async Task FakeCoreRefusesADesignImageItHasNeverSeenWithoutARoot()
    {
        // Guards the fake: it must be as strict as the real core, or the test above proves nothing.
        _state = _state with { Templates = GraphicsWireCatalog.Core() };
        Build();
        var manifest = "{\"templateId\":\"design-x-aaaaaa\",\"templateVersion\":1,\"assets\":[{\"id\":\"a\",\"file\":\"assets/" + Sha(PngB) + ".png\",\"sha256\":\"" + Sha(PngB) + "\"}]}";
        await Invoke("graphics.template.install", JsonSerializer.Serialize(new { manifest, packageRoot = "", requestId = "r1" }), default);
        Assert.Equal("graphics-package-root-required", Assert.Single(_state.TemplateInstalls, i => i.RequestId == "r1").Reason);
        Assert.DoesNotContain(_state.Templates, t => t.TemplateId == "design-x-aaaaaa");
    }

    /// <summary>The default starter show, built and saved the way the app does it: the Guest row on a compatibility preset and an ordinary save
    /// that pins the curated looks.</summary>
    private async Task<GraphicsWorkspaceLibrary> StarterShow()
    {
        var (library, _) = Build();
        var rows = GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarters.All[0], _state);
        Assert.True(await library.SavePlaylistAsync(rows, GraphicsWorkspaceLibrary.DefaultShotLayouts()), library.Status);
        Assert.Contains(library.Document.Playlist, r => r.TemplateId == "minimal-accent");
        Assert.Contains(library.Document.Templates, t => t.TemplateId == "centered-title");   // pinned by the ordinary save
        return library;
    }

    [Fact]
    public async Task TheDefaultStarterShowExportsReferencingEveryBuiltIn()
    {
        var library = await StarterShow();
        var export = await _service.ExportAsync(new GraphicsShowExportOptions("Starter", null), null, false, false);
        Assert.True(export.Ok, export.Message);
        var package = await GraphicsShowPackageReader.ReadAsync(export.Path!);
        Assert.Equal(["centered-title", "clock-panel", "corner-logo", "minimal-accent"], package.Manifest.BuiltInTemplates.Select(r => r.TemplateId).Order());
        Assert.Empty(package.Content.Templates);
        Assert.Equal(library.Document.Playlist.Select(r => r.Name), package.Content.Rows.Select(r => r.Name));

        // ...and imports into a clean profile.
        File.Delete(Doc); if (File.Exists(Doc + ".bak")) File.Delete(Doc + ".bak");
        var (clean, _) = Build();
        var imported = await _service.ApplyAsync(export.Path!, package.PackageSha256, new GraphicsShowImportChoices());
        Assert.True(imported.Ok, imported.Message);
        Assert.Equal(package.Content.Rows.Select(r => r.Name), clean.Document.Playlist.Select(r => r.Name));
    }

    [Fact]
    public async Task ImportIntoTheDefaultStarterShowBacksItUpAndApplies()
    {
        var library = await StarterShow();
        var (path, hash) = await Package(SourceShow());
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.True(result.Ok, result.Message);
        Assert.True(File.Exists(result.BackupPath));
        var backup = await GraphicsShowPackageReader.ReadAsync(result.BackupPath!);
        Assert.Contains(backup.Manifest.BuiltInTemplates, r => r.TemplateId == "minimal-accent");
        Assert.Contains(library.Document.Playlist, r => r.Name == "Show title (2)" && GraphicsDesignIds.IsDesignTemplateId(r.TemplateId));
    }

    [Fact]
    public async Task ExportWithTheCoreDownGivesTheCoreReason()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        foreach (var down in new Func<NativeGraphicsState?>[] { () => null, () => _state with { Templates = [] } })
        {
            _observeHook = down;
            var plan = await _service.PlanExportAsync(new GraphicsShowExportOptions("Down", null));
            Assert.Equal(GraphicsShowFileWords.CoreNeededForExport, plan.Refusal);
            var result = await _service.ExportAsync(new GraphicsShowExportOptions("Down", null), null, false, false);
            Assert.False(result.Ok);
            Assert.Equal(GraphicsShowFileWords.CoreNeededForExport, result.Message);
            Assert.DoesNotContain("Re-pin", result.Message);
        }
        Assert.False(Directory.Exists(Path.Combine(Folder, "exports")) && Directory.GetFiles(Path.Combine(Folder, "exports")).Length > 0);
        _observeHook = null;
        Assert.True((await _service.ExportAsync(new GraphicsShowExportOptions("Up", null), null, false, false)).Ok);
    }

    [Fact]
    public async Task SaveFailureLeavesTheDocumentByteIdenticalAndKeepsTheBackup()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        var (library, _) = Build();
        await library.LoadAsync();
        var (path, hash) = await Package(SourceShow());
        var bytes = File.ReadAllBytes(Doc);
        GraphicsShowImportResult result;
        // Held open without delete sharing: the store's File.Replace cannot swap the document in.
        using (new FileStream(Doc, FileMode.Open, FileAccess.Read, FileShare.Read))
            result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.False(result.Ok);
        Assert.Equal(library.Status, result.Message);
        Assert.NotEmpty(result.Message);
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
        Assert.NotNull(result.BackupPath);
        Assert.True(File.Exists(result.BackupPath));
        Assert.Single(Directory.GetFiles(Folder, "show.json.import-*.bak"));
        Assert.Equal(["Alpha"], library.Document.Playlist.Select(r => r.Name));
    }

    [Fact]
    public async Task AFailureAfterTheSaveIsReportedAndNeverThrown()
    {
        _state = _state with { Templates = GraphicsWireCatalog.Core() };   // the design must be installed after the save
        var (library, _) = Build();
        var (path, hash) = await Package(SourceShow());
        _throwOn = (action, _) => action == "graphics.template.install" ? new TimeoutException("the media core stopped answering") : null;
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.True(result.Ok, result.Message);
        Assert.Contains(GraphicsShowFileWords.AfterSave("the media core stopped answering"), result.Message);
        Assert.Contains("Backup saved as", result.Message);
        Assert.Equal(["Show title"], library.Document.Playlist.Select(r => r.Name));
        Assert.Equal(["Show title"], (await new GraphicsDocumentStore(Doc).LoadAsync()).Document.Playlist.Select(r => r.Name));
    }

    [Fact]
    public async Task ImageStoreByteLimitNamesBytesNotFiles()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        _cacheByteLimit = 4;
        Build();
        var (path, hash) = await Package(SourceShow());
        var bytes = File.ReadAllBytes(Doc);
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.False(result.Ok);
        Assert.Equal(GraphicsShowFileWords.CacheBytesFull(4, PngA.Length), result.Message);
        Assert.DoesNotContain("256 files", result.Message);
        Assert.Equal("The image store holds 512 MiB of images; this import needs 513 MiB.",
            GraphicsShowFileWords.CacheBytesFull(GraphicsShowFileService.DefaultCacheByteLimit, GraphicsShowFileService.DefaultCacheByteLimit + 1024 * 1024));
        Assert.False(Directory.Exists(Path.Combine(Folder, "backups")));
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
    }

    [Fact]
    public async Task AnImageFolderThatCannotBeWrittenSaysWriteNotRead()
    {
        await SaveTarget(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Build();
        var (path, hash) = await Package(SourceShow());
        File.WriteAllText(AssetRoot, "a file where the image folder should be");
        var bytes = File.ReadAllBytes(Doc);
        var result = await _service.ApplyAsync(path, hash, new GraphicsShowImportChoices());
        Assert.False(result.Ok);
        Assert.StartsWith("Couldn't write the images to the graphics image folder (", result.Message);
        Assert.DoesNotContain("Couldn't read the file", result.Message);
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
    }

    [Fact]
    public void CountsArePluralisedOnce()
    {
        Assert.StartsWith("Imported 1 item. Backup saved as b.cvpgraphics.", GraphicsShowFileWords.Imported(1, "b.cvpgraphics"));
        Assert.StartsWith("Imported 2 items. ", GraphicsShowFileWords.Imported(2, "b.cvpgraphics"));
        Assert.Equal("Exported 1 item to f.cvpgraphics. Fonts and sign-ins are not included.", GraphicsShowFileWords.Exported(1, "f.cvpgraphics"));
        Assert.Equal("Exported 3 items to f.cvpgraphics. Fonts and sign-ins are not included.", GraphicsShowFileWords.Exported(3, "f.cvpgraphics"));
        Assert.Equal("1 item would be imported.", GraphicsShowFileWords.WouldImport(1));
        Assert.Equal("2 items would be imported.", GraphicsShowFileWords.WouldImport(2));
    }
}
