using System.Diagnostics;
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
        TemplateId = "centered-title", TemplateVersion = 1, Name = "centered-title", Family = "title", Runtime = "declarative", ManifestHash = new string('a', 64), // a curated look as the real core lists it: no builtIn flag, no pack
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
        var path = Path.Combine(Folder, "exports", name);
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        await GraphicsShowPackageWriter.WriteAsync(plan, path, false);
        return path;
    }

    private static JsonElement Data(ControlInvokeResult result) { Assert.True(result.Ok, result.Error); return JsonDocument.Parse(result.Data!).RootElement.Clone(); }

    // ------------------------------------------------------------ pure seams

    [Fact]
    public void ExportFileNamesAreRefusedWhenTheyCouldEscapeOrAreDevices()
    {
        const string Message = "fileName must be a plain file name (no folders, no ..) of at most 100 characters.";
        foreach (var bad in new[] { "a/b", @"a\b", "..", @"..\x", "../x", @"C:\x\y.cvpgraphics", "C:x", "x:stream", "show.cvpgraphics:ads", "CON", "nul.cvpgraphics", "COM1.txt", "lpt9",
            "a?b", "a*b", "a<b", "trailing.", "a..b", new string('n', 101), "tab\there", @"\\server\share\x", "/etc/x" })
            Assert.Equal(Message, GraphicsShowControl.ExportFileNameRefusal(bad));
        foreach (var good in new[] { "", "  ", "My show", "My show.cvpgraphics", "show-2026.11.29", "CONSOLE" })
            Assert.Null(GraphicsShowControl.ExportFileNameRefusal(good));
    }

    [Fact]
    public void ExportDestinationIsInsideExportsAndNeverAnExistingFile()
    {
        var exports = Path.Combine(_dir, "x"); Directory.CreateDirectory(exports);
        Assert.Null(GraphicsShowControl.ExportDestination(exports, ""));
        Assert.Equal(Path.Combine(exports, "Show.cvpgraphics"), GraphicsShowControl.ExportDestination(exports, "Show"));
        Assert.Equal(Path.Combine(exports, "Show.cvpgraphics"), GraphicsShowControl.ExportDestination(exports, "Show.CVPGRAPHICS"));
        File.WriteAllBytes(Path.Combine(exports, "Show.cvpgraphics"), [1]);
        Assert.Equal(Path.Combine(exports, "Show (2).cvpgraphics"), GraphicsShowControl.ExportDestination(exports, "Show"));
        File.WriteAllBytes(Path.Combine(exports, "Show (2).cvpgraphics"), [1]);
        Assert.Equal(Path.Combine(exports, "Show (3).cvpgraphics"), GraphicsShowControl.ExportDestination(exports, "Show.cvpgraphics"));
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
        Assert.Equal("That file does not exist.", (await _control.ImportAsync("missing.cvpgraphics", false, "", "")).Error);
        Assert.Equal("path must be a file name, or a path inside the exports folder, ending in .cvpgraphics.", (await _control.ImportAsync("rel.zip", false, "", "")).Error);
        Assert.Equal("path must be a file name, or a path inside the exports folder, ending in .cvpgraphics.", (await _control.ImportAsync(@"\\server\share\x.cvpgraphics", false, "", "")).Error);
        var path = await Package();
        Assert.Equal("apply needs the packageSha256 from the preview.", (await _control.ImportAsync(path, true, "", "")).Error);
        Assert.StartsWith("choicesJson is not valid: ", (await _control.ImportAsync(path, false, "", "{oops")).Error);
        Assert.EndsWith(".", (await _control.ImportAsync(path, false, "", "{\"nope\":1}")).Error!);
        Assert.False(File.Exists(Doc));
    }

    [Fact]
    public async Task ImportAcceptsABareNameOrAFullPathInsideExports()
    {
        Build();
        var path = await Package("in.cvpgraphics");
        Assert.True((await _control.ImportAsync("in.cvpgraphics", false, "", "")).Ok);
        Assert.True((await _control.ImportAsync(path, false, "", "")).Ok);
        Assert.True((await _control.ImportAsync(path.Replace('\\', '/'), false, "", "")).Ok);
    }

    [Fact]
    public async Task ImportOutsideTheExportsFolderIsRefused()
    {
        Build();
        var inside = await Package("a.cvpgraphics");
        var outsideDir = Path.Combine(_dir, "elsewhere"); Directory.CreateDirectory(outsideDir);
        var outside = Path.Combine(outsideDir, "b.cvpgraphics"); File.Copy(inside, outside);
        var exports = Path.Combine(Folder, "exports");
        var expected = $"Put the file in {exports} to import it remotely.";
        Assert.Equal(expected, (await _control.ImportAsync(outside, false, "", "")).Error);
        Assert.Equal(expected, (await _control.ImportAsync(Path.Combine(exports, "..", "..", "elsewhere", "b.cvpgraphics"), false, "", "")).Error);
        Assert.Equal(expected, (await _control.ImportAsync(exports + "-sibling" + Path.DirectorySeparatorChar + "b.cvpgraphics", false, "", "")).Error);
        // A bare name never leaves the folder either.
        Assert.Equal("path must be a file name, or a path inside the exports folder, ending in .cvpgraphics.", (await _control.ImportAsync("..\\elsewhere\\b.cvpgraphics", false, "", "")).Error);
    }

    [Fact]
    public async Task ImportThroughAJunctionInsideExportsIsRefused()
    {
        Build();
        var inside = await Package("a.cvpgraphics");
        var targetDir = Path.Combine(_dir, "elsewhere"); Directory.CreateDirectory(targetDir);
        File.Copy(inside, Path.Combine(targetDir, "b.cvpgraphics"));
        var junction = Path.Combine(Folder, "exports", "link");
        var made = Process.Start(new ProcessStartInfo("cmd.exe", $"/c mklink /J \"{junction}\" \"{targetDir}\"") { CreateNoWindow = true, UseShellExecute = false, RedirectStandardOutput = true });
        made!.WaitForExit();
        Assert.True(Directory.Exists(junction), "the test could not create a junction");
        try
        {
            var result = await _control.ImportAsync(Path.Combine(junction, "b.cvpgraphics"), false, "", "");
            Assert.False(result.Ok);
            Assert.Equal($"Put the file in {Path.Combine(Folder, "exports")} to import it remotely.", result.Error);
            // Through a junction that points INTO exports from outside: the path is outside, refused too.
            var outer = Path.Combine(_dir, "outer-link");
            Process.Start(new ProcessStartInfo("cmd.exe", $"/c mklink /J \"{outer}\" \"{Path.Combine(Folder, "exports")}\"") { CreateNoWindow = true, UseShellExecute = false, RedirectStandardOutput = true })!.WaitForExit();
            Assert.False((await _control.ImportAsync(Path.Combine(outer, "a.cvpgraphics"), false, "", "")).Ok);
            Directory.Delete(outer);
        }
        finally { Directory.Delete(junction); } // removes the link, not the target
        Assert.True(File.Exists(Path.Combine(targetDir, "b.cvpgraphics")));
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
        foreach (var bad in new[] { @"exports\show.cvpgraphics", Path.Combine(_dir, "x.cvpgraphics"), "..", "CON", "a:b" })
            Assert.Equal("fileName must be a plain file name (no folders, no ..) of at most 100 characters.", (await _control.ExportAsync(bad, "", "", false)).Error);
        Assert.Equal("showName must be 1 to 80 characters.", (await _control.ExportAsync("", new string('n', 81), "", false)).Error);
        Assert.False(Directory.Exists(Path.Combine(Folder, "exports")));
        Assert.False(File.Exists(Path.Combine(_dir, "x.cvpgraphics")));
    }

    [Fact]
    public async Task ExportLandsInExportsWithANonOverwritingName()
    {
        Build();
        await new GraphicsDocumentStore(Doc).SaveAsync(new GraphicsShowDocument { Playlist = [Row("a", "Alpha"), Row("b", "Beta")] });
        var exports = Path.Combine(Folder, "exports");
        var first = Data(await _control.ExportAsync("Night show", "", "", false)).GetProperty("path").GetString()!;
        Assert.Equal(Path.Combine(exports, "Night show.cvpgraphics"), first);
        var firstBytes = File.ReadAllBytes(first);
        var second = Data(await _control.ExportAsync("Night show.cvpgraphics", "", "", false)).GetProperty("path").GetString()!;
        Assert.Equal(Path.Combine(exports, "Night show (2).cvpgraphics"), second);
        Assert.Equal(firstBytes, File.ReadAllBytes(first)); // the first file is untouched
        var third = Data(await _control.ExportAsync("Night show", "", "", false)).GetProperty("path").GetString()!;
        Assert.Equal(Path.Combine(exports, "Night show (3).cvpgraphics"), third);
        // A blank name writes a generated one, also in exports.
        var reply = Data(await _control.ExportAsync("", "", "", false));
        var generated = reply.GetProperty("path").GetString()!;
        Assert.Equal(exports, Path.GetDirectoryName(generated));
        Assert.StartsWith("Show graphics", Path.GetFileName(generated));
        Assert.True(reply.GetProperty("items").GetInt32() > 0);
        Assert.Equal(JsonValueKind.Array, reply.GetProperty("fontsLeftOut").ValueKind);
        Assert.Equal(JsonValueKind.Array, reply.GetProperty("notes").ValueKind);
        // Picked rows.
        var picked = Data(await _control.ExportAsync("Picked", "Picked", " b , ", false)).GetProperty("path").GetString()!;
        Assert.Equal("Beta", (await GraphicsShowPackageReader.ReadAsync(picked)).Content.Rows.Single().Name);
    }
}
