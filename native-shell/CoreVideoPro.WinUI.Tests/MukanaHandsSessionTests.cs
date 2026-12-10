using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class MukanaHandsSessionTests
{
    private DateTimeOffset _t = new(2026, 12, 10, 12, 0, 0, TimeSpan.Zero);
    private MukanaHandsSession New() => new(() => _t);
    private static MukanaHand H(string name, int? pin, MukanaHandStatus s = MukanaHandStatus.Raised) => new(name, pin, "", s);
    private static MukanaHands Q(string? id, params MukanaHand[] hs) => new(id, hs);
    private static string[] Keys(MukanaHandsSession s) => s.Seen.Select(p => p.Key).ToArray();

    [Fact]
    public void AnyStatusHandJoinsSeen()
    {
        var s = New();
        s.Observe(Q("q1", H("A", 1, MukanaHandStatus.Queued), H("B", 2, MukanaHandStatus.Active),
            H("C", 3, MukanaHandStatus.Called), H("D", 4, MukanaHandStatus.Raised), H("E", 5, MukanaHandStatus.Unknown)), true);
        Assert.Equal(new[] { "pin:1", "pin:2", "pin:3", "pin:4", "pin:5" }, Keys(s));
    }

    [Fact]
    public void HandDeletedStaysSeen()
    {
        var s = New();
        s.Observe(Q("q1", H("A", 1, MukanaHandStatus.Queued)), true);
        s.Observe(Q("q1", H("A", 1, MukanaHandStatus.Active)), true);
        s.Observe(Q("q1", H("A", 1, MukanaHandStatus.Called)), true);
        s.Observe(Q("q1"), true);
        Assert.Equal(new[] { "pin:1" }, Keys(s));
    }

    [Fact]
    public void RequeueDoesNotDuplicate()
    {
        var s = New();
        s.Observe(Q("q1", H("A", 1, MukanaHandStatus.Called)), true);
        s.Observe(Q("q1", H("A", 1, MukanaHandStatus.Queued)), true);
        Assert.Single(s.Seen);
    }

    [Fact]
    public void NewQuestionIdClearsSeenAndRemoved_KeepsAdded()
    {
        var s = New();
        s.Observe(Q("q1", H("A", 1)), true);
        s.Add("Guest Z");
        s.Remove("pin:1");
        Assert.True(s.IsRemoved("pin:1"));
        s.Observe(Q("q2", H("B", 2)), true);
        Assert.Equal("q2", s.QuestionId);
        Assert.Equal(new[] { "pin:2" }, Keys(s));
        Assert.False(s.IsRemoved("pin:1"));
        Assert.Equal(new[] { "name:guestz" }, s.Added.ToArray());
    }

    [Fact]
    public void NullFlickerUnder5sKeepsSeen()
    {
        var s = New();
        s.Observe(Q("q1", H("A", 1)), true);
        s.Observe(Q(null), true);
        _t += TimeSpan.FromSeconds(1);
        s.Observe(Q("q1", H("A", 1)), true);
        _t += TimeSpan.FromSeconds(10);
        s.Observe(Q("q1", H("A", 1)), true);
        Assert.Equal(new[] { "pin:1" }, Keys(s));
        Assert.Equal("q1", s.QuestionId);
    }

    [Fact]
    public void NullFor5sClears()
    {
        var s = New();
        s.Observe(Q("q1", H("A", 1)), true);
        s.Observe(Q(null), true);
        _t += TimeSpan.FromSeconds(4.9);
        s.Observe(Q(null), true);
        Assert.Single(s.Seen);
        _t += TimeSpan.FromSeconds(0.2);
        s.Observe(Q(null), true);
        Assert.Empty(s.Seen);
        Assert.Null(s.QuestionId);
    }

    [Fact]
    public void NotLiveNeverClears()
    {
        var s = New();
        s.Observe(Q("q1", H("A", 1)), true);
        s.Observe(Q("q2", H("B", 2)), false);
        s.Observe(null, false);
        _t += TimeSpan.FromMinutes(5);
        s.Observe(Q(null), false);
        Assert.Equal(new[] { "pin:1" }, Keys(s));
        Assert.Equal("q1", s.QuestionId);
    }

    [Fact]
    public void ReconnectSameQuestionKeeps_NewQuestionClears()
    {
        var s = New();
        s.Observe(Q("q1", H("A", 1)), true);
        s.Observe(null, false);
        s.Observe(Q("q1", H("B", 2)), true);
        Assert.Equal(new[] { "pin:1", "pin:2" }, Keys(s));
        s.Observe(null, false);
        s.Observe(Q("q2"), true);
        Assert.Empty(s.Seen);
    }

    [Fact]
    public void RemoveHoldsForQuestionAndClearsOnChange()
    {
        var s = New();
        s.Observe(Q("q1", H("A", 1), H("B", 2)), true);
        Assert.True(s.Remove("pin:1"));
        Assert.False(s.Remove("pin:1"));
        Assert.False(s.Remove("pin:99"));
        s.Observe(Q("q1", H("A", 1, MukanaHandStatus.Active), H("B", 2)), true);
        Assert.True(s.IsRemoved("pin:1"));
        Assert.Equal(new[] { "pin:1", "pin:2" }, Keys(s));
        s.Observe(Q("q2", H("A", 1)), true);
        Assert.False(s.IsRemoved("pin:1"));
        Assert.Equal(new[] { "pin:1" }, Keys(s));
    }

    [Fact]
    public void AddedNamesNormaliseAndRemove()
    {
        var s = New();
        Assert.True(s.Add("Jo Ann #12"));
        Assert.False(s.Add("jo-ann"));
        Assert.False(s.Add("   "));
        Assert.True(s.Remove("name:joann"));
        Assert.Empty(s.Added);
    }

    [Fact]
    public void PinlessHandKeysByName()
    {
        var s = New();
        s.Observe(Q("q1", H("Zoe Smith", null)), true);
        Assert.Equal(new[] { "name:zoesmith" }, Keys(s));
        Assert.Null(s.Seen[0].Pin);
    }

    [Fact]
    public void StableOrderOnArrival()
    {
        var s = New();
        s.Observe(Q("q1", H("B", 2), H("A", 1)), true);
        s.Observe(Q("q1", H("C", 3), H("A", 1), H("B", 2)), true);
        Assert.Equal(new[] { "pin:2", "pin:1", "pin:3" }, Keys(s));
    }

    [Fact]
    public void ChangedFiresOnlyOnRealChange()
    {
        var s = New();
        var n = 0;
        s.Changed += () => n++;
        s.Observe(Q("q1", H("A", 1)), true);
        Assert.Equal(1, n);
        s.Observe(Q("q1", H("A", 1, MukanaHandStatus.Called)), true);
        s.Observe(null, false);
        Assert.Equal(1, n);
        s.Add("X"); s.Add("X");
        Assert.Equal(2, n);
        s.Remove("nope");
        Assert.Equal(2, n);
    }
    [Fact]
    public void AddKeepsTheDisplayNameUntilRemovedOrReset()
    {
        var s = New();
        s.Add("  Al Added ");
        Assert.Equal("Al Added", s.AddedNames["name:aladded"]);
        s.Remove("name:aladded");
        Assert.False(s.AddedNames.ContainsKey("name:aladded"));
        s.Add("Bo Added");
        s.Reset();
        Assert.Empty(s.AddedNames);
    }

    [Fact]
    public void AddedNotInMeetingShowsTheNameGiven()
    {
        var s = New();
        s.Add("Al Added");
        var people = MukanaHandsMembership.Consider([], s, null, new Dictionary<int, string>(), [],
            new HashSet<string>(), new HashSet<string>());
        var row = Assert.Single(people);
        Assert.Equal(MukanaWallReason.NotInMeeting, row.Reason);
        Assert.Equal("Al Added", row.Name);
    }

    [Fact]
    public void RemoveTakesAPersonWhoIsBothAddedAndSeenOffInOnePress()
    {
        var s = New();
        s.Observe(Q("q1", H("Zoe Smith", null)), true);   // seen as name:zoesmith (no PIN)
        s.Add("Zoe Smith");                                  // added as name:zoesmith
        var n = 0;
        s.Changed += () => n++;
        Assert.True(s.Remove("name:zoesmith"));
        Assert.Empty(s.Added);
        Assert.True(s.IsRemoved("name:zoesmith"));
        Assert.Equal(1, n);
    }

    [Fact]
    public void HandsAreNotCollectedWhileTheQuestionIsNull()
    {
        var s = New();
        s.Observe(Q(null, H("A", 1, MukanaHandStatus.Queued)), true);
        Assert.Empty(s.Seen);
        s.Observe(Q("q1", H("A", 1, MukanaHandStatus.Queued)), true);
        Assert.Equal(new[] { "pin:1" }, Keys(s));
    }
}
