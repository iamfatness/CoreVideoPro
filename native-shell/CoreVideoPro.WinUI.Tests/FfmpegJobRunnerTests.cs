using CoreVideoPro.WinUI.Services;
using System.Diagnostics;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// #1676 re-review: a child the runner cannot put in its kill-on-close job is killed (and waited for) and the run fails
/// loudly; it never runs outside the job. The child is Windows' own ping.exe (a process that would otherwise run 30 s),
/// never the app's FFmpeg or anything the owner runs.
/// </summary>
public sealed class FfmpegJobRunnerTests
{
    [Fact]
    public async Task AChildThatCannotBeJobbedIsKilledAndTheRunFailsLoudly()
    {
        var ping = Path.Combine(Environment.SystemDirectory, "PING.EXE");
        var childId = 0;
        var runner = new FfmpegJobRunner(process =>
        {
            childId = process.Id;
            return "simulated AssignProcessToJobObject failure";
        });

        var error = await Assert.ThrowsAsync<IOException>(() =>
            runner.RunAsync(ping, ["-n", "30", "127.0.0.1"], _ => { }, CancellationToken.None));

        Assert.Contains("kill-on-close job", error.Message, StringComparison.Ordinal);
        Assert.Contains("simulated AssignProcessToJobObject failure", error.Message, StringComparison.Ordinal);
        Assert.NotEqual(0, childId);
        // The runner disposed its Process; the child must be gone (GetProcessById throws for no such process).
        Assert.Throws<ArgumentException>(() => Process.GetProcessById(childId));
    }

    // The service turns that into a loud conversion failure and leaves no partial copy.
    [Fact]
    public async Task AJobFailureFailsTheConversionWithNoPartialLeft()
    {
        var root = Directory.CreateTempSubdirectory("cvp-gpu-copy-job-");
        try
        {
            var source = Path.Combine(root.FullName, "clip", "earth.mov");
            Directory.CreateDirectory(Path.GetDirectoryName(source)!);
            File.WriteAllBytes(source, Mp4Fixture.Video("apch", 1920, 1080, durationSeconds: 2));
            var store = new MediaGpuCopyStore(root.FullName);
            var copy = store.CopyPathFor(Path.Combine("clip", "earth.mov"));
            var log = new List<string>();
            var ping = Path.Combine(Environment.SystemDirectory, "PING.EXE");
            using var service = new MediaGpuConversionService(
                new FfmpegJobRunner(_ => "simulated failure"), () => ping, line => { lock (log) log.Add(line); }, store);

            service.Enqueue(new MediaGpuConversionRequest("earth", "earth", source, copy, MediaVideoCodecProbe.Probe(source)!));
            await service.WhenIdleAsync();

            var status = service.StatusOf("earth");
            Assert.Equal(CoreVideoPro.WinUI.Models.MediaGpuCopyPhase.Failed, status.Phase);
            Assert.Contains("kill-on-close job", status.Error, StringComparison.Ordinal);
            Assert.False(File.Exists(copy + ".partial"));
            Assert.False(File.Exists(copy));
            lock (log) Assert.Contains(log, line => line.Contains("CONVERT FAILED", StringComparison.Ordinal));
        }
        finally
        {
            root.Delete(recursive: true);
        }
    }
}
