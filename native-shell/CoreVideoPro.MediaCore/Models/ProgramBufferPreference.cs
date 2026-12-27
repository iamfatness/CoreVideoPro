namespace CoreVideoPro.MediaCore.Models;

public static class ProgramBufferPreference
{
    public const int DefaultFrames = 3;
    public const string EnvironmentVariable = "COREVIDEO_PROGRAM_BUFFER_FRAMES";

    public static int Normalize(int frames) => frames is 2 or 3 ? frames : DefaultFrames;

    /// <summary>
    /// The depth Program runs at, from the snapshot's <c>programBuffer.effectiveFrames</c> (#1640: at least 3 above
    /// 1080p whatever the setting). Null when the core reports none (not buffered, or an older core).
    /// </summary>
    public static int? RunningFrames(System.Text.Json.JsonElement? programBuffer) =>
        programBuffer is { ValueKind: System.Text.Json.JsonValueKind.Object } buffer &&
        buffer.TryGetProperty("effectiveFrames", out var value) &&
        value.ValueKind == System.Text.Json.JsonValueKind.Number &&
        value.TryGetInt32(out var frames) && frames > 0
            ? frames
            : null;
}
