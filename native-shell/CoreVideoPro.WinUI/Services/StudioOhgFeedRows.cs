using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.ShowEngine;
using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.Services;

/// <summary>P1 Task 12: <see cref="IOhgFeedRows"/> over the Studio's graphics playout. An operator Show / Hide of the Q&amp;A
/// question or Headline row (strip owner "playlist"); the rows are added first when the playlist lacks them. UI thread.</summary>
internal sealed class StudioOhgFeedRows(StudioViewModel studio) : IOhgFeedRows
{
    public static void Attach(StudioViewModel studio, ShowEngineBridge bridge, ShowConfig config, Action<Action> dispatch)
    {
        var show = new OhgShowViewModel(new BridgeOhgActionInvoker(bridge), dispatch,
            () => bridge.Latest, () => bridge.Health, OhgSnapshotProjection.LookOptionsFromEngine(config.Engine),
            config.Shell.DriveHost, (text, asker) => { if (studio.MukanaQuestions.Endpoint is null) studio.GraphicsPlayout.OfferQuestion(GraphicsPlayoutService.QuestionFields(text, asker)); });
        show.FeedRows = new StudioOhgFeedRows(studio);
        show.Attach(bridge);
        studio.OhgShow = show;
    }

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
