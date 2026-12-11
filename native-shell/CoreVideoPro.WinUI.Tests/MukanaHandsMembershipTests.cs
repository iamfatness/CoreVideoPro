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

    [Fact]
    public void ReusedLastMembersAreFilteredThroughTheCurrentExcludedSet()
    {
        var excluded = new HashSet<string> { "zoom:1" };
        Assert.Equal(["zoom:2"], MukanaHandsMembership.Resolve(null, false, ["zoom:1", "zoom:2"], NoLinks, Cands, excluded));
    }

    [Fact]
    public void APinnedPersonWhoRaisesAHandIsListedOnceAsPinned()
    {
        var session = new MukanaHandsSession();
        session.Observe(new MukanaHands("q", [new MukanaHand("Bo Chen", 4, "", MukanaHandStatus.Active),
            new MukanaHand("Ann Lee", 3, "", MukanaHandStatus.Queued)]), true);
        var people = MukanaHandsMembership.Consider([new CoreVideoPro.WinUI.Models.PinnedPerson { Label = "Reader", DisplayName = "Bo Chen" }],
            session, null, NoLinks, Cands, NoExcluded, new HashSet<string> { "zoom:2" });
        Assert.Equal(["name:bochen", "pin:3"], people.Select(p => p.Key));
        Assert.Equal(MukanaWallReason.Pinned, people[0].Reason);
        Assert.True(people[0].Seated);                                    // a pinned host bypasses the host exclusion
        Assert.Equal(MukanaWallReason.AnsweredEarlier, people[1].Reason); // no current hands given: answered earlier
    }

    [Fact]
    public void ALeavingSceneDropsItsProgramHold()
    {
        var freeze = new TilesHandsFreeze();
        freeze.Members("s", true, ["zoom:1"], ["zoom:1", "zoom:2"]);
        Assert.Equal(["zoom:1"], freeze.Members("s", true, ["zoom:2"], ["zoom:1", "zoom:2"]));
        freeze.Members("s", false, [], []);
        Assert.Equal(["zoom:2"], freeze.Members("s", true, ["zoom:2"], ["zoom:1", "zoom:2"]));
    }

    [Fact]
    public async Task AChangeDuringASyncInFlightIsRetriedNotLost()
    {
        var tracker = new MukanaHandsSendTracker();
        tracker.MarkSent("p", ["zoom:1"]);
        var skipped = 0;
        var outcome = await tracker.ResyncIfNeededAsync("p", ["zoom:1", "zoom:2"],
            () => throw new MediaCoreSyncInFlightException(), () => skipped++, _ => { })!;
        Assert.Equal(SingleSendOutcome.SkippedForBackpressure, outcome);
        Assert.Equal(1, skipped);
        Assert.True(tracker.NeedsSend("p", ["zoom:1", "zoom:2"]));   // still pending: the retry will resend
        tracker.MarkSent("p", ["zoom:1", "zoom:2"]);                 // the retried sync built the wire
        Assert.Null(tracker.ResyncIfNeededAsync("p", ["zoom:1", "zoom:2"], () => Task.CompletedTask, () => { }, _ => { }));
    }

    [Fact]
    public void UiReadsCannotHideAChange()
    {
        var tracker = new MukanaHandsSendTracker();
        tracker.MarkSent("p", ["zoom:1"]);
        Assert.True(tracker.NeedsSend("p", ["zoom:2"]));
        Assert.True(tracker.NeedsSend("p", ["zoom:2"]));   // asking twice changes nothing
        tracker.Forget("p");
        Assert.False(tracker.NeedsSend("p", []));
    }
}
