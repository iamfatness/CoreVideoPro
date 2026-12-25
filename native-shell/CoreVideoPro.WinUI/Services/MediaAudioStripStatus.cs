using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1577: why the A1 media strip is silent. The core publishes each media source's clip audio in
/// <c>mediaSources[].audioStatus</c>; this picks the one the strip should show. Before it, a clip with no
/// audio track, or with audio Media Foundation refused, sat on a flat meter with nothing on the page.
///
/// The "media" strip governs every routed clip (AudioControlSourcePolicy.h), so it reads the clips on
/// Program, or with none on Program the clips cued in Preview. A per-clip strip (<c>media:&lt;assetId&gt;</c>)
/// reads its own clip. Scene backgrounds never play audio and are ignored. The worst status wins
/// (unavailable, then converting); "none" only when every clip read is silent by nature. Null means
/// nothing to show.
/// </summary>
public static class MediaAudioStripStatus
{
    private const string MediaStripId = "media";
    private const string MediaClipPrefix = "media:";

    public static string Label(string? status) => status switch
    {
        "none" => "No audio",
        "converting" => "Converting audio",
        "unavailable" => "Audio unavailable",
        _ => string.Empty,
    };

    public static string? ForStrip(string stripId, IReadOnlyList<NativeMediaCoreMediaSource> mediaSources)
    {
        if (mediaSources.Count == 0) return null;
        bool Governs(NativeMediaCoreMediaSource row) =>
            row.SourceId.StartsWith(MediaClipPrefix, StringComparison.Ordinal) &&
            (string.Equals(stripId, MediaStripId, StringComparison.Ordinal) ||
             string.Equals(stripId, row.SourceId, StringComparison.Ordinal));
        if (!string.Equals(stripId, MediaStripId, StringComparison.Ordinal) &&
            !stripId.StartsWith(MediaClipPrefix, StringComparison.Ordinal))
        {
            return null;
        }

        var clips = mediaSources.Where(row => Governs(row) && row.OnProgram).ToList();
        if (clips.Count == 0) clips = mediaSources.Where(row => Governs(row) && row.OnPreview).ToList();
        if (clips.Count == 0) return null;
        if (clips.Any(row => row.AudioStatus == "unavailable")) return "unavailable";
        if (clips.Any(row => row.AudioStatus == "converting")) return "converting";
        return clips.All(row => row.AudioStatus == "none") ? "none" : null;
    }

    /// <summary>Writes each strip's label in place (no collection churn). True when any label changed, so the
    /// remote <c>state.audioStrips</c> is pushed again.</summary>
    public static bool Apply(IEnumerable<AudioParticipantRow> rows, IReadOnlyList<NativeMediaCoreMediaSource> mediaSources)
    {
        var changed = false;
        foreach (var row in rows)
        {
            var label = Label(ForStrip(row.Id, mediaSources));
            if (string.Equals(row.AudioStatusLabel, label, StringComparison.Ordinal)) continue;
            row.AudioStatusLabel = label;
            changed = true;
        }

        return changed;
    }
}
