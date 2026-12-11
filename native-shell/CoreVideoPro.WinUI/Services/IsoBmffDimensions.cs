using System.Buffers.Binary;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1383: the display size of an MP4 / MOV clip from its first video track header (<c>moov/trak/tkhd</c>), so the shell knows
/// a clip's aspect when it is added to a scene (the Fit + blur default needs it; the core decodes the real pixels either way).
/// Header-only and bounded: it walks top-level boxes by their sizes (seeking past <c>mdat</c>, so a camera file with the
/// <c>moov</c> at the end costs a few reads), reads at most <see cref="MaxMoovBytes"/> of <c>moov</c>, and answers null for
/// anything it cannot read. A 90 or 270 degree display matrix (a phone clip stored landscape) swaps width and height.
/// </summary>
internal static class IsoBmffDimensions
{
    public const int MaxMoovBytes = 16 * 1024 * 1024;
    private const int MaxTopLevelBoxes = 4096;

    public static (int Width, int Height)? TryRead(Stream stream)
    {
        try
        {
            if (!stream.CanSeek || !stream.CanRead) return null;
            var length = stream.Length;
            long position = 0;
            Span<byte> header = stackalloc byte[16];
            for (var boxes = 0; boxes < MaxTopLevelBoxes && position + 8 <= length; boxes++)
            {
                stream.Position = position;
                if (stream.ReadAtLeast(header[..8], 8, throwOnEndOfStream: false) < 8) return null;
                long size = BinaryPrimitives.ReadUInt32BigEndian(header);
                var headerSize = 8;
                if (size == 1)
                {
                    if (stream.ReadAtLeast(header.Slice(8, 8), 8, throwOnEndOfStream: false) < 8) return null;
                    size = (long)BinaryPrimitives.ReadUInt64BigEndian(header.Slice(8, 8));
                    headerSize = 16;
                }
                else if (size == 0)
                {
                    size = length - position;
                }
                if (size < headerSize || position + size > length) return null;
                if (header[4] == 'm' && header[5] == 'o' && header[6] == 'o' && header[7] == 'v')
                {
                    var bodyLength = size - headerSize;
                    if (bodyLength > MaxMoovBytes) return null;
                    var body = new byte[bodyLength];
                    stream.Position = position + headerSize;
                    if (stream.ReadAtLeast(body, body.Length, throwOnEndOfStream: false) < body.Length) return null;
                    return FromMoov(body);
                }
                position += size;
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or NotSupportedException or ArgumentException)
        {
        }
        return null;
    }

    private static (int Width, int Height)? FromMoov(ReadOnlySpan<byte> moov)
    {
        foreach (var (type, trak) in Children(moov))
        {
            if (type != "trak") continue;
            foreach (var (childType, tkhd) in Children(trak))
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

    private static List<(string Type, byte[] Body)> Children(ReadOnlySpan<byte> parent)
    {
        var children = new List<(string, byte[])>();
        var offset = 0;
        while (offset + 8 <= parent.Length && children.Count < 1024)
        {
            long size = BinaryPrimitives.ReadUInt32BigEndian(parent.Slice(offset));
            var headerSize = 8;
            if (size == 1)
            {
                if (offset + 16 > parent.Length) break;
                size = (long)BinaryPrimitives.ReadUInt64BigEndian(parent.Slice(offset + 8));
                headerSize = 16;
            }
            else if (size == 0)
            {
                size = parent.Length - offset;
            }
            if (size < headerSize || offset + size > parent.Length) break;
            var type = System.Text.Encoding.ASCII.GetString(parent.Slice(offset + 4, 4));
            children.Add((type, parent.Slice(offset + headerSize, (int)size - headerSize).ToArray()));
            offset += (int)size;
        }
        return children;
    }
}
