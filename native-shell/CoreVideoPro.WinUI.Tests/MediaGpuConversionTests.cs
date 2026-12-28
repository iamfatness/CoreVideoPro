using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using System.Collections.Concurrent;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// #1670: the GPU copy. A conversion writes a GPU-decodable copy beside the media library (the original untouched), the bin
/// plays the copy once it is ready, an encoder that cannot start falls to the next, and every failure is loud (the row's status
/// and the log). FFmpeg is faked here (<see cref="FakeFfmpeg"/>); <c>MediaGpuConversionRealFfmpegTests</c> runs the real one.
/// Everything lives in a temp folder: never the owner's media folder or app data.
/// </summary>
public sealed class MediaGpuConversionTests : IDisposable
{
    private readonly DirectoryInfo _root = Directory.CreateTempSubdirectory("cvp-gpu-copy-");
    private readonly ConcurrentQueue<string> _log = new();

    public void Dispose() => _root.Delete(recursive: true);

    private string MediaRoot => Path.Combine(_root.FullName, "library");

    [Fact]
    public async Task AConversionWritesAGpuDecodableCopyAndTheOriginalIsUntouched()
    {
        var (source, request) = ProResClip();
        var originalBytes = File.ReadAllBytes(source);
        var ffmpeg = new FakeFfmpeg();
        var statuses = new ConcurrentQueue<MediaGpuCopyStatus>();
        using var service = Service(ffmpeg);
        service.StatusChanged += statuses.Enqueue;

        Assert.True(service.Enqueue(request));
        await service.WhenIdleAsync();

        var status = service.StatusOf(request.AssetId);
        Assert.Equal(MediaGpuCopyPhase.Ready, status.Phase);
        Assert.Equal(request.CopyPath, status.CopyPath);
        Assert.True(File.Exists(request.CopyPath));
        Assert.False(File.Exists(request.CopyPath + ".partial"));
        Assert.Equal(MediaGpuDecodeClass.GpuDecodable, MediaGpuDecodePolicy.Classify(MediaVideoCodecProbe.Probe(request.CopyPath)));
        Assert.Equal(originalBytes, File.ReadAllBytes(source));
        Assert.Equal(new[] { "hevc_nvenc" }, ffmpeg.Encoders);
        // Progress reaches the row: queued, converting with the clip's progress, ready.
        var phases = statuses.Select(s => s.Phase).Distinct().ToArray();
        Assert.Equal(new[] { MediaGpuCopyPhase.Queued, MediaGpuCopyPhase.Converting, MediaGpuCopyPhase.Ready }, phases);
        Assert.Contains(statuses, s => s.Phase == MediaGpuCopyPhase.Converting && Math.Abs(s.Progress - 0.5) < 0.001);
        Assert.Contains(_log, line => line.Contains("converted", StringComparison.Ordinal) && line.Contains("hevc_nvenc", StringComparison.Ordinal));
    }

    [Fact]
    public async Task TheBinPlaysTheCopyOnceItIsReady()
    {
        var bin = new MediaBinService(MediaRoot);
        var (_, request) = ProResClip();
        var before = Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets));
        Assert.Equal(MediaGpuDecodeClass.NeedsConversion, before.GpuDecode);
        Assert.Equal(before.FilePath, before.PlaybackPath);
        Assert.False(before.UsesGpuCopy);
        Assert.Equal("Software", before.DecodeLabel);

        using var service = Service(new FakeFfmpeg(), bin.GpuCopies);
        service.Enqueue(request with { CopyPath = bin.GpuCopies.CopyPathFor(before.RelativePath) });
        await service.WhenIdleAsync();

        var after = Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets));  // the copy is not a bin asset of its own
        Assert.Equal(before.Id, after.Id);
        Assert.Equal(before.FilePath, after.FilePath);
        Assert.True(after.UsesGpuCopy);
        Assert.Equal(bin.GpuCopies.CopyPathFor(before.RelativePath), after.PlaybackPath);
        Assert.Equal(string.Empty, after.DecodeLabel);
    }

    [Fact]
    public async Task AChangedOriginalNoLongerUsesItsOldCopy()
    {
        var bin = new MediaBinService(MediaRoot);
        var (source, request) = ProResClip();
        var asset = Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets));
        using var service = Service(new FakeFfmpeg(), bin.GpuCopies);
        service.Enqueue(request with { CopyPath = bin.GpuCopies.CopyPathFor(asset.RelativePath) });
        await service.WhenIdleAsync();
        Assert.True(Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets)).UsesGpuCopy);

        File.SetLastWriteTimeUtc(source, File.GetLastWriteTimeUtc(source).AddMinutes(1));

        Assert.False(Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets)).UsesGpuCopy);
    }

    [Fact]
    public void RemovingAClipAlsoMovesItsCopyToTheTrash()
    {
        var bin = new MediaBinService(MediaRoot);
        ProResClip();
        var asset = Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets));
        var copy = bin.GpuCopies.CopyPathFor(asset.RelativePath);
        Directory.CreateDirectory(Path.GetDirectoryName(copy)!);
        File.WriteAllBytes(copy, Mp4Fixture.Video("hvc1", 3840, 2160, codecConfig: Mp4Fixture.HvcC(2, 1, 10)));
        bin.GpuCopies.Commit(asset.FilePath, copy, "hevc_nvenc", MediaGpuSourceStamp.Of(asset.FilePath)!.Value);
        File.WriteAllBytes(copy + ".partial", [1]);  // a conversion that was stopped mid-way

        Assert.True(bin.DeleteAsset(asset));

        Assert.False(File.Exists(copy));
        Assert.False(File.Exists(copy + ".json"));
        Assert.False(File.Exists(copy + ".partial"));
        Assert.Empty(bin.LoadGroups());
    }

    [Fact]
    public async Task AnEncoderThatCannotStartFallsToTheNextAndTheLogNamesIt()
    {
        var (_, request) = ProResClip();
        var ffmpeg = new FakeFfmpeg { FailToStart = { "hevc_nvenc" } };
        using var service = Service(ffmpeg);

        service.Enqueue(request);
        await service.WhenIdleAsync();

        Assert.Equal(MediaGpuCopyPhase.Ready, service.StatusOf(request.AssetId).Phase);
        Assert.Equal(new[] { "hevc_nvenc", "hevc_amf" }, ffmpeg.Encoders);
        Assert.Contains(_log, line => line.Contains("hevc_nvenc", StringComparison.Ordinal) &&
                                      line.Contains("No capable devices found", StringComparison.Ordinal));
    }

    [Fact]
    public async Task EveryEncoderFailingIsLoudOnTheRowAndInTheLog()
    {
        var (source, request) = ProResClip();
        var ffmpeg = new FakeFfmpeg { FailToStart = MediaGpuConvertArguments.EncoderLadder.ToHashSet() };
        using var service = Service(ffmpeg);

        service.Enqueue(request);
        await service.WhenIdleAsync();

        var status = service.StatusOf(request.AssetId);
        Assert.Equal(MediaGpuCopyPhase.Failed, status.Phase);
        Assert.Equal(MediaGpuConvertArguments.EncoderLadder, ffmpeg.Encoders);
        foreach (var encoder in MediaGpuConvertArguments.EncoderLadder) Assert.Contains(encoder, status.Error, StringComparison.Ordinal);
        Assert.False(File.Exists(request.CopyPath));
        Assert.False(File.Exists(request.CopyPath + ".partial"));
        Assert.True(File.Exists(source));
        Assert.Contains(_log, line => line.Contains("CONVERT FAILED", StringComparison.Ordinal));
    }

    // A failure after the encode produced output (a full disk, a read error) is the file's problem, not the encoder's: it is
    // reported, never retried on every other encoder.
    [Fact]
    public async Task AFailureAfterTheEncodeStartedIsReportedWithoutTryingOtherEncoders()
    {
        var (_, request) = ProResClip();
        var ffmpeg = new FakeFfmpeg { FailAfterProgress = { "hevc_nvenc" } };
        using var service = Service(ffmpeg);

        service.Enqueue(request);
        await service.WhenIdleAsync();

        var status = service.StatusOf(request.AssetId);
        Assert.Equal(MediaGpuCopyPhase.Failed, status.Phase);
        Assert.Contains("No space left on device", status.Error, StringComparison.Ordinal);
        Assert.Equal(new[] { "hevc_nvenc" }, ffmpeg.Encoders);
        Assert.False(File.Exists(request.CopyPath + ".partial"));
    }

    [Fact]
    public async Task AnOutputTheGpuPathCannotDecodeIsAFailureNotACopy()
    {
        var (_, request) = ProResClip();
        var ffmpeg = new FakeFfmpeg { Output = () => Mp4Fixture.Video("apch", 3840, 2160) };
        using var service = Service(ffmpeg);

        service.Enqueue(request);
        await service.WhenIdleAsync();

        var status = service.StatusOf(request.AssetId);
        Assert.Equal(MediaGpuCopyPhase.Failed, status.Phase);
        Assert.Contains("not GPU-decodable", status.Error, StringComparison.Ordinal);
        Assert.False(File.Exists(request.CopyPath));
    }

    [Fact]
    public async Task NoFfmpegIsALoudFailure()
    {
        var (_, request) = ProResClip();
        using var service = new MediaGpuConversionService(new FakeFfmpeg(), () => null, _log.Enqueue, new MediaGpuCopyStore(MediaRoot));

        service.Enqueue(request);
        await service.WhenIdleAsync();

        var status = service.StatusOf(request.AssetId);
        Assert.Equal(MediaGpuCopyPhase.Failed, status.Phase);
        Assert.Contains("FFmpeg not found", status.Error, StringComparison.Ordinal);
        Assert.Contains(_log, line => line.Contains("CONVERT FAILED", StringComparison.Ordinal));
    }

    [Fact]
    public async Task AClipAlreadyQueuedIsNotQueuedTwice()
    {
        var (_, request) = ProResClip();
        var ffmpeg = new FakeFfmpeg { Gate = new TaskCompletionSource() };
        using var service = Service(ffmpeg);

        Assert.True(service.Enqueue(request));
        Assert.False(service.Enqueue(request));
        ffmpeg.Gate.SetResult();
        await service.WhenIdleAsync();

        Assert.Single(ffmpeg.Encoders);
    }

    [Fact]
    public async Task DisposeStopsARunningConversionAndLeavesNoPartialFile()
    {
        var (_, request) = ProResClip();
        var ffmpeg = new FakeFfmpeg { Gate = new TaskCompletionSource() };
        var service = Service(ffmpeg);
        service.Enqueue(request);
        await ffmpeg.Started.Task.WaitAsync(TimeSpan.FromSeconds(10));

        service.Dispose();

        Assert.True(ffmpeg.Cancelled);
        Assert.False(File.Exists(request.CopyPath));
        Assert.False(File.Exists(request.CopyPath + ".partial"));
    }

    // Review of #1676: the stamp is captured BEFORE FFmpeg reads the original and checked after it exits. An original changed
    // mid-conversion must not get a copy of its old bytes recorded under its new stamp (a stale picture on air).
    [Fact]
    public async Task AnOriginalChangedWhileConvertingIsALoudFailureAndKeepsNoCopy()
    {
        var bin = new MediaBinService(MediaRoot);
        var (source, request) = ProResClip();
        var asset = Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets));
        var ffmpeg = new FakeFfmpeg { DuringRun = () => File.AppendAllText(source, "new take") };
        using var service = Service(ffmpeg, bin.GpuCopies);

        service.Enqueue(request with { CopyPath = bin.GpuCopies.CopyPathFor(asset.RelativePath) });
        await service.WhenIdleAsync();

        var status = service.StatusOf(request.AssetId);
        Assert.Equal(MediaGpuCopyPhase.Failed, status.Phase);
        Assert.Contains("changed while it was converting", status.Error, StringComparison.Ordinal);
        Assert.Empty(bin.GpuCopies.FilesFor(asset.RelativePath));
        Assert.False(Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets)).UsesGpuCopy);
        Assert.Contains(_log, line => line.Contains("CONVERT FAILED", StringComparison.Ordinal));
    }

    // The manifest records the stamp the conversion started from, not one read after it (Commit takes it as an argument).
    [Fact]
    public async Task TheManifestRecordsTheStampTheConversionStartedFrom()
    {
        var bin = new MediaBinService(MediaRoot);
        var (source, request) = ProResClip();
        var asset = Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets));
        var before = MediaGpuSourceStamp.Of(source);
        using var service = Service(new FakeFfmpeg(), bin.GpuCopies);

        service.Enqueue(request with { CopyPath = bin.GpuCopies.CopyPathFor(asset.RelativePath) });
        await service.WhenIdleAsync();

        var manifest = File.ReadAllText(bin.GpuCopies.CopyPathFor(asset.RelativePath) + ".json");
        Assert.Contains($"\"SourceLength\":{before!.Value.Length}", manifest, StringComparison.Ordinal);
        Assert.Contains($"\"SourceWriteUtcTicks\":{before.Value.WriteUtcTicks}", manifest, StringComparison.Ordinal);
    }

    // A clip removed (trashed) while it converts leaves no copy behind, and no "Convert failed" for a clip that is gone.
    [Fact]
    public async Task AnOriginalRemovedWhileConvertingLeavesNothingAndNoFailure()
    {
        var bin = new MediaBinService(MediaRoot);
        var (source, request) = ProResClip();
        var asset = Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets));
        var ffmpeg = new FakeFfmpeg { DuringRun = () => File.Delete(source) };
        using var service = Service(ffmpeg, bin.GpuCopies);

        service.Enqueue(request with { CopyPath = bin.GpuCopies.CopyPathFor(asset.RelativePath) });
        await service.WhenIdleAsync();

        Assert.Equal(MediaGpuCopyPhase.None, service.StatusOf(request.AssetId).Phase);
        Assert.Empty(bin.GpuCopies.FilesFor(asset.RelativePath));
        Assert.DoesNotContain(_log, line => line.Contains("CONVERT FAILED", StringComparison.Ordinal));
        Assert.Contains(_log, line => line.Contains("removed while it was converting", StringComparison.Ordinal));
    }

    // Removing a clip cancels its conversion first, so FFmpeg lets go of the file before it is moved to the trash.
    [Fact]
    public async Task CancellingARunningConversionStopsFfmpegAndLeavesNothing()
    {
        var (_, request) = ProResClip();
        var ffmpeg = new FakeFfmpeg { Gate = new TaskCompletionSource() };
        using var service = Service(ffmpeg);
        service.Enqueue(request);
        await ffmpeg.Started.Task.WaitAsync(TimeSpan.FromSeconds(10));

        Assert.True(service.Cancel(request.AssetId));

        Assert.True(ffmpeg.Cancelled);
        Assert.Equal(MediaGpuCopyPhase.None, service.StatusOf(request.AssetId).Phase);
        Assert.False(File.Exists(request.CopyPath));
        Assert.False(File.Exists(request.CopyPath + ".partial"));
        Assert.False(service.Cancel(request.AssetId));  // nothing left to cancel
        await service.WhenIdleAsync();
    }

    [Fact]
    public async Task CancellingAQueuedConversionMeansItNeverRuns()
    {
        var (_, first) = ProResClip();
        var second = first with { AssetId = "media-second", CopyPath = first.CopyPath + ".second.mp4" };
        var ffmpeg = new FakeFfmpeg { Gate = new TaskCompletionSource() };
        using var service = Service(ffmpeg);
        service.Enqueue(first);
        service.Enqueue(second);
        await ffmpeg.Started.Task.WaitAsync(TimeSpan.FromSeconds(10));

        Assert.True(service.Cancel(second.AssetId));
        Assert.Equal(MediaGpuCopyPhase.None, service.StatusOf(second.AssetId).Phase);
        ffmpeg.Gate.SetResult();
        await service.WhenIdleAsync();

        Assert.Single(ffmpeg.Encoders);  // only the first clip ran
        Assert.Equal(MediaGpuCopyPhase.Ready, service.StatusOf(first.AssetId).Phase);
        Assert.False(File.Exists(second.CopyPath));
    }

    // Re-review of #1676: a cancel that lands after FFmpeg exited and its output passed the checks, but before the commit,
    // still wins: a cancelled job never commits (no copy, no manifest).
    [Fact]
    public async Task ACancelRacingTheCommitLeavesNoCopyAndNoManifest()
    {
        var bin = new MediaBinService(MediaRoot);
        var (_, request) = ProResClip();
        var asset = Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets));
        using var service = Service(new FakeFfmpeg(), bin.GpuCopies);
        service.BeforeCommitForTesting = id => Assert.True(service.Cancel(id, TimeSpan.Zero));

        service.Enqueue(request with { CopyPath = bin.GpuCopies.CopyPathFor(asset.RelativePath) });
        await service.WhenIdleAsync();

        Assert.Equal(MediaGpuCopyPhase.None, service.StatusOf(request.AssetId).Phase);
        Assert.Empty(bin.GpuCopies.FilesFor(asset.RelativePath));
        Assert.False(Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets)).UsesGpuCopy);
    }

    // A cancelled queued job leaves at once, so the clip (re-imported, say) can be queued and converted again.
    [Fact]
    public async Task ACancelledQueuedClipCanBeQueuedAgainAtOnce()
    {
        var (_, first) = ProResClip();
        var second = first with { AssetId = "media-second", CopyPath = first.CopyPath + ".second.mp4" };
        var ffmpeg = new FakeFfmpeg { Gate = new TaskCompletionSource() };
        using var service = Service(ffmpeg);
        service.Enqueue(first);
        service.Enqueue(second);
        await ffmpeg.Started.Task.WaitAsync(TimeSpan.FromSeconds(10));

        Assert.True(service.Cancel(second.AssetId));
        Assert.True(service.Enqueue(second));  // not refused as "already queued"
        ffmpeg.Gate.SetResult();
        await service.WhenIdleAsync();

        Assert.Equal(MediaGpuCopyPhase.Ready, service.StatusOf(second.AssetId).Phase);
        Assert.True(File.Exists(second.CopyPath));
        Assert.Equal(2, ffmpeg.Encoders.Length);  // the first clip and the re-queued second, once each
    }

    // Cancel after the job has finished (its CTS disposed) is a no-op, never an ObjectDisposedException.
    [Fact]
    public async Task CancelAfterTheJobFinishedIsHarmless()
    {
        var (_, request) = ProResClip();
        using var service = Service(new FakeFfmpeg());
        service.Enqueue(request);
        await service.WhenIdleAsync();

        Assert.False(service.Cancel(request.AssetId));
        Assert.Equal(MediaGpuCopyPhase.Ready, service.StatusOf(request.AssetId).Phase);
    }

    // The bin's remove (what the Studio's Remove runs): a clip converting is cancelled first, FFmpeg lets go, and the clip
    // goes to the trash with nothing of its copy left behind.
    [Fact]
    public async Task RemovingAConvertingClipCancelsItsConversionFirst()
    {
        var bin = new MediaBinService(MediaRoot);
        var (source, request) = ProResClip();
        var asset = Assert.Single(bin.LoadGroups().SelectMany(group => group.Assets));
        var ffmpeg = new FakeFfmpeg { Gate = new TaskCompletionSource() };
        using var service = Service(ffmpeg, bin.GpuCopies);
        request = request with { AssetId = asset.Id };  // the bin's id, as the Studio queues it
        service.Enqueue(request with { CopyPath = bin.GpuCopies.CopyPathFor(asset.RelativePath) });
        await ffmpeg.Started.Task.WaitAsync(TimeSpan.FromSeconds(10));
        var held = new HashSet<string> { asset.Id };

        Assert.True(MediaAssetRemoval.Remove(asset, bin, service, held));

        Assert.True(ffmpeg.Cancelled);
        Assert.Empty(held);
        Assert.False(File.Exists(source));
        Assert.Empty(bin.GpuCopies.FilesFor(asset.RelativePath));
        Assert.Equal(MediaGpuCopyPhase.None, service.StatusOf(request.AssetId).Phase);
        Assert.Empty(bin.LoadGroups());
        await service.WhenIdleAsync();
    }

    // earth.mov and earth.mp4 in one folder must never share (and overwrite) one copy.
    [Fact]
    public void TheCopyNameKeepsTheOriginalsExtension()
    {
        var store = new MediaGpuCopyStore(MediaRoot);

        var mov = store.CopyPathFor(Path.Combine("clip", "earth.mov"));
        var mp4 = store.CopyPathFor(Path.Combine("clip", "earth.mp4"));

        Assert.NotEqual(mov, mp4);
        Assert.Equal(Path.Combine(MediaRoot, ".gpu", "clip", "earth.mov.gpu.mp4"), mov);
    }

    // A session that closed or crashed mid-conversion leaves a .partial; the next start deletes it (and keeps finished copies).
    [Fact]
    public void StalePartialCopiesAreDeletedAtStartup()
    {
        var store = new MediaGpuCopyStore(MediaRoot);
        var copy = store.CopyPathFor(Path.Combine("clip", "earth.mov"));
        Directory.CreateDirectory(Path.GetDirectoryName(copy)!);
        File.WriteAllBytes(copy + ".partial", [1]);
        File.WriteAllBytes(copy + ".json.tmp", [1]);
        var finished = store.CopyPathFor(Path.Combine("clip", "done.mov"));
        File.WriteAllBytes(finished, [1]);

        _ = new MediaBinService(MediaRoot);

        Assert.False(File.Exists(copy + ".partial"));
        Assert.False(File.Exists(copy + ".json.tmp"));
        Assert.True(File.Exists(finished));
    }

    // The target: HEVC (Main 10 from a 10-bit source such as ProRes, so no banding is added), the clip's own size and frame
    // rate (no scale, no rate option), the audio copied when it is AAC and AAC otherwise, MP4 with the hvc1 tag and the index
    // up front, FFmpeg's progress on stdout. H.264 (8-bit 4:2:0, what DXVA decodes) only when no HEVC encoder starts.
    [Fact]
    public void TheConversionArgumentsKeepTheClipsSizeRateAndBitDepth()
    {
        var info = MediaVideoCodecProbe.Probe(new MemoryStream(Mp4Fixture.Video("apch", 3840, 2160, audioSampleEntry: "lpcm")))!;
        var request = new MediaGpuConversionRequest("a", "Earth", @"C:\in\earth.mov", @"C:\lib\.gpu\earth.gpu.mp4", info);

        var hevc = string.Join(' ', MediaGpuConvertArguments.Build("hevc_nvenc", request, @"C:\lib\.gpu\earth.gpu.mp4.partial"));
        Assert.Contains("-i C:\\in\\earth.mov", hevc, StringComparison.Ordinal);
        Assert.Contains("-map 0:v:0", hevc, StringComparison.Ordinal);
        Assert.Contains("-c:v hevc_nvenc", hevc, StringComparison.Ordinal);
        Assert.Contains("-profile:v main10", hevc, StringComparison.Ordinal);
        Assert.Contains("-pix_fmt p010le", hevc, StringComparison.Ordinal);
        Assert.Contains("-tag:v hvc1", hevc, StringComparison.Ordinal);
        Assert.Contains("-map 0:a:0 -c:a aac", hevc, StringComparison.Ordinal);
        Assert.Contains("-movflags +faststart", hevc, StringComparison.Ordinal);
        Assert.Contains("-progress pipe:1", hevc, StringComparison.Ordinal);
        Assert.EndsWith("-f mp4 C:\\lib\\.gpu\\earth.gpu.mp4.partial", hevc, StringComparison.Ordinal);
        Assert.DoesNotContain("scale", hevc, StringComparison.Ordinal);
        Assert.DoesNotContain(" -r ", hevc, StringComparison.Ordinal);

        var h264 = string.Join(' ', MediaGpuConvertArguments.Build("h264_mf", request, "out.partial"));
        Assert.Contains("-c:v h264_mf", h264, StringComparison.Ordinal);
        Assert.Contains("-pix_fmt nv12", h264, StringComparison.Ordinal);
        Assert.DoesNotContain("main10", h264, StringComparison.Ordinal);

        var aac = MediaVideoCodecProbe.Probe(new MemoryStream(Mp4Fixture.Video("apch", 1920, 1080, audioSampleEntry: "mp4a")))!;
        Assert.Contains("-map 0:a:0 -c:a copy",
            string.Join(' ', MediaGpuConvertArguments.Build("hevc_nvenc", request with { Source = aac }, "out.partial")), StringComparison.Ordinal);
        var silent = MediaVideoCodecProbe.Probe(new MemoryStream(Mp4Fixture.Video("mp4v", 1920, 1080)))!;  // 8-bit, no audio
        var silentArgs = string.Join(' ', MediaGpuConvertArguments.Build("hevc_nvenc", request with { Source = silent }, "out.partial"));
        Assert.Contains("-an", silentArgs, StringComparison.Ordinal);
        Assert.Contains("-profile:v main ", silentArgs, StringComparison.Ordinal);
        Assert.Contains("-pix_fmt nv12", silentArgs, StringComparison.Ordinal);
    }

    [Fact]
    public void ProgressIsTheEncodedTimeOverTheClipsDuration()
    {
        Assert.Equal(0.25, MediaGpuConvertArguments.ProgressOf("out_time_us=7500000", durationSeconds: 30)!.Value, precision: 6);
        Assert.Equal(1.0, MediaGpuConvertArguments.ProgressOf("out_time_us=99000000", durationSeconds: 30)!.Value, precision: 6);
        Assert.Null(MediaGpuConvertArguments.ProgressOf("out_time_us=N/A", durationSeconds: 30));
        Assert.Null(MediaGpuConvertArguments.ProgressOf("progress=continue", durationSeconds: 30));
        Assert.Null(MediaGpuConvertArguments.ProgressOf("out_time_us=1000000", durationSeconds: 0));
    }

    private MediaGpuConversionService Service(FakeFfmpeg ffmpeg, MediaGpuCopyStore? store = null) =>
        new(ffmpeg, () => @"C:\ffmpeg\bin\ffmpeg.exe", _log.Enqueue, store ?? new MediaGpuCopyStore(MediaRoot));

    private (string Source, MediaGpuConversionRequest Request) ProResClip()
    {
        var folder = Directory.CreateDirectory(Path.Combine(MediaRoot, "clip"));
        var source = Path.Combine(folder.FullName, "earth.mov");
        File.WriteAllBytes(source, Mp4Fixture.Video("apch", 3840, 2160, durationSeconds: 30));
        var info = MediaVideoCodecProbe.Probe(source)!;
        var copy = new MediaGpuCopyStore(MediaRoot).CopyPathFor(Path.Combine("clip", "earth.mov"));
        return (source, new MediaGpuConversionRequest("media-earth", "earth", source, copy, info));
    }

    /// <summary>Stands in for ffmpeg.exe: records the encoder of each run, reports progress, and writes the output file.</summary>
    private sealed class FakeFfmpeg : IFfmpegJobRunner
    {
        private readonly ConcurrentQueue<string> _encoders = new();
        public HashSet<string> FailToStart { get; init; } = [];
        public HashSet<string> FailAfterProgress { get; } = [];
        public Func<byte[]> Output { get; init; } = () => Mp4Fixture.Video("hvc1", 3840, 2160, codecConfig: Mp4Fixture.HvcC(2, 1, 10));
        public TaskCompletionSource? Gate { get; init; }
        public Action? DuringRun { get; init; }
        public TaskCompletionSource Started { get; } = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public bool Cancelled { get; private set; }
        public string[] Encoders => _encoders.ToArray();

        public async Task<FfmpegJobResult> RunAsync(string executable, IReadOnlyList<string> arguments, Action<string> onProgressLine,
            CancellationToken cancellation)
        {
            var encoder = arguments[arguments.ToList().IndexOf("-c:v") + 1];
            var output = arguments[^1];
            _encoders.Enqueue(encoder);
            Started.TrySetResult();
            if (FailToStart.Contains(encoder))
            {
                return new FfmpegJobResult(1, $"[{encoder} @ 0000] No capable devices found");
            }
            File.WriteAllBytes(output, [0, 0, 0, 8, (byte)'f', (byte)'r', (byte)'e', (byte)'e']);
            DuringRun?.Invoke();
            onProgressLine("out_time_us=15000000");
            onProgressLine("progress=continue");
            if (Gate is not null)
            {
                try
                {
                    await Gate.Task.WaitAsync(cancellation);
                }
                catch (OperationCanceledException)
                {
                    Cancelled = true;
                    throw;
                }
            }
            if (FailAfterProgress.Contains(encoder))
            {
                return new FfmpegJobResult(1, "av_interleaved_write_frame(): No space left on device");
            }
            File.WriteAllBytes(output, Output());
            onProgressLine("out_time_us=30000000");
            onProgressLine("progress=end");
            return new FfmpegJobResult(0, string.Empty);
        }
    }
}
