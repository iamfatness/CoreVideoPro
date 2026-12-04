using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Task 8.3 (owner ruling 2026-12-03): Q&amp;A without the OHG show engine, one path. With OHG on, the engine feeds the Q&amp;A row
/// exactly as before (<see cref="OfferFeedAsync"/> / <see cref="ApproveQuestionAsync"/>, untouched here). With OHG off, the shell drives the
/// row from its local queue (<see cref="GraphicsPlaylistRow.Questions"/>, saved in the show file):
/// <list type="bullet">
/// <item>Add / paste / reorder / delete edit the queue (<see cref="AddQuestionsAsync"/>, <see cref="MoveQuestionAsync"/>, <see cref="RemoveQuestionAsync"/>).</item>
/// <item>Show is the row's normal Show. Before it, <see cref="PrepareQuestionShowAsync"/> loads the first waiting question onto the row when
/// none is loaded yet (a question already on the row is shown again, never skipped).</item>
/// <item>Next (<see cref="NextQuestionAsync"/>) loads the next waiting question onto the row. Off air that is all; on air the row's text
/// changes and Program waits for Update (the amber state, no entrance replay), as every row edit does.</item>
/// </list>
/// A question loaded onto the row is answered: it leaves the waiting list and stays in the show file. Nothing loops.</summary>
public sealed partial class GraphicsPlayoutService
{
    private const string NoQuestionRow = "There is no Q&A question row. Add it in Graphics, Manage.";

    /// <summary>The template a new Q&amp;A row uses: the show pack's Q&amp;A question template (<c>{pack}-qa-question</c>, the pack naming rule
    /// tile names follow too) when the show's pack (<see cref="GraphicsTileNames.ShowPack"/>) ships one; otherwise the lower third the OHG
    /// rows use (the newest compact-solid, else the first lower third by id). Null when the catalog has no lower third.</summary>
    public static NativeGraphicsTemplate? QuestionTemplate(IReadOnlyList<NativeGraphicsTemplate> catalog, IReadOnlyList<GraphicsPlaylistRow> show)
    {
        if (GraphicsTileNames.ShowPack(show, catalog) is { } pack &&
            catalog.Where(t => t.Pack?.Id == pack && t.TemplateId == pack + "-qa-question").OrderByDescending(t => t.TemplateVersion).FirstOrDefault() is { } packQa)
            return packQa;
        return catalog.Where(t => t.TemplateId == "compact-solid").OrderByDescending(t => t.TemplateVersion).FirstOrDefault()
            ?? catalog.Where(t => t.Family == "lower-third").OrderBy(t => t.TemplateId, StringComparer.Ordinal).FirstOrDefault();
    }

    /// <summary>Manage → Add graphic → Q&amp;A question: adds the one Q&amp;A row (empty text, no questions yet) on <see cref="QuestionTemplate"/>.
    /// Refused when the show already has one. The OHG starter path (<see cref="EnsureFeedRowsAsync"/>) is unchanged.</summary>
    public async Task<NativeGraphicsOperationResult> AddQuestionRowAsync(CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (FeedRow(GraphicsPlaylistRow.QuestionFeed) is { } existing) return Refuse($"The show already has its Q&A question row ({existing.Name}).");
        var state = _observe();
        if (QuestionTemplate(state?.TemplateSummary ?? [], Playlist) is not { } template)
            return Refuse("The Q&A question row needs a lower-third template. Start the engine, then try again.");
        var rows = Playlist.ToList();
        var added = GraphicsWorkspaceLibrary.OhgFeedRows(template, null, rows).Single(r => r.Feed == GraphicsPlaylistRow.QuestionFeed);
        rows.Add(added);
        if (!await _library.SavePlaylistAsync(rows, cancellation: cancellation)) return Refuse(_library.Status);
        return new() { Accepted = true, InstanceId = InstanceIdFor(added.Id, ""), Reason = $"Added {added.Name}. Add questions in its DATA card." };
    }

    /// <summary>Adds typed or pasted questions at the end of the Q&amp;A row's queue (saved in the show file).</summary>
    public Task<NativeGraphicsOperationResult> AddQuestionsAsync(IReadOnlyList<GraphicsQuestionDraft> drafts, CancellationToken cancellation = default) =>
        EditQuestionsAsync(queue => queue.Add(drafts) is var (next, refusal) && refusal is null
            ? (next, $"{drafts.Count} {(drafts.Count == 1 ? "question" : "questions")} added.") : (null, refusal), cancellation);

    /// <summary>Deletes a waiting question.</summary>
    public Task<NativeGraphicsOperationResult> RemoveQuestionAsync(string questionId, CancellationToken cancellation = default) =>
        EditQuestionsAsync(queue => queue.Remove(questionId) is { } next ? (next, "Question deleted.") : (null, "That question is not waiting any more."), cancellation);

    /// <summary>Moves a waiting question up (-1) or down (+1) the waiting list.</summary>
    public Task<NativeGraphicsOperationResult> MoveQuestionAsync(string questionId, int delta, CancellationToken cancellation = default) =>
        EditQuestionsAsync(queue => queue.Move(questionId, delta) is { } next ? (next, "") : (null, delta < 0 ? "That question is already first." : "That question is already last."), cancellation);

    /// <summary>Next: the next waiting question goes onto the row. On air, Program waits for Update (amber); nothing is shown or replayed.
    /// Refused when nothing waits (no loop).</summary>
    public async Task<NativeGraphicsOperationResult> NextQuestionAsync(CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (FeedRow(GraphicsPlaylistRow.QuestionFeed) is not { } row) return Refuse(NoQuestionRow);
        var (queue, loaded) = (row.Questions ?? GraphicsQuestionQueue.Empty).Advance();
        if (loaded is null) return Refuse($"{row.Name} has no questions waiting.");
        if (await LoadQuestionAsync(row, queue, loaded, cancellation) is { } failed) return Refuse(failed);
        var onAir = FeedOnAir(GraphicsPlaylistRow.QuestionFeed);
        return new() { Accepted = true, InstanceId = InstanceIdFor(row.Id, ""),
            Reason = onAir ? $"{row.Name} has the next question. Update puts it on Program." : $"{row.Name} has the next question. Show it when ready." };
    }

    /// <summary>Before the row's normal Show with OHG off: when no question is on the row yet, the first waiting one is loaded. Null = go
    /// ahead and Show; else the refusal (recorded on the row, the rail shows it). A question already loaded is shown again as it is.</summary>
    public async Task<string?> PrepareQuestionShowAsync(string rowId, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (Row(rowId) is not { Feed: GraphicsPlaylistRow.QuestionFeed } row) return NoQuestionRow;
        var current = row.Questions ?? GraphicsQuestionQueue.Empty;
        if (current.Current is { } shown)
            return FieldString(row, GraphicsPlaylistEntry.NameVariable).Length > 0 ? null : await LoadQuestionAsync(row, current, shown, cancellation);
        var (queue, loaded) = current.Advance();
        if (loaded is null)
        {
            if (FieldString(row, GraphicsPlaylistEntry.NameVariable).Length > 0) return null; // text typed on the row itself (EDIT): show that
            return RefuseOnRow(InstanceIdFor(row.Id, ""), $"{row.Name} has no questions waiting. Add one in its DATA card.").Reason;
        }
        return await LoadQuestionAsync(row, queue, loaded, cancellation);
    }

    /// <summary>Writes the loaded question as the row's text (name = the question, title = "from {asker}", each clipped like the OHG feed's)
    /// with the queue in one save; a cued copy follows at once, Program waits for Update. Null when saved, else the reason.</summary>
    private async Task<string?> LoadQuestionAsync(GraphicsPlaylistRow row, GraphicsQuestionQueue queue, GraphicsQuestionItem loaded, CancellationToken cancellation)
    {
        var fields = QuestionFields(loaded.Text, loaded.Asker ?? "");
        var values = row.Fields.ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        foreach (var (key, value) in fields) values[key] = System.Text.Json.JsonSerializer.SerializeToElement(value);
        var rows = Playlist.Select(r => r.Id == row.Id ? r with { Fields = values, Questions = queue } : r).ToArray();
        if (!await _library.SavePlaylistAsync(rows, cancellation: cancellation)) return _library.Status;
        // The question is on the row now; a cued copy that could not follow says so on the status line (the next Cue carries it).
        var cue = await RefreshRowCueAsync(row.Id, cancellation);
        if (!cue.Accepted) Status = cue.Reason;
        Changed?.Invoke(this, EventArgs.Empty);
        return null;
    }

    private async Task<NativeGraphicsOperationResult> EditQuestionsAsync(Func<GraphicsQuestionQueue, (GraphicsQuestionQueue? Next, string? Reason)> edit, CancellationToken cancellation)
    {
        await _library.LoadAsync();
        if (FeedRow(GraphicsPlaylistRow.QuestionFeed) is not { } row) return Refuse(NoQuestionRow);
        var (next, reason) = edit(row.Questions ?? GraphicsQuestionQueue.Empty);
        if (next is null) return Refuse(reason ?? "Refused.");
        var rows = Playlist.Select(r => r.Id == row.Id ? r with { Questions = next.Items.Count == 0 ? null : next } : r).ToArray();
        if (!await _library.SavePlaylistAsync(rows, cancellation: cancellation)) return Refuse(_library.Status);
        Changed?.Invoke(this, EventArgs.Empty);
        return new() { Accepted = true, InstanceId = InstanceIdFor(row.Id, ""), Reason = reason ?? "" };
    }
}
