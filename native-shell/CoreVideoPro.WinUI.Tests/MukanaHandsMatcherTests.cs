using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class MukanaHandsMatcherTests
{
    private static MukanaHand H(string name, int? pin, MukanaHandStatus s = MukanaHandStatus.Raised)
        => new(name, pin, "", s);

    private static MukanaHandCandidate C(string id, string name, bool video = true) => new(id, name, video);

    private static readonly IReadOnlyDictionary<int, string> NoLinks = new Dictionary<int, string>();
    private static readonly IReadOnlySet<string> NoExcluded = new HashSet<string>();

    [Fact]
    public void AnyStatusMatchesActiveAndCalled()
    {
        var hands = new[]
        {
            H("A One", 1, MukanaHandStatus.Active), H("Q Two", 2, MukanaHandStatus.Queued),
            H("C Three", 3, MukanaHandStatus.Called), H("R Four", 4, MukanaHandStatus.Raised),
        };
        var cands = new[] { C("zoom:1", "A One"), C("zoom:2", "Q Two"), C("zoom:3", "C Three"), C("zoom:4", "R Four") };
        var rows = MukanaHandsMatcher.Match(hands, NoLinks, cands, NoExcluded, anyStatus: true);
        Assert.Equal(new[] { 1, 2, 3, 4 }, rows.Select(r => r.Hand.Pin!.Value).ToArray());
    }

    [Fact]
    public void DefaultStillRaisedQueuedOnly()
    {
        var hands = new[] { H("A One", 1, MukanaHandStatus.Active), H("C Three", 3, MukanaHandStatus.Called) };
        var cands = new[] { C("zoom:1", "A One"), C("zoom:3", "C Three") };
        Assert.Empty(MukanaHandsMatcher.Match(hands, NoLinks, cands, NoExcluded));
    }

    [Fact]
    public void OnlyRaisedAndQueuedHandsCount()
    {
        var hands = new[]
        {
            H("A One", 1, MukanaHandStatus.Active), H("Q Two", 2, MukanaHandStatus.Queued),
            H("C Three", 3, MukanaHandStatus.Called), H("R Four", 4, MukanaHandStatus.Raised),
        };
        var cands = new[] { C("zoom:1", "A One"), C("zoom:2", "Q Two"), C("zoom:3", "C Three"), C("zoom:4", "R Four") };
        var rows = MukanaHandsMatcher.Match(hands, NoLinks, cands, NoExcluded);
        Assert.Equal(new[] { 2, 4 }, rows.Select(r => r.Hand.Pin!.Value).ToArray());
    }

    [Fact]
    public void LinkBeatsNumberBeatsName()
    {
        var links = new Dictionary<int, string> { [1180] = "capture:edge-3" };
        var cands = new[] { C("zoom:9", "Andy Carluccio #1180"), C("capture:edge-3", "Edge 3") };
        var rows = MukanaHandsMatcher.Match(new[] { H("Andy Carluccio", 1180) }, links, cands, NoExcluded);
        var r = Assert.Single(rows);
        Assert.Equal(MukanaMatchKind.Linked, r.Kind);
        Assert.Equal("capture:edge-3", r.SourceId);
    }

    [Fact]
    public void NumberInNameMatchesWholeNumbersOnly()
    {
        var cands = new[] { C("zoom:1", "Guy 1062"), C("zoom:2", "John 10620") };
        var r = Assert.Single(MukanaHandsMatcher.Match(new[] { H("Someone Else", 1062) }, NoLinks, cands, NoExcluded));
        Assert.Equal(MukanaMatchKind.NumberInName, r.Kind);
        Assert.Equal("zoom:1", r.SourceId);
    }

    [Fact]
    public void NumberInNameNeedsExactlyOneCandidateElseFallsToName()
    {
        var cands = new[] { C("zoom:1", "Guy 1062"), C("zoom:2", "Gal 1062"), C("zoom:3", "Ann Lee") };
        var r = Assert.Single(MukanaHandsMatcher.Match(new[] { H("Ann Lee", 1062) }, NoLinks, cands, NoExcluded));
        Assert.Equal(MukanaMatchKind.NameGuess, r.Kind);
        Assert.Equal("zoom:3", r.SourceId);
    }

    [Fact]
    public void NullPinOnlyNameMatches()
    {
        var cands = new[] { C("zoom:1", "Ann Lee") };
        var r = Assert.Single(MukanaHandsMatcher.Match(new[] { H("Ann Lee", null) }, NoLinks, cands, NoExcluded));
        Assert.Equal(MukanaMatchKind.NameGuess, r.Kind);
    }

    [Theory]
    [InlineData("André Doelle", "andre doelle")]
    [InlineData("J.J. Mc Kenna", "JJ McKenna")]
    public void NameGuessFoldsAccentsAndPunctuation(string hand, string cand)
    {
        var r = Assert.Single(MukanaHandsMatcher.Match(new[] { H(hand, 5) }, NoLinks, new[] { C("zoom:1", cand) }, NoExcluded));
        Assert.Equal(MukanaMatchKind.NameGuess, r.Kind);
        Assert.Equal("zoom:1", r.SourceId);
    }

    [Fact]
    public void NormalizeNameDropsTrailingNumber()
    {
        Assert.Equal("jjmckenna", MukanaHandsMatcher.NormalizeName("J.J. Mc Kenna"));
        Assert.Equal("jjmckenna", MukanaHandsMatcher.NormalizeName("JJ McKenna #12"));
    }

    [Fact]
    public void TwoInputsWithTheSameNameAreNeverGuessed()
    {
        var cands = new[] { C("zoom:1", "Robert Green"), C("zoom:2", "Robert Green") };
        var r = Assert.Single(MukanaHandsMatcher.Match(new[] { H("Robert Green", 7) }, NoLinks, cands, NoExcluded));
        Assert.Equal(MukanaMatchKind.Unmatched, r.Kind);
        Assert.Null(r.SourceId);
    }

    [Fact]
    public void OnePersonWithSeveralHandsGetsOneTile()
    {
        var hands = new[] { H("J.J. Mc Kenna", 1383, MukanaHandStatus.Queued), H("J.J. Mc Kenna", 1022, MukanaHandStatus.Queued) };
        var rows = MukanaHandsMatcher.Match(hands, NoLinks, new[] { C("zoom:1", "JJ McKenna") }, NoExcluded);
        Assert.Single(rows);
        Assert.Single(MukanaHandsMatcher.Members(rows));
    }

    [Fact]
    public void UnmatchedRowsAreNeverDeduplicated()
    {
        var hands = new[] { H("Nobody", 1), H("Nobody", 2) };
        Assert.Equal(2, MukanaHandsMatcher.Match(hands, NoLinks, Array.Empty<MukanaHandCandidate>(), NoExcluded).Count);
    }

    [Fact]
    public void MatchedButNoVideoIsNotAMember()
    {
        var rows = MukanaHandsMatcher.Match(new[] { H("Ann Lee", 1) }, NoLinks, new[] { C("zoom:1", "Ann Lee", false) }, NoExcluded);
        Assert.Equal(MukanaMatchKind.NoVideo, Assert.Single(rows).Kind);
        Assert.Empty(MukanaHandsMatcher.Members(rows));
    }

    [Fact]
    public void ExcludedPeopleNeverBecomeMembers()
    {
        var rows = MukanaHandsMatcher.Match(new[] { H("Ann Lee", 1) }, NoLinks, new[] { C("zoom:1", "Ann Lee") },
            new HashSet<string> { "zoom:1" });
        Assert.Equal(MukanaMatchKind.Excluded, Assert.Single(rows).Kind);
        Assert.Empty(MukanaHandsMatcher.Members(rows));
    }

    [Fact]
    public void StaleLinkFallsThrough()
    {
        var links = new Dictionary<int, string> { [1] = "zoom:gone" };
        var r = Assert.Single(MukanaHandsMatcher.Match(new[] { H("Ann Lee", 1) }, links, new[] { C("zoom:1", "Ann Lee") }, NoExcluded));
        Assert.Equal(MukanaMatchKind.NameGuess, r.Kind);
        Assert.Equal("zoom:1", r.SourceId);
    }

    [Fact]
    public void NameGuessRefusedWhenTheInputCarriesADifferentNumber()
    {
        var r = Assert.Single(MukanaHandsMatcher.Match(new[] { H("Ann Lee", 1062) }, NoLinks, new[] { C("zoom:1", "Ann Lee #999") }, NoExcluded));
        Assert.Equal(MukanaMatchKind.Unmatched, r.Kind);
        Assert.Null(r.SourceId);
        // No pin, or no number on the candidate: unchanged.
        Assert.Equal(MukanaMatchKind.NameGuess, Assert.Single(MukanaHandsMatcher.Match(new[] { H("Ann Lee", null) }, NoLinks, new[] { C("zoom:1", "Ann Lee #999") }, NoExcluded)).Kind);
        Assert.Equal(MukanaMatchKind.NameGuess, Assert.Single(MukanaHandsMatcher.Match(new[] { H("Ann Lee", 1062) }, NoLinks, new[] { C("zoom:1", "Ann Lee") }, NoExcluded)).Kind);
    }

    [Fact]
    public void DuplicateAfterAnExcludedFirstRowIsDropped()
    {
        var hands = new[] { H("Ann Lee", 1), H("Ann Lee", 2) };
        var rows = MukanaHandsMatcher.Match(hands, NoLinks, new[] { C("zoom:1", "Ann Lee") }, new HashSet<string> { "zoom:1" });
        Assert.Equal(MukanaMatchKind.Excluded, Assert.Single(rows).Kind);
    }

    [Fact]
    public void NumberMatchBeatsAConflictingNameMatch()
    {
        var cands = new[] { C("zoom:1", "Guy 1062"), C("zoom:2", "Ann Lee") };
        var r = Assert.Single(MukanaHandsMatcher.Match(new[] { H("Ann Lee", 1062) }, NoLinks, cands, NoExcluded));
        Assert.Equal(MukanaMatchKind.NumberInName, r.Kind);
        Assert.Equal("zoom:1", r.SourceId);
    }

    [Fact]
    public void NullCandidateNameIsTolerated()
    {
        var cands = new[] { new MukanaHandCandidate("zoom:1", null!, true), C("zoom:2", "Ann Lee") };
        var r = Assert.Single(MukanaHandsMatcher.Match(new[] { H("Ann Lee", 5) }, NoLinks, cands, NoExcluded));
        Assert.Equal("zoom:2", r.SourceId);
    }
}
