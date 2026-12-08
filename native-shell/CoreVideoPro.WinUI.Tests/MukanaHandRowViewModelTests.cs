using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class MukanaHandRowViewModelTests
{
    private static MukanaHandRowViewModel Row(MukanaMatchKind kind, MukanaHandStatus status = MukanaHandStatus.Raised, int? pin = 1180, string? sourceName = null) =>
        new(new MukanaHandMatch(new MukanaHand("Ada Lovelace", pin, "Lagos", status), kind, sourceName is null ? null : "zoom:7"), sourceName);

    [Theory]
    [InlineData(MukanaMatchKind.Linked, "✓ Linked")]
    [InlineData(MukanaMatchKind.NumberInName, "# Number")]
    [InlineData(MukanaMatchKind.NameGuess, "≈ Guess")]
    [InlineData(MukanaMatchKind.Unmatched, "Unmatched")]
    [InlineData(MukanaMatchKind.NoVideo, "No video")]
    public void BadgeTextPerKind(MukanaMatchKind kind, string badge) => Assert.Equal(badge, Row(kind).BadgeText);

    [Fact]
    public void ExcludedHasABadge() => Assert.False(string.IsNullOrWhiteSpace(Row(MukanaMatchKind.Excluded).BadgeText));

    [Fact]
    public void NumberAndText()
    {
        var row = Row(MukanaMatchKind.Linked);
        Assert.Equal("#1180", row.NumberText);
        Assert.Equal("Ada Lovelace", row.Name);
        Assert.Equal("Lagos", row.Location);
    }

    [Fact]
    public void NoPinGivesEmptyNumberAndCannotLink() 
    {
        var row = Row(MukanaMatchKind.Unmatched, pin: null);
        Assert.Equal("", row.NumberText);
        Assert.False(row.CanLink);
    }

    [Theory]
    [InlineData(MukanaHandStatus.Queued, "Queued")]
    [InlineData(MukanaHandStatus.Raised, "Raised")]
    public void StatusText(MukanaHandStatus status, string text) => Assert.Equal(text, Row(MukanaMatchKind.Unmatched, status).StatusText);

    [Fact]
    public void OnlyNameGuessIsGuess()
    {
        foreach (var kind in Enum.GetValues<MukanaMatchKind>())
            Assert.Equal(kind == MukanaMatchKind.NameGuess, Row(kind).IsGuess);
    }

    [Fact]
    public void OnlyLinkedCanUnlink()
    {
        foreach (var kind in Enum.GetValues<MukanaMatchKind>())
            Assert.Equal(kind == MukanaMatchKind.Linked, Row(kind).CanUnlink);
    }

    [Fact]
    public void MatchedNameCarriesThrough() =>
        Assert.Equal("Ada on cam", Row(MukanaMatchKind.NameGuess, sourceName: "Ada on cam").MatchedName);
}

public sealed class MukanaHandsHeaderTests
{
    [Fact]
    public void FrozenWinsOverEverything() =>
        Assert.Equal("Frozen while on Program", MukanaHandsHeader.Text(true, true, "Live", false, false, 3, 2));

    [Fact]
    public void PausedShowsStatus() =>
        Assert.Equal("Mukana hands paused: Reconnecting", MukanaHandsHeader.Text(false, true, "Reconnecting", false, false, 0, 0));

    [Fact]
    public void PollingNeedsLiveConnection() =>
        Assert.Equal("Raised hands need the live connection", MukanaHandsHeader.Text(false, true, "ok", true, false, 1, 1));

    [Fact]
    public void NoEndpointAsksToConnect() =>
        Assert.Equal("Connect Mukana (MukanaAPI) to use raised hands.", MukanaHandsHeader.Text(false, false, "", false, false, 0, 0));

    [Fact]
    public void CountsWhenHealthy() =>
        Assert.Equal("4 hands · 3 on the wall", MukanaHandsHeader.Text(false, true, "ok", true, true, 4, 3));

    [Fact]
    public void ALegacyQuestionFeedAsksToConnectMukanaApi()
    {
        var dir = Directory.CreateTempSubdirectory("mukana-header-");
        try
        {
            using var source = new MukanaQuestionSource(_ => { }, () => { });
            source.Load(dir.FullName);
            // A legacy (hoka PHP) question feed has an endpoint but can never carry hands. Nothing listens on port 9.
            source.Connect("http://127.0.0.1:9/phpsdk/php-panel-rest.php?event=officehours&req=question");
            Assert.NotNull(source.Endpoint);
            Assert.False(source.IsApi);
            Assert.Equal("Connect Mukana (MukanaAPI) to use raised hands.", MukanaHandsHeaderText.Compose(false, source, 0, 0));
        }
        finally { dir.Delete(true); }
    }

    [Fact]
    public void AMukanaApiServerThatIsNotLiveReadsPaused()
    {
        var dir = Directory.CreateTempSubdirectory("mukana-header-");
        try
        {
            using var source = new MukanaQuestionSource(_ => { }, () => { });
            source.Load(dir.FullName);
            source.Connect("http://127.0.0.1:9/");
            Assert.True(source.IsApi);
            Assert.StartsWith("Mukana hands paused: ", MukanaHandsHeaderText.Compose(false, source, 0, 0));
        }
        finally { dir.Delete(true); }
    }

    private static IReadOnlyList<MukanaHandMatch> Matches(int count) =>
        Enumerable.Range(1, count).Select(i => new MukanaHandMatch(new MukanaHand("P" + i, i, "", MukanaHandStatus.Raised), MukanaMatchKind.Linked, "zoom:" + i)).ToList();

    [Fact]
    public void WallCountAppliesMaxTilesCap()
    {
        var settings = new CoreVideoPro.WinUI.Models.DynamicGallerySettings { MembershipMode = "mukana-hands", MaxTiles = 9 };
        var matches = Matches(12);
        var wall = MukanaHandsHeader.WallCount(settings, matches, [], null);
        Assert.Equal("12 hands · 9 on the wall", MukanaHandsHeader.Text(false, true, "ok", true, true, matches.Count, wall));
    }

    [Fact]
    public void WallCountAppliesExcludedSources()
    {
        var settings = new CoreVideoPro.WinUI.Models.DynamicGallerySettings { MembershipMode = "mukana-hands", MaxTiles = 9, ExcludedSourceIds = ["capture:1", "capture:2"] };
        var matches = Enumerable.Range(1, 5).Select(i => new MukanaHandMatch(new MukanaHand("P" + i, i, "", MukanaHandStatus.Raised), MukanaMatchKind.Linked, "capture:" + i)).ToList();
        Assert.Equal(3, MukanaHandsHeader.WallCount(settings, matches, [], null));
    }
}
