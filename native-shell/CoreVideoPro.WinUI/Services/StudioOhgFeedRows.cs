using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.Services;

/// <summary>P1 Task 12: <see cref="IOhgFeedRows"/> over the Studio's graphics playout. An operator Show / Hide of the Q&amp;A
/// question or Headline row (strip owner "playlist"); the rows are added first when the playlist lacks them. UI thread.</summary>
internal sealed class StudioOhgFeedRows(StudioViewModel studio) : IOhgFeedRows
{
    public async Task<string?> ShowAsync(string feed)
    {
        if (await studio.GraphicsPlayout.EnsureFeedRowsAsync().ConfigureAwait(true) is { } missing) return missing;
        var result = await studio.GraphicsPlayout.ShowFeedAsync(feed, auto: false).ConfigureAwait(true);
        return result.Accepted ? null : result.Reason;
    }

    public bool IsOnAir(string feed) => studio.GraphicsPlayout.FeedOnAir(feed);

    public async Task<string?> HideAsync(string feed)
    {
        var result = await studio.GraphicsPlayout.HideFeedAsync(feed).ConfigureAwait(true);
        return result.Accepted ? null : result.Reason;
    }
}
