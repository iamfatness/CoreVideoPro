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
            return new MukanaHandsWallInput(Endpoint, hands, HandsLive, links, candidates, new HashSet<string>(), roster, "111");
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
}
