using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Task 8.3 (owner ruling 2026-12-03, Q&amp;A without the OHG show engine): the DATA card's local question queue without any XAML, so it
/// runs headless in tests. One branch decides everything: with OHG configured (<c>StudioViewModel.OhgShow</c> is set) the Q&amp;A row keeps the
/// OHG approval queue exactly as before (<see cref="GraphicsRailData.QuestionQueue"/>); without it the row uses its local queue
/// (<see cref="GraphicsPlaylistRow.Questions"/>) and the row's Show first loads the first waiting question
/// (<see cref="GraphicsPlayoutService.PrepareQuestionShowAsync"/>).</summary>
internal static class GraphicsRailQuestions
{
    internal const string LocalHeader = "Questions";

    /// <summary>The Q&amp;A row's DATA card shows the local queue: OHG is not configured.</summary>
    public static bool UsesLocalQueue(GraphicsPlaylistRow row, bool ohgConfigured) => row.Feed == GraphicsPlaylistRow.QuestionFeed && !ohgConfigured;

    /// <summary>The row toggle's Show loads the first waiting question first (OHG off only; with OHG on the toggle is untouched).</summary>
    public static bool PreparesShow(GraphicsPlaylistRow row, bool ohgConfigured) => UsesLocalQueue(row, ohgConfigured);

    /// <summary>When the Q&amp;A card body is rebuilt. With OHG on it is the pre-8.3 signature (the offered question and the approved count);
    /// without OHG it is the local queue's content.</summary>
    public static string BodySignature(GraphicsPlaylistRow row, bool ohgConfigured, GraphicsFeedQuestion? next, int approved) =>
        ohgConfigured ? $"q|{next?.Text}|{next?.Title}|{approved}"
            : "local|" + (row.Questions is { } queue ? queue.CurrentId + "|" + string.Join("\u001f", queue.Items.Select(q => $"{q.Id}\u001e{q.Asker}\u001e{q.Text}\u001e{q.Answered}")) : "");

    /// <summary>The card's header: the waiting count (the count is the queue's own; nothing is reported by a server).</summary>
    public static string Header(GraphicsQuestionQueue? queue) => (queue?.Waiting.Count ?? 0) switch {
        0 => LocalHeader + " · none waiting", var n => $"{LocalHeader} · {n} waiting" };

    /// <summary>Next needs a waiting question; it never loops back.</summary>
    public static bool NextEnabled(GraphicsQuestionQueue? queue) => queue?.Waiting.Count > 0;

    /// <summary>Said beside a disabled Next once every question has been up; empty otherwise.</summary>
    public static string NextHint(GraphicsQuestionQueue? queue) =>
        queue is { Items.Count: > 0 } && !NextEnabled(queue) ? "No more questions waiting. Add or paste more below." : "";

    /// <summary>What is on the row now.</summary>
    public static string CurrentLine(GraphicsQuestionQueue? queue) => queue?.Current is { } current
        ? "On the row: " + current.Text + (current.Asker is { } asker ? " · from " + asker : "")
        : queue is { Items.Count: > 0 } ? "Nothing on the row yet. Show puts the first question up." : "No questions yet. Type one below, or paste several.";

    public static string Counter(string text, int max) => $"{(text ?? "").Length}/{max}";
    /// <summary>Fix round 0: the question counter is UTF-8 bytes against the on-air clip's limit (<see cref="GraphicsQuestionQueue.MaxQuestionBytes"/>,
    /// which is <see cref="GraphicsPlayoutService.FeedTextLimitBytes"/>), and says so when the question would not go on air whole.</summary>
    public static string QuestionCounter(string text) =>
        $"{GraphicsQuestionQueue.Bytes(text)}/{GraphicsQuestionQueue.MaxQuestionBytes} bytes" + (QuestionOver(text) ? " · too long to go on air" : "");
    public static bool QuestionOver(string text) => !GraphicsQuestionQueue.FitsOnAir(text);
    public static string MoveName(GraphicsQuestionItem item, int delta) => (delta < 0 ? "Move up: " : "Move down: ") + item.Text;
    public static string DeleteName(GraphicsQuestionItem item) => "Delete question: " + item.Text;
    public static string NextName(GraphicsPlaylistRow row) => "Next question: " + row.Name;
    public static string QueueName(GraphicsPlaylistRow row) => LocalHeader + " for " + row.Name;

    /// <summary>The paste result line: what was left out (never cut), or that there was nothing to add. Empty when every line was added.</summary>
    public static string PasteNote(GraphicsQuestionParse parsed)
    {
        if (parsed.Drafts.Count == 0 && parsed.Problems.Count == 0) return "Nothing to add: paste one question per line.";
        if (parsed.Problems.Count == 0) return "";
        var lines = string.Join(", ", parsed.Problems.Select(p => p.Split(' ')[1]));
        return parsed.Problems.Count == 1
            ? $"1 line is longer than fits on air ({GraphicsQuestionQueue.MaxQuestionBytes} bytes) and was not added (Line {lines})."
            : $"{parsed.Problems.Count} lines are longer than fits on air ({GraphicsQuestionQueue.MaxQuestionBytes} bytes) and were not added (Lines {lines}).";
    }
}

/// <summary>Task 8.3: Manage's Add buttons for the Q&amp;A question row (offered always, one per show) and the Data crawl (opens Design's crawl import).</summary>
internal static class GraphicsManageAdd
{
    public const string QuestionLabel = "＋ Q&A question", CrawlLabel = "＋ Data crawl…";
    public const string QuestionExists = "There is already a Q&A question row. Add questions in its DATA card on the Studio rail.";
    public const string CrawlTip = "Add a crawl from a CSV or JSON file: opens Design's Data crawl import, then Save to playlist.";

    public static bool QuestionEnabled(IReadOnlyList<GraphicsPlaylistRow> rows, bool busy) => !busy && rows.All(r => r.Feed != GraphicsPlaylistRow.QuestionFeed);

    public static string QuestionTip(bool ohgConfigured) => ohgConfigured
        ? "Add the Q&A question row. The OHG show engine supplies its questions for you to approve."
        : "Add the Q&A question row. You type or paste the questions in its DATA card on the Studio rail; Show puts the current one up and Next moves on.";
}
