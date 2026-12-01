using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Task 4.5 fix round 1: the rail's key preview feed. The renewal is the core's top-level request (no media-core-sync, no
/// snapshot), and a snapshot can never erase a texture the core announced once.</summary>
public sealed class GraphicsKeyPreviewFeedTests
{
    private sealed class Transport : IGraphicsKeyPreviewTransport
    {
        public List<int> Demands { get; } = [];
        public int CoreGeneration { get; set; } = 1;
        public Task SetGraphicsKeyPreviewDemandAsync(int leaseMs, CancellationToken cancellationToken = default) { Demands.Add(leaseMs); return Task.CompletedTask; }
    }

    private static GraphicsKeyPreviewSharedTexture Texture(long epoch, string handle = "0x1A2B", int generation = 1) => new()
    {
        Epoch = epoch, CoreGeneration = generation, Texture = new ProgramSharedTexture { SharedHandleHex = handle, Width = 480, Height = 270 }
    };

    [Fact]
    public async Task RenewalUsesTheTopLevelRequestAndNeverASyncOrASnapshot()
    {
        var transport = new Transport();
        var feed = new GraphicsKeyPreviewFeed(transport, () => true);
        await feed.SendLeaseAsync(3000);
        await feed.SendLeaseAsync(0);
        Assert.Equal(new[] { 3000, 0 }, transport.Demands);
        // The feed's only way out is the transport above: it holds no bridge, so it cannot reach SyncAsync or raise a snapshot.
        var source = string.Join(Environment.NewLine, new[] { "native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsKeyPreview.cs", "native-shell/CoreVideoPro.WinUI/Services/GraphicsKeyPreviewFeed.cs" }
            .SelectMany(file => File.ReadAllLines(RepoFile(file))).Where(line => !line.TrimStart().StartsWith("//", StringComparison.Ordinal)));
        Assert.DoesNotContain("SyncAsync", source);
        Assert.DoesNotContain("media-core-sync", source);
    }

    [Fact]
    public async Task ACoreThatIsNotRunningHasNothingToRenew()
    {
        var transport = new Transport();
        var feed = new GraphicsKeyPreviewFeed(transport, () => false);
        await feed.SendLeaseAsync(3000);
        Assert.Empty(transport.Demands);
        await new GraphicsKeyPreviewFeed(null, () => true).SendLeaseAsync(3000); // a bridge without the transport: no throw
    }

    [Theory]
    [InlineData("starting")]
    [InlineData("off")]
    [InlineData("live")]
    [InlineData("")]
    public void ASnapshotNeverErasesATextureTheCoreAnnouncedOnce(string lateState)
    {
        var feed = new GraphicsKeyPreviewFeed(null, () => true);
        Assert.True(feed.ApplyTexture(Texture(4)));
        feed.ApplyState(lateState); // out of order: a snapshot captured before the first export arrives after the fact
        Assert.NotNull(feed.Texture);
        Assert.Equal(4, feed.Texture!.Epoch);
        Assert.Equal(lateState, feed.State);
    }

    [Fact]
    public void OnlyANewerFactAnExplicitUnsupportedOrAStopClearsIt()
    {
        var feed = new GraphicsKeyPreviewFeed(null, () => true);
        feed.ApplyTexture(Texture(1));
        Assert.True(feed.ApplyTexture(Texture(2, "0x3C4D"))); // a respawned core or a new exporter: the newest fact wins, even at a lower epoch
        Assert.Equal("0x3C4D", feed.Texture!.Texture.SharedHandleHex);
        Assert.True(feed.ApplyTexture(Texture(1, "0x5E6F")));
        Assert.Equal("0x5E6F", feed.Texture!.Texture.SharedHandleHex);
        Assert.False(feed.ApplyTexture(Texture(1, "0x5E6F"))); // the same fact again changes nothing
        feed.LeaseStopped(); // the shell stopped the lease: the exporter is retired, so the old handle is dead
        Assert.Null(feed.Texture);
        feed.ApplyTexture(Texture(9));
        Assert.True(feed.ApplyState("unsupported"));
        Assert.Null(feed.Texture);
    }

    [Fact]
    public void AStateWordReportsAChangeOnlyWhenItChanged()
    {
        var feed = new GraphicsKeyPreviewFeed(null, () => true);
        Assert.True(feed.ApplyState("starting"));
        Assert.False(feed.ApplyState("starting"));
        Assert.True(feed.ApplyState("live"));
    }

    [Fact]
    public void ARespawnedCoreClearsTheFrozenPictureUntilItsOwnFact()
    {
        var transport = new Transport();
        var feed = new GraphicsKeyPreviewFeed(transport, () => true);
        Assert.True(feed.ApplyTexture(Texture(1, "0xAAA", generation: 1)));
        Assert.NotNull(feed.Texture);
        transport.CoreGeneration = 2; // the core died and was respawned: the old handle is dead
        Assert.Null(feed.Texture);
        Assert.True(feed.ApplyTexture(Texture(1, "0xBBB", generation: 2)));
        Assert.Equal("0xBBB", feed.Texture!.Texture.SharedHandleHex);
    }

    [Fact]
    public void ALateFactFromTheOldCoreCannotOverwriteTheNewOne()
    {
        var transport = new Transport { CoreGeneration = 2 };
        var feed = new GraphicsKeyPreviewFeed(transport, () => true);
        Assert.True(feed.ApplyTexture(Texture(1, "0xBBB", generation: 2)));
        Assert.False(feed.ApplyTexture(Texture(5, "0xAAA", generation: 1))); // a higher epoch from the dead core still loses
        Assert.Equal("0xBBB", feed.Texture!.Texture.SharedHandleHex);
    }

    [Fact]
    public void AReplayedCachedFactFromBeforeTheRespawnCannotResurrectAnOldHandle()
    {
        var transport = new Transport();
        var feed = new GraphicsKeyPreviewFeed(transport, () => true);
        feed.ApplyTexture(Texture(1, "0xAAA", generation: 1));
        transport.CoreGeneration = 2;
        Assert.False(feed.ApplyTexture(Texture(1, "0xAAA", generation: 1))); // the host replays its cached fact
        Assert.Null(feed.Texture);
    }

    [Fact]
    public void TheNewCoresFactArrivingBeforeAnythingObservedTheRespawnStillWins()
    {
        var transport = new Transport();
        var feed = new GraphicsKeyPreviewFeed(transport, () => true);
        feed.ApplyTexture(Texture(1, "0xAAA", generation: 1));
        transport.CoreGeneration = 2; // nothing has looked since the respawn
        Assert.True(feed.ApplyTexture(Texture(1, "0xBBB", generation: 2)));
        Assert.Equal("0xBBB", feed.Texture!.Texture.SharedHandleHex);
    }

    [Fact]
    public void ASnapshotOfARespawnedCoreAlsoClearsTheOldPicture()
    {
        var transport = new Transport();
        var feed = new GraphicsKeyPreviewFeed(transport, () => true);
        feed.ApplyTexture(Texture(1, generation: 1));
        transport.CoreGeneration = 2;
        Assert.True(feed.ApplyState("starting")); // changed: the picture went away
        Assert.Null(feed.Texture);
    }

    private static string RepoFile(string relative)
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
            if (File.Exists(Path.Combine(dir.FullName, relative))) return Path.Combine(dir.FullName, relative);
        throw new FileNotFoundException(relative);
    }
}
