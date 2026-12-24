namespace CoreVideoPro.MediaCore.Services;

/// <summary>
/// Which mixer strips are shown. Zoom guests follow <see cref="ZoomSourceSetPolicy"/>
/// (the same audio source set as spine subscribe). Non-Zoom PCM sources
/// (zoom-mix, zoom-share-audio, zoom-feed, local capture, media, capture devices) always stay.
/// </summary>
public static class MixerChannelSetPolicy
{
    /// <summary>
    /// The Zoom screen-share audio channel (#1460): the sharer's computer sound, whoever is
    /// sharing. The core ingests it under this id; it is a fixed console strip, never a guest.
    /// </summary>
    public const string ZoomShareAudioSourceId = "zoom-share-audio";

    /// <summary>
    /// The Zoom feed's sound back (#1538 phase 2): meeting B's mixed audio, which the core mixes under this id. A fixed
    /// console strip, never a guest; the core keeps it out of the return the feed sends to B.
    /// </summary>
    public const string ZoomFeedSourceId = "zoom-feed";

    public static bool IsZoomParticipantChannel(string sourceId)
    {
        if (string.IsNullOrWhiteSpace(sourceId) || sourceId.Contains(':', StringComparison.Ordinal))
        {
            return false;
        }

        return sourceId is not "zoom-mix" and not ZoomShareAudioSourceId and not ZoomFeedSourceId and not "local-machine-audio" and not "media";
    }

    public static bool DisplayOnMixer(string sourceId, IReadOnlySet<string> zoomSourceParticipantIds)
    {
        if (!IsZoomParticipantChannel(sourceId))
        {
            return true;
        }

        return zoomSourceParticipantIds.Contains(sourceId);
    }
}
