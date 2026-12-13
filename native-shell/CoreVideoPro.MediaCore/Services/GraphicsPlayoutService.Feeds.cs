using System.Text;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The question the connected Mukana source has up that the operator has not approved onto the Q&amp;A row yet.
/// <see cref="Title"/> is the row's second line, "from {asker}" (empty when the feed names nobody).
/// <para>Plan 2 Task 5: a Mukana question also carries the asker, their free-text location and the topic (clipped like the
/// feed text; "" when absent). <see cref="Fields"/> is what Studio offers, so they reach the Q&amp;A row on approval. A question
/// built from text and title only behaves exactly as before.</para></summary>
public sealed record GraphicsFeedQuestion(string Text, string Title)
{
    public string Asker { get; init; } = "";
    public string Location { get; init; } = "";
    public string Topic { get; init; } = "";

    /// <summary>A feed question from its raw parts: every value built by
    /// <see cref="GraphicsPlayoutService.QuestionFields(string, string, string, string)"/>.</summary>
    public static GraphicsFeedQuestion From(string text, string asker, string location, string topic)
    {
        var fields = GraphicsPlayoutService.QuestionFields(text, asker, location, topic);
        return new(fields[GraphicsPlaylistEntry.NameVariable], fields[GraphicsPlaylistEntry.TitleVariable]) {
            Asker = fields[GraphicsPlayoutService.AskerField], Location = fields[GraphicsPlayoutService.LocationField],
            Topic = fields[GraphicsPlayoutService.TopicField] };
    }

    /// <summary>The six question keys to offer (name, title, asker, location, flag, topic); name and title are <see cref="Text"/>
    /// and <see cref="Title"/> as they stand.</summary>
    public IReadOnlyDictionary<string, string> Fields()
    {
        var fields = GraphicsPlayoutService.QuestionFields(Text, Asker, Location, Topic).ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        fields[GraphicsPlaylistEntry.NameVariable] = Text;
        fields[GraphicsPlaylistEntry.TitleVariable] = Title;
        return fields;
    }
}

/// <summary>Q&amp;A question and Headline rows (P1 Task 12): Title rows with a persisted feed id (<c>ohg.question</c> /
/// <c>ohg.headline</c>; the names are kept for saved shows, #1424). A connected Mukana source supplies questions only; the Headline
/// row's text is typed by the operator. The row owns what is on air.
/// <list type="bullet">
/// <item>Headline text goes straight into the row's fields. While the row is on air that edit waits for Update, like any row edit.</item>
/// <item>A new question does NOT reach the row by itself (owner ruling 2026-11-14: the operator approves each question). It waits as
/// <see cref="NextQuestion"/> until <see cref="ApproveQuestionAsync"/>. Approving fills the row; it never shows it, and a Show never
/// approves (fix round 1). On air, an approved question turns the row amber and waits for Update.</item>
/// <item>Show / Hide happen only on an explicit action: the rail row, Manage, or <c>ohg.gfx.*.in/out</c> through
/// <see cref="FeedActionAsync"/>. Each reads the row's REAL state (no shadow visibility state anywhere): in when on Program and out
/// when off Program are no-op successes, and a refused Show is recorded on the row so the next press simply retries. A row shown
/// by <c>ohg.gfx.*</c> is listed in the strip with owner <see cref="AutoOwner"/> until it leaves Program.</item>
/// </list></summary>
public sealed partial class GraphicsPlayoutService
{
    /// <summary>The strip owner of a playlist row an <c>ohg.gfx.*</c> action put on air.</summary>
    public const string AutoOwner = "auto";
    /// <summary>The compatibility lower-third name field takes 256 UTF-8 bytes; a longer question is cut at a character boundary
    /// with an ellipsis rather than refused at Show (Mukana questions run to 279 characters).</summary>
    public const int FeedTextLimitBytes = 256;

    /// <summary>Row instances an <c>ohg.gfx.*</c> action showed, and whether Program has confirmed them yet (a Show is accepted before the
    /// snapshot shows it on Program, so an unconfirmed entry is kept until it lands).</summary>
    private readonly Dictionary<string, bool> _autoShown = new(StringComparer.Ordinal);
    /// <summary>The newest skipped questions (bounded): a skipped question stays skipped even after others came and went.</summary>
    private readonly List<string> _skippedQuestions = [];
    private const int SkippedMemory = 32;

    /// <summary>The offered question waiting for approval, or null.</summary>
    public GraphicsFeedQuestion? NextQuestion { get; private set; }
    /// <summary>Every field the waiting question was offered with (asker, location, flag, topic beside name and title), written to the
    /// row as a whole on approval so a question with no location clears the previous one's.</summary>
    private IReadOnlyDictionary<string, string>? _nextQuestionFields;
    /// <summary>Questions approved onto the Q&amp;A row this session (shell-counted, not reported by Mukana).</summary>
    public int ApprovedQuestions { get; private set; }
    public GraphicsPlaylistRow? FeedRow(string feed) => Playlist.FirstOrDefault(r => r.Feed == feed);

    /// <summary>True while this row instance is on Program because an <c>ohg.gfx.*</c> action asked for it.</summary>
    public bool IsAutoShown(string instanceId) { lock (_autoShown) return _autoShown.ContainsKey(instanceId); }

    /// <summary>Question field ids beside name and title (OH2 pack, Plan 2): the asker's name, their free-text location and the topic.
    /// The flag asset id is <see cref="GraphicsQuestionFlags.FlagField"/>.</summary>
    public const string AskerField = "asker", LocationField = "location", TopicField = "topic";

    /// <summary>A question as row fields: name = the question, title = "from {asker}", plus asker and empty location, flag
    /// and topic (every key, always: see the four-argument form).</summary>
    public static IReadOnlyDictionary<string, string> QuestionFields(string text, string asker) => QuestionFields(text, asker, "", "");

    /// <summary>A question as row fields, always the same six keys: name = the question, title = "from {asker}", asker, location, flag
    /// (<see cref="GraphicsQuestionFlags.AssetId"/> of the location) and topic, each clipped like the feed text; absent values are "".
    /// Every key is written every time because the Q&amp;A row merges keys, so a key left out would keep the previous question's
    /// location or flag on screen. Templates drop the keys they do not declare.</summary>
    public static IReadOnlyDictionary<string, string> QuestionFields(string text, string asker, string location, string topic)
    {
        asker ??= ""; location ??= ""; topic ??= "";
        var fields = new Dictionary<string, string>(StringComparer.Ordinal) {
            [GraphicsPlaylistEntry.NameVariable] = Clip(text),
            [GraphicsPlaylistEntry.TitleVariable] = Clip(asker.Trim().Length == 0 ? "" : "from " + asker.Trim()),
            [AskerField] = Clip(asker),
            [LocationField] = Clip(location),
            [GraphicsQuestionFlags.FlagField] = GraphicsQuestionFlags.AssetId(location),
            [TopicField] = Clip(topic) };
        return fields;
    }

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

    /// <summary>Add the Q&amp;A question and Headline rows when the playlist lacks them. With <paramref name="feed"/> (an <c>ohg.gfx.*.in</c>
    /// press, #1424) only that feed's row is added, so a deleted row of the other feed stays deleted. Uses the newest installed
    /// compact-solid lower third, else any lower third. Null = nothing to add or saved; otherwise the refusal.</summary>
    public async Task<string?> EnsureFeedRowsAsync(string? feed = null, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        var wanted = feed is null ? GraphicsPlaylistRow.Feeds : GraphicsPlaylistRow.Feeds.Where(f => f == feed).ToArray();
        if (wanted.All(f => FeedRow(f) is not null)) return null;
        var templates = _observe()?.Templates ?? [];
        var lowerThird = templates.Where(t => t.TemplateId == "compact-solid").OrderByDescending(t => t.TemplateVersion).FirstOrDefault()
            ?? templates.Where(t => t.Family == "lower-third").OrderBy(t => t.TemplateId, StringComparer.Ordinal).FirstOrDefault();
        if (lowerThird is null) return "The Q&A and Headline rows need a lower-third template. Start the engine, then try again.";
        var rows = Playlist.ToList();
        rows.AddRange(GraphicsWorkspaceLibrary.OhgFeedRows(lowerThird, null, rows).Where(r => wanted.Contains(r.Feed)));
        return await _library.SavePlaylistAsync(rows, cancellation: cancellation) ? null : _library.Status;
    }

    /// <summary>A feed's current data (P1 Task 12; a Mukana question). Headline: written into the row (an on-air row waits for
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
        if (feed == GraphicsPlaylistRow.QuestionFeed) OfferQuestion(fields);
    }

    public void OfferQuestion(IReadOnlyDictionary<string, string> fields)
    {
        var name = fields.GetValueOrDefault(GraphicsPlaylistEntry.NameVariable, "");
        var offered = name.Length == 0 ? null : new GraphicsFeedQuestion(name, fields.GetValueOrDefault(GraphicsPlaylistEntry.TitleVariable, ""));
        if (offered is not null && (_skippedQuestions.Contains(Signature(offered)) || FeedRow(GraphicsPlaylistRow.QuestionFeed) is { } row && FieldsMatch(row, fields))) offered = null;
        if (NextQuestion == offered) { if (offered is not null) _nextQuestionFields = fields; return; }
        NextQuestion = offered;
        _nextQuestionFields = offered is null ? null : fields;
        Changed?.Invoke(this, EventArgs.Empty);
    }

    /// <summary>Approve: the waiting question becomes the Q&amp;A row's text. Never shows the row; on air, the new text waits for Update.</summary>
    public async Task<NativeGraphicsOperationResult> ApproveQuestionAsync(CancellationToken cancellation = default)
    {
        if (NextQuestion is not { } next) return Refuse("No question is waiting for approval.");
        if (FeedRow(GraphicsPlaylistRow.QuestionFeed) is not { } row) return Refuse("There is no Q&A question row. Add it in Graphics, Manage.");
        // Every question key, "" unless offered: a question offered with name and title only (FeedFields) still clears the last one's location.
        var fields = QuestionFields("", "").ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        if (_nextQuestionFields is { } offered) foreach (var (key, value) in offered) fields[key] = value;
        fields[GraphicsPlaylistEntry.NameVariable] = next.Text; fields[GraphicsPlaylistEntry.TitleVariable] = next.Title;
        if (!await WriteFeedFieldsAsync(GraphicsPlaylistRow.QuestionFeed, fields, cancellation)) return Refuse(_library.Status);
        if (NextQuestion == next) { NextQuestion = null; _nextQuestionFields = null; }
        ApprovedQuestions++;
        Changed?.Invoke(this, EventArgs.Empty);
        return new() { Accepted = true, InstanceId = InstanceIdFor(row.Id, ""), Reason = $"{row.Name} has the approved question. Show it when ready." };
    }

    /// <summary>Skip: drop the waiting question; the same question offered again stays skipped.</summary>
    public void SkipQuestion()
    {
        if (NextQuestion is not { } next) return;
        _skippedQuestions.Remove(Signature(next)); _skippedQuestions.Add(Signature(next));
        if (_skippedQuestions.Count > SkippedMemory) _skippedQuestions.RemoveAt(0);
        NextQuestion = null; _nextQuestionFields = null;
        Changed?.Invoke(this, EventArgs.Empty);
    }

    /// <summary>The four <c>ohg.gfx.*</c> visibility actions (ids kept, #1424), routed to the rows by the shell: the row's real state
    /// decides what is on air. Null for every other action id.</summary>
    public static (string Feed, bool Show)? FeedAction(string? actionId) => actionId switch {
        "ohg.gfx.question.in" => (GraphicsPlaylistRow.QuestionFeed, true),
        "ohg.gfx.question.out" => (GraphicsPlaylistRow.QuestionFeed, false),
        "ohg.gfx.headline.in" => (GraphicsPlaylistRow.HeadlineFeed, true),
        "ohg.gfx.headline.out" => (GraphicsPlaylistRow.HeadlineFeed, false),
        _ => null
    };

    /// <summary>Run one <c>ohg.gfx.*</c> in/out against the row's real state (strip owner <see cref="AutoOwner"/> for a Show).
    /// An unknown id is refused.</summary>
    public Task<NativeGraphicsOperationResult> FeedActionAsync(string actionId, CancellationToken cancellation = default) =>
        FeedAction(actionId) is not { } route ? Task.FromResult(Refuse($"'{actionId}' is not a Q&A or Headline action."))
            : route.Show ? ShowFeedAsync(route.Feed, auto: true, cancellation) : HideFeedAsync(route.Feed, cancellation);

    /// <summary>True while the feed's row is on Program (or its Show is pending), read from native state.</summary>
    public bool FeedOnAir(string feed) =>
        FeedRow(feed) is { } row && _observe()?.Instances.FirstOrDefault(i => i.InstanceId == InstanceIdFor(row.Id, "")) is { } instance &&
        (IsOnProgram(instance) || instance.ShowPending);

    /// <summary>Show a feed row as it stands: only the text already on the row (a waiting question is NOT approved by a Show).
    /// <paramref name="auto"/> = an <c>ohg.gfx.*</c> action asked (strip owner <see cref="AutoOwner"/>). On Program (or pending)
    /// already = a no-op success, nothing replayed. A refusal is recorded on the row (the rail shows it) and the next press retries.</summary>
    public async Task<NativeGraphicsOperationResult> ShowFeedAsync(string feed, bool auto, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (FeedRow(feed) is not { } row) return Refuse($"There is no {FeedName(feed)} row. Add it in Graphics, Manage.");
        var id = InstanceIdFor(row.Id, "");
        if (FieldString(row, GraphicsPlaylistEntry.NameVariable).Length == 0)
            return RefuseOnRow(id, feed == GraphicsPlaylistRow.QuestionFeed
                ? $"{row.Name} has no approved question. Approve one in its Question approval list first."
                : $"{row.Name} has no text yet. Change the headline first.");
        if (FeedOnAir(feed))
            return new() { Accepted = true, InstanceId = id, Reason = $"{row.Name} is already on air." };
        // Another Show / Hide of this row is still running: refuse rather than queue a second entrance; the next press retries.
        if (IsPending(id)) return Refuse($"{row.Name} is still changing. Press again in a moment.");
        var shown = await PlayInAsync(EntryFor(row), cancellation);
        if (shown.Accepted && auto) { lock (_autoShown) _autoShown[id] = false; Observe(_observe()); }
        return shown;
    }

    /// <summary>Hide a feed row, read from native state: not on Program = a no-op success.</summary>
    public async Task<NativeGraphicsOperationResult> HideFeedAsync(string feed, CancellationToken cancellation = default)
    {
        await _library.LoadAsync();
        if (FeedRow(feed) is not { } row) return Refuse($"There is no {FeedName(feed)} row.");
        var id = InstanceIdFor(row.Id, "");
        if (!FeedOnAir(feed)) return new() { Accepted = true, InstanceId = id, Reason = $"{row.Name} is not on air." };
        return await PlayOutAsync(id, cancellation);
    }

    private NativeGraphicsOperationResult RefuseOnRow(string instanceId, string reason)
    {
        var refused = Refuse(reason);
        RecordOutcome([instanceId], refused);
        Status = reason; Changed?.Invoke(this, EventArgs.Empty);
        return refused;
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

    /// <summary>Forget <c>ohg.gfx.*</c> ownership of an instance once it has been on Program and left it (an operator Hide, Clear all).</summary>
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
