namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>The sections of the settings window, in menu order. One normaliser so the window, the
/// view model's last-used memory and the callers that pass a section name agree.</summary>
internal static class ProductionSettingsSections
{
    internal const string Default = "output";

    internal static IReadOnlyList<string> Keys { get; } =
        new[] { "output", "streaming", "audio", "recording", "multiviewer", "ffmpeg", "tally", "remote", "account", "health" };

    /// <summary>Trims, lower-cases, applies the aliases; an unknown or empty key becomes <see cref="Default"/>.</summary>
    internal static string Normalize(string? key)
    {
        var value = (key ?? string.Empty).Trim().ToLowerInvariant();
        value = value switch
        {
            "stream" => "streaming",
            "record" => "recording",
            "multiview" => "multiviewer",
            "panelist-tally" => "tally",
            "gateway" or "cvp-remote" => "remote",
            "licence" or "license" or "sign-in" => "account",
            _ => value
        };
        return Keys.Contains(value) ? value : Default;
    }
}
