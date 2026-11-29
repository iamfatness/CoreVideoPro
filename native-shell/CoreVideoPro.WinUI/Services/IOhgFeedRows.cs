namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// P1 Task 12: the OHG tab's Question / Headline In and Out buttons run the Q&amp;A question and Headline rail rows
/// directly (an operator Show / Hide, strip owner "playlist"), instead of asking the show engine to render. The engine's
/// <c>ohg.gfx.*</c> actions still work for other clients (Companion, OSC, the control API): they raise the engine's
/// visibility request, which <see cref="OhgHostAdapter"/> turns into the same row Show / Hide with owner "auto".
/// Each call returns null when done, else the refusal text.
/// </summary>
public interface IOhgFeedRows
{
    Task<string?> ShowAsync(string feed);
    Task<string?> HideAsync(string feed);
}
