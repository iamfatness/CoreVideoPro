using System.Text;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class BoundedLogFileTests : IDisposable
{
    private readonly string _directory = Path.Combine(
        Path.GetTempPath(),
        "corevideo-bounded-log-tests",
        Guid.NewGuid().ToString("N"));

    [Fact]
    public void RolloverBoundsFileAndRetainsNewestUtf8Entries()
    {
        var path = Path.Combine(_directory, "media-core.log");
        for (var index = 0; index < 80; index++)
        {
            BoundedLogFile.Append(
                path,
                $"[{index:000}] Elena Kovač — newest diagnostics stay readable{Environment.NewLine}",
                maxBytes: 1024);
        }

        var bytes = File.ReadAllBytes(path);
        var text = new UTF8Encoding(false, true).GetString(bytes);
        Assert.True(bytes.Length <= 1024 + 256, $"bounded log grew to {bytes.Length} bytes");
        Assert.Contains("[log-rollover]", text);
        Assert.Contains("[079] Elena Kovač", text);
        Assert.DoesNotContain("[000] Elena Kovač", text);
    }

    [Fact]
    public void RolloverMarkerNamesTheFirstRetainedEntry()
    {
        var path = Path.Combine(_directory, "media-core.log");
        for (var index = 0; index < 80; index++)
        {
            BoundedLogFile.Append(path, $"[2026-10-27T12:{index:00}:00.000-04:00] [monitor-worker] line {index}{Environment.NewLine}", maxBytes: 1024);
        }

        var text = File.ReadAllText(path, new UTF8Encoding(false, true));
        var marker = text.Split('\n')[0];
        Assert.StartsWith("[log-rollover] older entries removed; retained newest ", marker);
        Assert.Contains("starting at: [2026-10-27T12:", marker);
        // The named entry is the first line after the marker.
        var firstRetained = text.Split('\n')[1];
        Assert.Contains(firstRetained.Substring(0, 30), marker);
    }

    [Fact]
    public void ALiveLogReadsSharedWhileAnotherHandleHoldsWriteAccess()
    {
        // #1606: an append in flight holds write access. File.ReadAllText (FileShare.Read) refuses to open then;
        // ReadAllShared shares read, write and delete and always gets the text.
        var path = Path.Combine(_directory, "launch.log");
        BoundedLogFile.Append(path, "first entry" + Environment.NewLine);
        using var writer = new FileStream(path, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite | FileShare.Delete);
        Assert.Throws<IOException>(() => File.ReadAllText(path));
        Assert.Contains("first entry", BoundedLogFile.ReadAllShared(path), StringComparison.Ordinal);
    }

    [Fact]
    public void AppendSucceedsWhileAReaderHoldsTheLogOpenWithDeleteAccess()
    {
        // #1606: the writer shares delete too, so a reader that may delete or rotate the log (DELETE access)
        // never makes an entry vanish silently.
        var path = Path.Combine(_directory, "launch.log");
        BoundedLogFile.Append(path, "before" + Environment.NewLine);
        using var reader = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete,
            4096, FileOptions.DeleteOnClose);
        BoundedLogFile.Append(path, "while-open" + Environment.NewLine);
        using var text = new StreamReader(reader);
        Assert.Contains("while-open", text.ReadToEnd(), StringComparison.Ordinal);
    }

    [Fact]
    public async Task ConcurrentAppendsNeverBlockASharedReader()
    {
        var path = Path.Combine(_directory, "launch.log");
        BoundedLogFile.Append(path, "seed" + Environment.NewLine);
        using var stop = new CancellationTokenSource();
        var writers = Enumerable.Range(0, 4).Select(w => Task.Run(() =>
        {
            for (var i = 0; !stop.IsCancellationRequested; i++)
                BoundedLogFile.Append(path, $"writer {w} entry {i}" + Environment.NewLine, maxBytes: 64 * 1024);
        })).ToArray();
        try
        {
            for (var i = 0; i < 500; i++)
                Assert.False(string.IsNullOrEmpty(BoundedLogFile.ReadAllShared(path)));
        }
        finally
        {
            stop.Cancel();
            await Task.WhenAll(writers);
        }
    }

    public void Dispose()
    {
        if (Directory.Exists(_directory))
        {
            Directory.Delete(_directory, recursive: true);
        }
    }
}
