using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P5 Task 6: graphics.show.export and graphics.show.import. The pure validation statics, the reply shape and the dry-run-then-apply flow
/// run against a real service in a temp directory; no test reads or writes the owner's data.</summary>
public sealed class StudioControlSurfaceShowFileTests : IDisposable
{
    private readonly string _dir = Path.Combine(Path.GetTempPath(), "cvp-showctl-" + Guid.NewGuid().ToString("N"));
    private string Folder => Path.Combine(_dir, "graphics");
    private string Doc => Path.Combine(Folder, "show.json");
    private DateTime _utc = new(2026, 11, 29, 12, 0, 0, DateTimeKind.Utc);
    private int _hex;
    private GraphicsWorkspaceLibrary _library = null!;
    private GraphicsShowFileService _service = null!;
    private GraphicsShowControl _control = null!;

    public StudioControlSurfaceShowFileTests() { Directory.CreateDirectory(Folder); }
    public void Dispose() { try { Directory.Delete(_dir, true); } catch { } }

    private static NativeGraphicsTemplate Template() => new()
    {
        TemplateId = "centered-title", TemplateVersion = 1, Name = "centered-title", Family = "title", Runtime = "declarative", BuiltIn = true, ManifestHash = new string('a', 64),
        Definition = JsonSerializer.SerializeToElement(new { templateId = "centered-title", templateVersion = 1 }),
        Fields = [new() { Id = "heading", Type = "string", Default = JsonSerializer.SerializeToElement("") }],
    };

    private readonly NativeGraphicsState _state = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [Template()] };

    private static Task<NativeGraphicsOperationResult> Accept(string action, string body, CancellationToken _) =>
        Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, CurrentRevision = 1, Reason = "accepted" });

    private void Build()
    {
        var session = new GraphicsWorkspaceSession(Accept, () => _state, Path.Combine(_dir, "assetroot")); session.Observe(_state);
        _library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Doc), session);
        Func<NativeGraphicsState?> observe = () => _state;
        var designs = new GraphicsDesignService(_library, Accept, observe, (_, _) => Task.CompletedTask, () => _utc, () => "abc123");
        var playout = new GraphicsPlayoutService(_library, Accept, observe, (span, _) => { _utc += span; return Task.CompletedTask; }, () => _utc);
        _service = new GraphicsShowFileService(_library, designs, playout, () => Path.Combine(_dir, "assetroot"), observe,
            () => new Dictionary<string, string>(), "1.2.3", () => new DateTimeOffset(2026, 11, 29, 14, 5, 6, TimeSpan.Zero), () => (++_hex).ToString("x6"));
        _control = new GraphicsShowControl(_service);
    }

    private static GraphicsPlaylistRow Row(string id, string name, string heading = "Hello") => new()
    {
        Id = id, Kind = GraphicsPlaylistRow.Title, Name = name, TemplateId = "centered-title", TemplateVersion = 1,
        Fields = new Dictionary<string, JsonElement> { ["heading"] = JsonSerializer.SerializeToElement(heading) },
    };

    private async Task<string> Package(string name = "pkg.cvpgraphics")
    {
        var source = new GraphicsShowDocument { Playlist = [Row("title", "Show title", "New text")] };
        var context = new GraphicsShowExportContext([Template()], [], new Dictionary<string, string>(), GraphicsPalette.Default, "1.2.3", DateTimeOffset.UnixEpoch);
        var plan = GraphicsShowExport.Select(source, new GraphicsShowExportOptions("Test show", null), context);
        Assert.Null(plan.Refusal);
        var path = Path.Combine(_dir, name);
        await GraphicsShowPackageWriter.WriteAsync(plan, path, false);
        return path;
    }

    private static JsonElement Data(ControlInvokeResult result) { Assert.True(result.Ok, result.Error); return JsonDocument.Parse(result.Data!).RootElement.Clone(); }

    // ------------------------------------------------------------ pure seams

    [Fact]
    public void PathRefusals()
    {
        const string Message = "path must be an absolute path ending in .cvpgraphics.";
        Assert.Equal(Message, StudioControlSurface.ShowFilePathRefusal(@"exports\show.cvpgraphics", false));
        Assert.Equal(Message, StudioControlSurface.ShowFilePathRefusal(Path.Combine(_dir, "show.zip"), false));
        Assert.Equal(Message, StudioControlSurface.ShowFilePathRefusal("", false));
        Assert.Equal(Message, StudioControlSurface.ShowFilePathRefusal(@"\\?\C:\x\show.cvpgraphics", false));
        Assert.Equal(Message, StudioControlSurface.ShowFilePathRefusal(@"\\.\pipe\show.cvpgraphics", false));
        Assert.Equal(Message, StudioControlSurface.ShowFilePathRefusal(@"\\server\share\show.cvpgraphics", false));
        var missing = Path.Combine(_dir, "missing.cvpgraphics");
        Assert.Equal("That file does not exist.", StudioControlSurface.ShowFilePathRefusal(missing, true));
        Assert.Null(StudioControlSurface.ShowFilePathRefusal(missing, false));
        File.WriteAllBytes(missing, [1]);
        Assert.Null(StudioControlSurface.ShowFilePathRefusal(missing, true));
        // A directory is not a file.
        Directory.CreateDirectory(Path.Combine(_dir, "dir.cvpgraphics"));
        Assert.Equal("That file does not exist.", StudioControlSurface.ShowFilePathRefusal(Path.Combine(_dir, "dir.cvpgraphics"), true));
    }

    [Fact]
    public void ChoicesJsonParsesItemsPaletteAndScenes()
    {
        var choices = StudioControlSurface.ParseImportChoices(
            "{\"items\":{\"row:title\":\"replace\",\"design:d\":\"skip\"},\"palette\":\"keep\",\"slotSettings\":\"replace\",\"scenes\":{\"s1\":\"drop\",\"s2\":\"interview\"}}", out var error);
        Assert.Null(error);
        Assert.NotNull(choices);
        Assert.Equal("replace", choices!.Items["row:title"]);
        Assert.Equal("skip", choices.Items["design:d"]);
        Assert.Equal("keep", choices.Palette);
        Assert.Equal("replace", choices.SlotSettings);
        Assert.Equal("drop", choices.Scenes["s1"]);
        Assert.Equal("interview", choices.Scenes["s2"]);
        var blank = StudioControlSurface.ParseImportChoices("  ", out var blankError);
        Assert.Null(blankError); Assert.NotNull(blank); Assert.Empty(blank!.Items); Assert.Null(blank.Palette);
    }

    [Fact]
    public void ChoicesJsonRejectsUnknownTopLevelKey()
    {
        Assert.Null(StudioControlSurface.ParseImportChoices("{\"itemz\":{}}", out var unknown));
        Assert.Contains("itemz", unknown);
        Assert.Null(StudioControlSurface.ParseImportChoices("{not json", out var broken)); Assert.False(string.IsNullOrWhiteSpace(broken));
        Assert.Null(StudioControlSurface.ParseImportChoices("[1]", out var array)); Assert.False(string.IsNullOrWhiteSpace(array));
        Assert.Null(StudioControlSurface.ParseImportChoices("{\"items\":{\"a\":1}}", out var typed)); Assert.False(string.IsNullOrWhiteSpace(typed));
        Assert.Null(StudioControlSurface.ParseImportChoices("{\"palette\":true}", out var palette)); Assert.False(string.IsNullOrWhiteSpace(palette));
    }

    // ------------------------------------------------------------ import

    [Fact]
    public async Task ImportReplyNeverCarriesTheResultDocument()
    {
        Build();
        var path = await Package();
        var preview = await _service.PreviewAsync(path, null);
        Assert.True(preview.Ok, preview.Message);
        Assert.NotNull(preview.Plan!.Result);
        var dry = Data(GraphicsShowControl.ImportReply(preview, false));
        Assert.False(dry.TryGetProperty("result", out _));
        Assert.DoesNotContain("New text", dry.GetRawText());
        Assert.Equal(preview.Plan.PackageSha256, dry.GetProperty("packageSha256").GetString());
        Assert.True(dry.GetProperty("items").GetArrayLength() > 0);
        var apply = new GraphicsShowImportResult(true, "Imported.", "C:\\backup.cvpgraphics", preview.Plan);
        var applied = Data(GraphicsShowControl.ImportReply(apply, true));
        Assert.True(applied.GetProperty("ok").GetBoolean());
        Assert.Equal("Imported.", applied.GetProperty("message").GetString());
        Assert.Equal("C:\\backup.cvpgraphics", applied.GetProperty("backupPath").GetString());
        Assert.False(applied.GetProperty("plan").TryGetProperty("result", out _));
        Assert.DoesNotContain("New text", applied.GetRawText());
    }

    [Fact]
    public async Task ImportRefusals()
    {
        Build();
        var missing = Path.Combine(_dir, "missing.cvpgraphics");
        Assert.Equal("That file does not exist.", (await _control.ImportAsync(missing, false, "", "")).Error);
        Assert.Equal("path must be an absolute path ending in .cvpgraphics.", (await _control.ImportAsync("rel.cvpgraphics", false, "", "")).Error);
        var path = await Package();
        Assert.Equal("apply needs the packageSha256 from the preview.", (await _control.ImportAsync(path, true, "", "")).Error);
        Assert.StartsWith("choicesJson is not valid: ", (await _control.ImportAsync(path, false, "", "{oops")).Error);
        Assert.EndsWith(".", (await _control.ImportAsync(path, false, "", "{\"nope\":1}")).Error!);
        Assert.False(File.Exists(Doc));
    }

    [Fact]
    public async Task DryRunThenApplyWritesBackupAndTouchesNothingElse()
    {
        Build();
        var path = await Package();
        var plan = Data(await _control.ImportAsync(path, false, "", ""));
        Assert.False(File.Exists(Doc)); // a dry run writes nothing
        var sha = plan.GetProperty("packageSha256").GetString()!;
        var applied = Data(await _control.ImportAsync(path, true, sha, ""));
        Assert.True(applied.GetProperty("ok").GetBoolean());
        Assert.True(File.Exists(applied.GetProperty("backupPath").GetString()!));
        Assert.Equal("Show title", _library.Document.Playlist.Single().Name);
    }

    [Fact]
    public async Task ApplyCarriesTheDryRunsShowRevisionSoALaterEditIsRefused()
    {
        Build();
        await new GraphicsDocumentStore(Doc).SaveAsync(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        var path = await Package();
        var plan = Data(await _control.ImportAsync(path, false, "", ""));
        var sha = plan.GetProperty("packageSha256").GetString()!;
        Assert.True(await _library.SavePlaylistAsync([Row("a", "Alpha renamed")]), _library.Status);
        var bytes = File.ReadAllBytes(Doc);
        var stale = await _control.ImportAsync(path, true, sha, "");
        Assert.False(stale.Ok);
        Assert.Equal("The show changed while you were reviewing this import. Preview again.", stale.Error);
        Assert.Equal(bytes, File.ReadAllBytes(Doc));
        Assert.False(Directory.Exists(Path.Combine(Folder, "backups")));
        // Previewing again takes a fresh fingerprint and the apply goes through.
        await _control.ImportAsync(path, false, "", "");
        Assert.True((await _control.ImportAsync(path, true, sha, "")).Ok);
    }

    [Fact]
    public async Task ApplyWithoutAPreviewOfThatFileIsRefused()
    {
        Build();
        var path = await Package();
        var result = await _control.ImportAsync(path, true, new string('0', 64), "");
        Assert.False(result.Ok);
        Assert.Equal("Preview this file first, then apply with the packageSha256 it returns.", result.Error);
        Assert.False(File.Exists(Doc));
    }

    // ------------------------------------------------------------ export

    [Fact]
    public async Task ExportRefusals()
    {
        Build();
        await new GraphicsDocumentStore(Doc).SaveAsync(new GraphicsShowDocument { Playlist = [Row("a", "Alpha")] });
        Assert.Equal("path must be an absolute path ending in .cvpgraphics.", (await _control.ExportAsync(@"exports\show.cvpgraphics", "", "", false)).Error);
        Assert.Equal("path must be an absolute path ending in .cvpgraphics.", (await _control.ExportAsync(Path.Combine(_dir, "x.zip"), "", "", false)).Error);
        Assert.Equal("showName must be 1 to 80 characters.", (await _control.ExportAsync("", new string('n', 81), "", false)).Error);
        // An existing file is never overwritten.
        var existing = Path.Combine(_dir, "mine.cvpgraphics"); File.WriteAllBytes(existing, [1, 2, 3]);
        var refused = await _control.ExportAsync(existing, "", "", false);
        Assert.False(refused.Ok);
        Assert.Equal([1, 2, 3], File.ReadAllBytes(existing));
    }

    [Fact]
    public async Task ExportToABlankPathWritesIntoTheGraphicsFolderExports()
    {
        Build();
        await new GraphicsDocumentStore(Doc).SaveAsync(new GraphicsShowDocument { Playlist = [Row("a", "Alpha"), Row("b", "Beta")] });
        var reply = Data(await _control.ExportAsync("", "", "", false));
        var path = reply.GetProperty("path").GetString()!;
        Assert.StartsWith(Path.Combine(Folder, "exports"), path);
        Assert.True(File.Exists(path));
        Assert.True(reply.GetProperty("items").GetInt32() > 0);
        Assert.Equal(JsonValueKind.Array, reply.GetProperty("fontsLeftOut").ValueKind);
        Assert.Equal(JsonValueKind.Array, reply.GetProperty("notes").ValueKind);
        Assert.StartsWith("Show graphics", Path.GetFileName(path));
        // Picked rows, to an explicit path.
        var explicitPath = Path.Combine(_dir, "picked.cvpgraphics");
        var picked = Data(await _control.ExportAsync(explicitPath, "Picked", " b , ", false));
        Assert.Equal(explicitPath, picked.GetProperty("path").GetString());
        Assert.Equal("Beta", (await GraphicsShowPackageReader.ReadAsync(explicitPath)).Content.Rows.Single().Name);
    }
}
