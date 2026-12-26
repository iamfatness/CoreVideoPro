namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Scene order and scene hotkeys (#1610). The rail order is the operator's: drag a row, or Move up / Move down (Alt+Up /
/// Alt+Down) on a row, in the Studio rail or the Sources page scene list. It is saved by id (<c>SceneOrder</c>, prefs v21)
/// and is the order of <c>scene.list</c> and <c>state.scenes[]</c>, so Remote TD shows the same list.
/// A scene's hotkey (the Remote TD letter, <see cref="HotkeyLetters"/>) belongs to the scene, not to its place in the list
/// (vMix / OBS): moving a scene never changes a key. A scene without a key takes the first free one. Pure: no ViewModel.
/// </summary>
public static class SceneOrderPolicy
{
    /// <summary>The Remote TD scene keys, in the order a show without saved keys hands them out (the rail order).</summary>
    public const string HotkeyLetters = "qwertyuiop";

    public const string AlreadyFirst = "Already first", AlreadyLast = "Already last";

    /// <summary>Why <paramref name="id"/> cannot move by <paramref name="step"/> (-1 up, +1 down), or null when it can.</summary>
    public static string? MoveRefusal(IReadOnlyList<string> order, string id, int step)
    {
        var index = IndexOf(order, id);
        if (index < 0) return "This scene is no longer available.";
        if (step < 0 && index == 0) return AlreadyFirst;
        if (step > 0 && index == order.Count - 1) return AlreadyLast;
        return null;
    }

    /// <summary>The order with <paramref name="id"/> moved one place (step -1 up, +1 down), or null when nothing moves.</summary>
    public static IReadOnlyList<string>? Moved(IReadOnlyList<string> order, string id, int step)
    {
        if (step == 0 || MoveRefusal(order, id, step) is not null) return null;
        var index = IndexOf(order, id);
        return MovedTo(order, id, order[index + Math.Sign(step)]);
    }

    /// <summary>The order after dropping <paramref name="id"/> on <paramref name="targetId"/>: the dragged scene takes the
    /// target's place (the target and everything between shift one place toward where the dragged scene was). Null when
    /// either id is unknown or they are the same scene.</summary>
    public static IReadOnlyList<string>? MovedTo(IReadOnlyList<string> order, string id, string targetId)
    {
        var from = IndexOf(order, id);
        var to = IndexOf(order, targetId);
        if (from < 0 || to < 0 || from == to) return null;
        var list = order.ToList();
        list.RemoveAt(from);
        list.Insert(to, id);
        return list;
    }

    /// <summary>The current scenes in the saved order. Scenes the saved order does not name (a show saved before #1610, a
    /// scene added by a newer catalog) keep their relative order after the named ones; saved ids no longer present are
    /// ignored. A null or empty saved order leaves the current order unchanged.</summary>
    public static IReadOnlyList<string> Apply(IReadOnlyList<string> current, IReadOnlyList<string>? saved)
    {
        if (saved is not { Count: > 0 }) return current.ToList();
        var rank = new Dictionary<string, int>(StringComparer.Ordinal);
        foreach (var id in saved)
            if (!string.IsNullOrEmpty(id)) rank.TryAdd(id, rank.Count);
        return current
            .Select((id, index) => (id, index, rank: rank.TryGetValue(id, out var r) ? r : int.MaxValue))
            .OrderBy(row => row.rank)
            .ThenBy(row => row.index)
            .Select(row => row.id)
            .ToList();
    }

    /// <summary>Each scene's hotkey. A scene keeps its valid existing key (first holder wins a duplicate); a scene without
    /// one takes the first free letter in <see cref="HotkeyLetters"/>, in <paramref name="order"/>. Keys of scenes that
    /// are gone are freed. More scenes than letters: the rest have none.</summary>
    public static IReadOnlyDictionary<string, string> Hotkeys(IReadOnlyList<string> order, IReadOnlyDictionary<string, string>? existing)
    {
        var keys = new Dictionary<string, string>(StringComparer.Ordinal);
        var used = new HashSet<string>(StringComparer.Ordinal);
        foreach (var id in order)
        {
            if (existing is not null && existing.TryGetValue(id, out var key) && IsHotkey(key) && used.Add(key))
                keys[id] = key;
        }
        foreach (var id in order)
        {
            if (keys.ContainsKey(id)) continue;
            var free = HotkeyLetters.Select(c => c.ToString()).FirstOrDefault(c => !used.Contains(c));
            if (free is null) break;
            used.Add(free);
            keys[id] = free;
        }
        return keys;
    }

    public static bool IsHotkey(string? key) => key is { Length: 1 } && HotkeyLetters.Contains(key[0], StringComparison.Ordinal);

    private static int IndexOf(IReadOnlyList<string> order, string id)
    {
        for (var i = 0; i < order.Count; i++)
            if (string.Equals(order[i], id, StringComparison.Ordinal)) return i;
        return -1;
    }
}
