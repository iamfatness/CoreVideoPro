using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Pack motion style (#1420 Task 10): the rail names the row's pack on its instance, the same way it sends <c>palette</c>.</summary>
public sealed partial class GraphicsPlayoutServiceTests
{
    private const string BlankDesignId = "design-blank-a1b2c3";

    private void AddMotionPacks() => _state = _state with { Templates = [.. _state.Templates,
        GraphicsMotionStyleChoiceTests.PackLook("studio-hour-lower-third", "studio-hour", "Studio Hour"),
        GraphicsMotionStyleChoiceTests.PackLook("studio-hour-tile-name", "studio-hour", "Studio Hour", "tile-name", "full"),
        GraphicsMotionStyleChoiceTests.PackLook("studio-hour-tile-name-compact", "studio-hour", "Studio Hour", "tile-name", "compact"),
        GraphicsMotionStyleChoiceTests.PackLook("news-signal-lower-third", "news-signal", "News: Signal"),
        GraphicsMotionStyleChoiceTests.PackLook("news-signal-tile-name", "news-signal", "News: Signal", "tile-name", "full"),
        GraphicsMotionStyleChoiceTests.PackLook("news-signal-tile-name-compact", "news-signal", "News: Signal", "tile-name", "compact"),
        GraphicsMotionStyleChoiceTests.Design(BlankDesignId, null)] };

    private static GraphicsPlaylistRow GuestOn(string id, string templateId) =>
        new() { Id = id, Kind = GraphicsPlaylistRow.Guest, Name = id, TemplateId = templateId, TemplateVersion = 1 };

    [Fact] public async Task PlayoutCreateCarriesMotionStyleAndUpdateNoticesItsChange()
    {
        AddMotionPacks();
        var design = new GraphicsPlaylistRow { Id = "headline", Kind = GraphicsPlaylistRow.Title, Name = "Headline", TemplateId = BlankDesignId, TemplateVersion = 1 };
        var (library, service) = Build();
        Assert.True(await library.SavePlaylistAsync([GuestOn("a", "studio-hour-lower-third"), GuestOn("b", "studio-hour-lower-third"), design]), library.Status);

        // A pack look names its own pack, a blank design the show's (Studio Hour here), with its own layered motion.
        Assert.True((await service.EnsureInstanceAsync(GraphicsPlayoutService.EntryFor(library.Document.Playlist[0]))).Accepted);
        Assert.Equal("studio-hour", Bodies("graphics.instance.create").Single().GetProperty("motionStyle").GetString());
        var entry = GraphicsPlayoutService.EntryFor(design);
        Assert.True((await service.EnsureInstanceAsync(entry)).Accepted);
        var created = Bodies("graphics.instance.create").Last();
        Assert.Equal("studio-hour", created.GetProperty("motionStyle").GetString());
        Assert.Equal("own", created.GetProperty("animations").GetProperty("layers").GetString());

        // T9-c1: the core reports a styled revision's in/out as none. That is what was sent, not a change: no update.
        ClearCommands();
        Assert.True((await service.EnsureInstanceAsync(entry)).Accepted);
        Assert.Empty(Bodies("graphics.instance.update"));

        // The show moves to News: the design's style changes, and the cue update carries it with the motion.
        Assert.True(await library.SavePlaylistAsync([GuestOn("a", "news-signal-lower-third"), GuestOn("b", "news-signal-lower-third"), design]), library.Status);
        Assert.True((await service.EnsureInstanceAsync(entry)).Accepted);
        var update = Assert.Single(Bodies("graphics.instance.update"));
        Assert.Equal("news-signal", update.GetProperty("motionStyle").GetString());
        Assert.Equal("own", update.GetProperty("animations").GetProperty("layers").GetString());

        // A row with no show pack and a curated look send null: no style.
        ClearCommands();
        Assert.True(await library.SavePlaylistAsync([design]), library.Status);
        Assert.True((await service.EnsureInstanceAsync(entry)).Accepted);
        Assert.Equal(JsonValueKind.Null, Assert.Single(Bodies("graphics.instance.update")).GetProperty("motionStyle").ValueKind);
    }

    [Fact] public async Task ACuratedRowSendsNoMotionStyleKey()
    {
        var (library, service) = await BuildWithDefaultPlaylist();
        Assert.True((await service.EnsureInstanceAsync(GraphicsPlayoutService.EntryFor(library.Document.Playlist[1]))).Accepted);
        Assert.False(Bodies("graphics.instance.create").Single().TryGetProperty("motionStyle", out _));
    }
}
