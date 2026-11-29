namespace CoreVideoPro.Control;

/// <summary>What an <c>edit://</c> deep link points at.</summary>
public enum EditTargetKind { Source, Scene, GraphicRow, Design, Audio }

/// <summary>An <c>edit://&lt;kind&gt;/&lt;id&gt;</c> deep link to something the operator can edit (P6).</summary>
public sealed record EditLink(EditTargetKind Kind, string Id)
{
    private const string Prefix = "edit://";
    public const int MaxLinkLength = 1024;
    public const int MaxIdLength = 256;
    private const string BadShape = "Edit link must look like edit://<source|scene|graphic-row|design|audio>/<id>.";

    public static string Segment(EditTargetKind kind) => kind switch
    {
        EditTargetKind.Source => "source",
        EditTargetKind.Scene => "scene",
        EditTargetKind.GraphicRow => "graphic-row",
        EditTargetKind.Design => "design",
        EditTargetKind.Audio => "audio",
        _ => throw new ArgumentOutOfRangeException(nameof(kind)),
    };

    public string Format() => Prefix + Segment(Kind) + "/" + Uri.EscapeDataString(Id);

    public static bool TryParse(string? text, out EditLink? link, out string? error)
    {
        link = null;
        error = BadShape;
        if (text is null || text.Length > MaxLinkLength || !text.StartsWith(Prefix, StringComparison.Ordinal)) return false;
        var rest = text[Prefix.Length..];
        var slash = rest.IndexOf('/');
        if (slash < 0) return false;
        EditTargetKind? kind = null;
        foreach (var k in Enum.GetValues<EditTargetKind>())
            if (Segment(k) == rest[..slash]) kind = k;
        if (kind is null) return false;
        string id;
        try { id = Uri.UnescapeDataString(rest[(slash + 1)..]); }
        catch (UriFormatException) { return false; }
        if (id.Length > MaxIdLength) return false;
        if (id.Trim().Length == 0) { error = "Edit link has no id."; return false; }
        link = new EditLink(kind.Value, id);
        error = null;
        return true;
    }
}
