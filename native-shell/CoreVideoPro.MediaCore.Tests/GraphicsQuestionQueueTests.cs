using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Task 8.3 (owner ruling 2026-12-03): Q&amp;A without the OHG show engine. The Q&amp;A row keeps a local question queue in the show
/// file: an ordered list of questions (asker optional), the one on the row (current), and a flag on every question that has been on the row
/// so a reload never brings it back. Pure model rules here; the playout calls are in GraphicsPlayoutServiceTests.Questions.</summary>
public sealed class GraphicsQuestionQueueTests : IDisposable
{
    private readonly string _directory = Path.Combine(Path.GetTempPath(), "cvp-question-queue-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(_directory, true); } catch (DirectoryNotFoundException) { } }

    private static GraphicsPlaylistRow QaRow(GraphicsQuestionQueue? queue = null) => new() {
        Id = "qa-question", Kind = GraphicsPlaylistRow.Title, Name = "Q&A question", Feed = GraphicsPlaylistRow.QuestionFeed,
        TemplateId = "compact-solid", TemplateVersion = 1, Questions = queue };

    private static GraphicsQuestionQueue Queue(params (string? Asker, string Text)[] items) =>
        GraphicsQuestionQueue.Empty.Add(items.Select(i => new GraphicsQuestionDraft(i.Asker, i.Text)).ToArray()).Queue;

    // ---- paste parsing ---------------------------------------------------------------------------------------------------------

    [Fact]
    public void NameColonQuestionSplitsOnTheFirstColonSpaceOnly()
    {
        var parsed = GraphicsQuestionQueue.Parse("Ada: What is next: the sequel?\nBo Ek:   Why now?  ");
        Assert.Empty(parsed.Problems);
        Assert.Equal([new GraphicsQuestionDraft("Ada", "What is next: the sequel?"), new GraphicsQuestionDraft("Bo Ek", "Why now?")], parsed.Drafts);
    }

    [Fact]
    public void ALongPrefixOrAQuestionMarkBeforeTheColonKeepsTheWholeLineAsTheQuestion()
    {
        var forty = new string('a', 40); var fortyOne = new string('a', 41);
        var parsed = GraphicsQuestionQueue.Parse($"{forty}: fits\n{fortyOne}: too long a name\nWhy? Because: reasons\nNo colon at all");
        Assert.Equal([
            new GraphicsQuestionDraft(forty, "fits"),
            new GraphicsQuestionDraft(null, $"{fortyOne}: too long a name"),
            new GraphicsQuestionDraft(null, "Why? Because: reasons"),
            new GraphicsQuestionDraft(null, "No colon at all")], parsed.Drafts);
    }

    [Fact]
    public void BlankLinesAreSkippedAndAColonWithoutSpaceDoesNotSplit()
    {
        var parsed = GraphicsQuestionQueue.Parse("\r\n   \nTime:10pm?\r\n\r\nAda:  \n");
        Assert.Equal([new GraphicsQuestionDraft(null, "Time:10pm?"), new GraphicsQuestionDraft(null, "Ada:")], parsed.Drafts);
    }

    [Fact]
    public void AnOverLongLineIsNamedAndLeftOutNeverCut()
    {
        var parsed = GraphicsQuestionQueue.Parse($"Fine?\n{new string('q', GraphicsPlayoutService.FeedTextLimitBytes + 1)}\nAda: {new string('q', GraphicsPlayoutService.FeedTextLimitBytes)}");
        Assert.Equal(["Fine?", new string('q', GraphicsPlayoutService.FeedTextLimitBytes)], parsed.Drafts.Select(d => d.Text));
        Assert.Equal([$"Line 2 is longer than fits on air ({GraphicsPlayoutService.FeedTextLimitBytes} bytes)."], parsed.Problems);
    }

    // ---- fix round 0 (coordinator ruling): the question limit is the on-air clip's, in UTF-8 bytes ---------------------------------

    [Fact]
    public void TheQuestionLimitIsTheOnAirClipsByteLimit() =>
        Assert.Equal(GraphicsPlayoutService.FeedTextLimitBytes, GraphicsQuestionQueue.MaxQuestionBytes);

    [Fact]
    public void AQuestionOneByteOverTheOnAirClipIsRefusedAndAPastedOneIsFlagged()
    {
        // 'é' is two UTF-8 bytes: half the limit in characters is exactly the limit in bytes; one ASCII more is one byte over.
        var atLimit = new string('é', GraphicsPlayoutService.FeedTextLimitBytes / 2);
        var over = atLimit + "?";
        Assert.Equal(GraphicsPlayoutService.FeedTextLimitBytes, System.Text.Encoding.UTF8.GetByteCount(atLimit));
        Assert.Null(GraphicsQuestionQueue.Empty.Add([new GraphicsQuestionDraft(null, atLimit)]).Refusal);
        var refused = GraphicsQuestionQueue.Empty.Add([new GraphicsQuestionDraft(null, over)]);
        Assert.NotNull(refused.Refusal);
        Assert.Empty(refused.Queue.Items);
        var parsed = GraphicsQuestionQueue.Parse($"Fine?\n{over}\nAda: {atLimit}");
        Assert.Equal(["Fine?", atLimit], parsed.Drafts.Select(d => d.Text));
        Assert.Equal([$"Line 2 is longer than fits on air ({GraphicsPlayoutService.FeedTextLimitBytes} bytes)."], parsed.Problems);
        // Any other path that saves a queue (an import, a hand-edited show file) meets the same rule.
        var item = new GraphicsQuestionItem { Id = "q-1", Text = over };
        Assert.False(item.IsValid);
        Assert.True((item with { Text = atLimit }).IsValid);
    }

    // ---- the queue -------------------------------------------------------------------------------------------------------------

    [Fact]
    public void AddKeepsOrderAndGivesEachQuestionItsOwnId()
    {
        var queue = Queue(("Ada", "First?"), (null, "Second?"), ("Cy", "Third?"));
        Assert.Equal(["First?", "Second?", "Third?"], queue.Waiting.Select(q => q.Text));
        Assert.Equal(3, queue.Items.Select(q => q.Id).Distinct().Count());
        Assert.Null(queue.Current);
        Assert.Null(queue.Items[1].Asker);
        Assert.True(queue.IsValid);
    }

    [Fact]
    public void AddRefusesAnEmptyOrOverLongQuestionOrAsker()
    {
        Assert.NotNull(GraphicsQuestionQueue.Empty.Add([new GraphicsQuestionDraft("Ada", "   ")]).Refusal);
        Assert.NotNull(GraphicsQuestionQueue.Empty.Add([new GraphicsQuestionDraft(null, new string('q', GraphicsPlayoutService.FeedTextLimitBytes + 1))]).Refusal);
        Assert.NotNull(GraphicsQuestionQueue.Empty.Add([new GraphicsQuestionDraft(new string('a', 61), "Why?")]).Refusal);
        var ok = GraphicsQuestionQueue.Empty.Add([new GraphicsQuestionDraft(new string('a', 60), new string('q', GraphicsPlayoutService.FeedTextLimitBytes))]);
        Assert.Null(ok.Refusal);
        Assert.Single(ok.Queue.Items);
        // A blank asker is no asker.
        Assert.Null(GraphicsQuestionQueue.Empty.Add([new GraphicsQuestionDraft("  ", "Why?")]).Queue.Items[0].Asker);
    }

    [Fact]
    public void AdvanceLoadsTheFirstWaitingQuestionWithoutAnsweringIt()
    {
        var queue = Queue(("Ada", "First?"), (null, "Second?"));
        var (next, loaded) = queue.Advance();
        Assert.Equal("First?", loaded!.Text);
        Assert.Equal(loaded.Id, next.CurrentId);
        Assert.False(next.Current!.Answered);                 // fix round 1: loaded is not answered; only reaching Program is
        Assert.Equal(["Second?"], next.Waiting.Select(q => q.Text));
        var aired = next.MarkAired()!;                         // Show / Take / Update carried it
        Assert.True(aired.Current!.Answered);
        Assert.Null(aired.MarkAired());                        // once
        var (last, second) = aired.Advance();
        Assert.Equal("Second?", second!.Text);
        Assert.Empty(last.Waiting);
        // Exhausted: nothing loads, nothing changes, and there is no loop back to the first.
        var (same, none) = last.Advance();
        Assert.Null(none);
        Assert.Equal(last, same);
    }

    /// <summary>Fix round 1 (corrected in 1b): Next twice off air loses nothing. A loaded question that never reached Program stays waiting in
    /// its place, unanswered, when the pointer moves on.</summary>
    [Fact]
    public void NextTwiceWithoutAiringLosesNothing()
    {
        var queue = Queue((null, "Q1?"), (null, "Q2?"), (null, "Q3?"));
        var (once, _) = queue.Advance();
        var (twice, second) = once.Advance();
        Assert.Equal("Q2?", second!.Text);
        Assert.Equal("Q2?", twice.Current!.Text);
        Assert.Equal(["Q1?", "Q3?"], twice.Waiting.Select(q => q.Text)); // Q1 is passed over, in its place
        Assert.DoesNotContain(twice.Items, q => q.Answered);
        Assert.True(twice.IsValid);
        // An aired question is not put back: it is answered and stays out of the waiting list.
        var (afterAired, _) = once.MarkAired()!.Advance();
        Assert.Equal(["Q3?"], afterAired.Waiting.Select(q => q.Text));
        Assert.True(afterAired.Items.Single(q => q.Text == "Q1?").Answered);
    }

    // ---- fix round 1b (corrected ruling): the list keeps its order; "loaded" is a pointer into it ---------------------------------

    [Fact]
    public void NextThreeTimesOverFourQuestionsLandsOnTheFourthAndPassesNoneOver()
    {
        var queue = Queue((null, "Q1?"), (null, "Q2?"), (null, "Q3?"), (null, "Q4?"));
        for (var n = 0; n < 4; n++) queue = queue.Advance().Queue;     // Q1, Q2, Q3, Q4
        Assert.Equal("Q4?", queue.Current!.Text);
        Assert.Equal(["Q1?", "Q2?", "Q3?"], queue.Waiting.Select(q => q.Text)); // still waiting, in their places
        Assert.DoesNotContain(queue.Items, q => q.Answered);
        Assert.Equal(["Q1?", "Q2?", "Q3?", "Q4?"], queue.Items.Select(q => q.Text)); // the order never changes
        Assert.Empty(queue.Upcoming);
        Assert.Equal(3, queue.Skipped);
        var (end, none) = queue.Advance();                              // the end: no loop
        Assert.Null(none);
        Assert.Equal(queue, end);
    }

    [Fact]
    public void ShowOnTheSecondThenNextLeavesTheSecondAnsweredAndThePointerOnTheThird()
    {
        var queue = Queue((null, "Q1?"), (null, "Q2?"), (null, "Q3?"));
        queue = queue.Advance().Queue.Advance().Queue;                  // pointer on Q2 (Q1 passed over)
        queue = queue.MarkAired()!;                                     // Show: Q2 reached Program
        var (next, loaded) = queue.Advance();
        Assert.Equal("Q3?", loaded!.Text);
        Assert.Equal("Q3?", next.Current!.Text);
        Assert.True(next.Items.Single(q => q.Text == "Q2?").Answered);
        Assert.False(next.Items.Single(q => q.Text == "Q1?").Answered);
        Assert.Equal(["Q1?"], next.Waiting.Select(q => q.Text));
        Assert.Equal(1, next.Skipped);
        // ForShow (Show with no pointer, or the pointer's question gone) loads the first unanswered question: here the passed-over Q1.
        var (shown, first) = next.MarkAired()!.ForShow();
        Assert.Equal("Q1?", first!.Text);
        Assert.Equal("Q1?", shown.Current!.Text);
        Assert.Equal("Q1?", Queue((null, "Q1?"), (null, "Q2?")).ForShow().Loaded!.Text);
        // A passed-over question can be moved back after the pointer, so Next reaches it again.
        var four = Queue((null, "Q1?"), (null, "Q2?"), (null, "Q3?"), (null, "Q4?")).Advance().Queue.Advance().Queue; // pointer on Q2
        var moved = four.Move(four.Items.Single(q => q.Text == "Q1?").Id, +1)!;
        Assert.Equal("Q1?", moved.Advance().Loaded!.Text);              // moved past the pointer: Next reaches it
    }

    [Fact]
    public void RemoveAndMoveActOnWaitingQuestionsOnly()
    {
        var queue = Queue((null, "A?"), (null, "B?"), (null, "C?"));
        var (loaded, a) = queue.Advance();
        var b = loaded.Waiting[0]; var c = loaded.Waiting[1];
        Assert.Equal(["C?", "B?"], loaded.Move(c.Id, -1)!.Waiting.Select(q => q.Text));
        Assert.Equal(["C?", "B?"], loaded.Move(b.Id, +1)!.Waiting.Select(q => q.Text));
        Assert.Null(loaded.Move(b.Id, -1));          // already first waiting: the current question is not a place to move to
        Assert.Null(loaded.Move(c.Id, +1));          // already last
        Assert.Null(loaded.Move(a!.Id, +1));         // the current question is not in the waiting list
        Assert.Equal(["C?"], loaded.Remove(b.Id)!.Waiting.Select(q => q.Text));
        Assert.Null(loaded.Remove(a.Id));            // the current question stays (it is on the row)
        Assert.Null(loaded.Remove("nope"));
    }

    [Fact]
    public void AFullQueueDropsTheOldestAnsweredQuestionsFirstThenRefuses()
    {
        var queue = Queue(Enumerable.Range(1, GraphicsQuestionQueue.MaxItems).Select(n => ((string?)null, $"Q{n}?")).ToArray());
        Assert.NotNull(queue.Add([new GraphicsQuestionDraft(null, "One more?")]).Refusal);
        var (one, _) = queue.Advance();
        var (two, _) = one.MarkAired()!.Advance();  // Q1 aired (answered) and left behind; Q2 is current
        var added = two.Add([new GraphicsQuestionDraft(null, "One more?")]);
        Assert.Null(added.Refusal);
        Assert.Equal(GraphicsQuestionQueue.MaxItems, added.Queue.Items.Count);
        Assert.DoesNotContain(added.Queue.Items, q => q.Text == "Q1?");
        Assert.Equal("Q2?", added.Queue.Current!.Text); // the current question is never dropped
        Assert.Equal("One more?", added.Queue.Waiting[^1].Text);
    }

    [Fact]
    public void QueuesCompareByValue()
    {
        var a = Queue(("Ada", "Why?"));
        var b = JsonSerializer.Deserialize<GraphicsQuestionQueue>(JsonSerializer.Serialize(a, GraphicsDocumentStore.JsonOptions), GraphicsDocumentStore.JsonOptions)!;
        Assert.Equal(a, b);
        Assert.Equal(a.GetHashCode(), b.GetHashCode());
        Assert.NotEqual(a, a.Advance().Queue);
    }

    // ---- the row and the show file -----------------------------------------------------------------------------------------------

    [Fact]
    public void OnlyTheQaQuestionRowCarriesAQueue()
    {
        var queue = Queue(("Ada", "Why?"));
        Assert.True(QaRow(queue).IsValid);
        Assert.True(QaRow().IsValid);
        Assert.False((QaRow(queue) with { Feed = GraphicsPlaylistRow.HeadlineFeed }).IsValid);
        Assert.False((QaRow(queue) with { Feed = null }).IsValid);
        Assert.False(QaRow(queue with { CurrentId = "missing" }).IsValid);
        Assert.False(QaRow(queue with { Items = [.. queue.Items, queue.Items[0]] }).IsValid); // a repeated id
    }

    [Fact]
    public async Task TheQueueRoundTripsThroughTheShowFileWithItsCurrentAndAnsweredFlags()
    {
        var path = Path.Combine(_directory, "show.json");
        var queue = Queue(("Ada", "First?"), (null, "Second?")).Advance().Queue.MarkAired()!;
        await new GraphicsDocumentStore(path).SaveAsync(new GraphicsShowDocument { Playlist = [QaRow(queue)] });
        var loaded = (await new GraphicsDocumentStore(path).LoadAsync()).Document.Playlist.Single();
        Assert.Equal(queue, loaded.Questions);
        Assert.Equal("First?", loaded.Questions!.Current!.Text);
        Assert.Equal(["Second?"], loaded.Questions.Waiting.Select(q => q.Text));
        var text = await File.ReadAllTextAsync(path);
        Assert.Contains("\"questions\"", text);
        Assert.Contains("\"answered\": true", text);
    }

    [Fact]
    public async Task AnOlderShowFileLoadsAndSavesUnchanged()
    {
        var path = Path.Combine(_directory, "old.json");
        Directory.CreateDirectory(_directory);
        await File.WriteAllTextAsync(path, "{\"schemaVersion\":3,\"showId\":\"default\",\"playlist\":[{\"id\":\"qa-question\",\"kind\":\"title\",\"name\":\"Q&A question\",\"feed\":\"ohg.question\"}]}");
        var old = (await new GraphicsDocumentStore(path).LoadAsync()).Document;
        Assert.Null(old.Playlist[0].Questions);
        Assert.Equal(GraphicsQuestionQueue.Empty, old.Playlist[0].Questions ?? GraphicsQuestionQueue.Empty);
        await new GraphicsDocumentStore(path).SaveAsync(old);
        Assert.DoesNotContain("questions", await File.ReadAllTextAsync(path));
    }

    [Fact]
    public void ExportAndImportCarryTheQueue()
    {
        var row = QaRow(Queue(("Ada", "Why?")).Advance().Queue) with { ImagePath = null };
        Assert.Equal(row.Questions, GraphicsShowPackageRows.ForExport(row).Questions);
        Assert.Equal(row.Questions, GraphicsShowPackageRows.ForImport(row).Questions);
    }
}
