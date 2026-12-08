namespace CoreVideoPro.MediaCore.Services;

/// <summary>The one line splitter for text from a multi-line box. A WinUI <c>TextBox</c> hands each line break back as a lone
/// <c>'\r'</c>, pasted or loaded text may carry <c>"\r\n"</c> or <c>'\n'</c>: every style ends a line (edit round trip, 2026-11-30;
/// the names lists of the builder and Manage, and the Custom API column mappings, all parse through here).</summary>
public static class GraphicsTextLines
{
    public static string[] Split(string? text) => (text ?? "").Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
}
