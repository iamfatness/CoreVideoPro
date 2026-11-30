using System.Diagnostics;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>The .cvpgraphics reader (P5 Task 3) against hostile archives built in the test. Temp dirs only.</summary>
public sealed class GraphicsShowPackageReaderTests : IDisposable
{
    private const string Guid32 = "0123456789abcdef0123456789abcdef";
    private const string DesignTemplate = "templates/design-x-abc123-v1.json";
    private static readonly string DamagedPrefix = GraphicsShowFileWords.Damaged("").TrimEnd('.');
    private readonly string _dir = Path.Combine(Path.GetTempPath(), "cvp-showreader-" + Guid.NewGuid().ToString("N"));

    public GraphicsShowPackageReaderTests() => Directory.CreateDirectory(_dir);
    public void Dispose()
    {
        try
        {
            // Remove junctions first (never followed), then the tree.
            foreach (var link in Directory.EnumerateDirectories(_dir, "*", SearchOption.AllDirectories)
                         .Where(d => (File.GetAttributes(d) & FileAttributes.ReparsePoint) != 0).OrderByDescending(d => d.Length).ToList())
                Directory.Delete(link, false);
            Directory.Delete(_dir, true);
        }
        catch { }
    }

    private static JsonElement Json(string text) => JsonDocument.Parse(text).RootElement.Clone();
    private static string Hex(byte[] b) => Convert.ToHexString(SHA256.HashData(b)).ToLowerInvariant();
    private static string Ser(object o) => JsonSerializer.Serialize(o, GraphicsDocumentStore.JsonOptions);
    private string P(string name) => Path.Combine(_dir, name);

    private static readonly byte[] PngBytes = Encoding.UTF8.GetBytes("png-bytes-for-the-reader-test");
    private static readonly byte[] JpegBytes = Encoding.UTF8.GetBytes("jpeg-bytes-for-the-reader-test");
    private static string PngPath => "assets/" + Hex(PngBytes) + ".png";
    private static string JpegPath => "assets/" + Hex(JpegBytes) + ".jpeg";

    private static GraphicsShowExportContext Context() => new(
        [new NativeGraphicsTemplate { TemplateId = "centered-title", TemplateVersion = 1, Runtime = "declarative", BuiltIn = true }],
        [], new Dictionary<string, string>(), GraphicsPalette.Default, "1.2.3", new DateTimeOffset(2026, 11, 29, 0, 0, 0, TimeSpan.Zero));

    /// <summary>A whole show with a design (PNG + .jpeg image), a pinned template, a built-in row, a dataset, a feed with a
    /// credential, a feed whose address is left out, a Sources column and a shot layout, written by the real writer.</summary>
    private async Task<(string Path, GraphicsShowExportPlan Plan)> GoodAsync(string name = "good.cvpgraphics")
    {
        var root = Path.Combine(_dir, "src-" + Guid.NewGuid().ToString("N")[..6]);
        Directory.CreateDirectory(Path.Combine(root, "assets"));
        File.WriteAllBytes(Path.Combine(root, PngPath), PngBytes);
        File.WriteAllBytes(Path.Combine(root, JpegPath), JpegBytes);
        var design = new GraphicsDesign("d-x", "Design X", "lower-third", "design-x-abc123", 1,
            Json("{\"templateId\":\"design-x-abc123\",\"templateVersion\":1,\"assets\":[" +
                 "{\"file\":\"" + PngPath + "\",\"sha256\":\"" + Hex(PngBytes) + "\"}," +
                 "{\"file\":\"" + JpegPath + "\",\"sha256\":\"" + Hex(JpegBytes) + "\"}],\"layers\":[]}"),
            [new GraphicsDesignAsset("a-1", Hex(PngBytes), PngPath)], DateTimeOffset.UnixEpoch) { PackageRoot = root };
        var pin = new GraphicsSavedTemplate("lower-pin", 2, new string('c', 64), Json("{\"templateId\":\"lower-pin\",\"templateVersion\":2,\"layers\":[]}"), root);
        var doc = new GraphicsShowDocument
        {
            Playlist =
            [
                new GraphicsPlaylistRow { Id = "one", Name = "Row one", TemplateId = "design-x-abc123", TemplateVersion = 1 },
                new GraphicsPlaylistRow
                {
                    Id = "two", Name = "Row two", TemplateId = "lower-pin", TemplateVersion = 2,
                    DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1),
                    SourceMappings = new Dictionary<string, string> { ["name"] = "team" },
                },
                new GraphicsPlaylistRow
                {
                    Id = "three", Name = "Row three", TemplateId = "centered-title", TemplateVersion = 1,
                    DataBinding = new GraphicsDataBinding("news", "id", ["a"], null, 5, 1),
                },
            ],
            Designs = [design],
            Templates = [pin],
            DataSources = [new GraphicsDataSource("scores", "Scores", 1, DateTimeOffset.UnixEpoch, new GraphicsLocalData([new("id", "text")], [new("a", ["a"])]))],
            Feeds =
            [
                new GraphicsFeedDefinition("scores", "Scores", "custom-json", "https://api.example.com/scores", "id", true, 15, 3) { CredentialReference = Guid32 },
                new GraphicsFeedDefinition("news", "News", "rss", "https://news.example.com/rss?apikey=zzz", "id", false, 15, 1),
            ],
            SourceColumns = [new GraphicsSourceColumn("team", "Team", new Dictionary<int, string> { [1] = "A" })],
            ShotLayouts = [new ShotLayout { Id = "lay", Name = "Layout", RowIds = ["one"] }],
        };
        var plan = GraphicsShowExport.Select(doc, new GraphicsShowExportOptions("My show", null), Context());
        Assert.Null(plan.Refusal);
        var path = P(name);
        await GraphicsShowPackageWriter.WriteAsync(plan, path, false);
        return (path, plan);
    }

    private static List<(string Name, byte[] Bytes)> Entries(string path)
    {
        using var zip = ZipFile.OpenRead(path);
        return zip.Entries.Select(e =>
        {
            using var s = e.Open(); using var m = new MemoryStream(); s.CopyTo(m);
            return (e.FullName, m.ToArray());
        }).ToList();
    }

    private string Zip(string name, IEnumerable<(string Name, byte[] Bytes)> entries, Func<string, int?>? attributes = null,
        CompressionLevel level = CompressionLevel.Optimal)
    {
        var path = P(name);
        using var file = new FileStream(path, FileMode.Create);
        using var zip = new ZipArchive(file, ZipArchiveMode.Create);
        foreach (var (entryName, bytes) in entries)
        {
            var entry = zip.CreateEntry(entryName, level);
            if (attributes?.Invoke(entryName) is { } attr) entry.ExternalAttributes = attr;
            using var s = entry.Open(); s.Write(bytes);
        }
        return path;
    }

    /// <summary>Rebuilds a package: <paramref name="edit"/> changes the entries (manifest excluded); the manifest's entry list is
    /// recomputed from them unless <paramref name="recompute"/> is false; then the manifest JSON and text can be edited.</summary>
    private string Repack(string source, Func<List<(string Name, byte[] Bytes)>, IEnumerable<(string Name, byte[] Bytes)>>? edit = null,
        Action<JsonNode>? manifest = null, bool recompute = true, Func<string, string>? manifestText = null, string name = "bad.cvpgraphics")
    {
        var all = Entries(source);
        var node = JsonNode.Parse(all.Single(e => e.Name == "manifest.json").Bytes)!;
        var list = all.Where(e => e.Name != "manifest.json").ToList();
        var edited = (edit?.Invoke(list) ?? list).ToList();
        if (recompute)
            node["entries"] = new JsonArray(edited.Select(e => (JsonNode)new JsonObject { ["path"] = e.Name, ["sha256"] = Hex(e.Bytes), ["bytes"] = e.Bytes.Length }).ToArray());
        manifest?.Invoke(node);
        var text = node.ToJsonString();
        if (manifestText is not null) text = manifestText(text);
        return Zip(name, edited.Append(("manifest.json", Encoding.UTF8.GetBytes(text))));
    }

    private static Func<List<(string Name, byte[] Bytes)>, IEnumerable<(string Name, byte[] Bytes)>> EditEntry(string entry, Func<byte[], byte[]> change) =>
        list => list.Select(e => e.Name == entry ? (e.Name, change(e.Bytes)) : e);

    private static Func<byte[], byte[]> EditJson(Action<JsonNode> change) => bytes =>
    {
        var node = JsonNode.Parse(bytes)!; change(node); return Encoding.UTF8.GetBytes(node.ToJsonString());
    };

    private static Task<GraphicsShowPackageException> Refused(string path) =>
        Assert.ThrowsAsync<GraphicsShowPackageException>(() => GraphicsShowPackageReader.ReadAsync(path));

    private static async Task AssertDamaged(string path, string? entry = null)
    {
        var ex = await Refused(path);
        if (entry is null) Assert.StartsWith(DamagedPrefix, ex.Message);
        else Assert.Equal(GraphicsShowFileWords.Damaged(entry), ex.Message);
    }

    private static void PatchUncompressedSize(string zipPath, string entryName, uint size)
    {
        var b = File.ReadAllBytes(zipPath);
        var name = Encoding.UTF8.GetBytes(entryName);
        var patched = 0;
        for (var i = 0; i + 46 < b.Length; i++)
        {
            if (b[i] != 0x50 || b[i + 1] != 0x4b) continue;
            if (b[i + 2] == 3 && b[i + 3] == 4)
            {
                int n = b[i + 26] | b[i + 27] << 8;
                if (n == name.Length && b.AsSpan(i + 30, n).SequenceEqual(name)) { BitConverter.TryWriteBytes(b.AsSpan(i + 22, 4), size); patched++; }
            }
            else if (b[i + 2] == 1 && b[i + 3] == 2)
            {
                int n = b[i + 28] | b[i + 29] << 8;
                if (n == name.Length && b.AsSpan(i + 46, n).SequenceEqual(name)) { BitConverter.TryWriteBytes(b.AsSpan(i + 24, 4), size); patched++; }
            }
        }
        Assert.Equal(2, patched);
        File.WriteAllBytes(zipPath, b);
    }

    private static bool Junction(string link, string target)
    {
        using var p = Process.Start(new ProcessStartInfo("cmd.exe", $"/c mklink /J \"{link}\" \"{target}\"")
        { CreateNoWindow = true, UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true })!;
        p.WaitForExit();
        return Directory.Exists(link) && (File.GetAttributes(link) & FileAttributes.ReparsePoint) != 0;
    }

    // ---------------------------------------------------------------- round trip

    [Fact]
    public async Task RoundTripsAWriterPackage()
    {
        var (path, plan) = await GoodAsync();
        var before = Directory.GetFileSystemEntries(_dir, "*", SearchOption.AllDirectories).OrderBy(x => x).ToArray();
        var package = await GraphicsShowPackageReader.ReadAsync(path);
        Assert.Equal(before, Directory.GetFileSystemEntries(_dir, "*", SearchOption.AllDirectories).OrderBy(x => x).ToArray()); // the reader never writes

        Assert.Equal(Hex(File.ReadAllBytes(path)), package.PackageSha256);
        Assert.Equal(Ser(plan.Content), Ser(package.Content));
        Assert.Equal(Ser(plan.Manifest.Items), Ser(package.Manifest.Items));
        Assert.Equal(Ser(plan.Manifest.BuiltInTemplates), Ser(package.Manifest.BuiltInTemplates));
        Assert.Equal("My show", package.Manifest.ShowName);
        Assert.Equal(plan.Definitions.Select(d => d.Path).OrderBy(x => x), package.Definitions.Keys.OrderBy(x => x));
        foreach (var d in plan.Definitions)
            Assert.Equal(GraphicsShowPackageHash.Canonical(d.Definition), GraphicsShowPackageHash.Canonical(package.Definitions[d.Path]));
        Assert.Equal(plan.Assets.ToDictionary(a => a.Path, a => a.Sha256).OrderBy(x => x.Key), package.AssetHashes.OrderBy(x => x.Key));
        Assert.Contains(JpegPath, package.AssetHashes.Keys);

        var news = package.Content.Feeds.Single(f => f.Id == "news").ToDefinition();
        Assert.True(news.AddressNeeded); Assert.False(news.Enabled); Assert.Equal("", news.Endpoint); Assert.True(news.Valid());
        var scores = package.Content.Feeds.Single(f => f.Id == "scores").ToDefinition();
        Assert.Null(scores.CredentialReference); Assert.False(scores.Enabled); Assert.True(scores.Valid());
        Assert.True(package.Content.Feeds.Single(f => f.Id == "scores").HadSignIn); Assert.False(package.Content.Feeds.Single(f => f.Id == "news").HadSignIn);

        // Staged assets resolve every assets[] file the definition names, .jpeg included.
        var assetRoot = P("session-assets");
        Assert.Equal(2, await GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, package.AssetHashes.Keys.ToArray(), assetRoot));
        foreach (var asset in package.Definitions[DesignTemplate].GetProperty("assets").EnumerateArray())
        {
            var file = Path.Combine(assetRoot, asset.GetProperty("file").GetString()!);
            Assert.True(File.Exists(file), file);
            Assert.Equal(asset.GetProperty("sha256").GetString(), Hex(File.ReadAllBytes(file)));
        }
        Assert.Equal(new[] { Hex(JpegBytes) + ".jpeg", Hex(PngBytes) + ".png" }.OrderBy(x => x),
            Directory.GetFiles(Path.Combine(assetRoot, "assets")).Select(Path.GetFileName).OrderBy(x => x));
        Assert.Empty(Directory.GetDirectories(Path.Combine(assetRoot, "assets")));
    }

    [Fact]
    public async Task ReadingTheSameFileTwiceGivesTheSameHash()
    {
        var (path, _) = await GoodAsync();
        var a = await GraphicsShowPackageReader.ReadAsync(path);
        var b = await GraphicsShowPackageReader.ReadAsync(path);
        Assert.Equal(a.PackageSha256, b.PackageSha256);
    }

    // ---------------------------------------------------------------- path

    [Fact]
    public async Task RefusesRelativePathWrongExtensionAndOversizedFile()
    {
        var (path, _) = await GoodAsync();
        Assert.Equal(GraphicsShowFileWords.ChooseFile, (await Refused("good.cvpgraphics")).Message);
        var zipCopy = P("copy.zip"); File.Copy(path, zipCopy);
        Assert.Equal(GraphicsShowFileWords.ChooseFile, (await Refused(zipCopy)).Message);
        Assert.Equal(GraphicsShowFileWords.ChooseFile, (await Refused(@"\\?\" + path)).Message);
        var big = P("big.cvpgraphics");
        using (var f = new FileStream(big, FileMode.CreateNew)) f.SetLength(GraphicsShowPackageFormat.MaxArchiveBytes + 1);
        Assert.Equal("The file is larger than 64 MiB.", (await Refused(big)).Message);
        Assert.Equal("The file is larger than 64 MiB.", GraphicsShowFileWords.TooLarge);
        var upper = P("UPPER.CVPGRAPHICS"); File.Copy(path, upper);
        await GraphicsShowPackageReader.ReadAsync(upper); // extension ignores case
    }

    [Fact]
    public async Task RefusesAFileReachedThroughAJunction()
    {
        var (path, _) = await GoodAsync();
        var real = P("real"); Directory.CreateDirectory(real);
        File.Copy(path, Path.Combine(real, "x.cvpgraphics"));
        var link = P("link");
        if (!Junction(link, real)) return; // cannot create a junction on this box: nothing to prove
        await Refused(Path.Combine(link, "x.cvpgraphics"));
    }

    [Fact]
    public async Task RefusesANonZipFile()
    {
        var path = P("junk.cvpgraphics");
        File.WriteAllBytes(path, Encoding.UTF8.GetBytes("this is not a zip archive at all"));
        await AssertDamaged(path);
    }

    // ---------------------------------------------------------------- entry names

    [Fact]
    public async Task RefusesPathTraversalEntry()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, l => l.Append(("../evil.json", new byte[] { 1 }))), "../evil.json");
    }

    [Fact]
    public async Task RefusesBackslashAndDriveEntries()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, l => l.Append(("templates\\evil-v1.json", new byte[] { 1 })), name: "a.cvpgraphics"));
        await AssertDamaged(Repack(path, l => l.Append(("C:/evil.json", new byte[] { 1 })), name: "b.cvpgraphics"));
        await AssertDamaged(Repack(path, l => l.Append(("C:evil.json", new byte[] { 1 })), name: "c.cvpgraphics"));
    }

    public static TheoryData<string> HostileNames() => new()
    {
        "../evil.json", "templates/../../evil.json", "assets/../manifest.json", "assets/./" + new string('a', 64) + ".png",
        "/etc/passwd", "/show.json", "C:/Windows/evil.json", "C:evil.json", "templates\\evil-v1.json", "assets\\..\\x.png",
        "\\\\server\\share\\x.json", "//server/share/x.json", "show.json:ads", "show.json::$DATA", "CON", "NUL.json", "aux",
        "show.json.", "show.json ", "Show.json", "SHOW.JSON", "\uFF53how.json", "show\u2024json", "templates/a\u0301-v1.json",
        "manifest.json\n", "show.json\0", "assets/", "templates/", "evil.exe", "nested.zip",
        "assets/" + new string('a', 64) + ".PNG", "assets/" + new string('A', 64) + ".png", "assets/" + new string('a', 64) + ".gif",
        "assets/" + new string('a', 63) + ".png", "assets/sub/" + new string('a', 64) + ".png", "templates/Upper-v1.json",
        "templates/a-v0.json", "templates/a-v1.json/x", "templates/1a-v1.json", "templates/a-v1.JSON", "templates/a-v1.json\n",
        new string('a', 201),
    };

    [Theory]
    [MemberData(nameof(HostileNames))]
    public async Task RefusesHostileEntryNames(string hostile)
    {
        var path = Zip("hostile.cvpgraphics", [("show.json", "{}"u8.ToArray()), (hostile, [1, 2, 3])]);
        var ex = await Refused(path);
        Assert.StartsWith(DamagedPrefix, ex.Message);
        Assert.DoesNotContain(ex.Message, c => char.IsControl(c));
    }

    public static TheoryData<int> LinkAttributes() => new()
    {
        unchecked((int)0xA1FF0000), // unix symlink
        0x41ED0000,                 // unix directory
        0x61B60000, 0x21B60000, 0x11B60000, unchecked((int)0xC1B60000), // block, char, fifo, socket
        0x10,                       // DOS directory
        0x400,                      // Windows reparse point
    };

    [Theory]
    [MemberData(nameof(LinkAttributes))]
    public async Task RefusesDirectoryAndSymlinkEntries(int attributes)
    {
        var (path, _) = await GoodAsync();
        var hostile = Zip("links.cvpgraphics", Entries(path), name => name == "show.json" ? attributes : null);
        await AssertDamaged(hostile, "show.json");
    }

    [Fact]
    public async Task RefusesADirectoryEntry()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, l => l.Prepend(("assets/", Array.Empty<byte>()))), "assets/");
    }

    [Fact]
    public async Task RefusesDuplicateEntryNames()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, l => l.Append(l[0])), "show.json");
    }

    [Fact]
    public async Task RefusesOver512EntriesAndOver256Assets()
    {
        var many = Zip("many.cvpgraphics", Enumerable.Range(0, GraphicsShowPackageFormat.MaxEntries + 1).Select(i => ($"templates/t{i}-v1.json", new byte[] { 1 })));
        await AssertDamaged(many, "many.cvpgraphics");

        var names = Enumerable.Range(0, GraphicsShowPackageFormat.MaxAssets + 1).Select(i => "assets/" + Hex(BitConverter.GetBytes(i)) + ".png").ToList();
        var assets = Zip("assets.cvpgraphics", names.Select(n => (n, new byte[] { 1 })));
        await AssertDamaged(assets, names[^1]);
    }

    // ---------------------------------------------------------------- sizes

    [Fact]
    public async Task RefusesZipBomb()
    {
        var name = "assets/" + new string('a', 64) + ".png";
        var path = P("bomb.cvpgraphics");
        using (var file = new FileStream(path, FileMode.Create))
        using (var zip = new ZipArchive(file, ZipArchiveMode.Create))
        {
            var entry = zip.CreateEntry(name, CompressionLevel.Optimal);
            using var s = entry.Open();
            var zeros = new byte[1 << 20];
            for (var i = 0; i < 200; i++) s.Write(zeros);
        }
        Assert.True(new FileInfo(path).Length < 1 << 20);
        var counter = new GraphicsShowPackageReader.ReadCounter();
        var ex = await Assert.ThrowsAsync<GraphicsShowPackageException>(() => GraphicsShowPackageReader.ReadAsync(path, counter));
        Assert.Equal("The file expands too far to be a show graphics file.", ex.Message);
        Assert.Equal(GraphicsShowFileWords.Expands, ex.Message);
        Assert.True(counter.Expanded <= GraphicsShowPackageFormat.RatioFloorBytes, $"read {counter.Expanded}");
    }

    [Fact]
    public async Task RefusesARatioBombUnderEveryCap()
    {
        var (path, _) = await GoodAsync();
        var zeros = new byte[2 << 20]; // 2 MiB of zeros: under the 16 MiB asset cap, far over 200:1
        var name = "assets/" + Hex(zeros) + ".png";
        var counter = new GraphicsShowPackageReader.ReadCounter();
        var ex = await Assert.ThrowsAsync<GraphicsShowPackageException>(() =>
            GraphicsShowPackageReader.ReadAsync(Repack(path, l => l.Append((name, zeros))), counter));
        Assert.Equal(GraphicsShowFileWords.Expands, ex.Message);
        Assert.Equal(0, counter.Expanded);
    }

    [Fact]
    public async Task RefusesAnExpandedTotalOver256MiB()
    {
        var random = new Random(7);
        var entries = Enumerable.Range(0, 20).Select(i =>
        {
            var bytes = new byte[100 * 1024]; random.NextBytes(bytes);
            return ("assets/" + Hex(bytes) + ".png", bytes);
        }).ToList();
        var path = Zip("total.cvpgraphics", entries);
        foreach (var (name, _) in entries) PatchUncompressedSize(path, name, 15u << 20); // 15 MiB each, ratio ~150, total 300 MiB
        Assert.Equal(GraphicsShowFileWords.Expands, (await Refused(path)).Message);
    }

    [Fact]
    public async Task RefusesOversizedJson()
    {
        var (path, _) = await GoodAsync();
        var big = EditEntry("show.json", b => [.. b, .. Enumerable.Repeat((byte)' ', GraphicsShowPackageFormat.MaxShowBytes)]);
        Assert.Equal(GraphicsShowFileWords.Expands, (await Refused(Repack(path, big))).Message);
    }

    [Fact]
    public async Task RefusesHeaderThatUnderstatesSize()
    {
        var (path, _) = await GoodAsync();
        var real = new byte[300 * 1024]; new Random(3).NextBytes(real.AsSpan(0, 1024));
        var name = "assets/" + Hex(real) + ".png";
        var hostile = Repack(path, l => l.Prepend((name, real)), manifest: m =>
        {
            foreach (var e in m["entries"]!.AsArray()) if ((string)e!["path"]! == name) e["bytes"] = 1000;
        });
        PatchUncompressedSize(hostile, name, 1000);
        var counter = new GraphicsShowPackageReader.ReadCounter();
        var ex = await Assert.ThrowsAsync<GraphicsShowPackageException>(() => GraphicsShowPackageReader.ReadAsync(hostile, counter));
        Assert.Equal(GraphicsShowFileWords.Damaged(name), ex.Message);
        Assert.True(counter.Expanded <= GraphicsShowPackageFormat.RatioFloorBytes, $"read {counter.Expanded}");
    }

    // ---------------------------------------------------------------- manifest

    [Fact]
    public async Task RefusesMissingManifest()
    {
        var (path, _) = await GoodAsync();
        var hostile = Zip("nomanifest.cvpgraphics", Entries(path).Where(e => e.Name != "manifest.json"));
        await AssertDamaged(hostile, "manifest.json");
    }

    [Fact]
    public async Task RefusesNewerFormatWithTheVersionNumber()
    {
        var (path, _) = await GoodAsync();
        var ex = await Refused(Repack(path, manifest: m => m["formatVersion"] = 2));
        Assert.Equal("This file was made by a newer CoreVideo Pro (format 2). Update this app to import it.", ex.Message);
    }

    [Fact]
    public async Task RefusesOlderOrForeignFormat()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, manifest: m => m["formatVersion"] = 0, name: "a.cvpgraphics"), "manifest.json");
        await AssertDamaged(Repack(path, manifest: m => m["format"] = "zip", name: "b.cvpgraphics"), "manifest.json");
        await AssertDamaged(Repack(path, manifest: m => m["formatVersion"] = "1", name: "c.cvpgraphics"), "manifest.json");
    }

    [Fact]
    public async Task RefusesUndeclaredEntry()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, l => l.Append(("templates/extra-v1.json", "{}"u8.ToArray())), recompute: false), "templates/extra-v1.json");
    }

    [Fact]
    public async Task RefusesMissingDeclaredEntry()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, l => l.Where(e => e.Name != JpegPath), recompute: false), JpegPath);
    }

    [Fact]
    public async Task RefusesHashMismatch()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, EditEntry(PngPath, b => { var c = b.ToArray(); c[0] ^= 1; return c; }), recompute: false), PngPath);
    }

    [Fact]
    public async Task RefusesByteCountMismatch()
    {
        var (path, _) = await GoodAsync();
        var hostile = Repack(path, manifest: m =>
        {
            foreach (var e in m["entries"]!.AsArray()) if ((string)e!["path"]! == PngPath) e["bytes"] = PngBytes.Length + 1;
        });
        await AssertDamaged(hostile, PngPath);
    }

    [Fact]
    public async Task RefusesAnAssetWhoseNameIsNotItsHash()
    {
        var (path, _) = await GoodAsync();
        var name = "assets/" + new string('a', 64) + ".png";
        await AssertDamaged(Repack(path, l => l.Append((name, "x"u8.ToArray()))), name);
    }

    [Fact]
    public async Task RefusesDuplicateJsonKeysAndDeepJson()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, manifestText: t => "{\"appVersion\":\"x\"," + t[1..], name: "a.cvpgraphics"), "manifest.json");
        await AssertDamaged(Repack(path, EditEntry("show.json", b => [.. "{\"rows\":[],"u8.ToArray(), .. b[1..]]), name: "b.cvpgraphics"), "show.json");
        var deep = "{\"templateId\":\"design-x-abc123\",\"templateVersion\":1,\"x\":" + new string('[', 40) + new string(']', 40) + "}";
        await AssertDamaged(Repack(path, EditEntry(DesignTemplate, _ => Encoding.UTF8.GetBytes(deep)), name: "c.cvpgraphics"), DesignTemplate);
        var dup = "{\"templateId\":\"design-x-abc123\",\"templateVersion\":1,\"templateVersion\":1}";
        await AssertDamaged(Repack(path, EditEntry(DesignTemplate, _ => Encoding.UTF8.GetBytes(dup)), name: "d.cvpgraphics"), DesignTemplate);
        var deepShow = EditEntry("show.json", b => [.. Encoding.UTF8.GetBytes("{\"zz\":" + new string('[', 40) + new string(']', 40) + ","), .. b[1..]]);
        await AssertDamaged(Repack(path, deepShow, name: "e.cvpgraphics"), "show.json");
    }

    [Fact]
    public async Task RefusesAManifestThatIsNotAnObjectOrNotJson()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, manifestText: _ => "[]", name: "a.cvpgraphics"), "manifest.json");
        await AssertDamaged(Repack(path, manifestText: _ => "{not json", name: "b.cvpgraphics"), "manifest.json");
    }

    // ---------------------------------------------------------------- show.json

    [Fact]
    public async Task RefusesUnknownShowMember()
    {
        var (path, _) = await GoodAsync();
        var ex = await Refused(Repack(path, EditEntry("show.json", EditJson(n => n["rows"]![0]!["futureSetting"] = 1))));
        Assert.Equal(GraphicsShowFileWords.UnknownSettings, ex.Message);
        Assert.Equal("This file uses graphics settings this version of CoreVideo Pro doesn't know. Update this app to import it.", ex.Message);
    }

    [Fact]
    public async Task RefusesUnknownPaletteKeyAndUnknownRootMember()
    {
        var (path, _) = await GoodAsync();
        var palette = await Refused(Repack(path, EditEntry("show.json", EditJson(n => n["palette"]!["futureColour"] = "#fff")), name: "a.cvpgraphics"));
        Assert.Equal(GraphicsShowFileWords.UnknownSettings, palette.Message);
        var root = await Refused(Repack(path, EditEntry("show.json", EditJson(n => n["automationRules"] = new JsonArray())), name: "b.cvpgraphics"));
        Assert.Equal(GraphicsShowFileWords.UnknownSettings, root.Message);
    }

    [Fact]
    public async Task RefusesInvalidShowContent()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["rows"]![0]!["id"] = "Bad Id")), name: "a.cvpgraphics"), "show.json");
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["rows"]![1]!["id"] = "one")), name: "b.cvpgraphics"), "show.json");
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["rows"] = null)), name: "c.cvpgraphics"), "show.json");
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["rows"] = "nope")), name: "d.cvpgraphics"), "show.json");
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["feeds"]![0]!["format"] = "ftp")), name: "e.cvpgraphics"), "show.json");
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["designs"]![0]!["definitionPath"] = "templates/other-v1.json")), name: "f.cvpgraphics"), "show.json");
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["designs"]![0]!["templateId"] = "not-a-design")), name: "g.cvpgraphics"), "show.json");
        var tooMany = EditEntry("show.json", EditJson(n =>
        {
            var rows = n["rows"]!.AsArray();
            var template = rows[0]!.ToJsonString();
            for (var i = 0; i < 64; i++) { var r = JsonNode.Parse(template)!; r["id"] = "extra" + i; rows.Add(r); }
        }));
        await AssertDamaged(Repack(path, tooMany, name: "h.cvpgraphics"), "show.json");
    }

    [Fact]
    public async Task StripsCredentialReferenceAndEnablesNothing()
    {
        var (path, _) = await GoodAsync();
        var hostile = Repack(path, EditEntry("show.json", EditJson(n =>
        {
            foreach (var feed in n["feeds"]!.AsArray()) { feed!["credentialReference"] = Guid32; feed["enabled"] = true; }
        })));
        var package = await GraphicsShowPackageReader.ReadAsync(hostile);
        foreach (var feed in package.Content.Feeds)
        {
            var definition = feed.ToDefinition();
            Assert.Null(definition.CredentialReference);
            Assert.False(definition.Enabled);
        }
        Assert.DoesNotContain(Guid32, Ser(package.Content));
    }

    [Fact]
    public async Task ImagePathNeverSurvivesImport()
    {
        var (path, _) = await GoodAsync();
        var hostile = Repack(path, EditEntry("show.json", EditJson(n => n["rows"]![0]!["imagePath"] = @"C:\Users\x\logo.png")));
        // The row hash no longer matches the manifest item (the exporter never writes imagePath): refused as damaged.
        await AssertDamaged(hostile, "row:one");
    }

    // ---------------------------------------------------------------- definitions

    [Fact]
    public async Task RefusesTemplateWhoseInnerIdDiffersFromItsRecord()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, EditEntry(DesignTemplate, EditJson(n => n["templateId"] = "design-y-abc123")), name: "a.cvpgraphics"), DesignTemplate);
        await AssertDamaged(Repack(path, EditEntry(DesignTemplate, EditJson(n => n["templateVersion"] = 2)), name: "b.cvpgraphics"), DesignTemplate);
        await AssertDamaged(Repack(path, EditEntry("templates/lower-pin-v2.json", EditJson(n => n["templateId"] = "other")), name: "c.cvpgraphics"), "templates/lower-pin-v2.json");
    }

    [Fact]
    public async Task RefusesADefinitionAssetThatIsMissingOrHasAnotherHash()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, l => l.Where(e => e.Name != JpegPath), name: "a.cvpgraphics"), DesignTemplate);
        await AssertDamaged(Repack(path, EditEntry(DesignTemplate, EditJson(n => n["assets"]![1]!["sha256"] = new string('b', 64))), name: "b.cvpgraphics"), DesignTemplate);
    }

    [Fact]
    public async Task RefusesAnOrphanTemplateEntry()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, l => l.Append(("templates/orphan-v1.json", "{\"templateId\":\"orphan\",\"templateVersion\":1}"u8.ToArray()))), "templates/orphan-v1.json");
    }

    // ---------------------------------------------------------------- items

    [Fact]
    public async Task RefusesTamperedItemHash()
    {
        var (path, plan) = await GoodAsync();
        var key = plan.Manifest.Items[0].Key;
        await AssertDamaged(Repack(path, manifest: m => m["items"]![0]!["contentHash"] = new string('0', 64)), key);
    }

    [Fact]
    public async Task RefusesAMissingOrExtraItem()
    {
        var (path, plan) = await GoodAsync();
        var first = plan.Manifest.Items[0].Key;
        await AssertDamaged(Repack(path, manifest: m => m["items"]!.AsArray().RemoveAt(0), name: "a.cvpgraphics"), first);
        await AssertDamaged(Repack(path, manifest: m => m["items"]!.AsArray().Add(new JsonObject
        { ["key"] = "row:ghost", ["kind"] = "row", ["name"] = "Ghost", ["contentHash"] = new string('0', 64) }), name: "b.cvpgraphics"), "row:ghost");
    }

    [Fact]
    public async Task RefusesAChangedRowEvenWithFreshEntryHashes()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["rows"]![0]!["name"] = "Renamed"))), "row:one");
    }

    // ---------------------------------------------------------------- staging

    [Fact]
    public async Task StageAssetsRefusesAChangedFile()
    {
        var (path, _) = await GoodAsync();
        var package = await GraphicsShowPackageReader.ReadAsync(path);
        File.WriteAllBytes(path, File.ReadAllBytes(Repack(path, manifest: m => m["showName"] = "Changed", name: "other.cvpgraphics")));
        var assetRoot = P("stage-changed");
        var ex = await Assert.ThrowsAsync<GraphicsShowPackageException>(() =>
            GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, package.AssetHashes.Keys.ToArray(), assetRoot));
        Assert.Equal(GraphicsShowFileWords.FileChanged, ex.Message);
        Assert.False(Directory.Exists(Path.Combine(assetRoot, "assets")) && Directory.EnumerateFileSystemEntries(Path.Combine(assetRoot, "assets")).Any());
    }

    [Fact]
    public async Task StageAssetsKeepsSameHashFile()
    {
        var (path, _) = await GoodAsync();
        var package = await GraphicsShowPackageReader.ReadAsync(path);
        var assetRoot = P("stage-same");
        Directory.CreateDirectory(Path.Combine(assetRoot, "assets"));
        var existing = Path.Combine(assetRoot, PngPath);
        File.WriteAllBytes(existing, PngBytes);
        var stamp = new DateTime(2001, 1, 1, 0, 0, 0, DateTimeKind.Utc);
        File.SetLastWriteTimeUtc(existing, stamp);
        Assert.Equal(1, await GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, package.AssetHashes.Keys.ToArray(), assetRoot));
        Assert.Equal(stamp, File.GetLastWriteTimeUtc(existing));
        Assert.Equal(0, await GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, package.AssetHashes.Keys.ToArray(), assetRoot));
        Assert.Empty(Directory.GetFiles(Path.Combine(assetRoot, "assets"), "*.tmp"));
    }

    [Fact]
    public async Task StageAssetsRefusesADifferentFileWithTheSameName()
    {
        var (path, _) = await GoodAsync();
        var package = await GraphicsShowPackageReader.ReadAsync(path);
        var assetRoot = P("stage-repair");
        Directory.CreateDirectory(Path.Combine(assetRoot, "assets"));
        File.WriteAllBytes(Path.Combine(assetRoot, PngPath), "corrupt"u8.ToArray());
        var ex = await Assert.ThrowsAsync<GraphicsShowPackageException>(() =>
            GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, [PngPath], assetRoot));
        Assert.Equal($"A graphics asset on this PC needs repair: {Hex(PngBytes)}.png.", ex.Message);
        Assert.Equal("corrupt", File.ReadAllText(Path.Combine(assetRoot, PngPath)));
    }

    [Fact]
    public async Task StageAssetsNeverWritesOutsideAssetRoot()
    {
        var (path, _) = await GoodAsync();
        var package = await GraphicsShowPackageReader.ReadAsync(path);
        var target = P("elsewhere"); Directory.CreateDirectory(target);
        var link = P("linked-root");
        if (Junction(link, target))
        {
            await Assert.ThrowsAsync<GraphicsShowPackageException>(() =>
                GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, package.AssetHashes.Keys.ToArray(), link));
            Assert.Empty(Directory.EnumerateFileSystemEntries(target));

            // A junction where the assets folder should be is refused too.
            var root = P("root-with-linked-assets"); Directory.CreateDirectory(root);
            Assert.True(Junction(Path.Combine(root, "assets"), target));
            await Assert.ThrowsAsync<GraphicsShowPackageException>(() =>
                GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, package.AssetHashes.Keys.ToArray(), root));
            Assert.Empty(Directory.EnumerateFileSystemEntries(target));
        }
        // Paths that are not content-addressed asset entries are refused, whatever the archive holds.
        var assetRoot = P("stage-names");
        foreach (var bad in new[] { "show.json", "../" + PngPath, PngPath.ToUpperInvariant(), "assets/" + new string('a', 64) + ".png", DesignTemplate })
        {
            var ex = await Assert.ThrowsAsync<GraphicsShowPackageException>(() =>
                GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, [bad], assetRoot));
            Assert.StartsWith(DamagedPrefix, ex.Message);
        }
        Assert.False(Directory.Exists(Path.Combine(assetRoot, "assets")) && Directory.EnumerateFileSystemEntries(Path.Combine(assetRoot, "assets")).Any());
        await Assert.ThrowsAsync<GraphicsShowPackageException>(() =>
            GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, [PngPath], "relative-root"));
    }

    // ---------------------------------------------------------------- fix round 1: nothing but GraphicsShowPackageException escapes

    [Fact]
    public async Task RefusesNullMembersAsDamaged()
    {
        var (path, _) = await GoodAsync();
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["rows"]![0]!["id"] = null)), name: "a.cvpgraphics"), "show.json");
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["shotLayouts"]![0]!["rowIds"] = new JsonArray((JsonNode?)null))), name: "b.cvpgraphics"), "show.json");
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["rows"]![0]!["variants"] = new JsonArray(new JsonObject
            { ["id"] = null, ["name"] = "Guest", ["title"] = "", ["cells"] = new JsonObject() }))), name: "c.cvpgraphics"), "show.json");
        await AssertDamaged(Repack(path, EditEntry("show.json", EditJson(n => n["rows"]![0] = null)), name: "d.cvpgraphics"), "show.json");
    }

    /// <summary>Every JSON value in show.json (scalars and containers), replaced by null in turn: the reader either reads the file or
    /// refuses it with <see cref="GraphicsShowPackageException"/>. Nothing else may escape.</summary>
    [Fact]
    public async Task NullingAnyShowValueOnlyEverRefusesCleanly()
    {
        var (path, _) = await GoodAsync();
        var show = Entries(path).Single(e => e.Name == "show.json").Bytes;
        static IEnumerable<(JsonNode Parent, string? Key, int Index)> Slots(JsonNode node)
        {
            if (node is JsonObject o)
                foreach (var (key, value) in o.ToList())
                {
                    yield return (o, key, -1);
                    if (value is not null) foreach (var inner in Slots(value)) yield return inner;
                }
            else if (node is JsonArray a)
                for (var i = 0; i < a.Count; i++)
                {
                    yield return (a, null, i);
                    if (a[i] is { } value) foreach (var inner in Slots(value)) yield return inner;
                }
        }
        var count = Slots(JsonNode.Parse(show)!).Count();
        Assert.True(count > 50, $"only {count} values");
        var refused = 0;
        for (var i = 0; i < count; i++)
        {
            var root = JsonNode.Parse(show)!;
            var (parent, key, index) = Slots(root).ElementAt(i);
            if (key is not null) parent[key] = null; else parent[index] = null;
            var bytes = Encoding.UTF8.GetBytes(root.ToJsonString());
            var hostile = Repack(path, EditEntry("show.json", _ => bytes), name: $"null-{i}.cvpgraphics");
            try { await GraphicsShowPackageReader.ReadAsync(hostile); }
            catch (GraphicsShowPackageException) { refused++; }
            File.Delete(hostile);
        }
        Assert.True(refused > 0);
    }

    [Fact]
    public async Task StageAssetsSurfacesALockedDestinationAndLeavesNoTempFile()
    {
        var (path, _) = await GoodAsync();
        var package = await GraphicsShowPackageReader.ReadAsync(path);
        var assetRoot = P("stage-locked");
        var folder = Path.Combine(assetRoot, "assets");
        Directory.CreateDirectory(folder);
        var existing = Path.Combine(assetRoot, PngPath);
        File.WriteAllBytes(existing, PngBytes);
        using (new FileStream(existing, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            var ex = await Assert.ThrowsAsync<GraphicsShowPackageException>(() =>
                GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, [PngPath], assetRoot));
            Assert.StartsWith("Couldn't read the file", ex.Message);
        }
        Assert.Empty(Directory.GetFiles(folder, "*.tmp"));
    }

    [Fact]
    public async Task StageAssetsSurfacesAMoveFailureAndLeavesNoTempFile()
    {
        var (path, _) = await GoodAsync();
        var package = await GraphicsShowPackageReader.ReadAsync(path);
        var assetRoot = P("stage-blocked");
        var folder = Path.Combine(assetRoot, "assets");
        Directory.CreateDirectory(Path.Combine(assetRoot, PngPath)); // a folder squats on the image's name
        await Assert.ThrowsAsync<GraphicsShowPackageException>(() =>
            GraphicsShowPackageReader.StageAssetsAsync(path, package.PackageSha256, [PngPath], assetRoot));
        Assert.Empty(Directory.GetFiles(folder, "*.tmp"));
    }

    [Fact]
    public async Task UnreadableFileIsRefusedNotThrownRaw()
    {
        var (path, _) = await GoodAsync();
        using (new FileStream(path, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            var ex = await Refused(path);
            Assert.StartsWith("Couldn't read the file", ex.Message);
        }
        var missing = await Refused(P("missing.cvpgraphics"));
        Assert.StartsWith("Couldn't read the file", missing.Message);
    }

    [Fact]
    public async Task RefusesMoreTemplateEntriesThanAShowCanUse()
    {
        var names = Enumerable.Range(0, GraphicsDesignIds.MaxDesigns + 16 + 1).Select(i => $"templates/t{i}-v1.json").ToList();
        await AssertDamaged(Zip("templates.cvpgraphics", names.Select(n => (n, new byte[] { 1 }))), names[^1]);
    }

    [Fact]
    public async Task StripsCredentialsUnderACaseVariantFeedsKey()
    {
        var (path, _) = await GoodAsync();
        var hostile = Repack(path, EditEntry("show.json", EditJson(n =>
        {
            var o = n.AsObject();
            var feeds = o["feeds"]!; o.Remove("feeds");
            foreach (var feed in feeds.AsArray()) feed!["CredentialReference"] = Guid32;
            o["Feeds"] = feeds;
        })));
        var package = await GraphicsShowPackageReader.ReadAsync(hostile);
        Assert.DoesNotContain(Guid32, Ser(package.Content));
        Assert.All(package.Content.Feeds, f => Assert.Null(f.ToDefinition().CredentialReference));
    }

    [Fact]
    public async Task UnexpectedFaultInTheShowStepsIsKeptAsInnerException()
    {
        var (path, _) = await GoodAsync("fault.cvpgraphics");
        var counter = new GraphicsShowPackageReader.ReadCounter { Fault = () => throw new InvalidOperationException("reader bug 1234") };
        var error = await Assert.ThrowsAsync<GraphicsShowPackageException>(() => GraphicsShowPackageReader.ReadAsync(path, counter));
        var inner = Assert.IsType<InvalidOperationException>(error.InnerException);
        Assert.Equal("reader bug 1234", inner.Message);
        Assert.NotNull(inner.StackTrace);
    }
}
