using CoreVideoPro.WinUI.Models;
using System.Diagnostics;

namespace CoreVideoPro.WinUI.Services;

/// <summary>One clip to convert: its bin id, its file (read only, never written) and where its copy goes.</summary>
public sealed record MediaGpuConversionRequest(string AssetId, string Name, string SourcePath, string CopyPath, MediaVideoTrackInfo Source);

/// <summary>A clip's GPU copy as its row shows it. <see cref="Progress"/> is 0..1 while converting.</summary>
public sealed record MediaGpuCopyStatus(string AssetId, MediaGpuCopyPhase Phase, double Progress = 0, string? Error = null, string? CopyPath = null);

/// <summary>How an FFmpeg run ended: its exit code and the last of what it wrote to stderr.</summary>
public sealed record FfmpegJobResult(int ExitCode, string StderrTail);

/// <summary>Runs ffmpeg.exe once; <see cref="FfmpegJobRunner"/> in the app, a fake in tests.</summary>
public interface IFfmpegJobRunner
{
    /// <summary>Runs to exit, handing each stdout line (FFmpeg's <c>-progress</c> output) to <paramref name="onProgressLine"/>.
    /// Cancelling stops the process and throws <see cref="OperationCanceledException"/>.</summary>
    Task<FfmpegJobResult> RunAsync(string executable, IReadOnlyList<string> arguments, Action<string> onProgressLine,
        CancellationToken cancellation);
}

/// <summary>
/// #1670 (owner ruling 2026-12-27): converts clips the GPU decode path cannot play into GPU-decodable copies, one at a time in
/// the background (<see cref="MediaGpuConvertArguments"/> for the target and the encoder ladder). Writes the copy as
/// <c>.partial</c>, checks that the GPU path can decode what came out (<see cref="MediaGpuDecodePolicy"/> on its header), then
/// moves it into place and records it (<see cref="MediaGpuCopyStore"/>); the bin plays it from the next load. An encoder that
/// cannot start falls to the next; a run that fails after it started encoding is the file's problem and is not retried. Every
/// failure is loud: the row's status carries it and the log names each encoder with FFmpeg's own words. Status changes are
/// raised on the worker thread.
/// </summary>
public sealed class MediaGpuConversionService : IDisposable
{
    private readonly IFfmpegJobRunner _runner;
    private readonly Func<string?> _resolveFfmpeg;
    private readonly Action<string> _log;
    private readonly MediaGpuCopyStore _store;
    private readonly object _gate = new();
    private readonly Dictionary<string, MediaGpuCopyStatus> _statuses = new(StringComparer.Ordinal);
    private readonly CancellationTokenSource _shutdown = new();
    private Task _tail = Task.CompletedTask;
    private bool _disposed;

    public MediaGpuConversionService(IFfmpegJobRunner runner, Func<string?> resolveFfmpeg, Action<string> log, MediaGpuCopyStore store)
    {
        _runner = runner;
        _resolveFfmpeg = resolveFfmpeg;
        _log = log;
        _store = store;
    }

    public event Action<MediaGpuCopyStatus>? StatusChanged;

    public MediaGpuCopyStatus StatusOf(string assetId)
    {
        lock (_gate)
        {
            return _statuses.TryGetValue(assetId, out var status) ? status : new MediaGpuCopyStatus(assetId, MediaGpuCopyPhase.None);
        }
    }

    /// <summary>Queues a conversion. False when this clip is already queued or converting, or the service is shut down.</summary>
    public bool Enqueue(MediaGpuConversionRequest request)
    {
        lock (_gate)
        {
            if (_disposed) return false;
            if (_statuses.TryGetValue(request.AssetId, out var current) &&
                current.Phase is MediaGpuCopyPhase.Queued or MediaGpuCopyPhase.Converting)
            {
                return false;
            }
        }
        Publish(new MediaGpuCopyStatus(request.AssetId, MediaGpuCopyPhase.Queued));
        lock (_gate)
        {
            if (_disposed) return false;
            _tail = _tail.ContinueWith(_ => ConvertAsync(request), CancellationToken.None,
                TaskContinuationOptions.None, TaskScheduler.Default).Unwrap();
        }
        _log($"[media-gpu-copy] {request.Name}: queued ({request.Source.CodecLabel} {request.Source.Width}x{request.Source.Height})");
        return true;
    }

    /// <summary>Completes when every conversion queued so far has finished (tests, and a shutdown wait).</summary>
    public Task WhenIdleAsync()
    {
        lock (_gate)
        {
            return _tail;
        }
    }

    /// <summary>Stops a running conversion (its FFmpeg is killed and its partial file removed) and drops the queue.</summary>
    public void Dispose()
    {
        Task tail;
        lock (_gate)
        {
            if (_disposed) return;
            _disposed = true;
            tail = _tail;
        }
        _shutdown.Cancel();
        try
        {
            tail.Wait(TimeSpan.FromSeconds(3));
        }
        catch (AggregateException)
        {
        }
    }

    private async Task ConvertAsync(MediaGpuConversionRequest request)
    {
        var cancellation = _shutdown.Token;
        if (cancellation.IsCancellationRequested) return;
        var partial = request.CopyPath + ".partial";
        try
        {
            if (_resolveFfmpeg() is not { Length: > 0 } ffmpeg)
            {
                Fail(request, "FFmpeg not found (COREVIDEO_FFMPEG_BIN_DIR, the app folder or PATH)");
                return;
            }
            Directory.CreateDirectory(Path.GetDirectoryName(request.CopyPath)!);
            Publish(new MediaGpuCopyStatus(request.AssetId, MediaGpuCopyPhase.Converting));
            _log($"[media-gpu-copy] {request.Name}: converting {request.SourcePath} -> {request.CopyPath} (ffmpeg {ffmpeg})");
            var errors = new List<string>();
            foreach (var encoder in MediaGpuConvertArguments.EncoderLadder)
            {
                var encoding = false;
                var published = 0.0;
                var watch = Stopwatch.StartNew();
                var result = await _runner.RunAsync(ffmpeg, MediaGpuConvertArguments.Build(encoder, request, partial), line =>
                {
                    if (MediaGpuConvertArguments.ProgressOf(line, request.Source.DurationSeconds) is not { } progress) return;
                    encoding |= progress > 0;
                    if (progress - published < 0.01 && progress < 1) return;  // at most 100 updates a clip
                    published = progress;
                    Publish(new MediaGpuCopyStatus(request.AssetId, MediaGpuCopyPhase.Converting, progress));
                }, cancellation).ConfigureAwait(false);
                if (result.ExitCode == 0)
                {
                    var copy = MediaVideoCodecProbe.Probe(partial);
                    if (MediaGpuDecodePolicy.Classify(copy) != MediaGpuDecodeClass.GpuDecodable)
                    {
                        DeleteQuietly(partial);
                        Fail(request, $"{encoder}: the output is not GPU-decodable ({(copy?.IsVideo == true ? copy.CodecLabel : "unreadable")})");
                        return;
                    }
                    File.Move(partial, request.CopyPath, overwrite: true);
                    _store.Commit(request.SourcePath, request.CopyPath, encoder);
                    _log($"[media-gpu-copy] {request.Name}: converted with {encoder} in {watch.Elapsed.TotalSeconds:0.0} s " +
                         $"({new FileInfo(request.CopyPath).Length} bytes, {copy!.CodecLabel} {copy.Width}x{copy.Height}) -> {request.CopyPath}");
                    Publish(new MediaGpuCopyStatus(request.AssetId, MediaGpuCopyPhase.Ready, 1, CopyPath: request.CopyPath));
                    return;
                }
                DeleteQuietly(partial);
                var why = $"{encoder}: exit {result.ExitCode}" + (string.IsNullOrWhiteSpace(result.StderrTail) ? " (FFmpeg said nothing)" : $": {result.StderrTail}");
                errors.Add(why);
                _log($"[media-gpu-copy] {request.Name}: {why}");
                if (encoding) break;  // it was encoding: the file, the disk or the source failed, not the encoder
            }
            Fail(request, string.Join("; ", errors));
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            DeleteQuietly(partial);
            _log($"[media-gpu-copy] {request.Name}: stopped (shutdown); no copy written");
            lock (_gate)
            {
                _statuses[request.AssetId] = new MediaGpuCopyStatus(request.AssetId, MediaGpuCopyPhase.None);
            }
        }
        catch (Exception error)
        {
            DeleteQuietly(partial);
            Fail(request, $"{error.GetType().Name}: {error.Message}");
        }
    }

    private void Fail(MediaGpuConversionRequest request, string error)
    {
        _log($"[media-gpu-copy] {request.Name}: CONVERT FAILED - {error}");
        Publish(new MediaGpuCopyStatus(request.AssetId, MediaGpuCopyPhase.Failed, Error: error));
    }

    private void Publish(MediaGpuCopyStatus status)
    {
        lock (_gate)
        {
            _statuses[status.AssetId] = status;
        }
        try
        {
            StatusChanged?.Invoke(status);
        }
        catch (Exception error)
        {
            _log($"[media-gpu-copy] status handler failed: {error}");
        }
    }

    private static void DeleteQuietly(string path)
    {
        try
        {
            File.Delete(path);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
        }
    }
}
