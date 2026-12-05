using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Task 8.3 (owner ruling 2026-12-03): Q&amp;A without the OHG show engine. The rail's DATA card for the Q&amp;A row shows the local
/// question queue when OHG is off, and the OHG approval queue, unchanged, when OHG is on. Manage → Add graphic offers "Q&amp;A question"
/// always and "Data crawl…". The XAML cannot be built headless, so the words, the enabled rules and the branch live in
/// <see cref="GraphicsRailQuestions"/> and <see cref="GraphicsManageAdd"/> and are tested here; the layout probe captures the card.</summary>
public sealed class GraphicsRailQuestionsTests
{
    private static GraphicsPlaylistRow QaRow(GraphicsQuestionQueue? queue = null) => new() {
        Id = "qa-question", Kind = GraphicsPlaylistRow.Title, Name = "Q&A question", Feed = GraphicsPlaylistRow.QuestionFeed, Questions = queue };

    private static GraphicsQuestionQueue Queue(params string[] texts) =>
        GraphicsQuestionQueue.Empty.Add(texts.Select(t => new GraphicsQuestionDraft(t.StartsWith('A') ? "Ada" : null, t)).ToArray()).Queue;

    [Fact]
    public void OhgOnKeepsTheApprovalQueueExactlyAsBefore()
    {
        var row = QaRow(Queue("Ada asks?"));
        Assert.False(GraphicsRailQuestions.UsesLocalQueue(row, ohgConfigured: true));
        // The approval card's words and its rebuild signature are the pre-8.3 ones; the local queue is not part of it.
        Assert.Equal("Question approval · 1 waiting", GraphicsRailDataBehavior.QueueHeader(new GraphicsFeedQuestion("Why?", "from Ada")));
        Assert.Equal("Question approval · none waiting", GraphicsRailDataBehavior.QueueHeader(null));
        Assert.Equal("q|Why?|from Ada|2", GraphicsRailQuestions.BodySignature(row, ohgConfigured: true, new GraphicsFeedQuestion("Why?", "from Ada"), approved: 2));
        Assert.Equal(GraphicsRailQuestions.BodySignature(QaRow(), true, null, 0), GraphicsRailQuestions.BodySignature(row, true, null, 0));
    }

    [Fact]
    public void OhgOffUsesTheLocalQueueOnTheQaRowOnly()
    {
        var row = QaRow();
        Assert.True(GraphicsRailQuestions.UsesLocalQueue(row, ohgConfigured: false));
        var headline = row with { Id = "headline", Feed = GraphicsPlaylistRow.HeadlineFeed };
        Assert.False(GraphicsRailQuestions.UsesLocalQueue(headline, false));
        // The local card rebuilds when the queue changes, never on the OHG offer.
        Assert.NotEqual(GraphicsRailQuestions.BodySignature(row, false, null, 0), GraphicsRailQuestions.BodySignature(QaRow(Queue("Why?")), false, null, 0));
        Assert.Equal(GraphicsRailQuestions.BodySignature(row, false, null, 0), GraphicsRailQuestions.BodySignature(row, false, new GraphicsFeedQuestion("x", ""), 5));
        Assert.NotEqual(GraphicsRailQuestions.BodySignature(row, false, null, 0), GraphicsRailQuestions.BodySignature(row, true, null, 0));
    }

    [Fact]
    public void TheCardShowsTheWaitingCountAndNextIsOffWhenNoneWait()
    {
        Assert.Equal("Questions · none waiting", GraphicsRailQuestions.Header(null));
        Assert.Equal("Questions · 1 waiting", GraphicsRailQuestions.Header(Queue("Why?")));
        Assert.Equal("Questions · 3 waiting", GraphicsRailQuestions.Header(Queue("A?", "B?", "C?")));
        Assert.False(GraphicsRailQuestions.NextEnabled(null));
        Assert.True(GraphicsRailQuestions.NextEnabled(Queue("Why?")));
        var shown = Queue("Why?").Advance().Queue.MarkAired()!;
        Assert.False(GraphicsRailQuestions.NextEnabled(shown));
        Assert.Equal("Questions · none waiting", GraphicsRailQuestions.Header(shown));
        Assert.Equal("No more questions waiting. Add or paste more below.", GraphicsRailQuestions.NextHint(shown));
        Assert.Equal("", GraphicsRailQuestions.NextHint(Queue("Why?")));
    }

    /// <summary>Fix round 1b: at the end of the list Next is off and the card says how many were passed over; it never loops.</summary>
    [Fact]
    public void AtTheEndNextIsOffAndTheCardCountsTheSkippedQuestions()
    {
        var queue = Queue("Q1?", "Q2?", "Q3?", "Q4?");
        for (var n = 0; n < 4; n++) queue = queue.Advance().Queue;
        Assert.False(GraphicsRailQuestions.NextEnabled(queue));
        Assert.Equal("End of list: 3 skipped", GraphicsRailQuestions.NextHint(queue));
        Assert.Equal("Questions · 3 waiting", GraphicsRailQuestions.Header(queue));
        var middle = Queue("Q1?", "Q2?", "Q3?").Advance().Queue.Advance().Queue;    // pointer on Q2: Q3 is still ahead
        Assert.True(GraphicsRailQuestions.NextEnabled(middle));
        Assert.Equal("", GraphicsRailQuestions.NextHint(middle));
    }

    [Fact]
    public void TheCurrentLineNamesTheQuestionOnTheRow()
    {
        Assert.Equal("Nothing on the row yet. Show puts the first question up.", GraphicsRailQuestions.CurrentLine(Queue("Why?")));
        Assert.Equal("No questions yet. Type one below, or paste several.", GraphicsRailQuestions.CurrentLine(null));
        var (loaded, _) = Queue("Ada asks?").Advance();
        Assert.Equal("On the row: Ada asks? · from Ada", GraphicsRailQuestions.CurrentLine(loaded));
        var (plain, _) = Queue("Who pays?").Advance();
        Assert.Equal("On the row: Who pays?", GraphicsRailQuestions.CurrentLine(plain));
    }

    [Fact]
    public void CountersAndAutomationNamesFollowTheRailPattern()
    {
        Assert.Equal($"0/{GraphicsPlayoutService.FeedTextLimitBytes} bytes", GraphicsRailQuestions.QuestionCounter(""));
        Assert.Equal("12/60", GraphicsRailQuestions.Counter("Ada Lovelace", GraphicsQuestionQueue.MaxAskerLength));
        var item = new GraphicsQuestionItem { Id = "q-1", Text = "Why now?" };
        Assert.Equal("Move up: Why now?", GraphicsRailQuestions.MoveName(item, -1));
        Assert.Equal("Move down: Why now?", GraphicsRailQuestions.MoveName(item, +1));
        Assert.Equal("Delete question: Why now?", GraphicsRailQuestions.DeleteName(item));
        Assert.Equal("Next question: Q&A question", GraphicsRailQuestions.NextName(QaRow()));
        Assert.Equal("Questions for Q&A question", GraphicsRailQuestions.QueueName(QaRow()));
    }

    /// <summary>Fix round 0 (coordinator ruling): the question counter counts UTF-8 bytes against the on-air clip's limit (the clip's own
    /// constant), so a two-byte letter counts two; past the limit the counter flags it (and Add is refused).</summary>
    [Fact]
    public void TheQuestionCounterShowsBytesAgainstTheOnAirClip()
    {
        var limit = GraphicsPlayoutService.FeedTextLimitBytes;
        Assert.Equal($"2/{limit} bytes", GraphicsRailQuestions.QuestionCounter("é"));
        Assert.Equal($"6/{limit} bytes", GraphicsRailQuestions.QuestionCounter("Why?é"));
        var atLimit = new string('é', limit / 2);
        Assert.Equal($"{limit}/{limit} bytes", GraphicsRailQuestions.QuestionCounter(atLimit));
        Assert.False(GraphicsRailQuestions.QuestionOver(atLimit));
        Assert.Equal($"{limit + 1}/{limit} bytes · too long to go on air", GraphicsRailQuestions.QuestionCounter(atLimit + "?"));
        Assert.True(GraphicsRailQuestions.QuestionOver(atLimit + "?"));
        Assert.False(GraphicsRailQuestions.QuestionOver("  " + atLimit + "  ")); // the clip trims first, so does the count
    }

    [Fact]
    public void PasteReportsWhatItAddedAndWhatItLeftOut()
    {
        var parsed = GraphicsQuestionQueue.Parse("Ada: Why?\n\n" + new string('q', GraphicsPlayoutService.FeedTextLimitBytes + 1));
        Assert.Equal($"1 line is longer than fits on air ({GraphicsPlayoutService.FeedTextLimitBytes} bytes) and was not added (Line 3).", GraphicsRailQuestions.PasteNote(parsed));
        Assert.Equal("", GraphicsRailQuestions.PasteNote(GraphicsQuestionQueue.Parse("Why?")));
        Assert.Equal("Nothing to add: paste one question per line.", GraphicsRailQuestions.PasteNote(GraphicsQuestionQueue.Parse("\n \n")));
    }

    [Fact]
    public void ManageOffersQaQuestionAlwaysAndDataCrawl()
    {
        GraphicsPlaylistRow[] none = [new() { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Title" }];
        Assert.True(GraphicsManageAdd.QuestionEnabled(none, busy: false));
        Assert.False(GraphicsManageAdd.QuestionEnabled(none, busy: true));
        Assert.False(GraphicsManageAdd.QuestionEnabled([.. none, QaRow()], busy: false)); // one Q&A row per show
        Assert.Equal("＋ Q&A question", GraphicsManageAdd.QuestionLabel);
        Assert.Equal("＋ Data crawl…", GraphicsManageAdd.CrawlLabel);
        Assert.Contains("type or paste", GraphicsManageAdd.QuestionTip(ohgConfigured: false));
        Assert.Contains("show engine", GraphicsManageAdd.QuestionTip(ohgConfigured: true));
        Assert.Equal("There is already a Q&A question row. Add questions in its DATA card on the Studio rail.", GraphicsManageAdd.QuestionExists);
    }
}
