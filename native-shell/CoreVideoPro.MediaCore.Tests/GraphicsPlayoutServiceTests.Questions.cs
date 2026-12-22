using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Task 8.3 (owner ruling 2026-12-03): Q&amp;A without the OHG show engine. The operator adds the Q&amp;A row from Manage, types or
/// pastes questions into the row's local queue (saved in the show file), Show puts the current question up through the normal Show, and
/// Next loads the next one: on air it waits for Update (amber, no entrance replay). The OHG path (OfferFeed / Approve) is untouched and
/// stays pinned by GraphicsPlayoutServiceTests.Feeds.</summary>
public sealed partial class GraphicsPlayoutServiceTests
{
    private async Task<(GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Service, GraphicsPlaylistRow Row)> BuildWithQuestionRow()
    {
        var (library, service) = await BuildWithDefaultPlaylist();
        service.LocalQuestions = () => true; // no Mukana source connected, so the local queue is used
        var added = await service.AddQuestionRowAsync();
        Assert.True(added.Accepted, added.Reason);
        return (library, service, service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!);
    }

    private static GraphicsQuestionDraft[] Drafts(params (string? Asker, string Text)[] items) => items.Select(i => new GraphicsQuestionDraft(i.Asker, i.Text)).ToArray();

    [Fact]
    public async Task AddQuestionRowAddsOneEmptyQaRowWithoutOhgAndRefusesASecond()
    {
        var (_, service, row) = await BuildWithQuestionRow();
        Assert.Equal((GraphicsPlaylistRow.Title, "Q&A question", GraphicsPlaylistRow.QuestionFeed, ""), (row.Kind, row.Name, row.Feed, row.Hotkey));
        Assert.Equal("compact-solid", row.TemplateId); // no pack Q&A template in this show: the same lower third the OHG rows use
        Assert.Equal("", Field(row, "name"));
        Assert.Null(service.FeedRow(GraphicsPlaylistRow.HeadlineFeed)); // only the Q&A row: the Headline stays OHG's
        var second = await service.AddQuestionRowAsync();
        Assert.False(second.Accepted);
        Assert.Contains("already", second.Reason);
        Assert.Single(service.Playlist, r => r.Feed == GraphicsPlaylistRow.QuestionFeed);
    }

    [Fact]
    public void TheQaTemplateIsTheShowPacksQaQuestionWhenThePackHasOne()
    {
        NativeGraphicsTemplate Pack(string id, string pack, string family = "lower-third", string tile = "") =>
            Template(id, family, "declarative", "name", "title") with { Pack = new NativeGraphicsTemplatePack { Id = pack, Name = pack, Genre = "studio" }, TileName = tile };
        NativeGraphicsTemplate[] packs = [
            Pack("hour-lower-third", "hour"), Pack("hour-qa-question", "hour"), Pack("hour-tile-name", "hour", tile: "full"), Pack("hour-tile-name-compact", "hour", tile: "compact"),
            Pack("talk-lower-third", "talk"), Pack("talk-tile-name", "talk", tile: "full"), Pack("talk-tile-name-compact", "talk", tile: "compact")];
        var catalog = _state.Templates.Concat(packs).ToArray();
        GraphicsPlaylistRow Guest(string template) => new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest", TemplateId = template, TemplateVersion = 1 };
        Assert.Equal("hour-qa-question", GraphicsPlayoutService.QuestionTemplate(catalog, [Guest("hour-lower-third")])!.TemplateId);
        // A pack with no Q&A template, and a show with no pack look, both keep the OHG rows' lower third.
        Assert.Equal("compact-solid", GraphicsPlayoutService.QuestionTemplate(catalog, [Guest("talk-lower-third")])!.TemplateId);
        Assert.Equal("compact-solid", GraphicsPlayoutService.QuestionTemplate(catalog, [])!.TemplateId);
        Assert.Null(GraphicsPlayoutService.QuestionTemplate([Template("centered-title", "title", "declarative")], []));
    }

    [Fact]
    public async Task QuestionsAreSavedInTheShowFileAndSurviveAReload()
    {
        var (_, service, _) = await BuildWithQuestionRow();
        var added = await service.AddQuestionsAsync(Drafts(("Ada", "Why now?"), (null, "What is next?")));
        Assert.True(added.Accepted, added.Reason);
        var (reloadedLibrary, reloaded) = Build();
        await reloadedLibrary.LoadAsync();
        Assert.Equal(["Why now?", "What is next?"], reloaded.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!.Waiting.Select(q => q.Text));
    }

    [Fact]
    public async Task ShowLoadsTheFirstQuestionOntoTheRowAndAReloadDoesNotBringItBack()
    {
        var (_, service, row) = await BuildWithQuestionRow();
        await service.AddQuestionsAsync(Drafts(("Ada", "Why now?"), (null, "What is next?")));
        ClearCommands();
        Assert.Null(await service.PrepareQuestionShowAsync(row.Id));
        var loaded = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        Assert.Equal(("Why now?", "from Ada"), (Field(loaded, "name"), Field(loaded, "title")));
        Assert.Equal(["What is next?"], loaded.Questions!.Waiting.Select(q => q.Text));
        Assert.Empty(Commands); // preparing a Show only writes the row; the Show itself is the normal row Show
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!))).Accepted);
        var shown = _state.Instances.Single(i => i.InstanceId == GraphicsPlayoutService.InstanceIdFor(row.Id, ""));
        Assert.Equal("Why now?", shown.Fields.Name);
        Assert.NotEqual(0, shown.ProgramRevision);
        var (reloadedLibrary, reloaded) = Build();
        await reloadedLibrary.LoadAsync();
        var after = reloaded.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!;
        Assert.Equal(["What is next?"], after.Waiting.Select(q => q.Text));
        Assert.True(after.Items.Single(q => q.Text == "Why now?").Answered);
        // Fix round 1c (corrected ruling): Show always shows the question the pointer is on, aired or not: a second Show (the row was hidden
        // and is shown again) keeps the same question. Only Next advances.
        Assert.Null(await service.PrepareQuestionShowAsync(row.Id));
        Assert.Equal("Why now?", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"));
    }

    [Fact]
    public async Task ShowWithNoQuestionsRefusesWithTheReason()
    {
        var (_, service, row) = await BuildWithQuestionRow();
        var refusal = await service.PrepareQuestionShowAsync(row.Id);
        Assert.Equal("Q&A question has no questions waiting. Add one in its DATA card.", refusal);
        Assert.Equal(refusal, service.Refusal(row.Id));
    }

    [Fact]
    public async Task NextOffAirOnlyAdvancesTheCurrentQuestion()
    {
        var (_, service, row) = await BuildWithQuestionRow();
        await service.AddQuestionsAsync(Drafts(("Ada", "First?"), ("Bo", "Second?")));
        ClearCommands();
        var next = await service.NextQuestionAsync();
        Assert.True(next.Accepted, next.Reason);
        Assert.Equal(("First?", "from Ada"), (Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"), Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "title")));
        Assert.True((await service.NextQuestionAsync()).Accepted);
        Assert.Equal(("Second?", "from Bo"), (Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"), Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "title")));
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.trigger" or "graphics.instance.create");
        Assert.Empty(service.Strip.OnProgram);
        // Fix round 1b: the end of the list. Nothing aired off air, so the first question is passed over, still waiting in its place; Next
        // never loops back to it and says how many were passed over.
        var end = await service.NextQuestionAsync();
        Assert.False(end.Accepted);
        Assert.Equal("Q&A question is at the end of its list: 1 skipped.", end.Reason);
        Assert.Equal("Second?", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"));
        Assert.Equal(["First?"], service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!.Waiting.Select(q => q.Text));
    }

    [Fact]
    public async Task LoadByIdPutsThatWaitingQuestionOnTheRowAndShowsNothing()
    {
        // Remote protocol v0 qa.in {id}: like Next, but to the named question; the ones passed over stay waiting.
        var (_, service, _) = await BuildWithQuestionRow();
        await service.AddQuestionsAsync(Drafts(("Ada", "First?"), ("Bo", "Second?"), (null, "Third?")));
        var queue = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!;
        var third = queue.Items[2].Id;
        ClearCommands();
        var loaded = await service.LoadQuestionByIdAsync(third);
        Assert.True(loaded.Accepted, loaded.Reason);
        Assert.Equal("Third?", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"));
        Assert.Equal(third, service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!.CurrentId);
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.trigger");
        Assert.True((await service.LoadQuestionByIdAsync(third)).Accepted); // already on the row
        Assert.Equal(["First?", "Second?"], service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!.Waiting.Select(q => q.Text));
        var unknown = await service.LoadQuestionByIdAsync("q-99");
        Assert.False(unknown.Accepted);
        Assert.Equal("That question is not waiting.", unknown.Reason);
    }

    [Fact]
    public async Task NextOnAirWaitsForUpdateAndNeverReplaysAnEntrance()
    {
        var (_, service, row) = await BuildWithQuestionRow();
        await service.AddQuestionsAsync(Drafts(("Ada", "First?"), (null, "Second?")));
        Assert.Null(await service.PrepareQuestionShowAsync(row.Id));
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!))).Accepted);
        var instance = GraphicsPlayoutService.InstanceIdFor(row.Id, "");
        var programBefore = _state.Instances.Single(i => i.InstanceId == instance).ProgramRevision;
        ClearCommands();
        Assert.True((await service.NextQuestionAsync()).Accepted);
        Assert.Equal("Second?", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"));
        Assert.Equal("", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "title")); // no asker: the second line is empty
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.trigger" ||
            c.Action == "graphics.instance.update" && c.Body.TryGetProperty("target", out var t) && t.GetString() == "program");
        Assert.Equal(programBefore, _state.Instances.Single(i => i.InstanceId == instance).ProgramRevision);
        service.Observe(_state);
        Assert.Contains("name", service.DirtyFieldsOnAir(row.Id)); // amber: Update carries it (judged on a real core by the acceptance probe)
    }

    /// <summary>Fix round 0 (coordinator ruling): what the operator types is what goes on air. A question at the limit (counted in UTF-8 bytes
    /// against the on-air clip's own constant) reaches the row whole, through the show file and the clip, with no ellipsis; the asker line
    /// can never reach the clip at all.</summary>
    [Fact]
    public async Task AQuestionAtTheOnAirLimitReachesTheRowWhole()
    {
        var (_, service, row) = await BuildWithQuestionRow();
        var atLimit = new string('é', GraphicsPlayoutService.FeedTextLimitBytes / 2);
        var asker = new string('ü', GraphicsQuestionQueue.MaxAskerLength);
        Assert.True((await service.AddQuestionsAsync(Drafts((asker, atLimit)))).Accepted);
        var (reloadedLibrary, reloaded) = Build();
        await reloadedLibrary.LoadAsync();
        Assert.Equal(atLimit, reloaded.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!.Waiting.Single().Text);
        Assert.Null(await service.PrepareQuestionShowAsync(row.Id));
        var loaded = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        Assert.Equal(atLimit, Field(loaded, "name"));
        Assert.Equal("from " + asker, Field(loaded, "title"));
        Assert.True(System.Text.Encoding.UTF8.GetByteCount("from " + asker) <= GraphicsPlayoutService.FeedTextLimitBytes);
        var over = await service.AddQuestionsAsync(Drafts((null, atLimit + "?")));
        Assert.False(over.Accepted);
        Assert.Contains($"{GraphicsPlayoutService.FeedTextLimitBytes} bytes", over.Reason);
    }

    [Fact]
    public async Task ReorderAndDeleteAreSaved()
    {
        var (_, service, _) = await BuildWithQuestionRow();
        await service.AddQuestionsAsync(Drafts((null, "A?"), (null, "B?"), (null, "C?")));
        var waiting = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!.Waiting;
        Assert.True((await service.MoveQuestionAsync(waiting[2].Id, -1)).Accepted);
        Assert.True((await service.RemoveQuestionAsync(waiting[0].Id)).Accepted);
        Assert.False((await service.MoveQuestionAsync(waiting[2].Id, -1)).Accepted); // already first now
        Assert.False((await service.RemoveQuestionAsync("missing")).Accepted);
        Assert.Equal(["C?", "B?"], service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!.Waiting.Select(q => q.Text));
    }

    [Fact]
    public async Task AddRefusesWithoutAQaRowAndReportsAnOverLongQuestion()
    {
        var (_, service) = await BuildWithDefaultPlaylist();
        var refused = await service.AddQuestionsAsync(Drafts((null, "Why?")));
        Assert.False(refused.Accepted);
        Assert.Contains("no Q&A question row", refused.Reason);
        Assert.True((await service.AddQuestionRowAsync()).Accepted);
        var tooLong = await service.AddQuestionsAsync(Drafts((null, new string('q', GraphicsPlayoutService.FeedTextLimitBytes + 1))));
        Assert.False(tooLong.Accepted);
        Assert.Null(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions);
    }

    [Fact]
    public async Task TheOhgApprovalPathNeverTouchesTheLocalQueue()
    {
        // OHG on: the engine offers and the operator approves, exactly as before; a queue the row may carry is left as it is.
        var (_, service, row) = await BuildWithQuestionRow();
        await service.AddQuestionsAsync(Drafts(("Ada", "Local?")));
        service.LocalQuestions = () => false; // OHG configured
        var before = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions;
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("From Mukana?", "Ivy"));
        Assert.True((await service.ApproveQuestionAsync()).Accepted);
        var after = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        Assert.Equal(("From Mukana?", "from Ivy"), (Field(after, "name"), Field(after, "title")));
        Assert.Equal(before, after.Questions);
        Assert.True((await service.ShowFeedAsync(GraphicsPlaylistRow.QuestionFeed, auto: true)).Accepted);
        Assert.Equal("From Mukana?", _state.Instances.Single(i => i.InstanceId == GraphicsPlayoutService.InstanceIdFor(row.Id, "")).Fields.Name);
        Assert.Equal(before, service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions);
    }
}
