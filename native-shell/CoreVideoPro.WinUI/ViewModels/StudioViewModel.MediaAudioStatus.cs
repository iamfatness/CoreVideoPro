using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

public partial class StudioViewModel
{
    /// <summary>#1577: the A1 media strip's clip audio status, written in place on every snapshot. A change
    /// moves <see cref="AudioStripsRevision"/> so remote A1 pages get <c>state.audioStrips[].audioStatus</c>.</summary>
    private void RefreshMediaAudioStripStatus(IReadOnlyList<NativeMediaCoreMediaSource> mediaSources)
    {
        if (MediaAudioStripStatus.Apply(AudioParticipantRows, mediaSources))
        {
            AudioStripsRevision++;
        }
    }
}
