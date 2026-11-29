using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>P1 final review I2: a toggle while the row's own Show is still pending means Hide once the Show settles, never a
/// second Show (the replayed entrance on Program).</summary>
public sealed partial class GraphicsPlayoutServiceTests
{
    [Fact]
    public async Task AToggleDuringAPendingShowHidesAfterTheShowAndNeverReplaysIt()
    {
        var (_, service) = await BuildWithDefaultPlaylist();
        var row = service.Playlist.First(r => r.Kind != GraphicsPlaylistRow.Guest && !r.IsNonInstance && !r.HasVariants && r.TemplateId.Length > 0);
        var id = GraphicsPlayoutService.InstanceIdFor(row.Id, "");
        var preparing = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        _heldDelays[TimeSpan.FromMilliseconds(50)] = preparing;
        _holdCueInstance = id;

        var show = service.PlayInAsync(GraphicsPlayoutService.EntryFor(row));
        await _heldCueReached.Task.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.Equal([id], service.ShowsPending(row.Id));
        Assert.Empty(service.Strip.OnProgram); // the strip can't tell the toggle the row is coming up

        var hide = service.HideAfterShowAsync(row.Id, service.ShowsPending(row.Id));
        Assert.False(hide.IsCompleted);
        // A third press while the hide is queued is refused on the row, not a second Show.
        var third = await service.HideAfterShowAsync(row.Id, service.ShowsPending(row.Id));
        Assert.False(third.Accepted);
        Assert.Contains("still changing", third.Reason);

        _holdCueInstance = null;
        _state = _state with { Instances = _state.Instances.Select(i => i.InstanceId == id ? i with { CuePending = false } : i).ToArray() };
        preparing.SetResult();
        Assert.True((await show.WaitAsync(TimeSpan.FromSeconds(5))).Accepted);
        var hidden = await hide.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.True(hidden.Accepted, hidden.Reason);

        var triggers = Bodies("graphics.instance.trigger").Select(b => b.GetProperty("action").GetString()).ToArray();
        Assert.Equal(["show", "hide"], triggers);
        Assert.Equal(0, _state.Instances.Single(i => i.InstanceId == id).ProgramRevision);
        Assert.Empty(service.ShowsPending(row.Id));
    }
}
