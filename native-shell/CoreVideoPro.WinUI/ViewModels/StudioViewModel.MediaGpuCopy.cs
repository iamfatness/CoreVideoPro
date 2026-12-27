using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>The import choice (#1670): Convert or Keep original. The Media page implements it over its XamlRoot.</summary>
public interface IMediaConvertPrompt
{
    /// <summary>True to convert <paramref name="clips"/>; false to keep the originals.</summary>
    Task<bool> AskConvertAsync(IReadOnlyList<MediaAsset> clips);
}

/// <summary>
/// #1670 (owner ruling 2026-12-27): clips the GPU decode path cannot play (ProRes, anything Media Foundation refuses or decodes
/// in software). The import asks Convert / Keep original; the clip's menu on the Media page offers Convert for clips already in
/// shows. A conversion writes a GPU-decodable copy beside the library (<see cref="MediaGpuConversionService"/>, the original
/// untouched) and the bin plays the copy once it is ready: at once when the clip is off Program, else once it leaves Program
/// (a path change restarts the clip, which must never happen on air). Until then the row says Software, and the core decodes
/// the original at its own size capped at the canvas.
/// </summary>
public sealed partial class StudioViewModel
{
    private MediaGpuConversionService? _gpuConversions;
    private readonly HashSet<string> _gpuCopyHeld = new(StringComparer.Ordinal);

    /// <summary>Set by the Media page; null (no page yet) keeps the originals and logs it.</summary>
    public IMediaConvertPrompt? MediaConvertPrompt { get; set; }

    private MediaGpuConversionService GpuConversions
    {
        get
        {
            if (_gpuConversions is null)
            {
                _gpuConversions = new MediaGpuConversionService(
                    new FfmpegJobRunner(),
                    () => StudioStreamOutputValidation.ResolveFfmpegExecutable(FfmpegBinDirectory),
                    LaunchLog.Write,
                    _mediaBinService.GpuCopies);
                _gpuConversions.StatusChanged += status => RunOnUiThread(() => ApplyGpuCopyStatus(status));
            }

            return _gpuConversions;
        }
    }

    /// <summary>After an import: ask once about the imported clips that need a GPU copy. GPU-decodable clips never prompt.</summary>
    private async Task OfferGpuConversionAsync(IReadOnlyList<MediaAsset> imported)
    {
        var candidates = MediaGpuDecodePolicy.ImportConversionCandidates(imported.Select(asset => FindMediaAsset(asset.Id) ?? asset));
        if (candidates.Count == 0)
        {
            return;
        }

        var names = string.Join(", ", candidates.Select(asset => asset.Name));
        if (MediaConvertPrompt is not { } prompt)
        {
            LaunchLog.Write($"[media-gpu-copy] import: no Media page to ask; kept the originals of {names} (Convert is on each clip's menu)");
            return;
        }

        bool convert;
        try
        {
            convert = await prompt.AskConvertAsync(candidates);
        }
        catch (Exception error)
        {
            LaunchLog.WriteException("[media-gpu-copy] import prompt", error);
            return;
        }

        LaunchLog.Write($"[media-gpu-copy] import: {(convert ? "Convert" : "Keep original")} for {names}");
        if (!convert)
        {
            return;
        }

        foreach (var asset in candidates)
        {
            StartGpuConversion(asset);
        }
    }

    /// <summary>The clip's menu → Convert (clips already in shows, or one whose conversion failed).</summary>
    [RelayCommand]
    private void ConvertMediaAssetForGpu(string assetId)
    {
        if (FindMediaAsset(assetId) is { CanConvertForGpu: true } asset)
        {
            StartGpuConversion(asset);
        }
    }

    private void StartGpuConversion(MediaAsset asset)
    {
        var request = new MediaGpuConversionRequest(
            asset.Id,
            asset.Name,
            asset.FilePath,
            _mediaBinService.GpuCopies.CopyPathFor(asset.RelativePath),
            asset.VideoTrack is { IsVideo: true } track ? track : MediaVideoTrackInfo.Unread);
        if (GpuConversions.Enqueue(request))
        {
            CommandStatus = $"Converting {asset.Name}";
        }
    }

    // UI thread. The row's scalars are written in place (no bin rebuild at progress rate); a finished copy rebuilds the bin
    // once so the clip plays it.
    private void ApplyGpuCopyStatus(MediaGpuCopyStatus status)
    {
        var asset = FindMediaAsset(status.AssetId);
        if (asset is not null)
        {
            asset.GpuCopyPhase = status.Phase;
            asset.GpuCopyProgress = status.Progress;
            asset.GpuCopyError = status.Error;
        }

        var name = asset?.Name ?? status.AssetId;
        switch (status.Phase)
        {
            case MediaGpuCopyPhase.Failed:
                CommandStatus = $"{name}: convert failed";
                break;
            case MediaGpuCopyPhase.Ready:
                if (IsMediaAssetOnProgram(status.AssetId, LatestMediaSources))
                {
                    _gpuCopyHeld.Add(status.AssetId);
                    LaunchLog.Write($"[media-gpu-copy] {name}: copy ready; held until the clip leaves Program");
                }

                CommandStatus = $"{name} converted";
                RefreshMediaBin();
                _ = TrySyncMediaCoreAsync();
                break;
        }
    }

    // Snapshot rate, UI thread: the core's decode path onto each row, and a held copy released once its clip is off Program.
    private void RefreshMediaBinDecodeScalars(NativeMediaCoreStateSnapshot snapshot)
    {
        var mediaSources = snapshot.MediaSources;
        foreach (var group in MediaBinGroups)
        {
            foreach (var asset in group.Assets)
            {
                var row = MediaRoutePlaybackService.ResolveTransportRow(asset.Id, mediaSources);
                asset.CoreSoftwareDecode = string.Equals(row?.VideoDecode, "software", StringComparison.Ordinal);
                asset.CoreVideoDecodeReason = asset.CoreSoftwareDecode ? row?.VideoDecodeReason : null;
            }
        }

        if (_gpuCopyHeld.Count == 0)
        {
            return;
        }

        var released = _gpuCopyHeld.Where(id => !IsMediaAssetOnProgram(id, mediaSources)).ToList();
        if (released.Count == 0)
        {
            return;
        }

        foreach (var id in released)
        {
            _gpuCopyHeld.Remove(id);
            LaunchLog.Write($"[media-gpu-copy] {FindMediaAsset(id)?.Name ?? id}: left Program; now plays its GPU copy");
        }

        RefreshMediaBin();
        _ = TrySyncMediaCoreAsync();
    }

    /// <summary>Any core transport for the asset (its route or a scene background) is on Program.</summary>
    private static bool IsMediaAssetOnProgram(string assetId, IReadOnlyList<NativeMediaCoreMediaSource> mediaSources) =>
        mediaSources.Any(row => row.OnProgram && string.Equals(row.MediaAssetId, assetId, StringComparison.Ordinal));

    /// <summary>The bin row as rebuilt by ApplyMediaSelection: a held copy is not played yet; the conversion's status survives.</summary>
    private MediaAsset WithGpuCopyState(MediaAsset rebuilt, MediaAsset source)
    {
        var status = _gpuConversions?.StatusOf(source.Id);
        var row = MediaRoutePlaybackService.ResolveTransportRow(source.Id, LatestMediaSources);
        rebuilt.GpuCopyPhase = status?.Phase ?? MediaGpuCopyPhase.None;
        rebuilt.GpuCopyProgress = status?.Progress ?? 0;
        rebuilt.GpuCopyError = status?.Error;
        rebuilt.CoreSoftwareDecode = string.Equals(row?.VideoDecode, "software", StringComparison.Ordinal);
        rebuilt.CoreVideoDecodeReason = rebuilt.CoreSoftwareDecode ? row?.VideoDecodeReason : null;
        return rebuilt;
    }

    private void StopGpuConversionsForShutdown() => _gpuConversions?.Dispose();
}
