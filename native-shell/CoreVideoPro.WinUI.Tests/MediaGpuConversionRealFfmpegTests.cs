using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using System.Collections.Concurrent;
using System.Diagnostics;
using Xunit;
using Xunit.Abstractions;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// #1670 with the real ffmpeg.exe: FFmpeg-made ProRes fixtures (never the owner's media) in a temp folder. Proves the probe reads
/// what FFmpeg actually writes (ProRes 422, ProRes 4444 with and without alpha) and that the conversion ladder makes a copy the
/// GPU path decodes, at the clip's own size, on this machine's first working encoder. Prints and passes when FFmpeg is absent
/// (CI machines carry none), like the native media tests.
/// </summary>
public sealed class MediaGpuConversionRealFfmpegTests(ITestOutputHelper output) : IDisposable
{
    private readonly DirectoryInfo _root = Directory.CreateTempSubdirectory("cvp-gpu-copy-real-");

    public void Dispose() => _root.Delete(recursive: true);

    [Fact]
    public async Task AProResClipConvertsToACopyTheGpuPathDecodesAtItsOwnSize()
    {
        if (FindFfmpeg() is not { } ffmpeg)
        {
            output.WriteLine("[gpu-copy] skipped: FFmpeg not found");
            return;
        }
        var source = Path.Combine(_root.FullName, "library", "clip", "prores.mov");
        Directory.CreateDirectory(Path.GetDirectoryName(source)!);
        Assert.True(await RunFfmpegAsync(ffmpeg,
            "-f lavfi -i testsrc2=s=640x360:r=30:d=2 -f lavfi -i sine=f=440:d=2:r=48000 " +
            $"-c:v prores_ks -profile:v 3 -c:a pcm_s16le -shortest \"{source}\""));
        var info = MediaVideoCodecProbe.Probe(source);
        Assert.Equal(MediaGpuDecodeClass.NeedsConversion, MediaGpuDecodePolicy.Classify(info));
        var originalBytes = await File.ReadAllBytesAsync(source);

        var store = new MediaGpuCopyStore(Path.Combine(_root.FullName, "library"));
        var log = new ConcurrentQueue<string>();
        using var service = new MediaGpuConversionService(new FfmpegJobRunner(), () => ffmpeg, log.Enqueue, store);
        var request = new MediaGpuConversionRequest("prores", "prores", source, store.CopyPathFor(Path.Combine("clip", "prores.mov")), info!);
        service.Enqueue(request);
        await service.WhenIdleAsync().WaitAsync(TimeSpan.FromMinutes(2));
        foreach (var line in log) output.WriteLine(line);

        var status = service.StatusOf("prores");
        Assert.True(status.Phase == MediaGpuCopyPhase.Ready, status.Error);
        var copy = MediaVideoCodecProbe.Probe(request.CopyPath);
        Assert.Equal(MediaGpuDecodeClass.GpuDecodable, MediaGpuDecodePolicy.Classify(copy));
        Assert.Equal(640, copy!.Width);
        Assert.Equal(360, copy.Height);
        Assert.Equal(2.0, copy.DurationSeconds, precision: 1);
        Assert.Equal("mp4a", copy.AudioSampleEntry);
        Assert.Equal(originalBytes, await File.ReadAllBytesAsync(source));
        Assert.Equal(request.CopyPath, store.TryResolve(source, Path.Combine("clip", "prores.mov")));
    }

    // The alpha rule rests on the sample description's depth (32 = alpha, QuickTime's convention). This proves FFmpeg writes it
    // that way for ProRes 4444 with alpha, and not for 4444 without.
    [Fact]
    public async Task ProRes4444WithAlphaIsReadAsAlphaAndWithoutIsNot()
    {
        if (FindFfmpeg() is not { } ffmpeg)
        {
            output.WriteLine("[gpu-copy] skipped: FFmpeg not found");
            return;
        }
        var alpha = Path.Combine(_root.FullName, "alpha.mov");
        var opaque = Path.Combine(_root.FullName, "opaque.mov");
        Assert.True(await RunFfmpegAsync(ffmpeg,
            $"-f lavfi -i testsrc2=s=320x240:r=30:d=1 -vf format=yuva444p10le -c:v prores_ks -profile:v 4 \"{alpha}\""));
        Assert.True(await RunFfmpegAsync(ffmpeg,
            $"-f lavfi -i testsrc2=s=320x240:r=30:d=1 -vf format=yuv444p10le -c:v prores_ks -profile:v 4 \"{opaque}\""));

        Assert.Equal(MediaGpuDecodeClass.SoftwareAlpha, MediaGpuDecodePolicy.Classify(MediaVideoCodecProbe.Probe(alpha)));
        Assert.Equal(MediaGpuDecodeClass.NeedsConversion, MediaGpuDecodePolicy.Classify(MediaVideoCodecProbe.Probe(opaque)));
    }

    internal static string? FindFfmpeg()
    {
        foreach (var variable in new[] { "COREVIDEO_FFMPEG_BIN_DIR", "FFMPEG_BIN_DIR" })
        {
            if (Environment.GetEnvironmentVariable(variable) is { Length: > 0 } dir && File.Exists(Path.Combine(dir, "ffmpeg.exe")))
            {
                return Path.Combine(dir, "ffmpeg.exe");
            }
        }
        foreach (var dir in (Environment.GetEnvironmentVariable("PATH") ?? string.Empty).Split(Path.PathSeparator))
        {
            try
            {
                var candidate = Path.Combine(dir.Trim(), "ffmpeg.exe");
                if (File.Exists(candidate)) return candidate;
            }
            catch (ArgumentException)
            {
            }
        }
        return null;
    }

    private static async Task<bool> RunFfmpegAsync(string ffmpeg, string arguments)
    {
        using var process = Process.Start(new ProcessStartInfo(ffmpeg, "-nostdin -hide_banner -loglevel error -y " + arguments)
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardError = true,
        })!;
        var stderr = process.StandardError.ReadToEndAsync();
        await process.WaitForExitAsync();
        if (process.ExitCode != 0) throw new InvalidOperationException($"ffmpeg {arguments}: {await stderr}");
        return true;
    }
}
