using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1424 Task 4 fix round 1: only an <c>ohg.gfx.*.in</c> press adds a missing feed row, and only its own; an "out" press adds
/// nothing, so a Q&amp;A or Headline row deleted in Manage stays deleted. Runs the control surface's pre-step against a real playout service
/// in a temp directory.</summary>
public sealed class StudioControlSurfaceFeedRowTests : IDisposable
{
    private readonly string _dir = Path.Combine(Path.GetTempPath(), "cvp-feedrows-" + Guid.NewGuid().ToString("N"));
    private readonly NativeGraphicsState _state = new()
    {
        CoreEpoch = "core-a", SchemaVersion = 1,
        Templates = [new NativeGraphicsTemplate { TemplateId = "compact-solid", TemplateVersion = 1, Name = "compact-solid", Family = "lower-third", Runtime = "compatibility" }],
    };

    public void Dispose() { try { Directory.Delete(_dir, true); } catch { } }

    private static Task<NativeGraphicsOperationResult> Accept(string action, string body, CancellationToken _) =>
        Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, CurrentRevision = 1, Reason = "accepted" });

    /// <summary>A show whose feed rows were deleted: one plain Title row only.</summary>
    private async Task<GraphicsPlayoutService> ShowWithoutFeedRows()
    {
        var session = new GraphicsWorkspaceSession(Accept, () => _state); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_dir, "show.json")), session);
        var playout = new GraphicsPlayoutService(library, Accept, () => _state);
        var title = new GraphicsPlaylistRow
        {
            Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Show title", TemplateId = "compact-solid", TemplateVersion = 1,
            Fields = new Dictionary<string, JsonElement> { ["name"] = JsonSerializer.SerializeToElement("Hello") },
        };
        Assert.True(await library.SavePlaylistAsync([title]), library.Status);
        return playout;
    }

    [Fact]
    public async Task OutPressWithTheFeedRowsDeletedAddsNothing()
    {
        var playout = await ShowWithoutFeedRows();
        foreach (var id in new[] { "ohg.gfx.question.out", "ohg.gfx.headline.out" })
            Assert.Null(await StudioControlSurface.PrepareFeedActionAsync(playout, id));
        Assert.DoesNotContain(playout.Playlist, r => r.Feed is not null);
    }

    [Fact]
    public async Task InPressAddsOnlyItsOwnMissingRow()
    {
        var playout = await ShowWithoutFeedRows();
        Assert.Null(await StudioControlSurface.PrepareFeedActionAsync(playout, "ohg.gfx.question.in"));
        Assert.NotNull(playout.FeedRow(GraphicsPlaylistRow.QuestionFeed));
        Assert.Null(playout.FeedRow(GraphicsPlaylistRow.HeadlineFeed)); // a deleted Headline row stays deleted

        Assert.Null(await StudioControlSurface.PrepareFeedActionAsync(playout, "ohg.gfx.headline.in"));
        Assert.NotNull(playout.FeedRow(GraphicsPlaylistRow.HeadlineFeed));
        Assert.Single(playout.Playlist, r => r.Feed == GraphicsPlaylistRow.QuestionFeed);
    }

    [Fact]
    public async Task HeadlineInDoesNotResurrectADeletedQaRow()
    {
        var playout = await ShowWithoutFeedRows();
        Assert.Null(await StudioControlSurface.PrepareFeedActionAsync(playout, "ohg.gfx.headline.in"));
        Assert.NotNull(playout.FeedRow(GraphicsPlaylistRow.HeadlineFeed));
        Assert.Null(playout.FeedRow(GraphicsPlaylistRow.QuestionFeed));
    }
}
