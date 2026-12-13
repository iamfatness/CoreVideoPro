using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Task 8.3 fix round 1 (review Important 1 and 2, coordinator ruling). With OHG off, every Show and Cue of the Q&amp;A row (Manage's
/// Show = <c>graphics.playIn</c>, Cue = <c>graphics.toPreview</c>, the rail toggle, Ctrl+F, a shot layout) runs through one funnel in the
/// playout service that loads the first waiting question first, and refuses rather than put an empty plate up. A question is answered only
/// when it reaches Program (a Show, a Take of its cue, an Update that carries it).</summary>
public sealed partial class GraphicsPlayoutServiceTests
{
    private const string First = "Why now?", Second = "What is next?";

    private async Task<(GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Service, GraphicsPlaylistRow Row)> BuildWithWaitingQuestions()
    {
        var built = await BuildWithQuestionRow();
        Assert.True((await built.Service.AddQuestionsAsync(Drafts(("Ada", First), (null, Second)))).Accepted);
        return built;
    }

    private GraphicsQuestionQueue Queue(GraphicsPlayoutService service) => service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!;
    private NativeGraphicsInstance? QaInstance(GraphicsPlaylistRow row) => _state.Instances.FirstOrDefault(i => i.InstanceId == GraphicsPlayoutService.InstanceIdFor(row.Id, ""));
    private async Task<GraphicsQuestionQueue> Reloaded()
    {
        var (library, service) = Build();
        await library.LoadAsync();
        return service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!;
    }

    /// <summary>The Take: the core puts the cued copy on Program (as the shell's Take does), then the shell observes it.</summary>
    private async Task TakeAsync(GraphicsPlayoutService service)
    {
        _state = _state with { Instances = _state.Instances.Select(i => i.Cued ? i with {
            Cued = false, CueRevision = 0, ProgramRevision = i.Revision, ProgramTemplateVersion = i.TemplateVersion, Visibility = "on-air", ProgramFields = i.Fields } : i).ToArray() };
        service.Observe(_state);
        await service.QuestionAiredForTests;
    }

    [Fact]
    public async Task ManageShowOnAFreshRowPutsTheFirstQuestionUpAndMarksItAnswered()
    {
        var (_, service, row) = await BuildWithWaitingQuestions();
        // Manage's Show sends graphics.playIn: the entry is resolved before the press, from the row as it stands (no text yet).
        var shown = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(row));
        Assert.True(shown.Accepted, shown.Reason);
        Assert.Equal(First, QaInstance(row)!.Fields.Name);
        Assert.Equal("from Ada", QaInstance(row)!.Fields.Title);
        Assert.True(Queue(service).Current!.Answered);
        Assert.True((await Reloaded()).Items.Single(q => q.Text == First).Answered); // a reload after Show does not bring it back
        Assert.Equal([Second], (await Reloaded()).Waiting.Select(q => q.Text));
    }

    [Fact]
    public async Task CueThenTakeCarriesTheFirstQuestionAndOnlyTheTakeAnswersIt()
    {
        var (_, service, row) = await BuildWithWaitingQuestions();
        var cued = await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(row));
        Assert.True(cued.Accepted, cued.Reason);
        Assert.Equal(First, QaInstance(row)!.Fields.Name);
        Assert.False(Queue(service).Current!.Answered);            // on Preview only: not answered yet
        await TakeAsync(service);
        Assert.Equal(First, QaInstance(row)!.ProgramFields!.Name);
        Assert.True(Queue(service).Current!.Answered);             // the Take carried it to Program
        Assert.True((await Reloaded()).Items.Single(q => q.Text == First).Answered);
    }

    [Fact]
    public async Task WithNoQuestionWaitingShowAndCueAreRefusedAndNothingGoesOnAir()
    {
        var (_, service, row) = await BuildWithQuestionRow();
        ClearCommands();
        var show = await service.PlayInAsync(GraphicsPlayoutService.EntryFor(row));
        var cue = await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(row));
        foreach (var refused in new[] { show, cue })
        {
            Assert.False(refused.Accepted);
            Assert.Equal("Q&A question has no questions waiting. Add one in its DATA card.", refused.Reason);
        }
        Assert.DoesNotContain(Commands, c => c.Action is "graphics.instance.create" or "graphics.instance.cue" or "graphics.instance.trigger");
        Assert.Null(QaInstance(row));
        Assert.Empty(service.Strip.OnProgram);
        Assert.Empty(service.Strip.OnPreview);
    }

    [Fact]
    public async Task NextTwiceOffAirLosesNothingAndAReloadKeepsTheLoadedQuestion()
    {
        var (_, service, _) = await BuildWithWaitingQuestions();
        Assert.True((await service.NextQuestionAsync()).Accepted);
        Assert.True((await service.NextQuestionAsync()).Accepted);
        Assert.Equal(Second, Queue(service).Current!.Text);
        Assert.Equal([First], Queue(service).Waiting.Select(q => q.Text)); // the first is waiting again, at the front
        var reloaded = await Reloaded();
        Assert.DoesNotContain(reloaded.Items, q => q.Answered);
        Assert.Equal([First], reloaded.Waiting.Select(q => q.Text));
    }

    [Fact]
    public async Task OneNextOffAirKeepsTheLoadedQuestionUnansweredAfterAReload()
    {
        var (_, service, _) = await BuildWithWaitingQuestions();
        Assert.True((await service.NextQuestionAsync()).Accepted);
        var afterOne = await Reloaded();
        Assert.Equal(First, afterOne.Current!.Text);
        Assert.False(afterOne.Current.Answered);
        Assert.Equal([Second], afterOne.Waiting.Select(q => q.Text));
    }

    [Fact]
    public async Task NextOnAirIsAnsweredOnlyWhenUpdateCarriesItToProgram()
    {
        var (_, service, row) = await BuildWithWaitingQuestions();
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(row))).Accepted);
        _state = _state with { Instances = _state.Instances.Select(i => i.InstanceId == QaInstance(row)!.InstanceId ? i with { ProgramFields = i.Fields } : i).ToArray() };
        Assert.True((await service.NextQuestionAsync()).Accepted);
        Assert.Equal(Second, Queue(service).Current!.Text);
        Assert.False(Queue(service).Current!.Answered);            // amber, not on Program yet
        // Program now shows the second question (Update carried it): the observed Program text answers it.
        _state = _state with { Instances = _state.Instances.Select(i => i.InstanceId == QaInstance(row)!.InstanceId
            ? i with { ProgramFields = new NativeGraphicsFields { Name = Second }, ProgramRevision = i.Revision + 1, Revision = i.Revision + 1 } : i).ToArray() };
        service.Observe(_state);
        await service.QuestionAiredForTests;
        Assert.True(Queue(service).Current!.Answered);
    }

    /// <summary>Fix round 1b (corrected ruling): Show on the second question, then Next, leaves the second answered and the pointer on the
    /// third; the pointer survives a reload.</summary>
    [Theory]
    [InlineData("Ada")]
    [InlineData("Bea")]
    public async Task SnapshotKeepsTheNextDuplicateQuestionWaitingUntilItReachesProgram(string nextAsker)
    {
        var (_, service, row) = await BuildWithQuestionRow();
        Assert.True((await service.AddQuestionsAsync(Drafts(("Ada", First), (nextAsker, First)))).Accepted);
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(row))).Accepted);
        var previous = QaInstance(row)!;
        var program = previous with { ProgramFields = previous.Fields };
        _state = _state with { Instances = [program] };
        Assert.True((await service.NextQuestionAsync()).Accepted);

        service.Observe(_state);
        await service.QuestionAiredForTests;
        Assert.True(Queue(service).Current is { Answered: false } item && item.Asker == nextAsker);

        _state = _state with { Instances = [program with {
            ProgramFields = program.Fields with { Title = "from " + nextAsker },
            ProgramRevision = program.ProgramRevision + 1
        }] };
        service.Observe(_state);
        await service.QuestionAiredForTests;
        Assert.True((await Reloaded()).Current is { Answered: true } aired && aired.Asker == nextAsker);
    }

    [Fact]
    public async Task ShowOnTheSecondThenNextLeavesItAnsweredAndAReloadKeepsThePointer()
    {
        var (_, service, row) = await BuildWithQuestionRow();
        Assert.True((await service.AddQuestionsAsync(Drafts((null, "Q1?"), (null, "Q2?"), (null, "Q3?")))).Accepted);
        Assert.True((await service.NextQuestionAsync()).Accepted);
        Assert.True((await service.NextQuestionAsync()).Accepted);                    // pointer on Q2, Q1 passed over
        Assert.Equal("Q2?", (await Reloaded()).Current!.Text);                         // a reload keeps the pointer
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!))).Accepted);
        Assert.Equal("Q2?", QaInstance(row)!.Fields.Name);                             // Show put the loaded Q2 up, not the passed-over Q1
        Assert.True((await service.NextQuestionAsync()).Accepted);
        var queue = Queue(service);
        Assert.Equal("Q3?", queue.Current!.Text);
        Assert.True(queue.Items.Single(q => q.Text == "Q2?").Answered);
        Assert.Equal(["Q1?"], queue.Waiting.Select(q => q.Text));
        var reloaded = await Reloaded();
        Assert.Equal("Q3?", reloaded.Current!.Text);
        Assert.Equal(1, reloaded.Skipped);
    }

    /// <summary>Fix round 1c (corrected ruling): Show Q1, Hide, Show again puts Q1 back on air (Show never advances, even on an aired
    /// question), and Next then moves to Q2.</summary>
    [Fact]
    public async Task ShowHideShowBringsTheSameQuestionBackAndNextThenMovesOn()
    {
        var (_, service, row) = await BuildWithWaitingQuestions();
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(row))).Accepted);
        var id = QaInstance(row)!.InstanceId;
        Assert.True(Queue(service).Current is { Text: First, Answered: true });
        Assert.True((await service.PlayOutAsync(id)).Accepted);
        Assert.Equal(0, QaInstance(row)!.ProgramRevision);
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!))).Accepted);
        Assert.Equal(First, QaInstance(row)!.Fields.Name);
        Assert.NotEqual(0, QaInstance(row)!.ProgramRevision);
        Assert.Equal(First, Queue(service).Current!.Text);
        Assert.True((await service.NextQuestionAsync()).Accepted);
        Assert.Equal(Second, Queue(service).Current!.Text);
        Assert.Equal(Second, Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"));
    }

    /// <summary>Fix round 1c: when the pointer's question is gone (deleted from the show file by hand, or an import), Show loads the first
    /// unanswered question.</summary>
    [Fact]
    public async Task ShowWithThePointersQuestionGoneLoadsTheFirstUnanswered()
    {
        var (library, service, row) = await BuildWithWaitingQuestions();
        Assert.True((await service.NextQuestionAsync()).Accepted);                     // pointer on First
        Assert.True((await service.PlayInAsync(GraphicsPlayoutService.EntryFor(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!))).Accepted);
        Assert.True((await service.PlayOutAsync(QaInstance(row)!.InstanceId)).Accepted);
        var queue = Queue(service);
        var orphaned = queue with { Items = [.. queue.Items.Where(q => q.Id != queue.CurrentId)], CurrentId = null };
        Assert.True(await library.SavePlaylistAsync([.. service.Playlist.Select(r => r.Id == row.Id
            ? GraphicsRowFields.WithText(r with { Questions = orphaned }, "name", "") : r)]), library.Status);
        Assert.Null(await service.PrepareQuestionShowAsync(row.Id));
        Assert.Equal(Second, Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"));
    }

    [Fact]
    public async Task AShotLayoutNamingTheQaRowLoadsTheFirstQuestionOrIsRefused()
    {
        var (library, service, row) = await BuildWithQuestionRow();
        var layout = new ShotLayout { Id = "qa-layout", Name = "Questions", RowIds = [row.Id] };
        Assert.True(await library.SavePlaylistAsync(service.Playlist, [layout]), library.Status);
        var refused = await service.CueLayoutAsync(layout.Id, SelectScene, null);
        Assert.False(refused.Accepted);
        Assert.Contains("has no questions waiting", refused.Reason);
        Assert.Null(QaInstance(row));
        Assert.True((await service.AddQuestionsAsync(Drafts(("Ada", First)))).Accepted);
        var cued = await service.CueLayoutAsync(layout.Id, SelectScene, null);
        Assert.True(cued.Accepted, cued.Reason);
        Assert.Equal(First, QaInstance(row)!.Fields.Name);
    }

    [Fact]
    public async Task WithAFeedConnectedShowAndCueNeverTouchTheLocalQueue()
    {
        var (_, service, row) = await BuildWithWaitingQuestions();
        service.LocalQuestions = () => false; // a question feed connected: the approval behaviour, the row shows its own text
        ClearCommands();
        await service.ToPreviewAsync(GraphicsPlayoutService.EntryFor(row));
        Assert.Equal("", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"));
        Assert.Null(Queue(service).Current);
        Assert.Equal([First, Second], Queue(service).Waiting.Select(q => q.Text));
    }
}
