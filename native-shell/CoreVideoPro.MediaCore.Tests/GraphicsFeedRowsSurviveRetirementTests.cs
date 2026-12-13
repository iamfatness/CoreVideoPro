using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>#1424 Task 4: retiring the OHG show engine never changes a saved show. The Q&amp;A question and Headline rows keep their persisted
/// feed ids (<c>ohg.question</c>, <c>ohg.headline</c>) and the Q&amp;A row its local queue, through a save and reload and through a
/// <c>.cvpgraphics</c> export. The default playlist has no feed rows: they are added only on request.</summary>
public sealed class GraphicsFeedRowsSurviveRetirementTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-feed-rows-retire-" + Guid.NewGuid().ToString("N"));
    private readonly NativeGraphicsState _state = new() { CoreEpoch = "core-a", SchemaVersion = 1, Templates = [.. GraphicsWireCatalog.Core()] };

    public void Dispose()
    {
        try { if (Directory.Exists(_directory)) Directory.Delete(_directory, recursive: true); }
        catch (IOException) { }
    }

    private GraphicsWorkspaceLibrary Library()
    {
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult()), () => _state);
        session.Observe(_state);
        return new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(Path.Combine(_directory, "show.json")), session);
    }

    private static readonly GraphicsQuestionQueue Queue = new()
    {
        Items = [new GraphicsQuestionItem { Id = "q-1", Asker = "Ada", Text = "Why now?" }, new GraphicsQuestionItem { Id = "q-2", Text = "What is next?" }],
        CurrentId = "q-1",
    };

    /// <summary>The starter rows plus the two feed rows, with a two-question queue on the Q&amp;A row.</summary>
    private IReadOnlyList<GraphicsPlaylistRow> ShowWithFeedRows()
    {
        var starter = GraphicsShowStarters.All[0];
        var rows = GraphicsWorkspaceLibrary.DefaultPlaylistFor(starter, _state);
        var lowerThird = GraphicsShowStarters.Prepare(starter, _state)[0];
        return [.. rows, .. GraphicsWorkspaceLibrary.OhgFeedRows(lowerThird.Template, lowerThird.Draft.Style, rows)
            .Select(r => r.Feed == GraphicsPlaylistRow.QuestionFeed ? r with { Questions = Queue } : r)];
    }

    private static void AssertFeedRows(IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var question = Assert.Single(rows, r => r.Feed == "ohg.question");
        Assert.Single(rows, r => r.Feed == "ohg.headline");
        Assert.NotNull(question.Questions);
        Assert.Equal(Queue.Items, question.Questions!.Items);
        Assert.Equal("q-1", question.Questions.CurrentId);
    }

    [Fact]
    public async Task ShowFileWithQaQueueAndHeadline_RoundTripsUnchanged()
    {
        var library = Library();
        await library.LoadAsync();
        Assert.True(await library.SavePlaylistAsync(ShowWithFeedRows()), library.Status);
        var path = Path.Combine(_directory, "show.json");
        var savedBytes = File.ReadAllBytes(path);
        var before = JsonSerializer.Serialize(library.Document);

        var reloaded = Library();
        await reloaded.LoadAsync();
        AssertFeedRows(reloaded.Document.Playlist);
        Assert.Equal(before, JsonSerializer.Serialize(reloaded.Document));

        // Saving the reloaded rows again writes the same file.
        Assert.True(await reloaded.SavePlaylistAsync(reloaded.Document.Playlist), reloaded.Status);
        Assert.Equal(savedBytes, File.ReadAllBytes(path));
    }

    [Fact]
    public async Task CvpgraphicsExport_KeepsBothFeedRows()
    {
        var document = new GraphicsShowDocument { Playlist = [.. ShowWithFeedRows()] };
        var context = new GraphicsShowExportContext(GraphicsWireCatalog.Core(), [], new Dictionary<string, string>(), GraphicsPalette.Default, "1.2.3",
            new DateTimeOffset(2026, 12, 12, 12, 0, 0, TimeSpan.Zero));
        var plan = GraphicsShowExport.Select(document, new GraphicsShowExportOptions("Feed rows", null), context);
        Assert.Null(plan.Refusal);
        Directory.CreateDirectory(_directory);
        var package = Path.Combine(_directory, "feed-rows.cvpgraphics");
        await GraphicsShowPackageWriter.WriteAsync(plan, package, false);

        var read = await GraphicsShowPackageReader.ReadAsync(package);
        AssertFeedRows(read.Content.Rows);
    }

    [Fact]
    public void DefaultPlaylist_HasNoFeedRows()
    {
        // The engine-era switch is gone: the default playlist takes only the starter and the catalog.
        var method = typeof(GraphicsWorkspaceLibrary).GetMethod(nameof(GraphicsWorkspaceLibrary.DefaultPlaylistFor))!;
        Assert.Equal([typeof(GraphicsShowStarter), typeof(NativeGraphicsState)], method.GetParameters().Select(p => p.ParameterType));
        foreach (var starter in GraphicsShowStarters.All)
        {
            Assert.DoesNotContain(GraphicsWorkspaceLibrary.DefaultPlaylistFor(starter, _state), r => r.Feed is not null);
        }
    }
}
