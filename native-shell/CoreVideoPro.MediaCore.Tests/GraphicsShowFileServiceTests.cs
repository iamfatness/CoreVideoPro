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
    private Action? _nowHook;

    public GraphicsShowFileServiceTests() { Directory.CreateDirectory(_dir); Directory.CreateDirectory(Folder); }
    public void Dispose() { try { Directory.Delete(_dir, true); } catch { } }

    private static readonly byte[] PngA = [137, 80, 78, 71, 1, 2, 3, 4, 5, 6, 7, 8];
    private static readonly byte[] PngB = [137, 80, 78, 71, 9, 9, 9, 9, 9, 9, 9, 9];
    private static string Sha(byte[] bytes) => Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
    private static JsonElement Json(string text) => JsonDocument.Parse(text).RootElement.Clone();

    private static NativeGraphicsTemplate Template(string id, int version = 1, bool builtIn = false) => new()
    {
        TemplateId = id, TemplateVersion = version, Name = id, Family = "title", Runtime = "declarative", BuiltIn = builtIn, ManifestHash = new string('a', 64),
        Definition = JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = version }),
        Fields = [new() { Id = "heading", Type = "string", Default = JsonSerializer.SerializeToElement("") }, new() { Id = "subtitle", Type = "string", Default = JsonSerializer.SerializeToElement("") }],
    };

    private NativeGraphicsState _state = new()
    {
        CoreEpoch = "core-a", SchemaVersion = 1,
        Templates = [Template("centered-title", 1, true), Template("design-title-aaaaaa")],
    };

    private Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken _)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone();
        lock (_commands) _commands.Add((action, input));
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
                var manifest = JsonDocument.Parse(input.GetProperty("manifest").GetString()!).RootElement;
                _state = _state with { Templates = [.. _state.Templates, Template(manifest.GetProperty("templateId").GetString()!, manifest.GetProperty("templateVersion").GetInt32())] };
                break;
            }
        }
        return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "accepted" });
    }

    private (GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Playout) Build(Dictionary<string, string>? scenes = null)
    {
        var session = new GraphicsWorkspaceSession(Invoke, () => _state, AssetRoot); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Doc), session);
        Func<NativeGraphicsState?> observe = () => _observeHook is { } hook ? hook() : _state;
        var designs = new GraphicsDesignService(library, Invoke, observe, (_, _) => Task.CompletedTask, () => _utc, () => "abc123");
        var playout = new GraphicsPlayoutService(library, Invoke, observe, (span, _) => { _utc += span; return Task.CompletedTask; }, () => _utc);
        _service = new GraphicsShowFileService(library, designs, playout, () => AssetRoot, observe, () => scenes ?? new Dictionary<string, string>(),
            "1.2.3", () => { _nowHook?.Invoke(); return _clock; }, () => (++_hex).ToString("x6"));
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
        var context = new GraphicsShowExportContext([Template("centered-title", 1, true)], [], new Dictionary<string, string>(), GraphicsPalette.Default, "1.2.3", _clock);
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
}
