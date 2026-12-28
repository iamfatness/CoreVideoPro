using System.Buffers.Binary;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1670: a clip's video track as its MP4 / MOV sample description states it: the codec (the sample entry's four-character code),
/// its coded size and depth, the codec configuration that decides whether the GPU decode path (#1590) can play it (H.264 profile,
/// HEVC chroma format and bit depth, AV1 and VP9 profile), the duration and the audio track's codec. Header-only and bounded
/// (<see cref="IsoBmffBoxes"/>); no process is started, so it runs on every bin load.
/// </summary>
public sealed record MediaVideoTrackInfo
{
    /// <summary>The video sample entry's four-character code ("apch", "avc1", "hvc1", ...); empty when the file has no video track.</summary>
    public required string SampleEntry { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    /// <summary>The sample description's depth. 32 means the picture carries alpha (QuickTime: ProRes 4444, PNG, Animation).</summary>
    public int Depth { get; init; }
    public int? H264Profile { get; init; }
    public int? HevcProfile { get; init; }
    public int? HevcChromaFormat { get; init; }
    public int? HevcBitDepth { get; init; }
    public int? Av1Profile { get; init; }
    public bool Av1HighBitDepth { get; init; }
    public int? Vp9Profile { get; init; }
    public int? Vp9BitDepth { get; init; }
    public double DurationSeconds { get; init; }
    /// <summary>The first audio track's sample entry ("mp4a", "lpcm", ...); null when the file has no audio track.</summary>
    public string? AudioSampleEntry { get; init; }

    /// <summary>
    /// A clip whose header the probe could not read (WebM, a damaged MP4) that the core reports on the software path: converted
    /// with its first audio track kept if it has one, and without a progress fraction (no known duration).
    /// </summary>
    public static MediaVideoTrackInfo Unread { get; } = new() { SampleEntry = string.Empty, AudioSampleEntry = UnknownAudio };

    /// <summary>The <see cref="AudioSampleEntry"/> of <see cref="Unread"/>: the file may or may not have an audio track.</summary>
    public const string UnknownAudio = "?";

    public bool IsVideo => SampleEntry.Length > 0;
    public bool HasAlpha => Depth == 32;
    public bool HasAudio => AudioSampleEntry is not null;

    public bool IsProRes => SampleEntry is "apco" or "apcs" or "apcn" or "apch" or "ap4h" or "ap4x";

    /// <summary>The picture's bit depth as far as the header says (ProRes is 10-bit or more; unknown is 8).</summary>
    public int BitDepth => SampleEntry switch
    {
        _ when IsProRes => 10,
        "hvc1" or "hev1" or "dvh1" or "dvhe" => HevcBitDepth ?? 8,
        "av01" => Av1HighBitDepth ? 10 : 8,
        "vp09" => Vp9BitDepth ?? 8,
        "avc1" or "avc3" => H264Profile is 110 or 122 or 244 ? 10 : 8,
        _ => 8,
    };

    /// <summary>The codec's name for the clip row and the import choice.</summary>
    public string CodecLabel => SampleEntry switch
    {
        "apco" => "ProRes 422 Proxy",
        "apcs" => "ProRes 422 LT",
        "apcn" => "ProRes 422",
        "apch" => "ProRes 422 HQ",
        "ap4h" => "ProRes 4444",
        "ap4x" => "ProRes 4444 XQ",
        "avc1" or "avc3" => "H.264",
        "hvc1" or "hev1" or "dvh1" or "dvhe" => "HEVC",
        "av01" => "AV1",
        "vp09" => "VP9",
        "mp4v" => "MPEG-4",
        "jpeg" or "mjpa" or "mjpb" => "Motion JPEG",
        "AVdn" => "DNxHD",
        "AVdh" => "DNxHR",
        "png " => "PNG",
        "rle " => "Animation",
        "" => string.Empty,
        _ => SampleEntry.Trim().ToUpperInvariant(),
    };
}

public static class MediaVideoCodecProbe
{
    /// <summary>The file's tracks, or null when it is not an MP4 / MOV the probe can read.</summary>
    public static MediaVideoTrackInfo? Probe(string path)
    {
        try
        {
            using var stream = File.OpenRead(path);
            return Probe(stream);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException)
        {
            return null;
        }
    }

    public static MediaVideoTrackInfo? Probe(Stream stream) =>
        IsoBmffBoxes.TryReadMoov(stream) is { } moov ? FromMoov(moov) : null;

    /// <summary>From an already-read <c>moov</c> body. A readable file with no video track gives an empty <see cref="MediaVideoTrackInfo.SampleEntry"/>.</summary>
    public static MediaVideoTrackInfo FromMoov(ReadOnlySpan<byte> moov)
    {
        var duration = 0.0;
        MediaVideoTrackInfo? video = null;
        string? audio = null;
        foreach (var (type, body) in IsoBmffBoxes.Children(moov))
        {
            if (type == "mvhd")
            {
                duration = MvhdDuration(body);
            }
            else if (type == "trak" && Track(body) is { } track)
            {
                if (track.Handler == "vide" && video is null && track.Entry is { } entry) video = Visual(entry.Type, entry.Body);
                else if (track.Handler == "soun" && audio is null && track.Entry is { } sound) audio = sound.Type;
            }
        }
        return (video ?? new MediaVideoTrackInfo { SampleEntry = string.Empty }) with
        {
            DurationSeconds = duration,
            AudioSampleEntry = audio,
        };
    }

    private static double MvhdDuration(ReadOnlySpan<byte> body)
    {
        if (body.Length < 20) return 0;
        if (body[0] == 1)
        {
            if (body.Length < 32) return 0;
            var timescale = BinaryPrimitives.ReadUInt32BigEndian(body.Slice(20));
            var duration = BinaryPrimitives.ReadUInt64BigEndian(body.Slice(24));
            return timescale == 0 ? 0 : duration / (double)timescale;
        }
        var scale = BinaryPrimitives.ReadUInt32BigEndian(body.Slice(12));
        var length = BinaryPrimitives.ReadUInt32BigEndian(body.Slice(16));
        return scale == 0 ? 0 : length / (double)scale;
    }

    private static (string Handler, (string Type, byte[] Body)? Entry)? Track(ReadOnlySpan<byte> trak)
    {
        if (IsoBmffBoxes.Child(trak, "mdia") is not { } mdia) return null;
        if (IsoBmffBoxes.Child(mdia, "hdlr") is not { Length: >= 12 } hdlr) return null;
        var handler = System.Text.Encoding.ASCII.GetString(hdlr, 8, 4);
        var stsd = IsoBmffBoxes.Child(mdia, "minf") is { } minf && IsoBmffBoxes.Child(minf, "stbl") is { } stbl
            ? IsoBmffBoxes.Child(stbl, "stsd")
            : null;
        if (stsd is not { Length: > 8 }) return (handler, null);
        var entries = IsoBmffBoxes.Children(stsd.AsSpan(8));  // version/flags and entry_count first
        return entries.Count == 0 ? (handler, null) : (handler, entries[0]);
    }

    // VisualSampleEntry (ISO 14496-12) / QuickTime video sample description: 8 bytes of reserved + data reference index, then
    // width at 24, height at 26, depth at 74, and the codec configuration boxes from 78.
    private static MediaVideoTrackInfo Visual(string type, byte[] entry)
    {
        var info = new MediaVideoTrackInfo { SampleEntry = type };
        if (entry.Length < 78) return info;
        info = info with
        {
            Width = BinaryPrimitives.ReadUInt16BigEndian(entry.AsSpan(24)),
            Height = BinaryPrimitives.ReadUInt16BigEndian(entry.AsSpan(26)),
            Depth = BinaryPrimitives.ReadUInt16BigEndian(entry.AsSpan(74)),
        };
        foreach (var (configType, config) in IsoBmffBoxes.Children(entry.AsSpan(78)))
        {
            switch (configType)
            {
                case "avcC" when config.Length >= 2:
                    info = info with { H264Profile = config[1] };
                    break;
                case "hvcC" when config.Length >= 19:
                    info = info with
                    {
                        HevcProfile = config[1] & 0x1F,
                        HevcChromaFormat = config[16] & 0x03,
                        HevcBitDepth = (config[17] & 0x07) + 8,
                    };
                    break;
                case "av1C" when config.Length >= 3:
                    info = info with { Av1Profile = config[1] >> 5, Av1HighBitDepth = (config[2] & 0x40) != 0 };
                    break;
                case "vpcC" when config.Length >= 7:  // a FullBox: version and flags, then profile, level, bit depth
                    info = info with { Vp9Profile = config[4], Vp9BitDepth = config[6] >> 4 };
                    break;
            }
        }
        return info;
    }
}
