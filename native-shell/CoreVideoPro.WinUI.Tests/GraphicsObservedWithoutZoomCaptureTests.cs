using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// P4 final review I1: graphics state (the strip, ON AIR / armed, Companion and OSC tally, the Tile names sync and its retry, tied-row
/// arming, the migrations) must be observed on EVERY snapshot. It used to be observed only after the Zoom-capture gate in
/// <c>ApplySnapshotChanged</c>, so with Engine off (local cameras or NDI only) the rail chip stayed ON AIR after the core reported every
/// plate undrawn. StudioViewModel cannot be constructed in a unit test, so this pins the source the way NdiStatusSendersResetTests does;
/// the playout side of the same path (a snapshot whose plates turn undrawn moves them from On Program to Armed) is
/// GraphicsPlayoutTileNamesTests.ArmedPlatesAreNotOnProgramForTally.
/// </summary>
public sealed class GraphicsObservedWithoutZoomCaptureTests
{
    [Fact]
    public void GraphicsAreObservedOnEverySnapshotZoomCaptureOrNot()
    {
        var studio = File.ReadAllText(FindRepoFile(Path.Combine("native-shell", "CoreVideoPro.WinUI", "ViewModels", "StudioViewModel.cs")));
        var apply = Body(studio, "private void ApplySnapshotChanged(NativeMediaCoreStateSnapshot snapshot)", "private LiveProductionSync.LiveProductionSyncContext BuildLiveProductionContext()");
        // Capture off: the early-return branch observes graphics before it returns.
        var gated = Body(apply, "if (!ZoomCaptureSubscribed)", "return;");
        Assert.Contains("ObserveGraphicsState(snapshot.Graphics);", gated);
        // Capture on: the tail still observes them, after the roster patch (Tile names reads this snapshot's people).
        var tail = Body(studio, "private void ApplyGraphicsAndCaptionStateFromSnapshot(NativeMediaCoreStateSnapshot snapshot)", "private void ApplyProductionReadoutsFromSnapshot(");
        Assert.Contains("ObserveGraphicsState(snapshot.Graphics);", tail);
        var patch = apply.IndexOf("ApplyLiveProductionPatch(patch);", StringComparison.Ordinal);
        var graphics = apply.IndexOf("ApplyGraphicsAndCaptionStateFromSnapshot(snapshot);", StringComparison.Ordinal);
        Assert.True(patch >= 0 && graphics > patch, "the capture-on tail observes graphics after the roster patch");
        // Exactly these two observation sites: each snapshot is observed once on either path.
        Assert.Equal(2, Count(studio, "ObserveGraphicsState(snapshot.Graphics);"));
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
