using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1577: the A1 media strip says why its clip is silent, from the core's <c>mediaSources[].audioStatus</c>.</summary>
public sealed class MediaAudioStripStatusTests
{
    private static NativeMediaCoreMediaSource Clip(string assetId, string? audioStatus, bool onProgram = true, bool onPreview = false,
        string prefix = "media:") => new()
        {
            SourceId = prefix + assetId,
            MediaAssetId = assetId,
            State = onProgram ? "live" : "cued",
            OnProgram = onProgram,
            OnPreview = onPreview,
            AudioStatus = audioStatus,
        };

    [Theory]
    [InlineData("none", "No audio")]
    [InlineData("converting", "Converting audio")]
    [InlineData("unavailable", "Audio unavailable")]
    [InlineData("ok", "")]
    [InlineData("unknown", "")]
    [InlineData(null, "")]
    public void LabelsAreShortStatusValues(string? status, string label) =>
        Assert.Equal(label, MediaAudioStripStatus.Label(status));

    [Fact]
    public void TheMediaStripReadsTheClipOnProgram()
    {
        IReadOnlyList<NativeMediaCoreMediaSource> sources = [Clip("intro", "converting"), Clip("next", "ok", onProgram: false, onPreview: true)];
        Assert.Equal("converting", MediaAudioStripStatus.ForStrip("media", sources));
    }

    [Fact]
    public void WithNothingOnProgramTheCuedClipSpeaks()
    {
        IReadOnlyList<NativeMediaCoreMediaSource> sources = [Clip("cued", "unavailable", onProgram: false, onPreview: true)];
        Assert.Equal("unavailable", MediaAudioStripStatus.ForStrip("media", sources));
    }

    [Fact]
    public void ASilentClipBesideAnAudibleOneSaysNothing()
    {
        IReadOnlyList<NativeMediaCoreMediaSource> sources = [Clip("backdrop", "none"), Clip("song", "ok")];
        Assert.Null(MediaAudioStripStatus.ForStrip("media", sources));
        IReadOnlyList<NativeMediaCoreMediaSource> onlySilent = [Clip("backdrop", "none")];
        Assert.Equal("none", MediaAudioStripStatus.ForStrip("media", onlySilent));
    }

    [Fact]
    public void TheWorstStatusWins()
    {
        IReadOnlyList<NativeMediaCoreMediaSource> sources = [Clip("a", "converting"), Clip("b", "unavailable"), Clip("c", "none")];
        Assert.Equal("unavailable", MediaAudioStripStatus.ForStrip("media", sources));
    }

    [Fact]
    public void BackgroundsOtherStripsAndOldCoresSayNothing()
    {
        IReadOnlyList<NativeMediaCoreMediaSource> background = [Clip("bg", "unavailable", prefix: "background:")];
        Assert.Null(MediaAudioStripStatus.ForStrip("media", background));
        IReadOnlyList<NativeMediaCoreMediaSource> clip = [Clip("intro", "unavailable")];
        Assert.Null(MediaAudioStripStatus.ForStrip("zoom-123", clip));
        IReadOnlyList<NativeMediaCoreMediaSource> oldCore = [Clip("intro", null)];
        Assert.Null(MediaAudioStripStatus.ForStrip("media", oldCore));
        Assert.Null(MediaAudioStripStatus.ForStrip("media", []));
    }

    [Fact]
    public void AClipWithItsOwnStripIsReadThere()
    {
        IReadOnlyList<NativeMediaCoreMediaSource> sources = [Clip("intro", "converting")];
        Assert.Equal("converting", MediaAudioStripStatus.ForStrip("media:intro", sources));
        Assert.Null(MediaAudioStripStatus.ForStrip("media:other", sources));
    }

    [Fact]
    public void ApplyWritesTheRowsInPlaceAndReportsAChange()
    {
        var media = new AudioParticipantRow { Id = "media", Name = "Media" };
        var guest = new AudioParticipantRow { Id = "zoom-1", Name = "Guest" };
        var rows = new List<AudioParticipantRow> { media, guest };
        IReadOnlyList<NativeMediaCoreMediaSource> converting = [Clip("intro", "converting")];

        Assert.True(MediaAudioStripStatus.Apply(rows, converting));
        Assert.Equal("Converting audio", media.AudioStatusLabel);
        Assert.True(media.HasAudioStatus);
        Assert.Equal("", guest.AudioStatusLabel);
        Assert.False(guest.HasAudioStatus);
        Assert.False(MediaAudioStripStatus.Apply(rows, converting));

        IReadOnlyList<NativeMediaCoreMediaSource> ready = [Clip("intro", "ok")];
        Assert.True(MediaAudioStripStatus.Apply(rows, ready));
        Assert.Equal("", media.AudioStatusLabel);
        Assert.False(media.HasAudioStatus);
    }
}
