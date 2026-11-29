using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Probe-only stand-in for the core's row thumbnails (graphics operate P2 Task 10). The probe host has no media core, so this
/// answers <c>graphics.template.thumbnail</c> the way the core does (accept with a content-hash key, or refuse) and publishes a
/// FIXTURE picture for each accepted key. The rest is the real path: <see cref="GraphicsRowThumbnails"/> asks, decodes and announces,
/// and the compiled rail or Manage row shows what it announced. Every picture drawn here is a synthetic lower-third mock-up, never
/// something the renderer produced.</summary>
internal sealed class GraphicsThumbnailProbeFixture
{
    private readonly object _gate = new();
    private readonly Dictionary<string, string> _keys = new(StringComparer.Ordinal);       // subject -> accepted key
    private readonly List<string> _requests = [];                                         // subject of every request, in order
    private readonly Dictionary<string, (long Revision, byte[] Png)> _pictures = new(StringComparer.Ordinal);   // key -> fixture picture
    private NativeGraphicsState _state = new();
    private long _revision;

    /// <summary>A request whose fields mention this text is refused with a budget reason (the core's honest "no picture").</summary>
    public string RefuseWhenFieldsContain { get; init; } = "Over budget";

    public GraphicsRowThumbnails Thumbnails { get; }

    public GraphicsThumbnailProbeFixture(StudioViewModel studio)
    {
        Thumbnails = new GraphicsRowThumbnails(studio.GraphicsLibrary, InvokeAsync, () => { lock (_gate) return _state; }, (_, _) => Task.CompletedTask, fetch: FetchAsync);
        studio.UseGraphicsThumbnailsForProbe(Thumbnails);
    }

    public IReadOnlyList<string> Requests { get { lock (_gate) return [.. _requests]; } }
    public int RequestsFor(string rowId) { lock (_gate) return _requests.Count(r => r == GraphicsRowThumbnails.SubjectFor(rowId)); }

    /// <summary>The state the core would carry now: <paramref name="state"/> plus a ready entry (metadata only, as the core publishes it since
    /// Task 12) for every accepted key; the fixture picture itself is served by the fetch.</summary>
    public NativeGraphicsState Publish(NativeGraphicsState state)
    {
        lock (_gate)
        {
            foreach (var (subject, key) in _keys)
                if (!_pictures.ContainsKey(key)) _pictures[key] = (_pictures.Count + 1, Picture(subject));
            _state = state with { ThumbnailsRevision = ++_revision, Thumbnails = [.. _keys.Select(pair => new NativeGraphicsInstanceThumbnail {
                SubjectId = pair.Key, Key = pair.Value, State = "ready", Width = 160, Height = 90, PngBytes = _pictures[pair.Value].Png.Length, Revision = _pictures[pair.Value].Revision })] };
            return _state;
        }
    }

    /// <summary>The state with no thumbnails yet (the core is still rendering).</summary>
    public NativeGraphicsState Pending(NativeGraphicsState state) { lock (_gate) return _state = state with { Thumbnails = [], ThumbnailsRevision = ++_revision }; }

    private Task<NativeGraphicsThumbnailFetchResult> FetchAsync(IReadOnlyList<string> keys, CancellationToken cancellation)
    {
        lock (_gate)
        {
            var found = keys.Where(_pictures.ContainsKey).ToArray();
            return Task.FromResult(new NativeGraphicsThumbnailFetchResult { Accepted = true, Missing = keys.Except(found).ToArray(),
                Thumbnails = found.Select(k => new NativeGraphicsThumbnailPixels { Key = k, Revision = _pictures[k].Revision, Width = 160, Height = 90,
                    Backend = "probe-fixture", PngBase64 = Convert.ToBase64String(_pictures[k].Png) }).ToArray() });
        }
    }

    private Task<NativeGraphicsOperationResult> InvokeAsync(string action, string request, CancellationToken cancellation)
    {
        var body = JsonDocument.Parse(request).RootElement;
        if (body.TryGetProperty("retainSubjects", out var retain))
        {
            // The prune-only form (final review I1): the fixture's core drops every subject the shell no longer shows.
            var keep = retain.EnumerateArray().Select(e => e.GetString()!).ToHashSet(StringComparer.Ordinal);
            lock (_gate) foreach (var stale in _keys.Keys.Where(k => !keep.Contains(k)).ToArray()) _keys.Remove(stale);
            return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, Reason = GraphicsRowThumbnails.RetainedReason });
        }
        var subject = body.GetProperty("subjectId").GetString()!;
        lock (_gate) _requests.Add(subject);
        if (action != GraphicsRowThumbnails.Action) return Task.FromResult(new NativeGraphicsOperationResult { Reason = "unsupported-graphics-action" });
        var fields = body.TryGetProperty("fields", out var f) ? f.GetRawText() : "";
        if (RefuseWhenFieldsContain.Length > 0 && fields.Contains(RefuseWhenFieldsContain, StringComparison.Ordinal))
            return Task.FromResult(new NativeGraphicsOperationResult { Reason = "thumbnail-budget-refused" });
        var content = string.Join('|', new[] { "templateId", "templateVersion", "fields", "style", "palette", "image" }.Select(k => body.TryGetProperty(k, out var v) ? v.GetRawText() : ""));
        var key = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(content))).ToLowerInvariant();
        lock (_gate) _keys[subject] = key;
        return Task.FromResult(new NativeGraphicsOperationResult { Accepted = true, Reason = "thumbnail-queued", ThumbnailKey = key });
    }

    /// <summary>A 160x90 mock-up: a dark frame, a coloured plate and two text bars. The colour depends on the subject so rows differ.</summary>
    internal static byte[] Picture(string subject)
    {
        const int w = 160, h = 90;
        var hue = (uint)(SHA256.HashData(Encoding.UTF8.GetBytes(subject))[0]);
        byte[] accent = [(byte)(60 + hue % 160), (byte)(90 + hue * 7 % 140), (byte)(120 + hue * 13 % 120)];
        var raw = new byte[(w * 3 + 1) * h];
        for (var y = 0; y < h; y++)
        {
            var row = y * (w * 3 + 1); raw[row] = 0;
            for (var x = 0; x < w; x++)
            {
                byte r = (byte)(18 + y / 5), g = (byte)(22 + y / 5), b = (byte)(34 + y / 4);
                if (y >= 52 && y < 80 && x >= 10 && x < 140) { r = accent[0]; g = accent[1]; b = accent[2]; }
                if (y >= 58 && y < 66 && x >= 18 && x < 100) { r = g = b = 245; }
                if (y >= 69 && y < 74 && x >= 18 && x < 70) { r = g = b = 205; }
                var o = row + 1 + x * 3; raw[o] = r; raw[o + 1] = g; raw[o + 2] = b;
            }
        }
        using var deflated = new MemoryStream();
        using (var z = new ZLibStream(deflated, CompressionLevel.Optimal, true)) z.Write(raw);
        using var png = new MemoryStream();
        png.Write([137, 80, 78, 71, 13, 10, 26, 10]);
        var ihdr = new byte[13];
        System.Buffers.Binary.BinaryPrimitives.WriteUInt32BigEndian(ihdr.AsSpan(0, 4), w); System.Buffers.Binary.BinaryPrimitives.WriteUInt32BigEndian(ihdr.AsSpan(4, 4), h);
        ihdr[8] = 8; ihdr[9] = 2;
        Chunk(png, "IHDR", ihdr); Chunk(png, "IDAT", deflated.ToArray()); Chunk(png, "IEND", []);
        return png.ToArray();
    }

    private static void Chunk(Stream stream, string type, byte[] data)
    {
        Span<byte> length = stackalloc byte[4]; System.Buffers.Binary.BinaryPrimitives.WriteUInt32BigEndian(length, (uint)data.Length); stream.Write(length);
        var typed = Encoding.ASCII.GetBytes(type); stream.Write(typed); stream.Write(data);
        var crc = 0xFFFFFFFFu;
        foreach (var b in typed.Concat(data)) { crc ^= b; for (var k = 0; k < 8; k++) crc = (crc & 1) != 0 ? 0xEDB88320u ^ (crc >> 1) : crc >> 1; }
        System.Buffers.Binary.BinaryPrimitives.WriteUInt32BigEndian(length, ~crc); stream.Write(length);
    }
}
