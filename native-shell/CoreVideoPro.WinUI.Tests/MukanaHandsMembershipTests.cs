using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class MukanaHandsMembershipTests
{
    private static readonly IReadOnlyDictionary<int, string> NoLinks = new Dictionary<int, string>();
    private static readonly IReadOnlySet<string> NoExcluded = new HashSet<string>();
    private static readonly IReadOnlyList<MukanaHandCandidate> Cands = [new("zoom:1", "Ann Lee", true), new("zoom:2", "Bo Chen", true)];

    [Fact]
    public void NoHandsDataKeepsTheLastMembers()
    {
        string[] last = ["zoom:2"];
        Assert.Equal(last, MukanaHandsMembership.Resolve(null, false, last, NoLinks, Cands, NoExcluded));
        var hands = new MukanaHands("q", [new MukanaHand("Ann Lee", null, "", MukanaHandStatus.Queued)]);
        Assert.Equal(last, MukanaHandsMembership.Resolve(hands, false, last, NoLinks, Cands, NoExcluded));
        Assert.Equal(last, MukanaHandsMembership.Resolve(null, true, last, NoLinks, Cands, NoExcluded));
    }

    [Fact]
    public void EmptyHandsEmptiesTheWall()
    {
        var hands = new MukanaHands(null, []);
        Assert.Empty(MukanaHandsMembership.Resolve(hands, true, ["zoom:2"], NoLinks, Cands, NoExcluded));
    }

    [Fact]
    public void KnownHandsResolveThroughTheMatcher()
    {
        var hands = new MukanaHands("q", [new MukanaHand("Ann Lee", null, "", MukanaHandStatus.Queued)]);
        Assert.Equal(["zoom:1"], MukanaHandsMembership.Resolve(hands, true, [], NoLinks, Cands, NoExcluded));
    }
}
