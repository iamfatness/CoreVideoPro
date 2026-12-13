using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// Final review I1 and Minor 4 for the Mukana hands wall. StudioViewModel cannot be constructed in a unit test, so this pins
/// the source the way GraphicsObservedWithoutZoomCaptureTests does; the behaviour of the seam is MukanaHandsWallTests.
/// I1: only SyncActiveSceneAsync (the path that sends the Preview wall to the compositor) records what Preview was sent,
/// after BuildSyncCommands; BuildProductionSyncContext also feeds the 500 ms spine and the probe, so it must record nothing.
/// Minor 4: a link change must not rebuild the hands repeater inline inside the Unlink button's own Click (0xc000027b, #889).
/// </summary>
public sealed class MukanaHandsSyncSeamSourceTests
{
    private static readonly string ViewModels = Path.Combine("native-shell", "CoreVideoPro.WinUI", "ViewModels");

    [Fact]
    public void OnlyTheProductionSyncRecordsWhatPreviewWasSent()
    {
        var studio = File.ReadAllText(FindRepoFile(Path.Combine(ViewModels, "StudioViewModel.cs")));
        var context = Body(studio, "private MediaCoreProductionSyncContext BuildProductionSyncContext()", "private MediaCoreSceneRouteWire BuildSceneRouteWire(");
        Assert.DoesNotContain("RecordSentMukanaHands", context);
        Assert.DoesNotContain("TrackMukanaHandsSend", context);

        var sync = Body(studio, "private async Task<NativeMediaCoreStateSnapshot> SyncActiveSceneAsync(", "internal MediaCoreProductionSyncContext BuildProductionSyncContextForProbe()");
        var commands = sync.IndexOf("MediaCoreCommandBuilder.BuildSyncCommands(context)", StringComparison.Ordinal);
        var track = sync.IndexOf("TrackMukanaHandsSend(context, _bridge.SyncWithStopIntentAsync(", StringComparison.Ordinal);
        Assert.True(commands >= 0 && track > commands, "the send is tracked after the commands are built, around the bridge send");
        Assert.Equal(1, Count(studio, "TrackMukanaHandsSend("));
        Assert.Equal(0, Count(studio, "RecordSentMukanaHands("));
    }

    [Fact]
    public void ALinkChangeRefreshesThePanelThroughALowPriorityEnqueue()
    {
        var hands = File.ReadAllText(FindRepoFile(Path.Combine(ViewModels, "StudioViewModel.MukanaHands.cs")));
        // Two subscribers since #1425: the hands panel and the on-air names. Both defer; neither runs inline in the click.
        var changed = hands.Split('\n').Where(line => line.Contains("_panelistLinks.Changed +=", StringComparison.Ordinal)).ToList();
        Assert.Equal(2, changed.Count);
        Assert.All(changed, line => Assert.DoesNotContain("RunOnUiThread", line));
        Assert.Single(changed, line => line.Contains("DeferMukanaHandsChanged", StringComparison.Ordinal));
        Assert.Single(changed, line => line.Contains("DeferMukanaNamesChanged", StringComparison.Ordinal));
        var deferred = Body(hands, "private void DeferMukanaHandsChanged()", "private void OnMukanaHandsChanged()");
        Assert.Contains("UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low", deferred);
        var names = File.ReadAllText(FindRepoFile(Path.Combine(ViewModels, "StudioViewModel.MukanaNames.cs")));
        var namesDeferred = Body(names, "private void DeferMukanaNamesChanged()", "private bool _mukanaNamesResolveQueued;");
        Assert.Contains("UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low", namesDeferred);
    }

    private static int Count(string source, string needle)
    {
        var count = 0;
        for (var at = source.IndexOf(needle, StringComparison.Ordinal); at >= 0; at = source.IndexOf(needle, at + needle.Length, StringComparison.Ordinal)) count++;
        return count;
    }

    private static string Body(string source, string declaration, string endMarker)
    {
        var start = source.IndexOf(declaration, StringComparison.Ordinal);
        Assert.True(start >= 0, $"'{declaration}' not found");
        var end = source.IndexOf(endMarker, start, StringComparison.Ordinal);
        Assert.True(end >= 0, $"'{endMarker}' not found after '{declaration}'");
        return source[start..end];
    }

    private static string FindRepoFile(string relativePath)
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            var candidate = Path.Combine(dir.FullName, relativePath);
            if (File.Exists(candidate)) return candidate;
        }
        throw new FileNotFoundException($"Could not locate {relativePath} above {AppContext.BaseDirectory}.");
    }
}
