using System.Globalization;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>A person who has raised a hand for the current question. Key is "pin:N" or "name:normalised".</summary>
public sealed record MukanaSeenPerson(string Key, string Name, int? Pin);

/// <summary>
/// Per-show memory of who has answered the current Mukana question (sticky until the question changes).
/// Pure: no UI, IO or timers; time is injected and the 5 s null rule is evaluated on each Observe call.
/// </summary>
public sealed class MukanaHandsSession
{
    public static readonly TimeSpan NullQuestionGrace = TimeSpan.FromSeconds(5);

    private readonly Func<DateTimeOffset> _now;
    private readonly List<MukanaSeenPerson> _seen = new();
    private readonly HashSet<string> _seenKeys = new(StringComparer.Ordinal);
    private readonly HashSet<string> _removed = new(StringComparer.Ordinal);
    private readonly List<string> _added = new();
    private readonly Dictionary<string, string> _addedNames = new(StringComparer.Ordinal);
    private DateTimeOffset? _nullSince;
    private bool _nullHandled;

    public MukanaHandsSession(Func<DateTimeOffset>? now = null) => _now = now ?? (() => DateTimeOffset.UtcNow);

    public event Action? Changed;

    public string? QuestionId { get; private set; }
    public IReadOnlyList<MukanaSeenPerson> Seen => _seen;
    /// <summary>Added keys ("name:&lt;normalised&gt;") in add order.</summary>
    public IReadOnlyList<string> Added => _added;
    /// <summary>The display name each added key was given (trimmed), so a person who is not in the meeting reads by name.</summary>
    public IReadOnlyDictionary<string, string> AddedNames => _addedNames;

    public bool IsRemoved(string key) => _removed.Contains(key);

    public static string KeyFor(MukanaHand hand)
        => hand.Pin is int p ? "pin:" + p.ToString(CultureInfo.InvariantCulture)
                             : "name:" + MukanaHandsMatcher.NormalizeName(hand.Name);

    public void Observe(MukanaHands? hands, bool handsLive)
    {
        if (!handsLive || hands == null) { _nullSince = null; return; }
        var changed = false;

        if (hands.QuestionId == null)
        {
            var now = _now();
            _nullSince ??= now;
            if (!_nullHandled && now - _nullSince.Value >= NullQuestionGrace)
            {
                _nullHandled = true;
                changed |= ResetQuestion(null);
            }
        }
        else
        {
            _nullSince = null;
            _nullHandled = false;
            if (QuestionId != null && !string.Equals(QuestionId, hands.QuestionId, StringComparison.Ordinal))
                changed |= ResetQuestion(hands.QuestionId);
            else if (QuestionId == null) { QuestionId = hands.QuestionId; changed = true; }
        }

        // No live question: nothing to answer, so hands are not collected (they would join a question that does not exist).
        if (hands.QuestionId == null) { if (changed) Changed?.Invoke(); return; }
        foreach (var hand in hands.Panelists)
        {
            var key = KeyFor(hand);
            if (key == "name:" || _removed.Contains(key) || !_seenKeys.Add(key)) continue;
            _seen.Add(new MukanaSeenPerson(key, hand.Name, hand.Pin));
            changed = true;
        }
        if (changed) Changed?.Invoke();
    }

    public bool Add(string displayName)
    {
        var key = "name:" + MukanaHandsMatcher.NormalizeName(displayName ?? "");
        if (key == "name:" || _added.Contains(key)) return false;
        _added.Add(key);
        _addedNames[key] = displayName!.Trim();
        Changed?.Invoke();
        return true;
    }

    public bool Remove(string key)
    {
        // One press takes the person off: a key that is both added and seen (same normalised name) leaves both lists.
        var changed = false;
        if (_added.Remove(key)) { _addedNames.Remove(key); changed = true; }
        if (_seenKeys.Contains(key) && _removed.Add(key)) changed = true;
        if (changed) Changed?.Invoke();
        return changed;
    }

    public void Reset()
    {
        var changed = QuestionId != null || _seen.Count > 0 || _removed.Count > 0 || _added.Count > 0;
        QuestionId = null;
        _seen.Clear(); _seenKeys.Clear(); _removed.Clear(); _added.Clear(); _addedNames.Clear();
        _nullSince = null; _nullHandled = false;
        if (changed) Changed?.Invoke();
    }

    // Seen and Removed reset on a question change; Added is kept.
    private bool ResetQuestion(string? newId)
    {
        var changed = QuestionId != newId || _seen.Count > 0 || _removed.Count > 0;
        QuestionId = newId;
        _seen.Clear(); _seenKeys.Clear(); _removed.Clear();
        return changed;
    }
}
