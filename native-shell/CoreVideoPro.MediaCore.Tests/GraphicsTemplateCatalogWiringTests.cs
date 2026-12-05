using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>F.0 review M4: the three bridge lines that make the catalog cache work. If one regressed, consumers would get summary rows with
/// no fields or layers (or a stale cache after a respawn). The bridge needs a live core process to construct, so these pin the source the
/// way GraphicsObservedWithoutZoomCaptureTests does; the cache behaviour itself is GraphicsTemplateCatalogCacheTests.</summary>
public sealed class GraphicsTemplateCatalogWiringTests
{
    [Fact]
    public void TheHandshakeOptsInAndTheBridgeAppliesResetsAndRepublishes()
    {
        var supervisor = File.ReadAllText(FindRepoFile(Path.Combine("native-shell", "CoreVideoPro.MediaCore", "Services", "MediaCoreSupervisor.cs")));
        var handshake = Body(supervisor, "[\"type\"] = \"handshake\",", "},");
        Assert.Contains("[\"graphicsCatalog\"] = \"fetch\"", handshake);

        var bridge = File.ReadAllText(FindRepoFile(Path.Combine("native-shell", "CoreVideoPro.MediaCore", "Services", "MediaCoreBridgeService.cs")));
        var sync = Body(bridge, "private async Task<NativeMediaCoreStateSnapshot> SyncCoreAsync(", "private async Task RefreshAfterTemplateCatalogAsync()");
        var apply = sync.IndexOf("_templateCatalog.Apply(graphics)", StringComparison.Ordinal);
        var publish = sync.IndexOf("PublishSnapshot(snapshot);", StringComparison.Ordinal);
        Assert.True(apply >= 0 && publish > apply, "SyncCoreAsync applies the catalog cache before it publishes or returns the snapshot");
        Assert.Contains("_templateCatalog.Reset();", Body(bridge, "private void StopCore(Action stopSupervisor)", "private int _rosterBarrierRestartCount;"));
        Assert.Contains("_templateCatalog.CatalogArrived += () => _ = RefreshAfterTemplateCatalogAsync();", bridge);
        Assert.Contains("() => _syncScheduler.CommandActive", bridge);
    }

    private static string Body(string source, string declaration, string endMarker)
    {
        var start = source.IndexOf(declaration, StringComparison.Ordinal);
        Assert.True(start >= 0, $"'{declaration}' not found");
        var end = source.IndexOf(endMarker, start, StringComparison.Ordinal);
        Assert.True(end >= 0, $"'{endMarker}' not found after '{declaration}'");
        return source[start..end];
    }

    private static string FindRepoFile(string relativePath)
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            var candidate = Path.Combine(dir.FullName, relativePath);
            if (File.Exists(candidate)) return candidate;
        }
        throw new FileNotFoundException($"Could not locate {relativePath} above {AppContext.BaseDirectory}.");
    }
}
