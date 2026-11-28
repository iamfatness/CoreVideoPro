namespace CoreVideoPro.MediaCore.Services;

/// <summary>Where typed text is cut into undo steps (OBS pattern 7: live update separate from undo). Each keystroke
/// updates the private preview; the text becomes one undo step when a word ends (a space or line break typed after a
/// non-space) or after <see cref="Pause"/> without typing, and always at Enter, focus loss, a layer change or a save.
/// So one Undo takes back a word or a burst of typing, never a single keystroke.</summary>
public static class GraphicsTypingUndo
{
    public static readonly TimeSpan Pause = TimeSpan.FromMilliseconds(500);

    /// <summary>True when typing <paramref name="after"/> over <paramref name="before"/> just completed a word.</summary>
    public static bool EndsWord(string? before, string after) =>
        after.Length > (before?.Length ?? 0) && after.Length > 0 && char.IsWhiteSpace(after[^1]) &&
        (after.Length == 1 || !char.IsWhiteSpace(after[^2]));
}
