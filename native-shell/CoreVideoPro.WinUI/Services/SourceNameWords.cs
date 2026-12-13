using System.Globalization;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What the Sources Text flyout needs to say about one input's on-screen name (#1425).</summary>
public sealed record SourceNameInfo(NameOrigin Origin, MukanaNameMatch? Match, string RawZoomName, bool Connected, bool HasMeeting, int? LinkedPin = null)
{
    public static SourceNameInfo None { get; } = new(NameOrigin.Zoom, null, "", false, false);
}

/// <summary>The operator-facing words for where a name comes from and for linking a Mukana PIN. Pure, so the exact text is testable.</summary>
public static class SourceNameWords
{
    public const string NotConnected = "Connect Mukana to use registered names.";
    public const string NoMeeting = "Join the Zoom meeting to link panelists.";
    /// <summary>Refusal when a PIN already belongs to a different input.</summary>
    public static string PinLinkedElsewhere(int pin, string otherInputLabel) =>
        $"PIN {pin.ToString(CultureInfo.InvariantCulture)} is linked to {otherInputLabel}. Unlink it there first.";

    public const string SaveFailed = "Could not save the link.";
    public const string MukanaLocation = "Mukana location";
    public const string SourceDefault = "Source default";
    public const string PinHeader = "Mukana PIN";

    /// <summary>Where the shown name comes from; empty when it is the plain Zoom name.</summary>
    public static string Caption(SourceNameInfo info)
    {
        switch (info.Origin)
        {
            case NameOrigin.Typed:
                return info.Match is { } typed && !string.IsNullOrWhiteSpace(typed.Name)
                    ? "Typed in Sources (Mukana: " + typed.Name + ")"
                    : "Typed in Sources";
            case NameOrigin.Mukana when info.Match is { } match:
                return "From Mukana · PIN " + match.Pin.ToString(CultureInfo.InvariantCulture)
                    + (match.How == MukanaNameHow.Linked ? " (linked)" : " (in Zoom name)");
            default:
                return "";
        }
    }

    /// <summary>"Zoom name: {raw}"; empty when there is no raw name.</summary>
    public static string ZoomLine(string raw) => string.IsNullOrWhiteSpace(raw) ? "" : "Zoom name: " + raw.Trim();

    /// <summary>The Zoom line, empty when the raw name already is the shown name.</summary>
    public static string ZoomLine(string raw, string shownName) =>
        string.Equals(raw?.Trim(), shownName?.Trim(), StringComparison.Ordinal) ? "" : ZoomLine(raw ?? "");

    public static string DefaultModeLabel(SourceNameInfo info) =>
        info.Match is { } match && !string.IsNullOrWhiteSpace(match.Location) ? MukanaLocation : SourceDefault;

    /// <summary>Why the PIN field is disabled, or null when linking is possible.</summary>
    public static string? PinRefusal(SourceNameInfo info) =>
        !info.Connected ? NotConnected : !info.HasMeeting ? NoMeeting : null;

    /// <summary>Blank unlinks; otherwise a whole number of 1-9 ASCII digits. Anything else is refused.</summary>
    public static (bool Ok, int? Pin) ParsePin(string text)
    {
        var t = (text ?? "").Trim();
        if (t.Length == 0) return (true, null);
        if (t.Length > 9 || !t.All(char.IsAsciiDigit)) return (false, null);
        return (true, int.Parse(t, CultureInfo.InvariantCulture));
    }
}
