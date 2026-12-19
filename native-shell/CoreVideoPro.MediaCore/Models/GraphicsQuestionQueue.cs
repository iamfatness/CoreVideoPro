using System.Text;
using System.Text.Json.Serialization;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.MediaCore.Models;

/// <summary>One question the operator typed or pasted (Task 8.3): the asker is optional.</summary>
public sealed record GraphicsQuestionDraft(string? Asker, string Text);

/// <summary>One question in a Q&amp;A row's local queue. <see cref="Answered"/> is set once the question has reached Program (fix round 1,
/// coordinator ruling: a Show or a Take of the row carrying it, or an Update that carries it on air): it has left the waiting list for good,
/// and a reload does not bring it back. Being loaded onto the row is not being answered.</summary>
public sealed record GraphicsQuestionItem
{
    public string Id { get; init; } = "";
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? Asker { get; init; }
    public string Text { get; init; } = "";
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public bool Answered { get; init; }

    [JsonIgnore] public bool IsValid => GraphicsPlaylistRow.ValidId(Id) && Text.Trim().Length > 0 && GraphicsQuestionQueue.FitsOnAir(Text) &&
        (Asker is null || Asker.Trim().Length > 0 && Asker.Length <= GraphicsQuestionQueue.MaxAskerLength) &&
        !Text.Any(char.IsControl) && (Asker is null || !Asker.Any(char.IsControl));
}

/// <summary>Pasted lines as questions, and the lines that were left out with the reason.</summary>
public sealed record GraphicsQuestionParse(IReadOnlyList<GraphicsQuestionDraft> Drafts, IReadOnlyList<string> Problems);

/// <summary>Task 8.3 (owner ruling 2026-12-03, Q&amp;A without the OHG show engine): the Q&amp;A question row's local queue, saved on the row in the
/// show file. <see cref="Items"/> is the operator's order; <see cref="CurrentId"/> is the question on the row; every question that has been
/// on the row is <see cref="GraphicsQuestionItem.Answered"/>. The waiting list is the questions not answered yet, in order. Immutable: each
/// operation returns a new queue (or null / a refusal when it does not apply). Compared by value.</summary>
public sealed record GraphicsQuestionQueue
{
    /// <summary>Fix round 0 (coordinator ruling): the operator never types what will not go on air. A question goes onto the row through the
    /// feed clip (<see cref="GraphicsPlayoutService.QuestionFields"/>), so its limit is that clip's, in UTF-8 bytes, by reference.</summary>
    public const int MaxQuestionBytes = GraphicsPlayoutService.FeedTextLimitBytes;
    /// <summary>The asker line is short: "from " plus 60 characters of at most 4 bytes each is 245 bytes, so it never reaches the clip.</summary>
    public const int MaxAskerLength = 60;
    /// <summary>True when the question goes on air whole: its trimmed text (the clip trims first) is at most <see cref="MaxQuestionBytes"/> bytes.</summary>
    public static bool FitsOnAir(string text) => Encoding.UTF8.GetByteCount((text ?? "").Trim()) <= MaxQuestionBytes;
    /// <summary>The trimmed question's UTF-8 byte count, the number the card's counter shows.</summary>
    public static int Bytes(string text) => Encoding.UTF8.GetByteCount((text ?? "").Trim());
    /// <summary>Paste splits "Name: question" only when the name part is at most this long and has no '?'.</summary>
    public const int MaxPastedAskerLength = 40;
    /// <summary>Every question the row keeps, answered ones included. A full queue drops its oldest answered questions to take new ones.</summary>
    public const int MaxItems = 200;
    public static readonly GraphicsQuestionQueue Empty = new();

    public IReadOnlyList<GraphicsQuestionItem> Items { get; init; } = [];
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? CurrentId { get; init; }

    [JsonIgnore] public GraphicsQuestionItem? Current => CurrentId is null ? null : Items.FirstOrDefault(q => q.Id == CurrentId);
    /// <summary>The waiting list, in its order: not answered and not the one on the row (passed-over questions included). Reorder and delete
    /// work on it.</summary>
    [JsonIgnore] public IReadOnlyList<GraphicsQuestionItem> Waiting => [.. Items.Where(q => !q.Answered && q.Id != CurrentId)];

    /// <summary>The unanswered questions after the pointer, in list order (all of them when there is no pointer): what Next can reach.</summary>
    [JsonIgnore] public IReadOnlyList<GraphicsQuestionItem> Upcoming
    {
        get
        {
            var at = CurrentId is null ? -1 : Items.ToList().FindIndex(q => q.Id == CurrentId);
            return [.. Items.Skip(at + 1).Where(q => !q.Answered)];
        }
    }
    /// <summary>Unanswered questions the pointer has passed over (before it in the list): still waiting, never answered by being passed.</summary>
    [JsonIgnore] public int Skipped => Waiting.Count - Upcoming.Count(q => q.Id != CurrentId);

    [JsonIgnore] public bool IsValid => Items is not null && Items.Count <= MaxItems && Items.All(q => q is { IsValid: true }) &&
        Items.Select(q => q.Id).Distinct(StringComparer.Ordinal).Count() == Items.Count &&
        (CurrentId is null || Items.Any(q => q.Id == CurrentId));

    /// <summary>Paste: one question per line. "Name: question" splits on the first ": " only when the part before it is at most
    /// <see cref="MaxPastedAskerLength"/> characters and has no '?'; otherwise the whole line is the question. Blank lines are skipped. A line
    /// whose question is longer than fits on air (<see cref="MaxQuestionBytes"/> UTF-8 bytes) is left out and named, never cut.</summary>
    public static GraphicsQuestionParse Parse(string text)
    {
        var drafts = new List<GraphicsQuestionDraft>(); var problems = new List<string>();
        var lines = (text ?? "").Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
        for (var n = 0; n < lines.Length; n++)
        {
            var line = lines[n].Trim();
            if (line.Length == 0) continue;
            var draft = new GraphicsQuestionDraft(null, line);
            var split = line.IndexOf(": ", StringComparison.Ordinal);
            if (split > 0)
            {
                var asker = line[..split].Trim(); var question = line[(split + 2)..].Trim();
                if (asker.Length is > 0 and <= MaxPastedAskerLength && !asker.Contains('?') && question.Length > 0) draft = new(asker, question);
            }
            if (!FitsOnAir(draft.Text)) { problems.Add($"Line {n + 1} is longer than fits on air ({MaxQuestionBytes} bytes)."); continue; }
            drafts.Add(draft);
        }
        return new(drafts, problems);
    }

    /// <summary>Adds the drafts at the end of the queue, in order. Refused (queue unchanged) when a question is empty or too long, an asker is
    /// too long, or the queue would hold more than <see cref="MaxItems"/> after dropping its oldest answered questions (never the current one).</summary>
    public (GraphicsQuestionQueue Queue, string? Refusal) Add(IReadOnlyList<GraphicsQuestionDraft> drafts)
    {
        var added = new List<GraphicsQuestionItem>();
        var next = Items.Select(q => q.Id.StartsWith("q-", StringComparison.Ordinal) && int.TryParse(q.Id.AsSpan(2), out var n) ? n : 0).DefaultIfEmpty(0).Max() + 1;
        foreach (var draft in drafts)
        {
            var text = (draft.Text ?? "").Trim(); var asker = draft.Asker?.Trim() is { Length: > 0 } a ? a : null;
            if (text.Length == 0) return (this, "A question needs its text.");
            if (!FitsOnAir(text)) return (this, $"A question can be at most {MaxQuestionBytes} bytes, what goes on air ({Bytes(text)} typed).");
            if (asker is { Length: > MaxAskerLength }) return (this, $"The asker can be at most {MaxAskerLength} characters.");
            if (text.Any(char.IsControl) || asker?.Any(char.IsControl) == true) return (this, "A question is one line of text.");
            added.Add(new GraphicsQuestionItem { Id = "q-" + next++, Asker = asker, Text = text });
        }
        var items = Items.ToList();
        var over = items.Count + added.Count - MaxItems;
        for (var i = 0; over > 0 && i < items.Count;)
            if (items[i].Answered && items[i].Id != CurrentId) { items.RemoveAt(i); over--; } else i++;
        if (over > 0) return (this, $"The question list is full ({MaxItems}). Delete some waiting questions first.");
        return (this with { Items = [.. items, .. added] }, null);
    }

    /// <summary>Next (fix round 1b, corrected ruling: the list keeps its order and "loaded" is a pointer into it): moves the pointer to the next
    /// unanswered question after the current one, in list order (the first unanswered when there is no pointer). A question passed over stays
    /// waiting in its place, unanswered. At the end of the list = the same queue and null: no loop.</summary>
    public (GraphicsQuestionQueue Queue, GraphicsQuestionItem? Loaded) Advance() =>
        Upcoming.FirstOrDefault() is { } next ? (this with { CurrentId = next.Id }, next) : (this, null);

    /// <summary>Show with no pointer, or with the pointer's question gone (fix round 1c): the first unanswered question in the list (a passed-over
    /// one included). Null when every question is answered. A pointer on a question, aired or not, is shown as it is.</summary>
    public (GraphicsQuestionQueue Queue, GraphicsQuestionItem? Loaded) ForShow() =>
        Items.FirstOrDefault(q => !q.Answered) is { } first ? (this with { CurrentId = first.Id }, first) : (this, null);

    /// <summary>Remote <c>qa.in {id}</c>: put the pointer on one unanswered question (the current one included). Null when it
    /// is unknown or answered. Like <see cref="Advance"/>, questions passed over stay waiting in their places.</summary>
    public (GraphicsQuestionQueue Queue, GraphicsQuestionItem Loaded)? Point(string id) =>
        Items.FirstOrDefault(q => q.Id == id && !q.Answered) is { } item ? (this with { CurrentId = item.Id }, item) : null;

    /// <summary>The question on the row reached Program (a Show, a Take of its cue, an Update that carried it): it is answered. Null when
    /// there is no current question or it is answered already.</summary>
    public GraphicsQuestionQueue? MarkAired() => Current is { Answered: false } current
        ? this with { Items = [.. Items.Select(q => q.Id == current.Id ? q with { Answered = true } : q)] } : null;

    /// <summary>Deletes a waiting question. Null when it is not waiting (the current and answered questions stay).</summary>
    public GraphicsQuestionQueue? Remove(string id) =>
        Waiting.Any(q => q.Id == id) ? this with { Items = [.. Items.Where(q => q.Id != id)] } : null;

    /// <summary>Moves a waiting question past its waiting neighbour (delta -1 up, +1 down). Null when it is not waiting or is already at that end.</summary>
    public GraphicsQuestionQueue? Move(string id, int delta)
    {
        var waiting = Waiting.ToList();
        var at = waiting.FindIndex(q => q.Id == id);
        var to = at + Math.Sign(delta);
        if (at < 0 || delta == 0 || to < 0 || to >= waiting.Count) return null;
        (waiting[at], waiting[to]) = (waiting[to], waiting[at]);
        // Answered questions keep their places; the waiting ones fill the waiting places in the new order.
        var queue = new Queue<GraphicsQuestionItem>(waiting);
        return this with { Items = [.. Items.Select(q => q.Answered || q.Id == CurrentId ? q : queue.Dequeue())] };
    }

    public bool Equals(GraphicsQuestionQueue? other) => other is not null && CurrentId == other.CurrentId && Items.SequenceEqual(other.Items);
    public override int GetHashCode()
    {
        var hash = new HashCode(); hash.Add(CurrentId);
        foreach (var item in Items) hash.Add(item);
        return hash.ToHashCode();
    }
}
