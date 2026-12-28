using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1670 (owner ruling 2026-12-27): which clips the import asks to convert. A clip the GPU decode path (#1590) cannot play
/// decodes in software (FFmpeg for codecs Media Foundation lacks, such as ProRes; about 3 CPU cores for one 4K loop), so the
/// import offers a GPU-decodable copy. The header decides at import; the core's <c>mediaSources[].videoDecode</c> decides for a
/// clip that plays (a codec the header calls decodable can still have no decoder on this machine).
/// </summary>
public static class MediaGpuDecodePolicy
{
    public static MediaGpuDecodeClass Classify(MediaVideoTrackInfo? info)
    {
        if (info is null) return MediaGpuDecodeClass.Unknown;
        if (!info.IsVideo) return MediaGpuDecodeClass.NotVideo;
        var decodable = info.SampleEntry switch
        {
            // 8-bit 4:2:0 only: DXVA has no 10-bit, 4:2:2 or 4:4:4 H.264 (High 10 = 110, High 4:2:2 = 122, High 4:4:4 = 244).
            "avc1" or "avc3" => info.H264Profile is null or 66 or 77 or 88 or 100,
            // 4:2:0 up to 10-bit (Main, Main 10): the NV12 / P010 outputs the GPU reader asks for.
            "hvc1" or "hev1" or "dvh1" or "dvhe" => (info.HevcChromaFormat ?? 1) == 1 && (info.HevcBitDepth ?? 8) <= 10,
            "av01" => (info.Av1Profile ?? 0) == 0,  // Main: 4:2:0 8/10-bit
            "vp09" => info.Vp9Profile is null or 0 or 2,  // 4:2:0 8-bit and 10-bit
            _ => false,
        };
        if (decodable) return MediaGpuDecodeClass.GpuDecodable;
        return info.HasAlpha ? MediaGpuDecodeClass.SoftwareAlpha : MediaGpuDecodeClass.NeedsConversion;
    }

    /// <summary>
    /// True when the core's software-decode reason is one a GPU-decodable copy fixes: no GPU decoder output for the codec here
    /// (an FFmpeg fallback, no NV12/P010 output, system-memory frames). A full GPU frame budget, no compositor yet, or a device
    /// step that failed are not: the core retries those itself.
    /// </summary>
    public static bool CoreReasonNeedsConversion(string? reason) =>
        reason is { Length: > 0 } &&
        (reason.Contains("FFmpeg fallback", StringComparison.Ordinal) ||
         reason.Contains("no NV12/P010 decoder output", StringComparison.Ordinal) ||
         reason.Contains("system-memory frames", StringComparison.Ordinal));

    /// <summary>The imported clips the import asks about: those that need a copy and have none. GPU-decodable clips never prompt.</summary>
    public static IReadOnlyList<MediaAsset> ImportConversionCandidates(IEnumerable<MediaAsset> imported) =>
        imported.Where(asset => asset.GpuDecode == MediaGpuDecodeClass.NeedsConversion && asset.CanConvertForGpu).ToList();
}
