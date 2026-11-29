using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>P1 Task 12: Q&amp;A question and Headline rows. The show engine supplies data and visibility requests; the row owns
/// what is on air, a new question waits for approval, and an engine-shown row is listed with owner "auto".</summary>
public sealed partial class GraphicsPlayoutServiceTests
{
    private async Task<GraphicsPlayoutService> BuildWithFeedRows()
    {
        var (library, service) = Build();
        Assert.True(await library.SavePlaylistAsync(GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarters.All[0], _state, ohgEnabled: true)), library.Status);
        return service;
    }

    private static string Field(GraphicsPlaylistRow row, string key) => row.Fields.TryGetValue(key, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString()! : "";

    [Fact]
    public async Task DefaultPlaylistWithOhgAddsTheQaQuestionAndHeadlineRows()
    {
        Assert.DoesNotContain(GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarters.All[0], _state), r => r.Feed is not null);
        var service = await BuildWithFeedRows();
        var question = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        var headline = service.FeedRow(GraphicsPlaylistRow.HeadlineFeed)!;
        Assert.Equal((GraphicsPlaylistRow.Title, "Q&A question", ""), (question.Kind, question.Name, question.Hotkey));
        Assert.Equal((GraphicsPlaylistRow.Title, "Headline"), (headline.Kind, headline.Name));
        Assert.Equal("lower-third", _state.Templates.Single(t => t.TemplateId == question.TemplateId).Family);
        Assert.Equal("", Field(question, "name"));
    }

    [Fact]
    public async Task EnsureFeedRowsAddsOnlyTheMissingRowsAndTwoRowsCannotShareAFeed()
    {
        var (library, service) = Build();
        Assert.True(await library.SavePlaylistAsync(GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarters.All[0], _state)), library.Status);
        Assert.Null(await service.EnsureFeedRowsAsync());
        Assert.Null(await service.EnsureFeedRowsAsync());
        Assert.Single(service.Playlist, r => r.Feed == GraphicsPlaylistRow.QuestionFeed);
        Assert.Single(service.Playlist, r => r.Feed == GraphicsPlaylistRow.HeadlineFeed);
        var duplicate = service.FeedRow(GraphicsPlaylistRow.HeadlineFeed)! with { Id = "headline-2" };
        Assert.False(await library.SavePlaylistAsync([.. service.Playlist, duplicate]));
        // A feed is only valid on a Title row.
        Assert.False((new GraphicsPlaylistRow { Id = "x", Kind = GraphicsPlaylistRow.Logo, Name = "X", Feed = GraphicsPlaylistRow.QuestionFeed }).IsValid);
    }

    [Fact]
    public async Task ANewQuestionWaitsForApprovalAndApproveFillsTheRowWithoutShowingIt()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Why now?", "Ada"));
        Assert.Equal(new GraphicsFeedQuestion("Why now?", "from Ada"), service.NextQuestion);
        Assert.Equal("", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name")); // not on the row yet
        ClearCommands();
        var approved = await service.ApproveQuestionAsync();
        Assert.True(approved.Accepted, approved.Reason);
        var row = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        Assert.Equal(("Why now?", "from Ada"), (Field(row, "name"), Field(row, "title")));
        Assert.Null(service.NextQuestion);
        Assert.Equal(1, service.ApprovedQuestions);
        Assert.Empty(Commands); // nothing created, cued or shown
        Assert.Empty(service.Strip.OnProgram);
        // The same question offered again is already on the row: nothing waits.
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Why now?", "Ada"));
        Assert.Null(service.NextQuestion);
    }

    [Fact]
    public async Task SkipDropsTheQuestionAndItStaysSkippedWhenOfferedAgain()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Off topic?", "Bo"));
        service.SkipQuestion();
        Assert.Null(service.NextQuestion);
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Off topic?", "Bo"));
        Assert.Null(service.NextQuestion);
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Next one?", "Cy"));
        Assert.Equal("Next one?", service.NextQuestion?.Text);
        Assert.Equal(0, service.ApprovedQuestions);
    }

    [Fact]
    public async Task AnEngineShowIsListedAsAutoAndAnOperatorHideEndsIt()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Why now?", "Ada"));
        var shown = await service.ShowFeedAsync(GraphicsPlaylistRow.QuestionFeed, auto: true);
        Assert.True(shown.Accepted, shown.Reason);
        var chip = Assert.Single(service.Strip.OnProgram);
        Assert.Equal((GraphicsPlayoutService.AutoOwner, "qa-question"), (chip.Owner, chip.RowId));
        Assert.Equal(1, service.ApprovedQuestions); // the engine's show request approved the waiting question
        // Asking again while it is on air replays nothing.
        ClearCommands();
        Assert.True((await service.ShowFeedAsync(GraphicsPlaylistRow.QuestionFeed, auto: true)).Accepted);
        Assert.Empty(Commands);
        Assert.True((await service.PlayOutAsync(chip.InstanceId)).Accepted);
        Assert.Empty(service.Strip.OnProgram);
        // The operator's own Show afterwards is a playlist chip again.
        Assert.True((await service.ShowFeedAsync(GraphicsPlaylistRow.QuestionFeed, auto: false)).Accepted);
        Assert.Equal("playlist", Assert.Single(service.Strip.OnProgram).Owner);
    }

    [Fact]
    public async Task HeadlineTextOnAnOnAirRowWaitsForUpdate()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.HeadlineFeed, GraphicsPlayoutService.HeadlineFields("Ann Lee · Santa Venetia"));
        Assert.True((await service.ShowFeedAsync(GraphicsPlaylistRow.HeadlineFeed, auto: true)).Accepted);
        var row = service.FeedRow(GraphicsPlaylistRow.HeadlineFeed)!;
        ClearCommands();
        await service.OfferFeedAsync(GraphicsPlaylistRow.HeadlineFeed, GraphicsPlayoutService.HeadlineFields("Bo Ek · Oslo"));
        Assert.Equal("Bo Ek · Oslo", Field(service.FeedRow(GraphicsPlaylistRow.HeadlineFeed)!, "name"));
        Assert.DoesNotContain(Bodies("graphics.instance.update"), b => b.GetProperty("target").GetString() == "program");
        service.Observe(_state);
        Assert.Contains("name", service.DirtyFieldsOnAir(row.Id)); // the amber "edits not on air" state: Update carries it
    }

    [Fact]
    public async Task AFeedRowWithNoTextRefusesShowAndALongQuestionIsClipped()
    {
        var service = await BuildWithFeedRows();
        var refused = await service.ShowFeedAsync(GraphicsPlaylistRow.HeadlineFeed, auto: true);
        Assert.False(refused.Accepted);
        Assert.Contains("no text", refused.Reason);
        var clipped = GraphicsPlayoutService.QuestionFields(new string('é', 279), "Ada")["name"];
        Assert.True(System.Text.Encoding.UTF8.GetByteCount(clipped) <= GraphicsPlayoutService.FeedTextLimitBytes);
        Assert.EndsWith("…", clipped);
    }
}
