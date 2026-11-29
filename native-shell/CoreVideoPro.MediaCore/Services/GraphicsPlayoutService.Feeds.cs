using System.Text;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The OHG question the show engine has up that the operator has not approved onto the Q&amp;A row yet.</summary>
/// <summary><see cref="Title"/> is the row's second line, "from {asker}" (empty when the feed names nobody).</summary>
public sealed record GraphicsFeedQuestion(string Text, string Title);

/// <summary>Q&amp;A question and Headline rows (P1 Task 12): Title rows the OHG show engine FEEDS. The engine supplies text
/// and a visibility request; the row owns what is on air.
/// <list type="bullet">
/// <item>Headline text goes straight into the row's fields. While the row is on air that edit waits for Update, like any row edit.</item>
/// <item>A new question does NOT reach the row by itself (owner ruling 2026-11-14: the operator approves each question). It waits as
/// <see cref="NextQuestion"/> until <see cref="ApproveQuestionAsync"/> (or an engine show request, which is an operator act upstream).
/// Approving fills the row; it never shows it.</item>
/// <item>An engine show/hide request runs the row's ordinary Show / Hide; a row shown that way is listed in the strip with owner
/// <see cref="AutoOwner"/> until it leaves Program.</item>
/// </list></summary>
public sealed partial class GraphicsPlayoutService
{
    /// <summary>The strip owner of a playlist row the show engine put on air.</summary>
    public const string AutoOwner = "auto";
    /// <summary>The compatibility lower-third name field takes 256 UTF-8 bytes; a longer question is cut at a character boundary
    /// with an ellipsis rather than refused at Show (Mukana questions run to 279 characters).</summary>
    public const int FeedTextLimitBytes = 256;

    /// <summary>Row instances the engine showed, and whether Program has confirmed them yet (a Show is accepted before the
    /// snapshot shows it on Program, so an unconfirmed entry is kept until it lands).</summary>
    private readonly Dictionary<string, bool> _autoShown = new(StringComparer.Ordinal);
    private string _skippedQuestion = "";

    /// <summary>The engine's question waiting for approval, or null.</summary>
    public GraphicsFeedQuestion? NextQuestion { get; private set; }
    /// <summary>Questions approved onto the Q&amp;A row this session (shell-counted, not reported by Mukana).</summary>
    public int ApprovedQuestions { get; private set; }
    public GraphicsPlaylistRow? FeedRow(string feed) => Playlist.FirstOrDefault(r => r.Feed == feed);

    /// <summary>True while this row instance is on Program because the show engine asked for it.</summary>
    public bool IsAutoShown(string instanceId) { lock (_autoShown) return _autoShown.ContainsKey(instanceId); }

    /// <summary>The engine's question as row fields: name = the question, title = "from {asker}".</summary>
    public static IReadOnlyDictionary<string, string> QuestionFields(string text, string asker) =>
        FeedFields(text, asker.Trim().Length == 0 ? "" : "from " + asker.Trim());

    /// <summary>The headline as row fields: name = the headline line, title empty.</summary>
    public static IReadOnlyDictionary<string, string> HeadlineFields(string text) => FeedFields(text, "");

    /// <summary>Feed row fields (name, title), each clipped to <see cref="FeedTextLimitBytes"/>.</summary>
    public static IReadOnlyDictionary<string, string> FeedFields(string name, string title) => new Dictionary<string, string>(StringComparer.Ordinal) {
        [GraphicsPlaylistEntry.NameVariable] = Clip(name), [GraphicsPlaylistEntry.TitleVariable] = Clip(title) };

    internal static string Clip(string text)
    {
        text = (text ?? "").Trim();
        if (Encoding.UTF8.GetByteCount(text) <= FeedTextLimitBytes) return text;
        var cut = text.Length;
        while (cut > 0 && Encoding.UTF8.GetByteCount(text.AsSpan(0, cut)) + 3 > FeedTextLimitBytes) cut--;
        if (cut > 0 && char.IsHighSurrogate(text[cut - 1])) cut--;
        return text[..cut].TrimEnd() + "…";
    }

    /// <summary>Add the Q&amp;A question and Headline rows when the playlist lacks them (OHG enabled). Uses the newest installed
    /// compact-solid lower third, else any lower third. Null = nothing to add or saved; otherwise the refusal.</summary>
    public async Task<string?> EnsureFeedRowsAsync(CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (GraphicsPlaylistRow.Feeds.All(feed => FeedRow(feed) is not null)) return null;
        var templates = _observe()?.Templates ?? [];
        var lowerThird = templates.Where(t => t.TemplateId == "compact-solid").OrderByDescending(t => t.TemplateVersion).FirstOrDefault()
            ?? templates.Where(t => t.Family == "lower-third").OrderBy(t => t.TemplateId, StringComparer.Ordinal).FirstOrDefault();
        if (lowerThird is null) return "The Q&A and Headline rows need a lower-third template. Start the engine, then try again.";
        var rows = Playlist.ToList();
        rows.AddRange(GraphicsWorkspaceLibrary.OhgFeedRows(lowerThird, null, rows));
        return await _library.SavePlaylistAsync(rows, cancellation: cancellation) ? null : _library.Status;
    }

    /// <summary>The show engine's current data for a feed (P1 Task 12). Headline: written into the row (an on-air row waits for
    /// Update). Question: offered as <see cref="NextQuestion"/> unless the row already shows it or the operator skipped it.
    /// Empty text never blanks a row.</summary>
    public async Task OfferFeedAsync(string feed, IReadOnlyDictionary<string, string> fields, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        var name = fields.GetValueOrDefault(GraphicsPlaylistEntry.NameVariable, "");
        if (feed == GraphicsPlaylistRow.HeadlineFeed)
        {
            if (name.Length > 0) await WriteFeedFieldsAsync(feed, fields, cancellation);
            return;
        }
        if (feed != GraphicsPlaylistRow.QuestionFeed) return;
        var offered = name.Length == 0 ? null : new GraphicsFeedQuestion(name, fields.GetValueOrDefault(GraphicsPlaylistEntry.TitleVariable, ""));
        if (offered is not null && (Signature(offered) == _skippedQuestion || FeedRow(feed) is { } row && FieldsMatch(row, fields))) offered = null;
        if (NextQuestion == offered) return;
        NextQuestion = offered;
        Changed?.Invoke(this, EventArgs.Empty);
    }

    /// <summary>Approve: the waiting question becomes the Q&amp;A row's text. Never shows the row; on air, the new text waits for Update.</summary>
    public async Task<NativeGraphicsOperationResult> ApproveQuestionAsync(CancellationToken cancellation = default)
    {
        if (NextQuestion is not { } next) return Refuse("No question is waiting for approval.");
        if (FeedRow(GraphicsPlaylistRow.QuestionFeed) is not { } row) return Refuse("There is no Q&A question row. Add it in Graphics, Manage.");
        var fields = new Dictionary<string, string>(StringComparer.Ordinal) { [GraphicsPlaylistEntry.NameVariable] = next.Text, [GraphicsPlaylistEntry.TitleVariable] = next.Title };
        if (!await WriteFeedFieldsAsync(GraphicsPlaylistRow.QuestionFeed, fields, cancellation)) return Refuse(_library.Status);
        NextQuestion = null; ApprovedQuestions++;
        Changed?.Invoke(this, EventArgs.Empty);
        return new() { Accepted = true, InstanceId = InstanceIdFor(row.Id, ""), Reason = $"{row.Name} has the approved question. Show it when ready." };
    }

    /// <summary>Skip: drop the waiting question; the same question offered again stays skipped.</summary>
    public void SkipQuestion()
    {
        if (NextQuestion is not { } next) return;
        _skippedQuestion = Signature(next); NextQuestion = null;
        Changed?.Invoke(this, EventArgs.Empty);
    }

    /// <summary>Show a feed row. <paramref name="auto"/> = the show engine asked (strip owner <see cref="AutoOwner"/>). Showing the Q&amp;A
    /// row approves a waiting question first (the request is the operator's approval). Already on Program = nothing is replayed.</summary>
    public async Task<NativeGraphicsOperationResult> ShowFeedAsync(string feed, bool auto, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (feed == GraphicsPlaylistRow.QuestionFeed && NextQuestion is not null)
        {
            var approved = await ApproveQuestionAsync(cancellation);
            if (!approved.Accepted) return approved;
        }
        if (FeedRow(feed) is not { } row) return Refuse($"There is no {FeedName(feed)} row. Add it in Graphics, Manage.");
        if (FieldString(row, GraphicsPlaylistEntry.NameVariable).Length == 0) return Refuse($"{row.Name} has no text yet.");
        var id = InstanceIdFor(row.Id, "");
        if (_observe()?.Instances.FirstOrDefault(i => i.InstanceId == id) is { } current && IsOnProgram(current))
            return new() { Accepted = true, InstanceId = id, Reason = $"{row.Name} is already on air." };
        var shown = await PlayInAsync(EntryFor(row), cancellation);
        if (shown.Accepted && auto) { lock (_autoShown) _autoShown[id] = false; Observe(_observe()); }
        return shown;
    }

    /// <summary>Hide a feed row (nothing to do when it is not on Program).</summary>
    public async Task<NativeGraphicsOperationResult> HideFeedAsync(string feed, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (FeedRow(feed) is not { } row) return Refuse($"There is no {FeedName(feed)} row.");
        var id = InstanceIdFor(row.Id, "");
        if (_observe()?.Instances.FirstOrDefault(i => i.InstanceId == id) is not { } current || !IsOnProgram(current))
            return new() { Accepted = true, InstanceId = id, Reason = $"{row.Name} is not on air." };
        return await PlayOutAsync(id, cancellation);
    }

    private static string FeedName(string feed) => feed == GraphicsPlaylistRow.QuestionFeed ? "Q&A question" : "Headline";
    private static string Signature(GraphicsFeedQuestion question) => question.Text + "\u001f" + question.Title;
    private static bool FieldsMatch(GraphicsPlaylistRow row, IReadOnlyDictionary<string, string> fields) =>
        fields.All(pair => FieldString(row, pair.Key) == pair.Value);

    private async Task<bool> WriteFeedFieldsAsync(string feed, IReadOnlyDictionary<string, string> fields, CancellationToken cancellation)
    {
        var rows = Playlist.ToList();
        var index = rows.FindIndex(r => r.Feed == feed);
        if (index < 0) return false;
        if (FieldsMatch(rows[index], fields)) return true;
        var values = rows[index].Fields.ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        foreach (var (key, value) in fields) values[key] = JsonSerializer.SerializeToElement(value);
        rows[index] = rows[index] with { Fields = values };
        return await _library.SavePlaylistAsync(rows, cancellation: cancellation);
    }

    /// <summary>Forget engine ownership of an instance once it has been on Program and left it (an operator Hide, Clear all).</summary>
    private void PruneAutoShown(NativeGraphicsState state)
    {
        lock (_autoShown)
            foreach (var id in _autoShown.Keys.ToArray()) {
                var onAir = state.Instances.FirstOrDefault(i => i.InstanceId == id) is { } instance && IsOnProgram(instance);
                if (onAir) _autoShown[id] = true; else if (_autoShown[id]) _autoShown.Remove(id);
            }
    }

    private void ForgetAutoShown(string instanceId) { lock (_autoShown) _autoShown.Remove(instanceId); }
    private void ForgetAllAutoShown() { lock (_autoShown) _autoShown.Clear(); }
}
