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
/// the background (<see cref="MediaGpuConvertArguments"/> for the target and the encoder ladder).
/// <list type="bullet">
/// <item>The original's size and write time are captured before FFmpeg starts and checked again after it exits: a source
/// changed mid-conversion is a loud failure (the copy would be of the old bytes), never a copy blessed with the new stamp.</item>
/// <item>A source removed mid-conversion (or a conversion cancelled because its clip is being removed) leaves nothing behind and
/// no failure: the clip is gone.</item>
/// <item>The copy is written as <c>.partial</c>, its header must classify GPU-decodable, then it is moved into place and
/// recorded (<see cref="MediaGpuCopyStore"/>) with the captured stamp.</item>
/// <item>An encoder that cannot start falls to the next; a run that fails after it started encoding is the file's problem and is
/// not retried. Every failure is loud: the row's status carries it and the log names each encoder with FFmpeg's own words.</item>
/// </list>
/// Status changes are raised on the worker thread.
/// </summary>
public sealed class MediaGpuConversionService : IDisposable
{
    private readonly IFfmpegJobRunner _runner;
    private readonly Func<string?> _resolveFfmpeg;
    private readonly Action<string> _log;
    private readonly MediaGpuCopyStore _store;
    private readonly object _gate = new();
    private readonly Dictionary<string, MediaGpuCopyStatus> _statuses = new(StringComparer.Ordinal);
    private readonly Dictionary<string, Job> _jobs = new(StringComparer.Ordinal);
    private readonly CancellationTokenSource _shutdown = new();
    private Task _tail = Task.CompletedTask;
    private bool _disposed;

    // Running and the CTS's life are read and written under _gate, so Cancel never races a commit or a
    // dispose: the CTS is disposed only after the job is out of _jobs, under the same lock.
    private sealed class Job(CancellationTokenSource cancellation)
    {
        public CancellationTokenSource Cancellation { get; } = cancellation;
        public TaskCompletionSource Finished { get; } = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public bool Running;
    }

    /// <summary>Test seam: runs on the worker after FFmpeg's output passed its checks, just before the commit decision.</summary>
    internal Action<string>? BeforeCommitForTesting { get; set; }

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
        Job job;
        lock (_gate)
        {
            if (_disposed || _jobs.ContainsKey(request.AssetId)) return false;
            job = new Job(CancellationTokenSource.CreateLinkedTokenSource(_shutdown.Token));
            _jobs[request.AssetId] = job;
        }
        Publish(new MediaGpuCopyStatus(request.AssetId, MediaGpuCopyPhase.Queued));
        lock (_gate)
        {
            _tail = _tail.ContinueWith(_ => RunJobAsync(request, job), CancellationToken.None,
                TaskContinuationOptions.None, TaskScheduler.Default).Unwrap();
        }
        _log($"[media-gpu-copy] {request.Name}: queued ({request.Source.CodecLabel} {request.Source.Width}x{request.Source.Height})");
        return true;
    }

    /// <summary>
    /// Stops this clip's conversion (its clip is being removed): a queued one never runs, a running one's FFmpeg is killed and
    /// waited for (up to <paramref name="wait"/>), so the original is no longer open when the caller moves it. Leaves no copy and
    /// no failure. False when the clip had no conversion.
    /// </summary>
    public bool Cancel(string assetId, TimeSpan? wait = null)
    {
        Job? job;
        bool queued;
        lock (_gate)
        {
            if (!_jobs.TryGetValue(assetId, out job)) return false;
            // Under the lock the worker takes to start and to commit: a cancel seen here is seen there.
            job.Cancellation.Cancel();
            queued = !job.Running;
            // Still queued behind another clip: it leaves _jobs now (not when its turn comes), so the clip can be queued again.
            if (queued) _jobs.Remove(assetId);
        }
        if (queued)
        {
            Publish(new MediaGpuCopyStatus(assetId, MediaGpuCopyPhase.None));
            return true;
        }
        try
        {
            job.Finished.Task.Wait(wait ?? TimeSpan.FromSeconds(3));
        }
        catch (AggregateException)
        {
        }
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

    private async Task RunJobAsync(MediaGpuConversionRequest request, Job job)
    {
        try
        {
            await ConvertAsync(request, job).ConfigureAwait(false);
        }
        finally
        {
            lock (_gate)
            {
                // Only this job's entry: a cancelled queued job left already, and the clip may be queued again since.
                if (_jobs.TryGetValue(request.AssetId, out var current) && ReferenceEquals(current, job)) _jobs.Remove(request.AssetId);
                job.Cancellation.Dispose();  // out of _jobs, under the lock: Cancel can no longer reach it
            }
            job.Finished.TrySetResult();
        }
    }

    private async Task ConvertAsync(MediaGpuConversionRequest request, Job job)
    {
        var cancellation = job.Cancellation.Token;
        var partial = request.CopyPath + MediaGpuCopyStore.PartialSuffix;
        try
        {
            lock (_gate)
            {
                cancellation.ThrowIfCancellationRequested();  // cancelled while queued: never runs
                job.Running = true;  // a Cancel from here on waits for this run to let go of the file
            }
            if (MediaGpuSourceStamp.Of(request.SourcePath) is not { } madeFrom)
            {
                Gone(request, partial, "the original is gone");
                return;
            }
            if (_resolveFfmpeg() is not { Length: > 0 } ffmpeg)
            {
                Fail(request, "FFmpeg not found (COREVIDEO_FFMPEG_BIN_DIR, the app folder or PATH)");
                return;
            }
            Directory.CreateDirectory(Path.GetDirectoryName(request.CopyPath)!);
            Publish(new MediaGpuCopyStatus(request.AssetId, MediaGpuCopyPhase.Converting));
            _log($"[media-gpu-copy] {request.Name}: converting {request.SourcePath} ({madeFrom.Length} bytes) -> {request.CopyPath} (ffmpeg {ffmpeg})");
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

                // The original as it is now: gone, or changed since FFmpeg started reading it.
                var now = MediaGpuSourceStamp.Of(request.SourcePath);
                if (now is null)
                {
                    Gone(request, partial, "the original was removed while it was converting");
                    return;
                }
                if (now != madeFrom)
                {
                    DeleteQuietly(partial);
                    Fail(request, "the original changed while it was converting; no copy kept (convert again)");
                    return;
                }

                if (result.ExitCode == 0)
                {
                    var copy = MediaVideoCodecProbe.Probe(partial);
                    if (MediaGpuDecodePolicy.Classify(copy) != MediaGpuDecodeClass.GpuDecodable)
                    {
                        DeleteQuietly(partial);
                        Fail(request, $"{encoder}: the output is not GPU-decodable ({(copy?.IsVideo == true ? copy.CodecLabel : "unreadable")})");
                        return;
                    }
                    BeforeCommitForTesting?.Invoke(request.AssetId);
                    lock (_gate)
                    {
                        // The last point a cancel (the clip being removed) can stop it: a cancelled job never commits.
                        cancellation.ThrowIfCancellationRequested();
                    }
                    File.Move(partial, request.CopyPath, overwrite: true);
                    _store.Commit(request.SourcePath, request.CopyPath, encoder, madeFrom);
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
            if (_shutdown.IsCancellationRequested)
            {
                _log($"[media-gpu-copy] {request.Name}: stopped (shutdown); no copy written");
                lock (_gate)
                {
                    _statuses[request.AssetId] = new MediaGpuCopyStatus(request.AssetId, MediaGpuCopyPhase.None);
                }
            }
            else
            {
                Gone(request, partial, "cancelled because the clip is being removed");
            }
        }
        catch (Exception error)
        {
            DeleteQuietly(partial);
            Fail(request, $"{error.GetType().Name}: {error.Message}");
        }
    }

    // The clip's original is gone (removed, trashed) or its removal cancelled the conversion: nothing is kept and nothing has
    // failed, so the status returns to None (there is no row left to say "Convert failed" on).
    private void Gone(MediaGpuConversionRequest request, string partial, string why)
    {
        DeleteQuietly(partial);
        _log($"[media-gpu-copy] {request.Name}: {why}; no copy kept");
        Publish(new MediaGpuCopyStatus(request.AssetId, MediaGpuCopyPhase.None));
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
