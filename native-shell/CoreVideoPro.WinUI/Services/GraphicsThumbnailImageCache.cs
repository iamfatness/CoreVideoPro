using Microsoft.UI.Xaml.Media.Imaging;
using Windows.Storage.Streams;

namespace CoreVideoPro.WinUI.Services;

/// <summary>An LRU of the 32 most recent row-thumbnail bitmaps, keyed by the core's thumbnail key (a content hash, so one key is
/// one picture for ever). UI thread only: a <see cref="BitmapImage"/> is a XAML object, and building or releasing one off the UI
/// thread is the churn the 0xc000027b crash class is made of (docs/reference/winui-crash-class-0xc000027b.md). The bytes come
/// already decoded and validated from <c>GraphicsRowThumbnails</c>; only the bitmap is made here, once per key.</summary>
internal sealed class GraphicsThumbnailImageCache
{
    public const int Capacity = 32;
    /// <summary>The core renders 256x144 thumbnails (W5); decode at exactly that width, never larger.</summary>
    public const int DecodeWidth = 256;
    /// <summary>One cache for the rail and Manage, so a row that shows in both decodes once.</summary>
    public static GraphicsThumbnailImageCache Shared { get; } = new();

    private readonly Dictionary<string, BitmapImage> _images = new(StringComparer.Ordinal);
    private readonly LinkedList<string> _recent = new();   // most recent first
    private readonly Dictionary<string, Task<BitmapImage?>> _building = new(StringComparer.Ordinal);

    public int Count => _images.Count;

    /// <summary>The cached bitmap, made most recent, or null.</summary>
    public BitmapImage? TryGet(string key)
    {
        if (!_images.TryGetValue(key, out var image)) return null;
        _recent.Remove(key); _recent.AddFirst(key);
        return image;
    }

    /// <summary>The bitmap for a key, built from its PNG bytes at most once (concurrent callers share one build). Null when the bytes
    /// do not decode: the row keeps its placeholder, never a half-made image.</summary>
    public Task<BitmapImage?> GetAsync(string key, byte[] png)
    {
        if (TryGet(key) is { } cached) return Task.FromResult<BitmapImage?>(cached);
        if (_building.TryGetValue(key, out var running)) return running;
        var build = BuildAsync(key, png); _building[key] = build;
        return build;
    }

    private async Task<BitmapImage?> BuildAsync(string key, byte[] png)
    {
        try
        {
            using var stream = new InMemoryRandomAccessStream();
            using (var writer = new DataWriter(stream.GetOutputStreamAt(0))) { writer.WriteBytes(png); await writer.StoreAsync(); writer.DetachStream(); }
            stream.Seek(0);
            var bitmap = new BitmapImage { DecodePixelWidth = DecodeWidth, DecodePixelType = DecodePixelType.Logical };
            await bitmap.SetSourceAsync(stream);
            Add(key, bitmap);
            return bitmap;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return null; }
        finally { _building.Remove(key); }
    }

    private void Add(string key, BitmapImage image)
    {
        _images[key] = image; _recent.Remove(key); _recent.AddFirst(key);
        while (_recent.Count > Capacity) { _images.Remove(_recent.Last!.Value); _recent.RemoveLast(); }
    }
}
