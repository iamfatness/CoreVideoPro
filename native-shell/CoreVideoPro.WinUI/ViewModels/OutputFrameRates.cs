using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.ViewModels;

// #1310: Program runs on a 60 Hz clock, so a 50 fps output took five of every six
// pictures (uneven motion, not a 50 Hz output). 50 is not offered until a real
// 50 Hz Program clock exists (#1750; the Mac's ruling, 2026-12-03); a saved or
// requested 50 becomes 60, the rate those outputs actually ran at.
internal static class OutputFrameRates
{
    public static IReadOnlyList<RouteSelectOption> Choices { get; } =
    [
        new() { Value = "24", Label = "24 fps" },
        new() { Value = "30", Label = "30 fps" },
        new() { Value = "60", Label = "60 fps" }
    ];

    public static int Normalize(int fps) => fps == 50 ? 60 : fps;

    public static string? Normalize(string? fps) =>
        int.TryParse(fps, out var value) && value == 50 ? "60" : fps;
}
