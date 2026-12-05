namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// P1 Task 12: the OHG tab's Question / Headline In and Out buttons run the Q&amp;A question and Headline rail rows
/// directly (an operator Show / Hide, strip owner "playlist"), instead of asking the show engine to render. The
/// <c>ohg.gfx.*</c> ids from other clients (Companion, OSC, the control API) are routed to the same rows by
/// <c>StudioControlSurface</c> (owner "auto"). Every path reads the row's real state, so nothing can drift.
/// Show / Hide return null when done, else the refusal text.
/// </summary>
public interface IOhgFeedRows
{
    Task<string?> ShowAsync(string feed);
    Task<string?> HideAsync(string feed);

    /// <summary>The row's real on-air state (the OHG tab's ON AIR tag reads this, not the engine's request flag).</summary>
    bool IsOnAir(string feed);
}
