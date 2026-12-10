using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What the hands-wall edits need from the view model (StudioViewModel implements it; tests fake it).</summary>
public interface IMukanaHandsEditHost
{
    /// <summary>The scene's wall settings when it exists and is in mukana-hands mode, else null. Read only: edits go through
    /// <see cref="PersistPinned"/>.</summary>
    DynamicGallerySettings? HandsWall(string sceneId);
    /// <summary>True when the scene is a built-in (catalog) scene: only custom scenes persist, so its pins last until restart.</summary>
    bool IsBuiltInScene(string sceneId);
    /// <summary>True when that scene is a hands wall on Program; a null id asks whether any hands wall is on Program.</summary>
    bool HandsWallOnProgram(string? sceneId);
    /// <summary>Saves the scene's new pinned list to every copy of the scene and to the show.</summary>
    void PersistPinned(string sceneId, List<PinnedPerson> pinned);
    /// <summary>Rebuilds the panel and resyncs the Preview wall, deferred off the current click.</summary>
    void ResyncHands();
    MukanaHandsSession Session { get; }
}

/// <summary>
/// The operator's hands-wall edits: pin and unpin (saved with the scene), add and remove (this show's session). Each returns
/// success and leaves a one-line <see cref="Message"/> for the panel. Program is frozen at Take, so an edit while a hands
/// wall is on Program says it applies after the cut. UI-thread only.
/// </summary>
public sealed class MukanaHandsEditor(IMukanaHandsEditHost host)
{
    public const int MaxPinned = 16;
    public const int MaxLabelLength = 40;
    public const string AppliesAfterCut = "Applies after the cut.";
    public const string BuiltInNote = "Built-in scene: pins last until restart. Save a copy of the scene to keep them.";

    public string Message { get; private set; } = "";

    public bool Pin(string sceneId, string? label, string? displayName)
    {
        var name = (displayName ?? "").Trim();
        var key = MukanaHandsMatcher.NormalizeName(name);
        if (key.Length == 0) return Fail("Choose a person to pin.");
        if (host.HandsWall(sceneId) is not { } wall) return Fail("That scene is not a raised-hands wall.");
        var text = (label ?? "").Trim();
        if (text.Length > MaxLabelLength) text = text[..MaxLabelLength];
        var pinned = wall.PinnedPeople.Select(p => p.Clone()).ToList();
        var existing = pinned.FirstOrDefault(p => MukanaHandsMatcher.NormalizeName(p.DisplayName ?? "") == key);
        if (existing is not null) existing.Label = text;   // the same person again relabels; the saved spelling stays
        else
        {
            if (pinned.Count >= MaxPinned) return Fail($"A wall pins at most {MaxPinned} people.");
            pinned.Add(new PinnedPerson { Label = text, DisplayName = name });
        }
        host.PersistPinned(sceneId, pinned);
        host.ResyncHands();
        return Done((text.Length > 0 ? $"Pinned {name} ({text})." : $"Pinned {name}."), sceneId);
    }

    public bool Unpin(string sceneId, string? displayName)
    {
        var key = MukanaHandsMatcher.NormalizeName(displayName ?? "");
        if (host.HandsWall(sceneId) is not { } wall) return Fail("That scene is not a raised-hands wall.");
        var pinned = wall.PinnedPeople.Select(p => p.Clone()).ToList();
        if (key.Length == 0 || pinned.RemoveAll(p => MukanaHandsMatcher.NormalizeName(p.DisplayName ?? "") == key) == 0)
            return Fail($"{(displayName ?? "").Trim()} is not pinned.");
        host.PersistPinned(sceneId, pinned);
        host.ResyncHands();
        return Done($"Unpinned {(displayName ?? "").Trim()}.", sceneId);
    }

    /// <summary>Moves a pinned person to <paramref name="newIndex"/> (clamped), saved like a pin.</summary>
    public bool Move(string sceneId, string? displayName, int newIndex)
    {
        var key = MukanaHandsMatcher.NormalizeName(displayName ?? "");
        if (host.HandsWall(sceneId) is not { } wall) return Fail("That scene is not a raised-hands wall.");
        var pinned = wall.PinnedPeople.Select(p => p.Clone()).ToList();
        var from = key.Length == 0 ? -1 : pinned.FindIndex(p => MukanaHandsMatcher.NormalizeName(p.DisplayName ?? "") == key);
        if (from < 0) return Fail($"{(displayName ?? "").Trim()} is not pinned.");
        var to = Math.Clamp(newIndex, 0, pinned.Count - 1);
        var person = pinned[from];
        if (to == from) { Message = $"Already at position {to + 1}."; return true; }
        pinned.RemoveAt(from);
        pinned.Insert(to, person);
        host.PersistPinned(sceneId, pinned);
        host.ResyncHands();
        return Done($"Moved {person.DisplayName} to position {to + 1}.", sceneId);
    }

    /// <summary>Adds a person for the whole show (the session's Changed resyncs the wall).</summary>
    public bool Add(string? displayName)
    {
        var name = (displayName ?? "").Trim();
        if (MukanaHandsMatcher.NormalizeName(name).Length == 0) return Fail("Choose a person to add.");
        if (!host.Session.Add(name)) return Fail($"{name} is already added.");
        return Done($"Added {name} to the wall.", null);
    }

    /// <summary>Removes an added person, or a Mukana person for the current question (the session's Changed resyncs).</summary>
    public bool Remove(string? key)
    {
        if (string.IsNullOrWhiteSpace(key) || !host.Session.Remove(key)) return Fail("That person is not on the wall.");
        return Done("Removed from the wall.", null);
    }

    private bool Fail(string message) { Message = message; return false; }

    private bool Done(string message, string? sceneId)
    {
        Message = host.HandsWallOnProgram(sceneId) ? message + " " + AppliesAfterCut : message;
        if (sceneId is not null && host.IsBuiltInScene(sceneId)) Message += " " + BuiltInNote;
        return true;
    }
}
