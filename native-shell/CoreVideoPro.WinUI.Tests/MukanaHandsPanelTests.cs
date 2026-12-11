using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Task 4 (hands wall pinned and sticky): the view-model seams behind the hands panel. StudioViewModel cannot be
/// constructed in a test, so the wiring lives in small pure types (feed, editor, rows, log) and the hooks are pinned by source.</summary>
public sealed class MukanaHandsPanelTests
{
    private static readonly Uri EndpointA = new("http://127.0.0.1:3001/");
    private static readonly Uri EndpointB = new("http://10.0.0.5:3001/");
    private static MukanaHand H(string name, int? pin, MukanaHandStatus s = MukanaHandStatus.Queued) => new(name, pin, "", s);
    private static MukanaHands Q(string? id, params MukanaHand[] hs) => new(id, hs);

    [Fact]
    public void SessionObservesEveryHandsUpdate()
    {
        // The feed has no notion of scenes: every hands update reaches the session, hands scene on Preview or not.
        var session = new MukanaHandsSession();
        var feed = new MukanaHandsSessionFeed(session);
        feed.Observe(EndpointA, "123", Q("q1", H("Ann", 1)), true);
        feed.Observe(EndpointA, "123", Q("q1", H("Ann", 1, MukanaHandStatus.Active), H("Bob", 2)), true);
        Assert.Equal(new[] { "pin:1", "pin:2" }, session.Seen.Select(p => p.Key));
        Assert.Equal("q1", session.QuestionId);
    }

    [Fact]
    public void SessionObservesTheNullQuestionRuleOnTheTick()
    {
        var now = new DateTimeOffset(2026, 12, 10, 12, 0, 0, TimeSpan.Zero);
        var session = new MukanaHandsSession(() => now);
        var feed = new MukanaHandsSessionFeed(session);
        feed.Observe(EndpointA, "123", Q("q1", H("Ann", 1)), true);
        feed.Observe(EndpointA, "123", Q(null), true);
        now = now.AddSeconds(6);
        // No new hands update arrives; the periodic tick re-observes the same data and the 5 s rule fires.
        feed.Observe(EndpointA, "123", Q(null), true);
        Assert.Empty(session.Seen);
    }

    [Fact]
    public void NewEndpointOrMeetingResetsSession()
    {
        var session = new MukanaHandsSession();
        var feed = new MukanaHandsSessionFeed(session);
        feed.Observe(EndpointA, "123", Q("q1", H("Ann", 1)), true);
        session.Add("Al Added");

        // A disconnect (no endpoint, data not live) keeps everything.
        feed.Observe(null, "123", null, false);
        Assert.Single(session.Seen);
        Assert.Single(session.Added);
        // Reconnecting to the same server keeps everything too.
        feed.Observe(EndpointA, "123", Q("q1", H("Ann", 1)), true);
        Assert.Single(session.Seen);

        feed.Observe(EndpointB, "123", Q("q1"), true);
        Assert.Empty(session.Seen);
        Assert.Empty(session.Added);

        feed.Observe(EndpointB, "123", Q("q1", H("Cy", 3)), true);
        session.Add("Al Added");
        feed.Observe(EndpointB, "456", Q("q1"), true);
        Assert.Empty(session.Seen);
        Assert.Empty(session.Added);
    }

    private sealed class FakeHost : IMukanaHandsEditHost
    {
        public Dictionary<string, DynamicGallerySettings> Walls { get; } = new(StringComparer.Ordinal);
        public HashSet<string> OnProgram { get; } = new(StringComparer.Ordinal);
        public List<(string SceneId, List<PinnedPerson> Pinned)> Persisted { get; } = [];
        public int Resyncs { get; private set; }
        public MukanaHandsSession Session { get; } = new();
        public DynamicGallerySettings? HandsWall(string sceneId) => Walls.GetValueOrDefault(sceneId);
        public bool IsBuiltInScene(string sceneId) => false;
        public bool HandsWallOnProgram(string? sceneId) => sceneId is null ? OnProgram.Count > 0 : OnProgram.Contains(sceneId);
        public void PersistPinned(string sceneId, List<PinnedPerson> pinned)
        {
            Persisted.Add((sceneId, pinned));
            Walls[sceneId].PinnedPeople = pinned;
        }
        public void ResyncHands() => Resyncs++;
    }

    private static FakeHost Host() { var h = new FakeHost(); h.Walls["custom-hands"] = new DynamicGallerySettings { MembershipMode = "mukana-hands" }; return h; }

    [Fact]
    public void PinPersistsToSceneAndResyncsPreview()
    {
        var host = Host();
        var editor = new MukanaHandsEditor(host);
        Assert.True(editor.Pin("custom-hands", "Host", "Hana Host"));
        Assert.True(editor.Pin("custom-hands", " Reader ", "Rita Reader"));
        var saved = host.Persisted[^1];
        Assert.Equal("custom-hands", saved.SceneId);
        Assert.Equal(new[] { ("Host", "Hana Host"), ("Reader", "Rita Reader") }, saved.Pinned.Select(p => (p.Label, p.DisplayName)));
        Assert.Equal(2, host.Resyncs);

        // Same person again (any spacing or case) relabels in place, never duplicates.
        Assert.True(editor.Pin("custom-hands", "Co-host", "hana  HOST"));
        Assert.Equal(new[] { "Co-host", "Reader" }, host.Walls["custom-hands"].PinnedPeople.Select(p => p.Label));

        Assert.True(editor.Unpin("custom-hands", "Rita Reader"));
        Assert.Equal(new[] { "Hana Host" }, host.Walls["custom-hands"].PinnedPeople.Select(p => p.DisplayName));
        Assert.False(editor.Unpin("custom-hands", "Nobody"));

        Assert.False(editor.Pin("custom-hands", "Host", "  "));
        Assert.False(editor.Pin("no-such-scene", "Host", "Hana Host"));
        Assert.Equal(4, host.Resyncs);
    }

    [Fact]
    public void PinIsCappedAtSixteen()
    {
        var host = Host();
        var editor = new MukanaHandsEditor(host);
        for (var i = 0; i < 16; i++) Assert.True(editor.Pin("custom-hands", "", "Person " + (char)('A' + i)));
        Assert.False(editor.Pin("custom-hands", "", "Person Q"));
        Assert.Equal(16, host.Walls["custom-hands"].PinnedPeople.Count);
    }

    [Fact]
    public void EditWhileOnProgramShowsAppliesAfterCut()
    {
        var host = Host();
        var editor = new MukanaHandsEditor(host);
        Assert.True(editor.Pin("custom-hands", "Host", "Hana Host"));
        Assert.DoesNotContain("applies after the cut", editor.Message, StringComparison.OrdinalIgnoreCase);

        host.OnProgram.Add("custom-hands");
        Assert.True(editor.Pin("custom-hands", "Reader", "Rita Reader"));
        Assert.Contains("applies after the cut", editor.Message, StringComparison.OrdinalIgnoreCase);
        Assert.True(editor.Add("Al Added"));
        Assert.Contains("applies after the cut", editor.Message, StringComparison.OrdinalIgnoreCase);
        Assert.True(editor.Remove("name:aladded"));
        Assert.Contains("applies after the cut", editor.Message, StringComparison.OrdinalIgnoreCase);
        Assert.True(editor.Unpin("custom-hands", "Rita Reader"));
        Assert.Contains("applies after the cut", editor.Message, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void AddAndRemoveGoThroughTheSession()
    {
        var host = Host();
        var editor = new MukanaHandsEditor(host);
        Assert.True(editor.Add("Al Added"));
        Assert.Equal(new[] { "name:aladded" }, host.Session.Added);
        Assert.False(editor.Add("al added"));
        Assert.False(editor.Add(" "));
        Assert.True(editor.Remove("name:aladded"));
        Assert.Empty(host.Session.Added);
        Assert.False(editor.Remove("name:aladded"));
    }

    [Theory]
    [InlineData(MukanaWallReason.Pinned, "Host", "Pinned (Host)")]
    [InlineData(MukanaWallReason.Pinned, null, "Pinned")]
    [InlineData(MukanaWallReason.Pinned, "", "Pinned")]
    [InlineData(MukanaWallReason.Added, null, "Added")]
    [InlineData(MukanaWallReason.HandQueued, null, "Hand: queued")]
    [InlineData(MukanaWallReason.HandActive, null, "Hand: active")]
    [InlineData(MukanaWallReason.HandCalled, null, "Hand: answered")]
    [InlineData(MukanaWallReason.HandRaised, null, "Hand: raised")]
    [InlineData(MukanaWallReason.AnsweredEarlier, null, "Answered earlier this question")]
    [InlineData(MukanaWallReason.NotInMeeting, null, "Not in meeting")]
    [InlineData(MukanaWallReason.Ambiguous, null, "Ambiguous name")]
    [InlineData(MukanaWallReason.NoVideo, null, "No video")]
    [InlineData(MukanaWallReason.SpeakerDirectorExcluded, null, "Excluded from the speaker director")]
    [InlineData(MukanaWallReason.Excluded, null, "Excluded in this scene")]
    [InlineData(MukanaWallReason.RemovedThisQuestion, null, "Removed for this question")]
    [InlineData(MukanaWallReason.OverTileLimit, null, "Over the tile limit")]
    public void ReasonTextPerPerson(MukanaWallReason reason, string? label, string text)
    {
        Assert.Equal(text, MukanaWallReasonText.For(reason, label));
        var row = new MukanaWallPersonViewModel(new MukanaWallPerson("k", "Ann", label, reason, "zoom:1", false));
        Assert.Equal(text, row.ReasonText);
    }

    [Fact]
    public void EveryReasonHasText()
    {
        foreach (var reason in Enum.GetValues<MukanaWallReason>())
            Assert.False(string.IsNullOrWhiteSpace(MukanaWallReasonText.For(reason, null)));
    }

    [Fact]
    public void ProgramHeldMemberWithoutARowIsListedAsHeldUntilTheCut()
    {
        var people = new[]
        {
            new MukanaWallPerson("name:hanahost", "Hana Host", "Host", MukanaWallReason.Pinned, "zoom:h", true),
        };
        var rows = MukanaWallPanelRows.Build(people, ["zoom:h", "zoom:old"], id => id == "zoom:old" ? "Old Answerer" : null);
        Assert.Equal(2, rows.Count);
        Assert.Equal("Pinned (Host)", rows[0].ReasonText);
        Assert.Equal("Old Answerer", rows[1].Name);
        Assert.Equal("Held until the cut", rows[1].ReasonText);
        Assert.True(rows[1].Seated);
        Assert.False(rows[1].CanRemove);
    }

    [Fact]
    public void RowActionsFollowTheReason()
    {
        MukanaWallPersonViewModel Row(MukanaWallReason r, bool seated = true) =>
            new(new MukanaWallPerson("k", "Ann", r == MukanaWallReason.Pinned ? "Host" : null, r, "zoom:1", seated));
        Assert.True(Row(MukanaWallReason.Pinned).CanUnpin);
        Assert.False(Row(MukanaWallReason.Pinned).CanRemove);
        Assert.True(Row(MukanaWallReason.Added).CanRemove);
        Assert.True(Row(MukanaWallReason.HandActive).CanRemove);
        Assert.True(Row(MukanaWallReason.AnsweredEarlier).CanRemove);
        Assert.False(Row(MukanaWallReason.RemovedThisQuestion, false).CanRemove);
        Assert.True(Row(MukanaWallReason.NotInMeeting, false).CanRemove);
    }

    [Fact]
    public void MembershipChangeLogsOneLine()
    {
        var log = new MukanaHandsMembershipLog();
        var hana = new MukanaWallPerson("name:hanahost", "Hana Host", "Host", MukanaWallReason.Pinned, "zoom:h", true);
        var ann = new MukanaWallPerson("pin:1", "Ann", null, MukanaWallReason.HandQueued, "zoom:a", true);
        string? Name(string id) => null;

        Assert.Equal(new[] { "mukana-hands: Hands wall +Hana Host (Pinned (Host))" },
            log.Observe("custom-hands", "Hands wall", "q1", ["zoom:h"], [hana], Name));
        // Same members again: nothing to log.
        Assert.Empty(log.Observe("custom-hands", "Hands wall", "q1", ["zoom:h"], [hana], Name));
        Assert.Equal(new[] { "mukana-hands: Hands wall +Ann (Hand: queued)" },
            log.Observe("custom-hands", "Hands wall", "q1", ["zoom:h", "zoom:a"], [hana, ann], Name));
        var removed = ann with { Reason = MukanaWallReason.RemovedThisQuestion, Seated = false };
        Assert.Equal(new[] { "mukana-hands: Hands wall -Ann (Removed for this question)" },
            log.Observe("custom-hands", "Hands wall", "q1", ["zoom:h"], [hana, removed], Name));
        log.Observe("custom-hands", "Hands wall", "q1", ["zoom:h", "zoom:a"], [hana, ann], Name);
        Assert.Equal(new[] { "mukana-hands: Hands wall -Ann (Question changed)" },
            log.Observe("custom-hands", "Hands wall", "q2", ["zoom:h"], [hana], Name));
        Assert.Equal(new[] { "mukana-hands: Hands wall -Hana Host (Left the wall)" },
            log.Observe("custom-hands", "Hands wall", "q2", [], [], id => id == "zoom:h" ? "Hana Host" : null));
    }

    [Fact]
    public void ForgottenSceneStartsAgain()
    {
        var log = new MukanaHandsMembershipLog();
        var hana = new MukanaWallPerson("name:hanahost", "Hana Host", "Host", MukanaWallReason.Pinned, "zoom:h", true);
        log.Observe("s", "S", null, ["zoom:h"], [hana], _ => null);
        log.Forget("s");
        Assert.Single(log.Observe("s", "S", null, ["zoom:h"], [hana], _ => null));
    }

    // ---- source pins for the StudioViewModel hooks (it cannot be constructed in a test) ----

    private static readonly string ViewModels = Path.Combine("native-shell", "CoreVideoPro.WinUI", "ViewModels");

    [Fact]
    public void HandsUpdatesObserveTheSessionBeforeAnySceneCheck()
    {
        var playout = File.ReadAllText(FindRepoFile(Path.Combine(ViewModels, "StudioViewModel.GraphicsPlayout.cs")));
        var line = playout.Split('\n').Single(l => l.Contains("OnMukanaHandsChanged", StringComparison.Ordinal));
        var observe = line.IndexOf("ObserveMukanaHands", StringComparison.Ordinal);
        Assert.True(observe >= 0 && observe < line.IndexOf("OnMukanaHandsChanged", StringComparison.Ordinal),
            "the hands callback observes the session first, on the UI thread, whatever is on Preview");
        Assert.Contains("RunOnUiThread", line);

        var hands = File.ReadAllText(FindRepoFile(Path.Combine(ViewModels, "StudioViewModel.MukanaHands.cs")));
        Assert.Contains("_handsSession.Changed += DeferMukanaHandsChanged", hands);
        Assert.Contains("CurrentTilesMeetingId()", Body(hands, "private void ObserveMukanaHands()", "}"));
    }

    [Fact]
    public void TheHandsTickStopsAtShutdown()
    {
        var sync = File.ReadAllText(FindRepoFile(Path.Combine(ViewModels, "StudioViewModel.SyncOwnership.cs")));
        Assert.Contains("StopMukanaHandsTick", Body(sync, "internal void StopDispatcherTimersForShutdown()", "}"));
    }

    private static string Body(string source, string declaration, string endMarker)
    {
        var start = source.IndexOf(declaration, StringComparison.Ordinal);
        Assert.True(start >= 0, $"'{declaration}' not found");
        var end = source.IndexOf(endMarker, start + declaration.Length, StringComparison.Ordinal);
        Assert.True(end >= 0);
        return source[start..end];
    }

    private static string FindRepoFile(string relativePath)
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            var candidate = Path.Combine(dir.FullName, relativePath);
            if (File.Exists(candidate)) return candidate;
        }
        throw new FileNotFoundException($"Could not locate {relativePath} above {AppContext.BaseDirectory}.");
    }

    // ---- final fix wave: the panel's XAML (the view cannot be instantiated in a test, so pin the markup) ----

    private static System.Xml.Linq.XDocument SourcesXaml() =>
        System.Xml.Linq.XDocument.Load(FindRepoFile(Path.Combine("native-shell", "CoreVideoPro.WinUI", "Views", "SourcesPage.xaml")));

    private static string? Attr(System.Xml.Linq.XElement e, string local) =>
        e.Attributes().FirstOrDefault(a => a.Name.LocalName == local)?.Value;

    private static System.Xml.Linq.XElement HandsPanel(System.Xml.Linq.XDocument doc) =>
        doc.Descendants().Single(e => Attr(e, "AutomationProperties.AutomationId") == "MukanaHandsPanel");

    [Fact]
    public void HandsRowButtonsCarryTheirRowInTagNotDataContext()
    {
        // App check D1: inside an x:Bind ItemsRepeater template DataContext is not set, so the row buttons did nothing.
        var buttons = HandsPanel(SourcesXaml()).Descendants().Where(e => e.Name.LocalName == "Button" && Attr(e, "Click") is { } c
            && c.StartsWith("OnMukana", StringComparison.Ordinal) && e.Ancestors().Any(a => a.Name.LocalName == "DataTemplate")).ToList();
        Assert.Equal(5, buttons.Count);   // Up, Down, Unpin, wall row action, hands-table Link
        Assert.All(buttons, b => Assert.Equal("{x:Bind}", Attr(b, "Tag")));

        var code = File.ReadAllText(FindRepoFile(Path.Combine("native-shell", "CoreVideoPro.WinUI", "Views", "SourcesPage.xaml.cs")));
        foreach (var handler in buttons.Select(b => Attr(b, "Click")!).Distinct())
        {
            var start = code.IndexOf("private void " + handler + "(", StringComparison.Ordinal);
            Assert.True(start >= 0, handler);
            var next = code.IndexOf("private void ", start + 1, StringComparison.Ordinal);
            var body = code[start..(next < 0 ? code.Length : next)];
            Assert.DoesNotContain("DataContext", body);
        }
        foreach (var row in new[] { "MukanaHandRowViewModel row", "MukanaPinnedRowViewModel row", "MukanaWallPersonViewModel row" })
            Assert.DoesNotContain("DataContext: " + row, code);
        Assert.DoesNotContain("DataContext: ViewModels.MukanaHandRowViewModel", code);
    }

    [Fact]
    public void HandsListsAreDiscoverableInTheAutomationTree()
    {
        // ItemsRepeater has no automation peer: the list ids live on the ScrollViewer that hosts it, and each row has an id and name.
        var panel = HandsPanel(SourcesXaml());
        foreach (var id in new[] { "MukanaPinnedList", "MukanaWallList", "MukanaHandsList" })
        {
            var host = panel.Descendants().Single(e => Attr(e, "AutomationProperties.AutomationId") == id);
            Assert.Equal("ScrollViewer", host.Name.LocalName);
            Assert.False(string.IsNullOrEmpty(Attr(host, "AutomationProperties.Name")));
            Assert.Contains(host.Elements(), e => e.Name.LocalName == "ItemsRepeater");
        }
        Assert.DoesNotContain(panel.Descendants(), e => e.Name.LocalName == "ItemsRepeater" && Attr(e, "AutomationProperties.AutomationId") is not null);
        foreach (var id in new[] { "MukanaPinnedRow", "MukanaWallRow", "MukanaHandRow" })
            Assert.Equal("{x:Bind AutomationName}", Attr(panel.Descendants().Single(e => Attr(e, "AutomationProperties.AutomationId") == id), "AutomationProperties.Name"));
    }

    [Fact]
    public void HandsPanelIsNotUnderTheLayerLock()
    {
        // Pin, add and remove are operator actions, not layout edits: a locked layer must not disable them (final review I2).
        var panel = HandsPanel(SourcesXaml());
        Assert.DoesNotContain(panel.AncestorsAndSelf(), e => Attr(e, "IsEnabled") is { } v && v.Contains("CanEditSelected", StringComparison.Ordinal));
        Assert.DoesNotContain(panel.Descendants(), e => Attr(e, "IsEnabled") is { } v && v.Contains("CanEditSelected", StringComparison.Ordinal));
    }

    [Fact]
    public void AStateQueryOnASceneOffAirWritesNoMembershipLog()
    {
        var panel = File.ReadAllText(FindRepoFile(Path.Combine(ViewModels, "StudioViewModel.MukanaHandsPanel.cs")));
        var query = Body(panel, "private (IReadOnlyList<MukanaWallPerson> People, IReadOnlyList<string> Members) HandsWallQuery(", "    }");
        Assert.Contains("var live = sceneId == PreviewSceneId || sceneId == ActiveSceneId;", query);
        Assert.Contains("MukanaHandMembersFor(scene, log: live)", query);
        var hands = File.ReadAllText(FindRepoFile(Path.Combine(ViewModels, "StudioViewModel.MukanaHands.cs")));
        var members = Body(hands, "private IReadOnlyList<string>? MukanaHandMembersFor(Scene scene, bool log = true)", "_handsLog.Observe(");
        Assert.Contains("if (!log) return members;", members);
    }

    [Fact]
    public void TheHandsTableStillTreatsSpeakerDirectorExcludedAsExcluded()
    {
        // Only the wall's pinned and added people bypass the exclusion; the raised-hands table keeps today's view.
        var hands = File.ReadAllText(FindRepoFile(Path.Combine(ViewModels, "StudioViewModel.MukanaHands.cs")));
        var rows = Body(hands, "internal IReadOnlyList<MukanaHandMatch> MukanaHandRows", "MukanaHandsMatcher.Match(");
        Assert.Contains("excluded.UnionWith(hostIds);", rows);
        Assert.Contains("excluded.UnionWith(reserved);", rows);
        Assert.Contains("if (participant.IsMe) excluded.Add(id);", hands);
    }
}
