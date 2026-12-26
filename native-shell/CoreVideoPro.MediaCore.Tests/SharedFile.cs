namespace CoreVideoPro.MediaCore.Tests;

/// <summary>
/// Reads a file a fake core (node) may be appending to right now (#1618, #1619). <c>File.ReadAllText</c> and
/// <c>File.ReadAllLines</c> open with <c>FileShare.Read</c>, which denies writers: while such a read is open the fake's
/// <c>fs.appendFileSync</c> fails with EBUSY, the uncaught error kills node, and the test sees "Media core exited" (or a
/// rejoin that failed) instead of what it is testing. Node opens its files sharing read, write and delete; this reader
/// does the same, so neither side can refuse the other. A missing file reads as empty (the fake has not created it yet).
/// </summary>
internal static class SharedFile
{
    public static string ReadAllText(string path)
    {
        try
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            using var reader = new StreamReader(stream);
            return reader.ReadToEnd();
        }
        catch (FileNotFoundException) { return ""; }
        catch (DirectoryNotFoundException) { return ""; }
    }

    /// <summary>The lines of one shared read, like <c>File.ReadAllLines</c> (a final line break adds no empty line).</summary>
    public static string[] ReadAllLines(string path)
    {
        var lines = new List<string>();
        using var reader = new StringReader(ReadAllText(path));
        while (reader.ReadLine() is { } line) lines.Add(line);
        return [.. lines];
    }
}
