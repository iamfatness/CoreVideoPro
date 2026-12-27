namespace CoreVideoPro.WinUI.Models;

/// <summary>#1670: whether a media file can play on the GPU decode path (#1590), from its own header.</summary>
public enum MediaGpuDecodeClass
{
    /// <summary>The header could not be read (not an MP4 / MOV, such as WebM): no prompt; the core's runtime answer decides the row.</summary>
    Unknown,
    /// <summary>A still, an audio file, or a container with no video track.</summary>
    NotVideo,
    /// <summary>H.264 8-bit 4:2:0, HEVC 4:2:0 up to 10-bit, AV1 Main, VP9 profile 0/2: Media Foundation decodes these on DXVA.</summary>
    GpuDecodable,
    /// <summary>Everything else (ProRes, DNxHD, Motion JPEG, 4:2:2 / 4:4:4 / 10-bit H.264, ...): plays on the software path until converted.</summary>
    NeedsConversion,
    /// <summary>Carries alpha. Nothing the GPU path decodes keeps alpha, so it stays on the software path, which does; never offered a conversion.</summary>
    SoftwareAlpha,
}

/// <summary>#1670: a clip's GPU copy, as its row shows it.</summary>
public enum MediaGpuCopyPhase
{
    None,
    Queued,
    Converting,
    Ready,
    Failed,
}
