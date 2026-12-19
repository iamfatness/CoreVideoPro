using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Task 8.3 (owner ruling 2026-12-03): Q&amp;A without a question feed, one path. With a Mukana source connected, Mukana feeds the Q&amp;A
/// row through the approval queue (<see cref="OfferFeedAsync"/> / <see cref="ApproveQuestionAsync"/>, untouched here). Without one, the shell drives the
/// row from its local queue (<see cref="GraphicsPlaylistRow.Questions"/>, saved in the show file):
/// <list type="bullet">
/// <item>Add / paste / reorder / delete edit the queue (<see cref="AddQuestionsAsync"/>, <see cref="MoveQuestionAsync"/>, <see cref="RemoveQuestionAsync"/>).</item>
/// <item>Fix round 1: every Show and Cue of the row funnels through <see cref="QuestionGuardAsync"/> (<see cref="PlayInAsync"/>,
/// <see cref="ToPreviewAsync"/>, <see cref="CueLayoutAsync"/>): when no question is on the row yet the first waiting one is loaded first
/// (<see cref="PrepareQuestionShowAsync"/>; the question the pointer is on is shown, aired or not; with no pointer, or its question gone,
/// the first unanswered question is loaded), and with nothing to show the
/// Show or Cue is refused, never an empty plate. Scene ties arm the row's own text in the core and do not pass the funnel (documented).</item>
/// <item>Next (<see cref="NextQuestionAsync"/>) loads the next waiting question onto the row. Off air that is all; on air the row's text
/// changes and Program waits for Update (the amber state, no entrance replay), as every row edit does.</item>
/// </list>
/// Fix round 1 (coordinator ruling): a question is answered only when it reaches Program: after an accepted Show of the row carrying it,
/// an accepted Update that carries it, or a Take (or any other path) that puts it on Program, seen in the observed Program text
/// (<see cref="ObserveQuestionAir"/>). Fix round 1b: the list keeps its order and "loaded" is a pointer into it; Next moves the pointer to the
/// next unanswered question, a question passed over stays waiting in its place, and at the end Next stops (no loop).
/// Answered questions stay in the show file and never come back. Nothing loops.</summary>
public sealed partial class GraphicsPlayoutService
{
    private const string NoQuestionRow = "There is no Q&A question row. Add it in Graphics, Manage.";
    /// <summary>True while the Q&amp;A row runs from its local queue: no Mukana source is connected (the shell binds
    /// <c>!StudioViewModel.UsesQuestionFeed</c>). Null or false = the approval path: no Show or Cue touches the queue.</summary>
    public Func<bool>? LocalQuestions { get; set; }
    private bool UsesLocalQuestions => LocalQuestions?.Invoke() == true;
    private Task _questionAired = Task.CompletedTask;
    /// <summary>Re-entry guard and the last attempt (question id + Program revision): a library save raises Changed, which observes again
    /// synchronously; neither a nested nor a repeated attempt for the same airing may start another save.</summary>
    private bool _questionAirBusy;
    private (string QuestionId, string CoreEpoch, long ProgramRevision)? _questionAirAttempt;
    /// <summary>The answered-mark save started by <see cref="ObserveQuestionAir"/> (tests await it).</summary>
    internal Task QuestionAiredForTests => _questionAired;

    /// <summary>The one funnel every Show and Cue of the Q&amp;A row passes (fix round 1): with the local queue in use, loads the first waiting
    /// question when none is on the row; null = go ahead, else the refusal (nothing to show: never an empty plate). Any other row, or a feed connected:
    /// null, untouched.</summary>
    private async Task<string?> QuestionGuardAsync(string rowId) =>
        UsesLocalQuestions && Row(rowId) is { Feed: GraphicsPlaylistRow.QuestionFeed } ? await PrepareQuestionShowAsync(rowId, refreshCue: false) : null;

    private static bool CarriesQuestion(GraphicsPlaylistRow row, GraphicsQuestionItem question, NativeGraphicsFields? programFields = null)
    {
        var fields = QuestionFields(question.Text, question.Asker ?? "");
        var name = fields[GraphicsPlaylistEntry.NameVariable];
        var title = fields[GraphicsPlaylistEntry.TitleVariable];
        return FieldString(row, GraphicsPlaylistEntry.NameVariable) == name &&
            FieldString(row, GraphicsPlaylistEntry.TitleVariable) == title &&
            (programFields is null || (programFields.Name == name && programFields.Title == title));
    }

    /// <summary>An accepted Show or Update, or an observed Program snapshot carrying the question, retires it from the queue.</summary>
    private async Task MarkQuestionAiredAsync(string rowId)
    {
        if (!UsesLocalQuestions || Row(rowId) is not { Feed: GraphicsPlaylistRow.QuestionFeed, Questions: { Current: { Answered: false } current } queue } row ||
            !CarriesQuestion(row, current) || queue.MarkAired() is not { } aired) return;
        if (await _library.SavePlaylistAsync([.. Playlist.Select(r => r.Id == row.Id ? r with { Questions = aired } : r)])) Changed?.Invoke(this, EventArgs.Empty);
    }

    /// <summary>Answer the question on an observed Take or scene tie once Program carries its question and attribution.</summary>
    private void ObserveQuestionAir(NativeGraphicsState state)
    {
        if (!UsesLocalQuestions || _questionAirBusy || _library.Busy || FeedRow(GraphicsPlaylistRow.QuestionFeed) is not { Questions.Current: { Answered: false } current } row) return;
        if (state.Instances.FirstOrDefault(i => i.InstanceId == InstanceIdFor(row.Id, "")) is not { ProgramFields: { } fields } instance ||
            !IsOnProgram(instance) || !CarriesQuestion(row, current, fields)) return;
        var attempt = (current.Id, state.CoreEpoch, instance.ProgramRevision);
        if (attempt == _questionAirAttempt) return;
        _questionAirAttempt = attempt;
        _questionAired = MarkAiredSafelyAsync(row.Id);
    }

    private async Task MarkAiredSafelyAsync(string rowId)
    {
        _questionAirBusy = true;
        try { await MarkQuestionAiredAsync(rowId); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { Status = "The question on air could not be marked answered: " + ex.Message; }
        finally { _questionAirBusy = false; }
    }

    /// <summary>Show (fix round 1 funnel): the Q&amp;A row with the local queue loads its question first, or is refused; an accepted Show answers it.</summary>
    public async Task<NativeGraphicsOperationResult> PlayInAsync(GraphicsPlaylistEntry entry, CancellationToken cancellation = default)
    {
        if (await QuestionGuardAsync(entry.RowId) is { } refused) return Refuse(refused);
        var shown = await PlayInCoreAsync(entry, cancellation);
        if (shown.Accepted) await MarkQuestionAiredAsync(entry.RowId);
        return shown;
    }

    /// <summary>Cue (fix round 1 funnel): the Q&amp;A row with the local queue loads its question first, or is refused. A cue answers nothing;
    /// the Take that carries it does (<see cref="ObserveQuestionAir"/>).</summary>
    public async Task<NativeGraphicsOperationResult> ToPreviewAsync(GraphicsPlaylistEntry entry, CancellationToken cancellation = default) =>
        await QuestionGuardAsync(entry.RowId) is { } refused ? Refuse(refused) : await ToPreviewCoreAsync(entry, cancellation);

    /// <summary>Update on air; when it carries the Q&amp;A row's current question to Program, that question is answered.</summary>
    public async Task<NativeGraphicsOperationResult> UpdateRowOnAirAsync(string rowId, CancellationToken cancellation = default)
    {
        var updated = await UpdateRowOnAirCoreAsync(rowId, cancellation);
        if (updated.Accepted) await MarkQuestionAiredAsync(rowId);
        return updated;
    }

    /// <summary>A shot layout that names the Q&amp;A row passes the same funnel before anything is staged (refused whole when it has nothing to show).</summary>
    private async Task<string?> LayoutQuestionGuardAsync(string layoutId)
    {
        await _library.LoadAsync();
        if (Layout(layoutId) is not { } layout) return null;
        foreach (var rowId in layout.RowIds)
            if (await QuestionGuardAsync(rowId) is { } refused) return $"{layout.Name}: {refused}";
        return null;
    }

    /// <summary>The template a new Q&amp;A row uses: the show pack's Q&amp;A question template (<c>{pack}-qa-question</c>, the pack naming rule
    /// tile names follow too) when the show's pack (<see cref="GraphicsTileNames.ShowPack"/>) ships one; otherwise the lower third the feed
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
    /// Refused when the show already has one. <see cref="EnsureFeedRowsAsync"/> (an <c>ohg.gfx.*.in</c> press) adds missing feed rows.</summary>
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
        var list = row.Questions ?? GraphicsQuestionQueue.Empty;
        var (queue, loaded) = list.Advance();
        if (loaded is null) return Refuse(list.Skipped > 0 ? $"{row.Name} is at the end of its list: {list.Skipped} skipped." : $"{row.Name} has no questions waiting.");
        if (await LoadQuestionAsync(row, queue, loaded, cancellation) is { } failed) return Refuse(failed);
        var onAir = FeedOnAir(GraphicsPlaylistRow.QuestionFeed);
        return new() { Accepted = true, InstanceId = InstanceIdFor(row.Id, ""),
            Reason = onAir ? $"{row.Name} has the next question. Update puts it on Program." : $"{row.Name} has the next question. Show it when ready." };
    }

    /// <summary>Remote <c>qa.in {id}</c> (remote protocol v0): the named waiting question goes onto the row (like Next, but to that
    /// question). The question already on the row is a no-op success. Refused when it is unknown or answered. Nothing is shown.</summary>
    public async Task<NativeGraphicsOperationResult> LoadQuestionByIdAsync(string questionId, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (FeedRow(GraphicsPlaylistRow.QuestionFeed) is not { } row) return Refuse(NoQuestionRow);
        var list = row.Questions ?? GraphicsQuestionQueue.Empty;
        if (list.CurrentId == questionId && list.Current is not null) return new() { Accepted = true, InstanceId = InstanceIdFor(row.Id, "") };
        if (list.Point(questionId) is not { } pointed) return Refuse("That question is not waiting.");
        if (await LoadQuestionAsync(row, pointed.Queue, pointed.Loaded, cancellation) is { } failed) return Refuse(failed);
        return new() { Accepted = true, InstanceId = InstanceIdFor(row.Id, ""), Reason = $"{row.Name} has the chosen question." };
    }

    /// <summary>Before the row's normal Show with the local queue in use: when no question is on the row yet, the first waiting one is loaded. Null = go
    /// ahead and Show; else the refusal (recorded on the row, the rail shows it). The question the pointer is on is shown as it is, aired or
    /// not; with no pointer, or the pointer's question gone, the first unanswered question in the list is loaded (fix round 1c).</summary>
    public async Task<string?> PrepareQuestionShowAsync(string rowId, CancellationToken cancellation = default) => await PrepareQuestionShowAsync(rowId, refreshCue: true, cancellation);

    private async Task<string?> PrepareQuestionShowAsync(string rowId, bool refreshCue, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (Row(rowId) is not { Feed: GraphicsPlaylistRow.QuestionFeed } row) return NoQuestionRow;
        var current = row.Questions ?? GraphicsQuestionQueue.Empty;
        // Fix round 1c (corrected ruling): Show always shows the question the pointer is on, aired or not (a Hide then Show brings it back);
        // only with no pointer, or the pointer's question gone, is the first unanswered question in the list loaded. Only Next advances.
        if (current.Current is { } shown)
            return FieldString(row, GraphicsPlaylistEntry.NameVariable).Length > 0 ? null : await LoadQuestionAsync(row, current, shown, cancellation, refreshCue);
        var (queue, loaded) = current.ForShow();
        if (loaded is null)
        {
            if (FieldString(row, GraphicsPlaylistEntry.NameVariable).Length > 0) return null; // text typed on the row itself (EDIT): show that
            return RefuseOnRow(InstanceIdFor(row.Id, ""), $"{row.Name} has no questions waiting. Add one in its DATA card.").Reason;
        }
        return await LoadQuestionAsync(row, queue, loaded, cancellation, refreshCue);
    }

    /// <summary>Writes the loaded question as the row's text (name = the question, title = "from {asker}", each clipped like the feed text)
    /// with the queue in one save; a cued copy follows at once, Program waits for Update. Null when saved, else the reason.</summary>
    private async Task<string?> LoadQuestionAsync(GraphicsPlaylistRow row, GraphicsQuestionQueue queue, GraphicsQuestionItem loaded, CancellationToken cancellation, bool refreshCue = true)
    {
        var fields = QuestionFields(loaded.Text, loaded.Asker ?? "");
        var values = row.Fields.ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        foreach (var (key, value) in fields) values[key] = System.Text.Json.JsonSerializer.SerializeToElement(value);
        var rows = Playlist.Select(r => r.Id == row.Id ? r with { Fields = values, Questions = queue } : r).ToArray();
        // Ignore the existing Program revision for the newly selected item, even if both items have identical fields.
        // Set the guard before the synchronous library Changed notification can observe the previous Program.
        if (row.Questions?.CurrentId != loaded.Id && _observe() is { } state &&
            state.Instances.FirstOrDefault(i => i.InstanceId == InstanceIdFor(row.Id, "") && i.ProgramRevision > 0) is { } live)
            _questionAirAttempt = (loaded.Id, state.CoreEpoch, live.ProgramRevision);
        if (!await _library.SavePlaylistAsync(rows, cancellation: cancellation)) return _library.Status;
        // The question is on the row now; a cued copy that could not follow says so on the status line (the next Cue carries it). The Show / Cue
        // funnel skips this: the Cue it is about to send carries the question.
        if (refreshCue && await RefreshRowCueAsync(row.Id, cancellation) is { Accepted: false } cue) Status = cue.Reason;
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
