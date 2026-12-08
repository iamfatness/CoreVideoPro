using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using Windows.Graphics.Imaging;
using Windows.Storage.Streams;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Final review row 17 (W7): the rail's BRANDING rows (Logo, Live bug, Sponsor) show the picture the real core rendered, not only the
/// kind label the layout fixture shows. Each Branding row must get a thumbnail through the shell's own path (<see cref="GraphicsRowThumbnails"/>:
/// <c>graphics.template.thumbnail</c>, the snapshot's ready entry and revision, then <c>graphics-template-thumbnail-fetch</c>), the core's entry for
/// the row's subject must be <c>ready</c> with a revision above 0 and the same key, and the PNG must decode to a picture that is not blank. The PNGs
/// are saved in the evidence folder as the capture.</summary>
internal sealed partial class GraphicsAcceptanceProbe
{
    private static readonly TimeSpan BrandingThumbnailTimeout = TimeSpan.FromSeconds(30);

    private async Task<string?> BrandingThumbnailsAsync()
    {
        var rows = GraphicsRailSwitchModel.SwitchRows(_studio.GraphicsPlayout.Playlist);
        if (rows.Count == 0) return "the show has no BRANDING rows (Logo, Live bug, Sponsor) to judge";
        var thumbnails = _studio.GraphicsThumbnails;
        var arrived = await Until(() => rows.All(r => thumbnails.Bytes(r.Id) is { Length: > 0 }), BrandingThumbnailTimeout);
        var state = await GraphicsNowAsync();
        var lines = new List<string>(); var failures = new List<string>();
        foreach (var row in rows)
        {
            var bytes = thumbnails.Bytes(row.Id);
            var key = thumbnails.KeyOf(row.Id) ?? "";
            var entry = state?.Thumbnails.FirstOrDefault(t => t.SubjectId == GraphicsRowThumbnails.SubjectFor(row.Id));
            var core = entry is null ? "no core entry" : $"core {entry.State} rev {entry.Revision} {entry.Width}x{entry.Height} key {entry.Key}{(entry.Reason.Length > 0 ? " reason " + entry.Reason : "")}";
            if (bytes is not { Length: > 0 }) { failures.Add($"{row.Id} ({row.Kind}): no picture after {BrandingThumbnailTimeout.TotalSeconds:0} s ({core})"); continue; }
            if (entry is not { State: "ready", Revision: > 0 } || entry.Key != key) { failures.Add($"{row.Id} ({row.Kind}): the picture is not the core's ready entry (shell key {key}; {core})"); continue; }
            var (width, height, painted) = await PaintedPixelsAsync(bytes);
            if (width <= 0 || height <= 0 || painted == 0) { failures.Add($"{row.Id} ({row.Kind}): the PNG is blank or does not decode ({width}x{height}, {painted} painted pixels)"); continue; }
            var file = Path.Combine(_evidence, $"branding-thumbnail-{row.Id}.png");
            await File.WriteAllBytesAsync(file, bytes);
            lines.Add($"{row.Id} ({row.Kind}): {width}x{height} PNG, {painted} painted pixels, {core}, saved {Path.GetFileName(file)}");
        }
        if (!arrived && failures.Count == 0) failures.Add("the thumbnails did not all arrive in time");
        return failures.Count > 0 ? string.Join(" | ", failures) + (lines.Count > 0 ? " (rendered: " + string.Join("; ", lines) + ")" : "")
            : Passed($"{rows.Count} BRANDING rows show the core's rendered thumbnails: " + string.Join("; ", lines));
    }

    /// <summary>Decodes the PNG and counts pixels with any alpha (a rendered graphic over transparency); width, height and that count.</summary>
    private static async Task<(int Width, int Height, int Painted)> PaintedPixelsAsync(byte[] png)
    {
        try
        {
            using var stream = new InMemoryRandomAccessStream();
            using (var writer = new DataWriter(stream.GetOutputStreamAt(0))) { writer.WriteBytes(png); await writer.StoreAsync(); await writer.FlushAsync(); writer.DetachStream(); }
            var decoder = await BitmapDecoder.CreateAsync(stream);
            var pixels = await decoder.GetPixelDataAsync(BitmapPixelFormat.Bgra8, BitmapAlphaMode.Straight, new BitmapTransform(),
                ExifOrientationMode.IgnoreExifOrientation, ColorManagementMode.DoNotColorManage);
            var data = pixels.DetachPixelData();
            var painted = 0;
            for (var i = 3; i < data.Length; i += 4) if (data[i] != 0) painted++;
            return ((int)decoder.PixelWidth, (int)decoder.PixelHeight, painted);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return (0, 0, 0); }
    }
}
