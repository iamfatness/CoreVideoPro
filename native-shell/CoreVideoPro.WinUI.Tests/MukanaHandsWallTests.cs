using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// The hands wall's state across builds (final review fix wave): what Preview was sent, what Take freezes, what a leaver
/// does on Program, and what a disconnect or a new server does. The rig models the StudioViewModel build sequence:
/// every build resolves through <see cref="MukanaHandsWall.Members"/> and then the payload builder's
/// <see cref="TilesMembershipPolicy.Resolve"/>; only a production sync (SyncActiveSceneAsync) records what Preview was
/// sent, through <see cref="MukanaHandsSendTracker.TrackAsync{T}"/>; the 500 ms spine and the probe build without recording.
/// </summary>
public sealed class MukanaHandsWallTests
{
    private static readonly Uri Api = new("http://192.168.1.20:3001/");
    private static readonly Uri OtherApi = new("http://192.168.1.21:3001/");

    private sealed class Rig
    {
        public readonly MukanaHandsWall Wall = new();
        public readonly DynamicGallerySettings Settings = new() { MembershipMode = "mukana-hands", MaxTiles = 4 };
        public string Preview = "hands";
        public string Active = "speaker";
        public Uri? Endpoint = Api;
        public bool HandsLive = true;
        public List<string> Raised = [];
        public HashSet<string> Present = new(StringComparer.Ordinal);
        public IReadOnlyList<string> PreviewReceived = [];
        // The show's session, fed the way the view model feeds it (Observe on every hands update, reset on a new endpoint).
        public readonly MukanaHandsSession Session = new();
        private Uri? _sessionEndpoint = Api;
        public IReadOnlyList<string> ProgramReceived = [];

        public Rig(params string[] people)
        {
            foreach (var p in people) Present.Add(p);
        }

        // Each person p is "zoom:p", linked from pin = its index in the alphabet (a=1, b=2, ...).
        private static int Pin(string p) => p[0] - 'a' + 1;

        private MukanaHandsWallInput Input()
        {
            var all = "abcdefgh".Select(c => c.ToString()).ToList();
            var links = all.ToDictionary(Pin, p => "zoom:" + p);
            var candidates = all.Where(Present.Contains).Select(p => new MukanaHandCandidate("zoom:" + p, "Guest " + p, true)).ToList();
            var hands = new MukanaHands("q1", Raised.Select(p => new MukanaHand("Guest " + p, Pin(p), "", MukanaHandStatus.Raised)).ToList());
            var roster = all.Where(Present.Contains).Select(p => new TilesIdentityPolicy.Person("zoom:" + p, "Guest " + p)).ToList();
            if (!Equals(_sessionEndpoint, Endpoint)) { Session.Reset(); _sessionEndpoint = Endpoint; }
            Session.Observe(hands, HandsLive);
            return new MukanaHandsWallInput(Endpoint, hands, HandsLive, links, candidates, new HashSet<string>(), roster, "111",
                [], Session, new HashSet<string>());
        }

        public IReadOnlyList<string> Members(string scene) => Wall.Members(scene, Settings, scene == Active, Input());

        /// <summary>What the payload builder would put on the wire for this scene.</summary>
        public IReadOnlyList<string> Wire(string scene) =>
            TilesMembershipPolicy.Resolve(Settings, [], null, Input().Roster, "111", Members(scene)).Select(id => id[5..]).ToList();

        /// <summary>The spine (500 ms) and the probe: builds both walls, records nothing.</summary>
        public void Spine() { Wire(Active); Wire(Preview); }

        /// <summary>SyncActiveSceneAsync: Program then Preview built in one capture, then the send is tracked.</summary>
        public async Task Sync(Task<int>? response = null)
        {
            var program = Wire(Active);
            var preview = Wire(Preview);
            await Wall.Sent.TrackAsync(Preview, preview.Select(id => "zoom:" + id).ToList(), response ?? Task.FromResult(0));
            ProgramReceived = program;
            PreviewReceived = preview;
        }

        /// <summary>OnMukanaHandsChanged: resync Preview when it differs from what was last sent.</summary>
        public async Task HandsChanged()
        {
            if (Preview == Active) return;
            if (Wall.Sent.NeedsSend(Preview, Members(Preview))) await Sync();
        }

        public void Take() { (Active, Preview) = (Preview, Active); }
    }

    [Fact]
    public async Task PreviewResyncsDespiteASpineCaptureThenTakeHoldsWhatPreviewGotAndALeaverIsNotBackfilled()
    {
        var rig = new Rig("a", "b", "c", "d", "e");
        // 1. Preview shows [a,b].
        rig.Raised = ["a", "b"];
        await rig.Sync();
        Assert.Equal(["a", "b"], rig.PreviewReceived);

        // 2. Hands become [a,b,c]; the spine captures before the change handler runs. Preview must still be resynced.
        rig.Raised = ["a", "b", "c"];
        rig.Spine();
        await rig.HandsChanged();
        Assert.Equal(["a", "b", "c"], rig.PreviewReceived);

        // A hand raised after Preview's last send, just before Take, must not reach Program unseen.
        rig.Raised = ["a", "b", "c", "d"];

        // 3. Take: Program holds exactly what Preview last received.
        rig.Take();
        await rig.Sync();
        Assert.Equal(["a", "b", "c"], rig.ProgramReceived);

        // 4. b leaves Zoom (and drops out of hands); e raises: b is dropped, nobody is added.
        rig.Present.Remove("b");
        rig.Raised = ["a", "c", "d", "e"];
        rig.Spine();
        await rig.Sync();
        Assert.Equal(["a", "c"], rig.ProgramReceived);

        // 5. Cut away: the hold is released and the wall follows the live hands again.
        rig.Take();
        await rig.Sync();
        Assert.Equal(["a", "c", "d", "e"], rig.PreviewReceived);
        rig.Take();
        await rig.Sync();
        Assert.Equal(["a", "c", "d", "e"], rig.ProgramReceived);
    }

    [Fact]
    public void TheSpineAloneNeverMarksPreviewAsSent()
    {
        var rig = new Rig("a", "b");
        rig.Raised = ["a", "b"];
        rig.Spine();
        rig.Spine();
        Assert.True(rig.Wall.Sent.NeedsSend(rig.Preview, rig.Members(rig.Preview)));
    }

    [Fact]
    public async Task AFailedSendIsForgottenSoTheNextChangeResends()
    {
        var rig = new Rig("a", "b");
        rig.Raised = ["a", "b"];
        await Assert.ThrowsAsync<InvalidOperationException>(() => rig.Sync(Task.FromException<int>(new InvalidOperationException("core gone"))));
        Assert.True(rig.Wall.Sent.NeedsSend(rig.Preview, rig.Members(rig.Preview)));
    }

    [Fact]
    public async Task AnOlderFailureDoesNotForgetANewerSend()
    {
        var tracker = new MukanaHandsSendTracker();
        var failing = new TaskCompletionSource<int>();
        var first = tracker.TrackAsync("p", ["zoom:a"], failing.Task);
        await tracker.TrackAsync("p", ["zoom:a", "zoom:b"], Task.FromResult(0));
        failing.SetException(new InvalidOperationException("late failure"));
        await Assert.ThrowsAsync<InvalidOperationException>(() => first);
        Assert.False(tracker.NeedsSend("p", ["zoom:a", "zoom:b"]));
    }

    [Fact]
    public async Task FreezeHoldsTheCappedListSoALeaverIsNotBackfilled()
    {
        var rig = new Rig("a", "b", "c");
        rig.Settings.MaxTiles = 2;
        rig.Raised = ["a", "b", "c"];
        rig.Take();
        await rig.Sync();
        Assert.Equal(["a", "b"], rig.ProgramReceived);
        rig.Present.Remove("b");
        await rig.Sync();
        Assert.Equal(["a"], rig.ProgramReceived);
    }

    [Fact]
    public async Task AnExclusionAddedOnAirDropsButNeverAdds()
    {
        var rig = new Rig("a", "b", "c");
        rig.Settings.MaxTiles = 2;
        rig.Raised = ["a", "b", "c"];
        rig.Take();
        await rig.Sync();
        rig.Settings.ExcludedSourceIds = ["zoom-name:Guest a"];   // exclusions persist by name or pid
        await rig.Sync();
        Assert.Equal(["b"], rig.ProgramReceived);
    }

    [Fact]
    public async Task WithNothingSentTakeSeedsFromThePostPolicyLiveList()
    {
        var rig = new Rig("a", "b", "c");
        rig.Settings.MaxTiles = 2;
        rig.Raised = ["c", "a", "b"];
        rig.Take();
        rig.Spine();   // the hold is taken by whichever build sees the scene on Program first
        Assert.Equal(["c", "a"], rig.Wire(rig.Active));
    }

    [Fact]
    public void NoSourceConnectedGivesAnEmptyWall()
    {
        var rig = new Rig("a", "b");
        rig.Raised = ["a", "b"];
        Assert.Equal(["a", "b"], rig.Wire(rig.Preview));
        rig.Endpoint = null;
        Assert.Empty(rig.Wire(rig.Preview));
    }

    [Fact]
    public void ANewServerForgetsTheLastList()
    {
        var rig = new Rig("a", "b");
        rig.Raised = ["a", "b"];
        Assert.Equal(["a", "b"], rig.Wire(rig.Preview));
        rig.Endpoint = OtherApi;
        rig.HandsLive = false;   // the new server has not delivered hands yet
        Assert.Empty(rig.Wire(rig.Preview));
    }

    [Fact]
    public void ConnectedButNotLiveKeepsTheLastList()
    {
        var rig = new Rig("a", "b");
        rig.Raised = ["a", "b"];
        Assert.Equal(["a", "b"], rig.Wire(rig.Preview));
        rig.HandsLive = false;
        rig.Raised = [];
        Assert.Equal(["a", "b"], rig.Wire(rig.Preview));
    }

    // ---- Pinned, added and seen people (2026-12-10 design) ----

    private sealed class Board
    {
        public readonly MukanaHandsWall Wall = new();
        public readonly DynamicGallerySettings Settings = new() { MembershipMode = "mukana-hands", MaxTiles = 16 };
        public readonly MukanaHandsSession Session = new();
        public readonly List<MukanaHandCandidate> Cands = [];
        public readonly Dictionary<int, string> Links = new();
        public readonly HashSet<string> Excluded = new(StringComparer.Ordinal);
        public readonly HashSet<string> Hosts = new(StringComparer.Ordinal);
        public readonly HashSet<string> Reserved = new(StringComparer.Ordinal);
        public readonly List<PinnedPerson> Pinned = [];
        public MukanaHands? Hands = new("q1", []);
        public bool Live = true;
        public Uri? Endpoint = Api;

        public Board Cand(string id, string name, bool video = true) { Cands.Add(new MukanaHandCandidate(id, name, video)); return this; }
        public Board Pin(string label, string name) { Pinned.Add(new PinnedPerson { Label = label, DisplayName = name }); return this; }

        /// <summary>A hands update for the question: the view model observes it into the session.</summary>
        public void Raise(string question, params (string Name, int? Pin, MukanaHandStatus Status)[] hands)
        {
            Hands = new MukanaHands(question, hands.Select(h => new MukanaHand(h.Name, h.Pin, "", h.Status)).ToList());
            Session.Observe(Hands, Live);
        }

        public MukanaHandsWallInput Input() => new(Endpoint, Hands, Live, Links, Cands, Excluded,
            Cands.Select(c => new TilesIdentityPolicy.Person(c.SourceId, c.Name)).ToList(), "111",
            Pinned, Session, Hosts, Reserved);

        public IReadOnlyList<string> Build(string scene = "s", bool onProgram = false) => Wall.Members(scene, Settings, onProgram, Input());

        public MukanaWallPerson Person(string key, string scene = "s") => Wall.People(scene).Single(p => p.Key == key);
    }

    private const MukanaHandStatus Q = MukanaHandStatus.Queued;
    private const MukanaHandStatus A = MukanaHandStatus.Active;
    private const MukanaHandStatus C = MukanaHandStatus.Called;
    private const MukanaHandStatus R = MukanaHandStatus.Raised;

    [Fact]
    public void OrderPinnedThenAddedThenSeen()
    {
        var b = new Board().Cand("zoom:h", "Hana Host").Cand("zoom:r", "Rita Reader").Cand("zoom:a", "Al Added")
            .Cand("zoom:g", "Gus One").Cand("zoom:z", "Zed Two").Cand("zoom:n", "New Guy")
            .Pin("Reader", "Rita Reader").Pin("Host", "Hana Host");
        b.Session.Add("Al Added");
        b.Raise("q1", ("Zed Two", 8, Q), ("Gus One", 7, R));
        Assert.Equal(["zoom:r", "zoom:h", "zoom:a", "zoom:z", "zoom:g"], b.Build());

        // A new hand appends; nobody already seated moves, even when Mukana reorders its own list.
        b.Raise("q1", ("New Guy", 9, Q), ("Gus One", 7, A), ("Zed Two", 8, C));
        Assert.Equal(["zoom:r", "zoom:h", "zoom:a", "zoom:z", "zoom:g", "zoom:n"], b.Build());

        Assert.Equal(MukanaWallReason.Pinned, b.Person("name:ritareader").Reason);
        Assert.Equal("Reader", b.Person("name:ritareader").Label);
        Assert.Equal(MukanaWallReason.Added, b.Person("name:aladded").Reason);
        Assert.Equal(MukanaWallReason.HandActive, b.Person("pin:7").Reason);
        Assert.Equal(["name:ritareader", "name:hanahost", "name:aladded", "pin:8", "pin:7", "pin:9"],
            b.Wall.People("s").Select(p => p.Key));
    }

    [Fact]
    public void PinnedHostIsSeated_UnpinnedHostExcluded()
    {
        var b = new Board().Cand("zoom:h", "Hana Host").Cand("zoom:h2", "Hal Cohost").Pin("Host", "Hana Host");
        b.Hosts.UnionWith(["zoom:h", "zoom:h2"]);
        b.Raise("q1", ("Hal Cohost", 3, Q));
        Assert.Equal(["zoom:h"], b.Build());
        Assert.True(b.Person("name:hanahost").Seated);
        var cohost = b.Person("pin:3");
        Assert.Equal(MukanaWallReason.Excluded, cohost.Reason);
        Assert.False(cohost.Seated);

        // Adding bypasses the host exclusion too; the same tile is listed once.
        b.Session.Add("Hal Cohost");
        Assert.Equal(["zoom:h", "zoom:h2"], b.Build());
        Assert.Equal(MukanaWallReason.Added, b.Person("name:halcohost").Reason);
        Assert.DoesNotContain(b.Wall.People("s"), p => p.Key == "pin:3");
    }

    [Fact]
    public void PinnedSelfStaysExcluded_SpeakerDirectorExclusionIsBypassed()
    {
        // Controller ruling 6 (final review I1): "Exclude from speaker director" is how the owner marks the host (#1387), so
        // pinned and added people bypass it like the Zoom-host exclusion. Only self and the scene's own exclusions still apply.
        var b = new Board().Cand("zoom:me", "CVP Booth").Cand("zoom:spk", "Speaker Sue").Cand("zoom:g", "Gus One")
            .Cand("zoom:al", "Al Added").Cand("zoom:x", "Xena Seen")
            .Pin("Host", "CVP Booth").Pin("Reader", "Speaker Sue").Pin("", "Gus One");
        b.Excluded.Add("zoom:me");
        b.Reserved.UnionWith(["zoom:spk", "zoom:al", "zoom:x"]);
        b.Settings.ExcludedSourceIds = ["zoom-name:Gus One"];
        b.Session.Add("Al Added");
        b.Raise("q1", ("Xena Seen", 9, Q));
        Assert.Equal(["zoom:spk", "zoom:al"], b.Build());
        Assert.Equal(MukanaWallReason.Excluded, b.Person("name:cvpbooth").Reason);
        Assert.Equal(MukanaWallReason.Pinned, b.Person("name:speakersue").Reason);
        Assert.Equal(MukanaWallReason.Added, b.Person("name:aladded").Reason);
        var gus = b.Person("name:gusone");
        Assert.Equal(MukanaWallReason.Excluded, gus.Reason);   // the scene's own exclusion
        Assert.Null(gus.Label);                               // an empty label shows no label
        var seen = b.Person("pin:9");
        Assert.Equal(MukanaWallReason.SpeakerDirectorExcluded, seen.Reason);
        Assert.False(seen.Seated);
    }

    [Fact]
    public void PinnedNotInMeetingSkipped()
    {
        var b = new Board().Cand("zoom:r", "Rita Reader").Cand("zoom:g", "Gus One")
            .Pin("Host", "Nobody Here").Pin("Reader", "Rita Reader");
        b.Raise("q1", ("Gus One", 7, Q), ("Gone Guest", 11, Q));
        Assert.Equal(["zoom:r", "zoom:g"], b.Build());
        var host = b.Person("name:nobodyhere");
        Assert.Equal(MukanaWallReason.NotInMeeting, host.Reason);
        Assert.Null(host.SourceId);
        Assert.Equal("Host", host.Label);
        Assert.Equal("Nobody Here", host.Name);
        Assert.Equal(MukanaWallReason.NotInMeeting, b.Person("pin:11").Reason);
    }

    [Fact]
    public void AmbiguousPinnedNameSeatsNeither()
    {
        var b = new Board().Cand("zoom:p1", "Pat Lee").Cand("zoom:p2", "pat  lee.").Cand("zoom:k", "Kim Wu").Cand("zoom:k2", "Kim Wu")
            .Pin("Host", "Pat Lee");
        b.Session.Add("Kim Wu");
        Assert.Empty(b.Build());
        Assert.Equal(MukanaWallReason.Ambiguous, b.Person("name:patlee").Reason);
        Assert.Null(b.Person("name:patlee").SourceId);
        Assert.Equal(MukanaWallReason.Ambiguous, b.Person("name:kimwu").Reason);
    }

    [Fact]
    public void RejoinWithNewSourceIdKeepsSeat()
    {
        var b = new Board().Cand("zoom:r1", "Rita Reader").Cand("zoom:g1", "Gus One").Pin("Reader", "Rita Reader");
        b.Links[7] = "zoom:g1";
        b.Raise("q1", ("Gus One", 7, Q));
        Assert.Equal(["zoom:r1", "zoom:g1"], b.Build());

        // Both drop out of Zoom and rejoin with new session ids; Mukana has deleted the hand meanwhile.
        b.Cands.Clear();
        b.Cand("zoom:g2", "Gus One").Cand("zoom:r2", "Rita Reader");
        b.Raise("q1");
        Assert.Equal(["zoom:r2", "zoom:g2"], b.Build());
        Assert.Equal("zoom:g2", b.Person("pin:7").SourceId);
        Assert.Equal(MukanaWallReason.AnsweredEarlier, b.Person("pin:7").Reason);
    }

    [Fact]
    public void SeenResolutionIsStickyWhileSourcePresent()
    {
        var b = new Board().Cand("zoom:g", "Gus One");
        b.Raise("q1", ("Gus One", 7, Q));
        Assert.Equal(["zoom:g"], b.Build());

        // "Table 7" joins: number-in-name would now win for PIN 7, but Gus keeps his tile mid-question.
        b.Cand("zoom:t7", "Table 7");
        Assert.Equal(["zoom:g"], b.Build());
        Assert.Equal("zoom:g", b.Person("pin:7").SourceId);
        b.Raise("q1", ("Gus One", 7, A));
        Assert.Equal(["zoom:g"], b.Build());

        // An explicit panelist link to another present input still wins.
        b.Links[7] = "zoom:t7";
        Assert.Equal(["zoom:t7"], b.Build());
        b.Links.Clear();
        Assert.Equal(["zoom:t7"], b.Build());   // now sticky on the linked tile while it stays

        // The next question resolves from scratch.
        b.Raise("q2", ("Gus One", 7, Q));
        b.Cands.RemoveAll(c => c.SourceId == "zoom:t7");
        Assert.Equal(["zoom:g"], b.Build());
    }

    [Fact]
    public void UnlinkDropsLinkedStickySeat()
    {
        var b = new Board().Cand("zoom:c", "Cara Diaz").Cand("zoom:d", "Dan Ek");
        b.Links[5] = "zoom:d";
        b.Raise("q1", ("Cara Diaz", 5, Q));
        Assert.Equal(["zoom:d"], b.Build());

        // Unlink: Cara resolves to her own tile by name, never Dan's, and stays there after another hands update.
        b.Links.Clear();
        Assert.Equal(["zoom:c"], b.Build());
        b.Raise("q1", ("Cara Diaz", 5, A));
        Assert.Equal(["zoom:c"], b.Build());
        Assert.Equal("zoom:c", b.Person("pin:5").SourceId);

        // Linked again, then unlinked while Cara is not in the meeting: not in meeting, never Dan's picture.
        b.Links[5] = "zoom:d";
        Assert.Equal(["zoom:d"], b.Build());
        b.Cands.RemoveAll(c => c.SourceId == "zoom:c");
        b.Links.Clear();
        Assert.Empty(b.Build());
        Assert.Equal(MukanaWallReason.NotInMeeting, b.Person("pin:5").Reason);
        Assert.Null(b.Person("pin:5").SourceId);

        // A link repointed to another present input moves the seat to it.
        b.Cand("zoom:c", "Cara Diaz").Cand("zoom:e", "Cam Two");
        b.Links[5] = "zoom:d";
        Assert.Equal(["zoom:d"], b.Build());
        b.Links[5] = "zoom:e";
        Assert.Equal(["zoom:e"], b.Build());
    }

    [Fact]
    public void SeenNameMatchingTwoInputsIsAmbiguous()
    {
        var b = new Board().Cand("zoom:p1", "Pat Lee").Cand("zoom:p2", "Pat Lee");
        b.Raise("q1", ("Pat Lee", 12, Q));
        Assert.Empty(b.Build());
        var pat = b.Person("pin:12");
        Assert.Equal(MukanaWallReason.Ambiguous, pat.Reason);
        Assert.Null(pat.SourceId);
    }

    [Fact]
    public void NoVideoNotSeatedThenReturns()
    {
        var b = new Board().Cand("zoom:r", "Rita Reader", video: false).Cand("zoom:g", "Gus One", video: false).Pin("Reader", "Rita Reader");
        b.Raise("q1", ("Gus One", 7, Q));
        Assert.Empty(b.Build());
        Assert.Equal(MukanaWallReason.NoVideo, b.Person("name:ritareader").Reason);
        Assert.Equal(MukanaWallReason.NoVideo, b.Person("pin:7").Reason);
        Assert.Equal("zoom:g", b.Person("pin:7").SourceId);

        b.Cands.Clear();
        b.Cand("zoom:r", "Rita Reader").Cand("zoom:g", "Gus One");
        Assert.Equal(["zoom:r", "zoom:g"], b.Build());
        Assert.Equal(MukanaWallReason.HandQueued, b.Person("pin:7").Reason);
    }

    [Fact]
    public void SeenPersonAfterHandDeletedReasonAnsweredEarlier()
    {
        var b = new Board().Cand("zoom:g", "Gus One").Cand("zoom:z", "Zed Two");
        b.Raise("q1", ("Gus One", 7, Q), ("Zed Two", 8, R));
        Assert.Equal(["zoom:g", "zoom:z"], b.Build());
        Assert.Equal(MukanaWallReason.HandQueued, b.Person("pin:7").Reason);
        Assert.Equal(MukanaWallReason.HandRaised, b.Person("pin:8").Reason);
        b.Raise("q1", ("Gus One", 7, A), ("Zed Two", 8, R));
        Assert.Equal(["zoom:g", "zoom:z"], b.Build());
        Assert.Equal(MukanaWallReason.HandActive, b.Person("pin:7").Reason);
        b.Raise("q1", ("Gus One", 7, C), ("Zed Two", 8, R));
        Assert.Equal(["zoom:g", "zoom:z"], b.Build());
        Assert.Equal(MukanaWallReason.HandCalled, b.Person("pin:7").Reason);
        b.Raise("q1", ("Zed Two", 8, R));
        Assert.Equal(["zoom:g", "zoom:z"], b.Build());
        Assert.Equal(MukanaWallReason.AnsweredEarlier, b.Person("pin:7").Reason);
        Assert.True(b.Person("pin:7").Seated);

        // The operator removes Gus for this question: off the wall, still listed with the reason.
        b.Session.Remove("pin:7");
        Assert.Equal(["zoom:z"], b.Build());
        Assert.Equal(MukanaWallReason.RemovedThisQuestion, b.Person("pin:7").Reason);
        Assert.False(b.Person("pin:7").Seated);

        // A new question clears the seen people.
        b.Raise("q2");
        Assert.Empty(b.Build());
    }

    [Fact]
    public void OverMaxTilesReasonOverTileLimit()
    {
        var b = new Board().Cand("zoom:r", "Rita Reader").Cand("zoom:g", "Gus One").Cand("zoom:z", "Zed Two").Pin("Reader", "Rita Reader");
        b.Settings.MaxTiles = 2;
        b.Raise("q1", ("Gus One", 7, Q), ("Zed Two", 8, Q));
        Assert.Equal(["zoom:r", "zoom:g"], b.Build());
        var zed = b.Person("pin:8");
        Assert.Equal(MukanaWallReason.OverTileLimit, zed.Reason);
        Assert.False(zed.Seated);
        Assert.Equal("zoom:z", zed.SourceId);
    }

    [Fact]
    public void ProgramHoldsThroughQuestionChangeAndHandDelete()
    {
        var b = new Board().Cand("zoom:g", "Gus One").Cand("zoom:z", "Zed Two").Cand("zoom:n", "New Guy");
        b.Raise("q1", ("Gus One", 7, Q), ("Zed Two", 8, Q));
        var preview = b.Build();
        b.Wall.Sent.MarkSent("s", preview);
        b.Raise("q1", ("Gus One", 7, Q), ("Zed Two", 8, Q), ("New Guy", 9, Q));   // after Preview's last send
        Assert.Equal(["zoom:g", "zoom:z"], b.Build(onProgram: true));

        b.Raise("q1", ("Zed Two", 8, C));                       // Mukana deletes Gus's hand
        Assert.Equal(["zoom:g", "zoom:z"], b.Build(onProgram: true));
        b.Raise("q2", ("New Guy", 9, Q));                       // the host puts up the next question
        Assert.Equal(["zoom:g", "zoom:z"], b.Build(onProgram: true));
        Assert.Equal(["zoom:n"], b.Build("other"));              // another scene on Preview follows the new question
        Assert.Equal("pin:7", b.Wall.KeyFor("s", "zoom:g"));      // a held member keeps the key it was seated under

        b.Cands.RemoveAll(c => c.SourceId == "zoom:z");          // only a leaver changes Program
        Assert.Equal(["zoom:g"], b.Build(onProgram: true));
    }

    [Fact]
    public void DisconnectedEndpointStillEmptiesWall()
    {
        var b = new Board().Cand("zoom:r", "Rita Reader").Cand("zoom:g", "Gus One").Pin("Reader", "Rita Reader");
        b.Raise("q1", ("Gus One", 7, Q));
        Assert.Equal(["zoom:r", "zoom:g"], b.Build());
        b.Endpoint = null;
        Assert.Empty(b.Build());
        Assert.Empty(b.Wall.People("s"));
    }
}
