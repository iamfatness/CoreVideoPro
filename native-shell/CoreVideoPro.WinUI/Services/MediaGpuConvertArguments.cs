using System.Globalization;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1670: the FFmpeg command that makes a clip's GPU copy.
///
/// <para><b>Target.</b> HEVC in MP4 (<c>hvc1</c> tag, index up front), at the clip's own size and frame rate (no scale, no rate
/// option: FFmpeg keeps both). HEVC Main 10 (P010) from a source deeper than 8 bits (ProRes is 10-bit), so the copy adds no
/// banding; Main (NV12) otherwise. The GPU decode path (#1590) asks Media Foundation's DXVA decoder for exactly NV12 or P010,
/// and HEVC Main / Main 10 decode that way on every GPU it supports (#1590 measured 4K60 HEVC at 5 % CPU). H.264 High 8-bit
/// 4:2:0 only when no HEVC encoder starts: it decodes on DXVA everywhere but has no 10-bit decode, and needs more bits for the
/// same picture. Audio is copied when it is already AAC and made AAC (320 kb/s) otherwise: Media Foundation plays AAC without
/// the #1577 WAV proxy.</para>
///
/// <para><b>Encoders</b> (<see cref="EncoderLadder"/>), hardware first so a conversion during a show takes no CPU from the core:
/// NVENC, AMF, Quick Sync, then Media Foundation's encoder; the same four for H.264. The last, <c>h264_mf</c>, also has
/// Windows' own software encoder behind it, so a machine with no hardware encoder still gets a copy. The pinned runtime is the
/// LGPL FFmpeg build (no libx264 / libx265).</para>
/// </summary>
public static class MediaGpuConvertArguments
{
    public static IReadOnlyList<string> EncoderLadder { get; } =
    [
        "hevc_nvenc", "hevc_amf", "hevc_qsv", "hevc_mf",
        "h264_nvenc", "h264_amf", "h264_qsv", "h264_mf",
    ];

    public static IReadOnlyList<string> Build(string encoder, MediaGpuConversionRequest request, string outputPath)
    {
        var source = request.Source;
        var hevc = encoder.StartsWith("hevc_", StringComparison.Ordinal);
        var tenBit = hevc && source.BitDepth > 8;
        var arguments = new List<string>
        {
            "-nostdin", "-hide_banner", "-loglevel", "error", "-y",
            "-i", request.SourcePath,
            "-map", "0:v:0",
        };
        if (source.AudioSampleEntry == MediaVideoTrackInfo.UnknownAudio)
        {
            arguments.AddRange(["-map", "0:a:0?", "-c:a", "aac", "-b:a", "320k"]);  // the first audio track if there is one
        }
        else if (source.HasAudio)
        {
            var copyAudio = string.Equals(source.AudioSampleEntry, "mp4a", StringComparison.Ordinal);
            arguments.AddRange(["-map", "0:a:0", "-c:a", copyAudio ? "copy" : "aac"]);
            if (!copyAudio) arguments.AddRange(["-b:a", "320k"]);
        }
        else
        {
            arguments.Add("-an");
        }
        arguments.AddRange(["-c:v", encoder]);
        arguments.AddRange(QualityOptions(encoder, source));
        // NVENC, AMF and Quick Sync name their profiles; Media Foundation takes its profile from the pixel format.
        if (!encoder.EndsWith("_mf", StringComparison.Ordinal))
        {
            arguments.AddRange(["-profile:v", hevc ? tenBit ? "main10" : "main" : "high"]);
        }
        arguments.AddRange(["-pix_fmt", tenBit ? "p010le" : "nv12"]);
        if (hevc) arguments.AddRange(["-tag:v", "hvc1"]);
        arguments.AddRange(["-movflags", "+faststart", "-progress", "pipe:1", "-nostats", "-f", "mp4", outputPath]);
        return arguments;
    }

    /// <summary>The fraction of the clip encoded so far from one <c>-progress</c> line, or null for any other line.</summary>
    public static double? ProgressOf(string line, double durationSeconds)
    {
        const string key = "out_time_us=";
        if (durationSeconds <= 0 || !line.StartsWith(key, StringComparison.Ordinal)) return null;
        if (!long.TryParse(line.AsSpan(key.Length), NumberStyles.Integer, CultureInfo.InvariantCulture, out var microseconds)) return null;
        return Math.Clamp(microseconds / 1_000_000.0 / durationSeconds, 0, 1);
    }

    // Visually lossless for a background or a stinger: constant quality where the encoder has it, else a bitrate by picture area
    // (40 Mb/s HEVC, 60 Mb/s H.264 at 3840x2160; never below 8 Mb/s).
    private static IEnumerable<string> QualityOptions(string encoder, MediaVideoTrackInfo source)
    {
        var hevc = encoder.StartsWith("hevc_", StringComparison.Ordinal);
        switch (encoder[(encoder.IndexOf('_') + 1)..])
        {
            case "nvenc":
                return ["-preset", "p5", "-tune", "hq", "-rc", "vbr", "-cq", "19", "-b:v", "0"];
            case "amf":
                return ["-quality", "quality", "-rc", "cqp", "-qp_i", "18", "-qp_p", "20"];
            case "qsv":
                return ["-preset", "slow", "-global_quality", "20"];
            default:
                var pixels = Math.Max(1L, (long)source.Width * source.Height);
                var perUhd = hevc ? 40_000_000L : 60_000_000L;
                var bitrate = Math.Max(8_000_000L, pixels * perUhd / (3840L * 2160L));
                var options = new List<string> { "-b:v", bitrate.ToString(CultureInfo.InvariantCulture) };
                if (hevc) options.AddRange(["-hw_encoding", "1"]);  // Media Foundation's HEVC encoder is hardware only
                return options;
        }
    }
}
