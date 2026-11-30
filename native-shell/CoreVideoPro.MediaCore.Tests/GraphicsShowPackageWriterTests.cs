using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsShowPackageWriterTests : IDisposable
{
    private const string Guid32 = "0123456789abcdef0123456789abcdef";
    private readonly string _dir = Path.Combine(Path.GetTempPath(), "cvp-showwriter-" + Guid.NewGuid().ToString("N"));

    public GraphicsShowPackageWriterTests() => Directory.CreateDirectory(_dir);
    public void Dispose() { try { Directory.Delete(_dir, true); } catch { } }

    private static JsonElement Json(string text) => JsonDocument.Parse(text).RootElement.Clone();
    private static string Hex(byte[] b) => Convert.ToHexString(SHA256.HashData(b)).ToLowerInvariant();

    private static GraphicsShowExportContext Context() => new(
        [new NativeGraphicsTemplate { TemplateId = "centered-title", TemplateVersion = 1, Runtime = "declarative", BuiltIn = true }],
        [], new Dictionary<string, string>(), new GraphicsPalette(), "1.2.3", new DateTimeOffset(2026, 11, 29, 0, 0, 0, TimeSpan.Zero));

    /// <summary>A show with one design carrying one real image on disk.</summary>
    private (GraphicsShowExportPlan Plan, string ImagePath) PlanWithImage(GraphicsShowDocument? extra = null)
    {
        var imageBytes = Encoding.UTF8.GetBytes("not-really-a-png-but-bytes");
        var hash = Hex(imageBytes);
        var root = Path.Combine(_dir, "pkg"); Directory.CreateDirectory(Path.Combine(root, "assets"));
        var image = Path.Combine(root, "assets", hash + ".png"); File.WriteAllBytes(image, imageBytes);
        var design = new GraphicsDesign("d-x", "Design X", "lower-third", "design-x-abc123", 1,
            Json("{\"templateId\":\"design-x-abc123\",\"templateVersion\":1,\"assets\":[{\"file\":\"assets/" + hash + ".png\",\"sha256\":\"" + hash + "\"}],\"layers\":[]}"),
            [new GraphicsDesignAsset("a-1", hash, "assets/" + hash + ".png")], DateTimeOffset.UnixEpoch) { PackageRoot = root };
        var doc = extra ?? new GraphicsShowDocument();
        doc = doc with
        {
            Playlist = [.. doc.Playlist, new GraphicsPlaylistRow { Id = "one", Name = "Row one", TemplateId = "design-x-abc123", TemplateVersion = 1 }],
            Designs = [design],
        };
        var plan = GraphicsShowExport.Select(doc, new GraphicsShowExportOptions("My show", null), Context());
        Assert.Null(plan.Refusal);
        return (plan, image);
    }

    private string Dest(string name = "show.cvpgraphics") => Path.Combine(_dir, name);

    [Fact]
    public async Task WritesManifestLastWithEveryEntryHashed()
    {
        var (plan, _) = PlanWithImage();
        var manifest = await GraphicsShowPackageWriter.WriteAsync(plan, Dest(), false);
        using var zip = ZipFile.OpenRead(Dest());
        Assert.Equal("manifest.json", zip.Entries[^1].FullName);
        Assert.Equal("show.json", zip.Entries[0].FullName);
        Assert.Equal(manifest.Entries.Select(e => e.Path).Append("manifest.json").OrderBy(x => x, StringComparer.Ordinal),
            zip.Entries.Select(e => e.FullName).OrderBy(x => x, StringComparer.Ordinal));
        foreach (var e in manifest.Entries)
        {
            using var s = zip.GetEntry(e.Path)!.Open(); using var m = new MemoryStream(); s.CopyTo(m);
            Assert.Equal(e.Bytes, m.Length); Assert.Equal(e.Sha256, Hex(m.ToArray()));
        }
        Assert.Contains(manifest.Entries, e => e.Path.StartsWith("assets/"));
        Assert.Contains(manifest.Entries, e => e.Path.StartsWith("templates/"));
        using var mf = zip.GetEntry("manifest.json")!.Open();
        var onDisk = JsonSerializer.Deserialize<GraphicsShowManifest>(mf, GraphicsDocumentStore.JsonOptions)!;
        Assert.Equal(manifest.Entries.Count, onDisk.Entries.Count);
        Assert.Equal("My show", onDisk.ShowName);
        Assert.Empty(Directory.GetFiles(_dir, "*.tmp"));
    }

    [Fact]
    public async Task PackageBytesNeverContainTheCredentialOrImagePath()
    {
        var feed = new GraphicsFeedDefinition("scores", "Scores", "custom-json", "https://api.example.com/scores", "id", true) { CredentialReference = Guid32 };
        var doc = new GraphicsShowDocument
        {
            Feeds = [feed],
            Playlist = [new GraphicsPlaylistRow { Id = "logo", Name = "Logo", TemplateId = "centered-title", TemplateVersion = 1, ImagePath = @"C:\Users\someone\logo.png" }],
        };
        var (plan, _) = PlanWithImage(doc);
        await GraphicsShowPackageWriter.WriteAsync(plan, Dest(), false);
        using var zip = ZipFile.OpenRead(Dest());
        foreach (var e in zip.Entries)
        {
            using var s = e.Open(); using var m = new MemoryStream(); s.CopyTo(m);
            var text = Encoding.Latin1.GetString(m.ToArray());
            Assert.DoesNotContain(Guid32, text, StringComparison.OrdinalIgnoreCase);
            Assert.DoesNotContain("someone", text, StringComparison.OrdinalIgnoreCase);
        }
    }

    [Fact]
    public async Task AssetChangedDuringExportWritesNothing()
    {
        var (plan, image) = PlanWithImage();
        File.WriteAllBytes(image, Encoding.UTF8.GetBytes("changed after the plan"));
        var ex = await Assert.ThrowsAsync<InvalidDataException>(() => GraphicsShowPackageWriter.WriteAsync(plan, Dest(), false));
        Assert.Contains("changed while exporting. Nothing was written.", ex.Message);
        Assert.False(File.Exists(Dest()));
        Assert.Empty(Directory.GetFiles(_dir, "*.tmp"));
    }

    [Fact]
    public async Task AssetChangedDuringExportKeepsExistingDestination()
    {
        var (plan, image) = PlanWithImage();
        await GraphicsShowPackageWriter.WriteAsync(plan, Dest(), false);
        var before = File.ReadAllBytes(Dest());
        File.WriteAllBytes(image, Encoding.UTF8.GetBytes("changed"));
        await Assert.ThrowsAsync<InvalidDataException>(() => GraphicsShowPackageWriter.WriteAsync(plan, Dest(), true));
        Assert.Equal(before, File.ReadAllBytes(Dest()));
        Assert.Empty(Directory.GetFiles(_dir, "*.tmp"));
    }

    [Fact]
    public async Task OverwriteReplacesAnExistingFile()
    {
        var (plan, _) = PlanWithImage();
        File.WriteAllText(Dest(), "old");
        await GraphicsShowPackageWriter.WriteAsync(plan, Dest(), true);
        using var zip = ZipFile.OpenRead(Dest());
        Assert.NotNull(zip.GetEntry("manifest.json"));
    }

    [Fact]
    public async Task RefusesExistingFileWithoutOverwriteAndKeepsIt()
    {
        var (plan, _) = PlanWithImage();
        File.WriteAllText(Dest(), "keep me");
        var ex = await Assert.ThrowsAsync<InvalidDataException>(() => GraphicsShowPackageWriter.WriteAsync(plan, Dest(), false));
        Assert.Equal("A file already exists there; choose another name.", ex.Message);
        Assert.Equal("keep me", File.ReadAllText(Dest()));
        Assert.Empty(Directory.GetFiles(_dir, "*.tmp"));
    }

    [Fact]
    public async Task RefusesRelativePathAndWrongExtension()
    {
        var (plan, _) = PlanWithImage();
        await Assert.ThrowsAsync<InvalidDataException>(() => GraphicsShowPackageWriter.WriteAsync(plan, "show.cvpgraphics", false));
        await Assert.ThrowsAsync<InvalidDataException>(() => GraphicsShowPackageWriter.WriteAsync(plan, Dest("show.zip"), false));
        await Assert.ThrowsAsync<DirectoryNotFoundException>(() => GraphicsShowPackageWriter.WriteAsync(plan, Path.Combine(_dir, "missing", "x.cvpgraphics"), false));
        Assert.Empty(Directory.GetFiles(_dir, "*.cvpgraphics"));
        Assert.Empty(Directory.GetFiles(_dir, "*.zip"));
    }

    [Fact]
    public async Task HighlyRepetitiveEntryIsRefusedBecauseTheReaderWould()
    {
        var (plan, _) = PlanWithImage();
        var repetitive = plan with { Definitions = [new GraphicsShowExportDefinition("templates/flat-v1.json", Json("{\"x\":\"" + new string((char)121, 200 * 1024) + "\"}"), "")] };
        File.WriteAllText(Dest(), "keep me");
        var ex = await Assert.ThrowsAsync<InvalidDataException>(() => GraphicsShowPackageWriter.WriteAsync(repetitive, Dest(), true));
        Assert.Equal("templates/flat-v1.json compresses too far to import safely. Nothing was written.", ex.Message);
        Assert.Equal("keep me", File.ReadAllText(Dest()));
        Assert.Empty(Directory.GetFiles(_dir, "*.tmp"));
        Assert.True(GraphicsShowPackageFormat.ExceedsRatio(70_000, 10));
        Assert.False(GraphicsShowPackageFormat.ExceedsRatio(60_000, 1));
    }

    [Fact]
    public async Task RefusedPlanIsNotWritten()
    {
        var (plan, _) = PlanWithImage();
        var ex = await Assert.ThrowsAsync<InvalidDataException>(() => GraphicsShowPackageWriter.WriteAsync(plan with { Refusal = "Nope." }, Dest(), false));
        Assert.Equal("Nope.", ex.Message);
        Assert.False(File.Exists(Dest()));
    }

    [Fact]
    public async Task OverLimitShowIsRefusedAndNoTempFileRemains()
    {
        var (plan, _) = PlanWithImage();
        var big = plan with { Content = plan.Content with { Rows = [.. plan.Content.Rows, plan.Content.Rows[0] with { Name = new string('x', 2 * 1024 * 1024) }] } };
        await Assert.ThrowsAsync<InvalidDataException>(() => GraphicsShowPackageWriter.WriteAsync(big, Dest(), false));
        Assert.False(File.Exists(Dest()));
        Assert.Empty(Directory.GetFiles(_dir, "*.tmp"));

        var oversized = plan with { Definitions = [new GraphicsShowExportDefinition("templates/big-v1.json", Json("{\"x\":\"" + new string('y', 300 * 1024) + "\"}"), "")] };
        await Assert.ThrowsAsync<InvalidDataException>(() => GraphicsShowPackageWriter.WriteAsync(oversized, Dest(), false));
        Assert.False(File.Exists(Dest()));
        Assert.Empty(Directory.GetFiles(_dir, "*.tmp"));
    }
}
