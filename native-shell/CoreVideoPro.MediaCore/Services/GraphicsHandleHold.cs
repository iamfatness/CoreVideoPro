namespace CoreVideoPro.MediaCore.Services;

/// <summary>A layer's local box in design pixels (the draft document's own x, y, width and height).</summary>
public readonly record struct GraphicsLayerBox(double X, double Y, double Width, double Height);

/// <summary>Keeps the Designer canvas's selection outline in step with the native pixels under it (OBS pattern 5:
/// the UI draws at pointer rate, each edit carries a revision, the UI holds its outline until the compositor
/// shows that revision).
/// <para>The canvas keeps one native layout as its <em>reference</em> together with the draft document that
/// layout described. The outline is always the reference layer's rectangle moved by how far the current draft's
/// local numbers differ from the reference document's, so it is at the draft's position the moment the draft
/// changes (a drag, an arrow-key nudge, an inspector number, an Undo): it never trails the pointer and never goes
/// back to an older position. A newer native layout replaces the reference only when no gesture is running and
/// the preview on screen shows at least the newest revision sent for the draft; until then the outline stays
/// where the draft says, even if that layout or an older frame arrives first. A late frame for an older revision
/// never moves anything: the editor accepts forward progress only.</para></summary>
public static class GraphicsHandleHold
{
    /// <summary>True when a validated native layout may become the canvas's reference now.</summary>
    /// <param name="hasReference">The canvas has a reference layout for this design.</param>
    /// <param name="inGesture">A drag or a held arrow-key nudge is running.</param>
    /// <param name="requestedRevision">The newest preview revision sent for the current draft (-1: none).</param>
    /// <param name="displayedRevision">The newest revision whose native pixels are displayed (-1: none).</param>
    public static bool ShouldAdopt(bool hasReference, bool inGesture, long requestedRevision, long displayedRevision) =>
        !hasReference || (!inGesture && !PixelsBehind(requestedRevision, displayedRevision));

    /// <summary>The preview on screen is older than the newest revision sent for the draft.</summary>
    public static bool PixelsBehind(long requestedRevision, long displayedRevision) => requestedRevision > displayedRevision;

    /// <summary>The outline for the draft: the reference rectangle moved and resized by the draft's local change since the
    /// reference document, scaled to canvas pixels. Equal boxes return the reference rectangle unchanged.</summary>
    public static GraphicsRect Predict(GraphicsRect referenceRect, GraphicsLayerBox reference, GraphicsLayerBox current, double scale) =>
        new(referenceRect.X + (current.X - reference.X) * scale, referenceRect.Y + (current.Y - reference.Y) * scale,
            Math.Max(0, referenceRect.Width + (current.Width - reference.Width) * scale),
            Math.Max(0, referenceRect.Height + (current.Height - reference.Height) * scale));
}
