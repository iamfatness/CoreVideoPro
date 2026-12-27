using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using System.Buffers.Binary;
using System.Text;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// #1670: which clips the GPU decode path (#1590) can play, read from the file's own sample description, and which the import
/// asks to convert. Fixtures are synthetic MP4/MOV headers (<see cref="Mp4Fixture"/>); the real-FFmpeg proof of the conversion
/// is <c>MediaGpuConversionRealFfmpegTests</c>.
/// </summary>
public sealed class MediaGpuDecodeTests
{
    [Fact]
    public void ProResIsClassifiedAsNeedingConversion()
    {
        var info = Probe(Mp4Fixture.Video("apch", 3840, 2160, depth: 24, durationSeconds: 30));

        Assert.NotNull(info);
        Assert.Equal("apch", info!.SampleEntry);
        Assert.Equal("ProRes 422 HQ", info.CodecLabel);
        Assert.Equal(3840, info.Width);
        Assert.Equal(2160, info.Height);
        Assert.Equal(10, info.BitDepth);
        Assert.Equal(30, info.DurationSeconds, precision: 3);
        Assert.Equal(MediaGpuDecodeClass.NeedsConversion, MediaGpuDecodePolicy.Classify(info));
    }

    [Theory]
    [InlineData("apco")]
    [InlineData("apcs")]
    [InlineData("apcn")]
    [InlineData("ap4h")]
    [InlineData("AVdn")]
    [InlineData("mp4v")]
    [InlineData("jpeg")]
    public void CodecsWithoutAGpuDecodePathNeedConversion(string sampleEntry)
    {
        var info = Probe(Mp4Fixture.Video(sampleEntry, 1920, 1080, depth: 24));

        Assert.Equal(MediaGpuDecodeClass.NeedsConversion, MediaGpuDecodePolicy.Classify(info));
    }

    // Nothing the GPU path decodes carries alpha (it decodes NV12/P010 and makes the picture opaque), so a clip with alpha
    // keeps it on the software path, which does keep alpha (FFmpeg BGRA). It is never offered a conversion that would lose it.
    [Fact]
    public void AClipWithAlphaStaysOnTheSoftwarePathAndIsNeverOfferedConversion()
    {
        var info = Probe(Mp4Fixture.Video("ap4h", 1920, 1080, depth: 32));

        Assert.Equal("ProRes 4444", info!.CodecLabel);
        Assert.True(info.HasAlpha);
        Assert.Equal(MediaGpuDecodeClass.SoftwareAlpha, MediaGpuDecodePolicy.Classify(info));
    }

    [Theory]
    [InlineData(66)]   // Baseline
    [InlineData(77)]   // Main
    [InlineData(100)]  // High (8-bit 4:2:0)
    public void EightBitFourTwoZeroH264IsGpuDecodable(int profile)
    {
        var info = Probe(Mp4Fixture.Video("avc1", 1920, 1080, codecConfig: Mp4Fixture.AvcC(profile)));

        Assert.Equal(profile, info!.H264Profile);
        Assert.Equal(MediaGpuDecodeClass.GpuDecodable, MediaGpuDecodePolicy.Classify(info));
    }

    [Theory]
    [InlineData(110)]  // High 10: DXVA has no 10-bit H.264
    [InlineData(122)]  // High 4:2:2
    [InlineData(244)]  // High 4:4:4
    public void H264ProfilesTheGpuCannotDecodeNeedConversion(int profile)
    {
        var info = Probe(Mp4Fixture.Video("avc1", 1920, 1080, codecConfig: Mp4Fixture.AvcC(profile)));

        Assert.Equal(MediaGpuDecodeClass.NeedsConversion, MediaGpuDecodePolicy.Classify(info));
    }

    [Theory]
    [InlineData("hvc1", 1, 1, 8)]   // Main
    [InlineData("hev1", 2, 1, 10)]  // Main 10
    public void FourTwoZeroHevcUpToTenBitIsGpuDecodable(string sampleEntry, int profile, int chroma, int bitDepth)
    {
        var info = Probe(Mp4Fixture.Video(sampleEntry, 3840, 2160, codecConfig: Mp4Fixture.HvcC(profile, chroma, bitDepth)));

        Assert.Equal("HEVC", info!.CodecLabel);
        Assert.Equal(bitDepth, info.BitDepth);
        Assert.Equal(MediaGpuDecodeClass.GpuDecodable, MediaGpuDecodePolicy.Classify(info));
    }

    [Theory]
    [InlineData(4, 2, 10)]  // Range extensions 4:2:2
    [InlineData(4, 3, 10)]  // 4:4:4
    [InlineData(4, 1, 12)]  // 12-bit
    public void HevcTheGpuPathCannotDecodeNeedsConversion(int profile, int chroma, int bitDepth)
    {
        var info = Probe(Mp4Fixture.Video("hvc1", 1920, 1080, codecConfig: Mp4Fixture.HvcC(profile, chroma, bitDepth)));

        Assert.Equal(MediaGpuDecodeClass.NeedsConversion, MediaGpuDecodePolicy.Classify(info));
    }

    [Fact]
    public void Av1MainAndVp9ProfileZeroAreGpuDecodable()
    {
        Assert.Equal(MediaGpuDecodeClass.GpuDecodable,
            MediaGpuDecodePolicy.Classify(Probe(Mp4Fixture.Video("av01", 1920, 1080, codecConfig: Mp4Fixture.Av1C(0)))));
        Assert.Equal(MediaGpuDecodeClass.NeedsConversion,
            MediaGpuDecodePolicy.Classify(Probe(Mp4Fixture.Video("av01", 1920, 1080, codecConfig: Mp4Fixture.Av1C(1)))));
        Assert.Equal(MediaGpuDecodeClass.GpuDecodable,
            MediaGpuDecodePolicy.Classify(Probe(Mp4Fixture.Video("vp09", 1920, 1080, codecConfig: Mp4Fixture.VpcC(0)))));
        Assert.Equal(MediaGpuDecodeClass.NeedsConversion,
            MediaGpuDecodePolicy.Classify(Probe(Mp4Fixture.Video("vp09", 1920, 1080, codecConfig: Mp4Fixture.VpcC(1)))));
    }

    [Fact]
    public void AFileTheProbeCannotReadIsUnknownAndAudioOnlyIsNotVideo()
    {
        Assert.Null(Probe(Encoding.ASCII.GetBytes("\u001aE\u00df\u00a3 not an ISO-BMFF file")));
        Assert.Equal(MediaGpuDecodeClass.Unknown, MediaGpuDecodePolicy.Classify(null));

        var audioOnly = Probe(Mp4Fixture.AudioOnly("mp4a"));
        Assert.NotNull(audioOnly);
        Assert.False(audioOnly!.IsVideo);
        Assert.Equal(MediaGpuDecodeClass.NotVideo, MediaGpuDecodePolicy.Classify(audioOnly));
    }

    [Fact]
    public void TheAudioTrackSampleEntryIsReadForTheConversion()
    {
        Assert.Equal("mp4a", Probe(Mp4Fixture.Video("apch", 1920, 1080, audioSampleEntry: "mp4a"))!.AudioSampleEntry);
        Assert.Equal("lpcm", Probe(Mp4Fixture.Video("apch", 1920, 1080, audioSampleEntry: "lpcm"))!.AudioSampleEntry);
        Assert.Null(Probe(Mp4Fixture.Video("apch", 1920, 1080))!.AudioSampleEntry);
    }

    // The core's runtime answer: a clip the header probe called GPU-decodable can still decode in software. Only a reason that
    // a converted copy fixes (no decoder for the codec here) makes it a conversion candidate; a full GPU frame budget or no
    // compositor yet does not.
    [Theory]
    [InlineData("FFmpeg fallback at 3840x2160; no NV12/P010 decoder output for this codec (hr=0xc00d5212)", true)]
    [InlineData("no NV12/P010 decoder output for this codec (hr=0xc00d36b4)", true)]
    [InlineData("the decoder returned system-memory frames", true)]
    [InlineData("residency-budget: 3840x2160 needs 158 MB, 400 MB of 512 MB GPU frame budget in use", false)]
    [InlineData("no GPU compositor", false)]
    [InlineData(null, false)]
    public void OnlyACodecRefusalFromTheCoreMakesAClipAConversionCandidate(string? reason, bool expected)
    {
        Assert.Equal(expected, MediaGpuDecodePolicy.CoreReasonNeedsConversion(reason));
    }

    // "Existing GPU-decodable clips never prompt": the import asks only about clips that need a copy and have none.
    [Fact]
    public void TheImportPromptListsOnlyClipsThatNeedConversion()
    {
        var prores = Asset("prores", MediaGpuDecodeClass.NeedsConversion);
        var h264 = Asset("h264", MediaGpuDecodeClass.GpuDecodable);
        var alpha = Asset("alpha", MediaGpuDecodeClass.SoftwareAlpha);
        var webm = Asset("webm", MediaGpuDecodeClass.Unknown);
        var still = Asset("still", MediaGpuDecodeClass.NotVideo);

        var candidates = MediaGpuDecodePolicy.ImportConversionCandidates([prores, h264, alpha, webm, still]);

        Assert.Equal(new[] { "prores" }, candidates.Select(asset => asset.Id));
        Assert.Empty(MediaGpuDecodePolicy.ImportConversionCandidates([h264, alpha, webm, still]));
    }

    [Fact]
    public void TheClipRowShowsTheSoftwarePathUntilACopyIsInUse()
    {
        var prores = Asset("prores", MediaGpuDecodeClass.NeedsConversion);
        Assert.Equal("Software", prores.DecodeLabel);
        Assert.True(prores.CanConvertForGpu);

        prores.GpuCopyPhase = MediaGpuCopyPhase.Converting;
        prores.GpuCopyProgress = 0.42;
        Assert.Equal("Converting 42%", prores.DecodeLabel);
        Assert.False(prores.CanConvertForGpu);

        prores.GpuCopyPhase = MediaGpuCopyPhase.Failed;
        prores.GpuCopyError = "hevc_nvenc: No NVENC capable devices found";
        Assert.Equal("Convert failed", prores.DecodeLabel);
        Assert.True(prores.CanConvertForGpu);

        var held = Asset("held", MediaGpuDecodeClass.NeedsConversion, gpuCopyHeld: true);
        Assert.Equal("Copy ready", held.DecodeLabel);
        Assert.False(held.CanConvertForGpu);

        var converted = Asset("converted", MediaGpuDecodeClass.NeedsConversion, playbackPath: @"C:\media\.gpu\clip.gpu.mp4");
        Assert.True(converted.UsesGpuCopy);
        Assert.Equal(string.Empty, converted.DecodeLabel);
        Assert.False(converted.CanConvertForGpu);

        var h264 = Asset("h264", MediaGpuDecodeClass.GpuDecodable);
        Assert.Equal(string.Empty, h264.DecodeLabel);
        Assert.False(h264.CanConvertForGpu);
        // The core says software for a codec reason: the row says so and the menu offers the conversion.
        h264.CoreVideoDecodeReason = "no NV12/P010 decoder output for this codec (hr=0xc00d36b4)";
        h264.CoreSoftwareDecode = true;
        Assert.Equal("Software", h264.DecodeLabel);
        Assert.True(h264.CanConvertForGpu);

        var alpha = Asset("alpha", MediaGpuDecodeClass.SoftwareAlpha);
        Assert.Equal("Software", alpha.DecodeLabel);
        Assert.False(alpha.CanConvertForGpu);
    }

    internal static MediaAsset Asset(string id, MediaGpuDecodeClass decode, bool gpuCopyHeld = false, string? playbackPath = null) => new()
    {
        Id = id,
        Name = id,
        Kind = "clip",
        FilePath = $@"C:\media\clip\{id}.mov",
        RelativePath = $@"clip\{id}.mov",
        GpuDecode = decode,
        GpuCopyHeld = gpuCopyHeld,
        PlaybackPath = playbackPath,
    };

    private static MediaVideoTrackInfo? Probe(byte[] file) => MediaVideoCodecProbe.Probe(new MemoryStream(file));
}

/// <summary>Synthetic MP4 / MOV headers: <c>ftyp</c>, <c>moov</c> (<c>mvhd</c>, one video and optionally one audio track), <c>mdat</c>.</summary>
internal static class Mp4Fixture
{
    public static byte[] Video(string sampleEntry, int width, int height, int depth = 24, byte[]? codecConfig = null,
        double durationSeconds = 10, string? audioSampleEntry = null)
    {
        var tracks = new List<byte[]> { Trak("vide", VisualEntry(sampleEntry, width, height, depth, codecConfig)) };
        if (audioSampleEntry is not null) tracks.Add(Trak("soun", AudioEntry(audioSampleEntry)));
        return File(durationSeconds, tracks);
    }

    public static byte[] AudioOnly(string sampleEntry) => File(10, [Trak("soun", AudioEntry(sampleEntry))]);

    public static byte[] AvcC(int profile) => Box("avcC", [1, (byte)profile, 0, 40, 0xFF, 0xE0, 0]);

    public static byte[] HvcC(int profile, int chromaFormat, int bitDepth)
    {
        var body = new byte[23];
        body[0] = 1;
        body[1] = (byte)(profile & 0x1F);
        body[16] = (byte)(0xFC | (chromaFormat & 0x03));
        body[17] = (byte)(0xF8 | ((bitDepth - 8) & 0x07));
        body[18] = (byte)(0xF8 | ((bitDepth - 8) & 0x07));
        return Box("hvcC", body);
    }

    public static byte[] Av1C(int profile) => Box("av1C", [0x81, (byte)(profile << 5), 0x0C, 0]);

    public static byte[] VpcC(int profile) => Box("vpcC", [1, 0, 0, 0, (byte)profile, 10, 0x82, 1, 1, 1, 0, 0]);

    public static byte[] Box(string type, params byte[][] parts)
    {
        var length = 8 + parts.Sum(part => part.Length);
        var box = new byte[length];
        BinaryPrimitives.WriteUInt32BigEndian(box, (uint)length);
        Encoding.ASCII.GetBytes(type).CopyTo(box, 4);
        var offset = 8;
        foreach (var part in parts)
        {
            part.CopyTo(box, offset);
            offset += part.Length;
        }
        return box;
    }

    private static byte[] File(double durationSeconds, List<byte[]> tracks)
    {
        var mvhd = new byte[100];
        BinaryPrimitives.WriteUInt32BigEndian(mvhd.AsSpan(12), 1000);
        BinaryPrimitives.WriteUInt32BigEndian(mvhd.AsSpan(16), (uint)Math.Round(durationSeconds * 1000));
        var moovParts = new List<byte[]> { Box("mvhd", mvhd) };
        moovParts.AddRange(tracks);
        return [.. Box("ftyp", Encoding.ASCII.GetBytes("qt  "), new byte[4]), .. Box("moov", [.. moovParts]), .. Box("mdat", new byte[16])];
    }

    private static byte[] Trak(string handler, byte[] sampleEntry)
    {
        var hdlr = new byte[24];
        Encoding.ASCII.GetBytes(handler).CopyTo(hdlr, 8);
        var stsdHeader = new byte[8];
        BinaryPrimitives.WriteUInt32BigEndian(stsdHeader.AsSpan(4), 1);
        var stbl = Box("stbl", Box("stsd", stsdHeader, sampleEntry));
        return Box("trak", Box("mdia", Box("hdlr", hdlr), Box("minf", stbl)));
    }

    private static byte[] VisualEntry(string type, int width, int height, int depth, byte[]? codecConfig)
    {
        var fields = new byte[78];
        BinaryPrimitives.WriteUInt16BigEndian(fields.AsSpan(6), 1);  // data_reference_index
        BinaryPrimitives.WriteUInt16BigEndian(fields.AsSpan(24), (ushort)width);
        BinaryPrimitives.WriteUInt16BigEndian(fields.AsSpan(26), (ushort)height);
        BinaryPrimitives.WriteUInt16BigEndian(fields.AsSpan(74), (ushort)depth);
        BinaryPrimitives.WriteInt16BigEndian(fields.AsSpan(76), -1);
        return codecConfig is null ? Box(type, fields) : Box(type, fields, codecConfig);
    }

    private static byte[] AudioEntry(string type) => Box(type, new byte[28]);
}
