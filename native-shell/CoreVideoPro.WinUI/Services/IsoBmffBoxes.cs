using System.Buffers.Binary;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// The MP4 / MOV box reader the header probes share (#1383 display size, #1670 video codec): finds the <c>moov</c> box by walking
/// top-level boxes by their sizes (seeking past <c>mdat</c>, so a camera file with the <c>moov</c> at the end costs a few reads),
/// reads at most <see cref="MaxMoovBytes"/> of it, and lists a box's children. Header-only and bounded; null or empty for anything
/// it cannot read.
/// </summary>
internal static class IsoBmffBoxes
{
    public const int MaxMoovBytes = 16 * 1024 * 1024;
    private const int MaxTopLevelBoxes = 4096;

    /// <summary>The body of the file's <c>moov</c> box, or null when there is none or it cannot be read.</summary>
    public static byte[]? TryReadMoov(Stream stream)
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
                    return body;
                }
                position += size;
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or NotSupportedException or ArgumentException)
        {
        }
        return null;
    }

    /// <summary>The boxes directly inside <paramref name="parent"/> (type and body), in file order.</summary>
    public static List<(string Type, byte[] Body)> Children(ReadOnlySpan<byte> parent)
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

    /// <summary>The body of the first direct child of type <paramref name="type"/>, or null.</summary>
    public static byte[]? Child(ReadOnlySpan<byte> parent, string type)
    {
        foreach (var (childType, body) in Children(parent))
        {
            if (childType == type) return body;
        }
        return null;
    }
}
