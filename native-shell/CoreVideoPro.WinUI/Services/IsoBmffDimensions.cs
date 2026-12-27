using System.Buffers.Binary;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1383: the display size of an MP4 / MOV clip from its first video track header (<c>moov/trak/tkhd</c>), so the shell knows
/// a clip's aspect when it is added to a scene (the Fit + blur default needs it; the core decodes the real pixels either way).
/// Header-only and bounded (<see cref="IsoBmffBoxes"/>), and answers null for anything it cannot read. A 90 or 270 degree display
/// matrix (a phone clip stored landscape) swaps width and height.
/// </summary>
internal static class IsoBmffDimensions
{
    public const int MaxMoovBytes = IsoBmffBoxes.MaxMoovBytes;

    public static (int Width, int Height)? TryRead(Stream stream) =>
        IsoBmffBoxes.TryReadMoov(stream) is { } moov ? FromMoov(moov) : null;

    /// <summary>The display size from an already-read <c>moov</c> body (<see cref="IsoBmffBoxes.TryReadMoov"/>).</summary>
    public static (int Width, int Height)? FromMoov(ReadOnlySpan<byte> moov)
    {
        foreach (var (type, trak) in IsoBmffBoxes.Children(moov))
        {
            if (type != "trak") continue;
            foreach (var (childType, tkhd) in IsoBmffBoxes.Children(trak))
            {
                if (childType != "tkhd") continue;
                if (FromTkhd(tkhd) is { } size) return size;
            }
        }
        return null;
    }

    private static (int Width, int Height)? FromTkhd(ReadOnlySpan<byte> body)
    {
        if (body.Length < 4) return null;
        var matrixAt = body[0] == 1 ? 52 : 40;
        if (body.Length < matrixAt + 44) return null;
        var width = (int)(BinaryPrimitives.ReadUInt32BigEndian(body.Slice(matrixAt + 36)) >> 16);
        var height = (int)(BinaryPrimitives.ReadUInt32BigEndian(body.Slice(matrixAt + 40)) >> 16);
        if (width <= 0 || height <= 0) return null;  // an audio track: keep looking
        var a = BinaryPrimitives.ReadInt32BigEndian(body.Slice(matrixAt));
        var b = BinaryPrimitives.ReadInt32BigEndian(body.Slice(matrixAt + 4));
        return Math.Abs((long)b) > Math.Abs((long)a) ? (height, width) : (width, height);
    }
}
