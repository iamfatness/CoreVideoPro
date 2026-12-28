using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// The Media bin's remove step (lifecycle L4 + #1670), shared by the Studio view model and its tests: a conversion of the clip
/// is stopped first (a queued one never runs; a running one's FFmpeg is killed and waited for, so it lets go of the original),
/// a GPU copy held for Program is dropped, then the clip, its copy, manifest and any partial move to the recoverable .trash.
/// The reference check (scenes, Inputs) stays with the caller, which refuses before this runs.
/// </summary>
public static class MediaAssetRemoval
{
    public static bool Remove(MediaAsset asset, MediaBinService bin, MediaGpuConversionService? conversions, ISet<string> heldCopies)
    {
        conversions?.Cancel(asset.Id);
        heldCopies.Remove(asset.Id);
        return bin.DeleteAsset(asset);
    }
}
