using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsTileNamesTests
{
    private static GraphicsTileNameCandidate Person(string id, int slot, string? sources = null, string? zoom = null, bool needsSources = false, string title = "") =>
        new(id, slot, true, needsSources, sources, title, zoom);
    private static readonly string[] None = [];

    [Fact]
    public void SourcesNameWinsThenZoomThenNoPlate()
    {
        var r = GraphicsTileNames.Resolve([Person("a", 1, "Ada", "Zed", title: "CTO"), Person("b", 2, null, "Bo"), Person("c", 3)], None);
        Assert.Equal(2, r.Plates.Count);
        Assert.Equal(("Ada", "CTO", "sources"), (r.Plates[0].Name, r.Plates[0].Title, r.Plates[0].Origin));
        Assert.Equal(("Bo", "zoom"), (r.Plates[1].Name, r.Plates[1].Origin));
        Assert.Equal(("c", "no-name"), (r.Skipped[0].SourceId, r.Skipped[0].Reason));
    }

    [Fact]
    public void CameraWithoutSourcesNameGetsNoPlate()
    {
        var r = GraphicsTileNames.Resolve([Person("cam", 1, null, "Logitech BRIO", needsSources: true)], None);
        Assert.Empty(r.Plates); Assert.Equal("no-name", Assert.Single(r.Skipped).Reason);
    }

    [Fact]
    public void ScreenMediaAndBrowserNeverQualify()
    {
        var r = GraphicsTileNames.Resolve([new("scr", 1, false, true, "Screen", "T", null), new("m", 2, false, false, null, "", "Clip")], None);
        Assert.Empty(r.Plates); Assert.Empty(r.Skipped);
    }

    [Fact]
    public void ZoomFallbackHasNoTitle()
    {
        var plate = Assert.Single(GraphicsTileNames.Resolve([Person("z", 1, null, "Host", title: "Ignored")], None).Plates);
        Assert.Equal("", plate.Title); Assert.Equal("zoom", plate.Origin);
    }

    [Fact]
    public void OddNamesResolveHonestly()
    {
        var r = GraphicsTileNames.Resolve([Person("a", 1, "  ", "Ana"), Person("b", 2, " ", "  "), Person("c", 3, "مريم"), Person("d", 4, new string('x', 200)), Person("e", 5, "🎉🎉")], None);
        Assert.Equal(("Ana", "zoom"), (r.Plates[0].Name, r.Plates[0].Origin));
        Assert.Equal("b", Assert.Single(r.Skipped).SourceId);
        Assert.Equal("no-name", r.Skipped[0].Reason);
        Assert.Equal(("مريم", "sources"), (r.Plates[1].Name, r.Plates[1].Origin)); Assert.Empty(r.Plates[1].Flags);
        Assert.Contains(GraphicsTileNames.TooLong, r.Plates[2].Flags);
        Assert.Contains(GraphicsTileNames.EmojiOnly, r.Plates[3].Flags);
    }

    [Fact]
    public void TheHostsOwnSelfViewNeverGetsAPlateEvenWhenRouted()
    {
        // Final review M1: the CoreVideo user's own video (Zoom's is_me) assigned to a Show Input is never named, not even with a Sources name.
        var self = new GraphicsTileNameCandidate("zoom:1", 1, true, false, "Studio", "", "CoreVideo Bot", IsSelf: true);
        var r = GraphicsTileNames.Resolve([self, Person("zoom:2", 2, null, "Ada")], None);
        Assert.Equal("zoom:2", Assert.Single(r.Plates).SourceId);
        Assert.Equal(("zoom:1", GraphicsTileNames.SelfView), (r.Skipped[0].SourceId, r.Skipped[0].Reason));
        var people = GraphicsTileNames.People([self], None, new Dictionary<string, string>(), _ => "shown");
        Assert.Equal(GraphicsTileNames.SelfView, Assert.Single(people).Reason);
        Assert.Equal("", people[0].TileState);
        Assert.Equal("your own video never gets a tile name", people[0].ReasonText);
    }

    [Fact]
    public void TheCoresIsMeReachesTheRosterContext()
    {
        // The core's participant rows carry "isMe" (ZoomEngineRuntime/ZoomEngineState); the shell keeps it so the self-view can be excluded.
        var raw = JsonSerializer.Deserialize<IReadOnlyList<RawParticipantEvent>>("""[{"userId":"1","displayName":"Bot","isMe":true},{"userId":"2","displayName":"Ada"}]""",
            new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        var mapped = LiveProductionSync.MapRawParticipants(raw);
        Assert.Equal([true, false], mapped.Select(p => p.IsMe));
        var spine = JsonSerializer.Deserialize<ZoomMediaSpineParticipant>("""{"sdkUserId":"1","displayName":"Bot","isMe":true}""", new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        Assert.True(spine.IsMe);
        var merged = ZoomMediaSpineSnapshotMerger.ToCaptureSnapshot(new ZoomMediaSpineNativeSnapshot { MeetingState = "in-meeting", Participants = [spine] });
        Assert.True(Assert.Single(merged.Participants).IsMe);
    }

    [Fact]
    public void ControlAndBidiOverrideCharactersNeverReachAPlate()
    {
        // Zoom names are untrusted and land on Program: C0/C1 controls and bidi embeddings, overrides and isolates are stripped; a right-to-left
        // name itself is untouched.
        var r = GraphicsTileNames.Resolve([
            Person("a", 1, null, "Ada\u0007\u0000 \u202ELovelace\u202C"), Person("b", 2, "\u2066Bo\u2069", title: "C\u0085T\u001bO"),
            Person("c", 3, null, "\u202E\u0001"), Person("d", 4, "مريم")], None);
        Assert.Equal(("Ada Lovelace", "zoom"), (r.Plates[0].Name, r.Plates[0].Origin));
        Assert.Equal(("Bo", "CTO"), (r.Plates[1].Name, r.Plates[1].Title));
        Assert.Equal("مريم", r.Plates[2].Name);
        Assert.Equal(("c", "no-name"), (Assert.Single(r.Skipped).SourceId, r.Skipped[0].Reason));
    }

    [Theory]
    [InlineData("iPhone", GraphicsTileNames.DeviceName)]
    [InlineData("Zoom user", GraphicsTileNames.GenericName)]
    [InlineData("Guest 2", GraphicsTileNames.GenericName)]
    [InlineData("ada@example.com", GraphicsTileNames.Email)]
    [InlineData("DESKTOP-4F2K9QZ", GraphicsTileNames.DeviceName)]
    public void JunkFlagsMatchTheSpecExamples(string name, string flag) => Assert.Contains(flag, GraphicsTileNames.JunkFlags(name));

    [Fact]
    public void CleanNameHasNoFlagsAndWordsMatch()
    {
        Assert.Empty(GraphicsTileNames.JunkFlags("Ada Otieno"));
        Assert.Equal("Looks like a device name", GraphicsTileNames.FlagText(GraphicsTileNames.DeviceName));
        Assert.Equal("Generic Zoom name", GraphicsTileNames.FlagText(GraphicsTileNames.GenericName));
        Assert.Equal("No letters", GraphicsTileNames.FlagText(GraphicsTileNames.EmojiOnly));
        Assert.Equal("An email address", GraphicsTileNames.FlagText(GraphicsTileNames.Email));
        Assert.Equal("Over 40 characters", GraphicsTileNames.FlagText(GraphicsTileNames.TooLong));
    }

    [Fact]
    public void SeventeenPeopleGiveSixteenPlatesAndOneOverLimit()
    {
        var people = Enumerable.Range(1, 17).Select(i => Person($"p{i:00}", i, $"P{i}")).Reverse().ToArray();
        var r = GraphicsTileNames.Resolve(people, None);
        Assert.Equal(16, r.Plates.Count); Assert.Equal("p01", r.Plates[0].SourceId);
        var skip = Assert.Single(r.Skipped); Assert.Equal(("p17", "over-limit"), (skip.SourceId, skip.Reason));
    }

    [Fact]
    public void HiddenSourceIsSkipped()
    {
        var r = GraphicsTileNames.Resolve([Person("a", 1, "Ada"), Person("b", 2, "Bo")], ["a"]);
        Assert.Equal("b", Assert.Single(r.Plates).SourceId); Assert.Equal(("a", "hidden"), (r.Skipped[0].SourceId, r.Skipped[0].Reason));
    }

    [Fact]
    public void PlateHasTitleAndEntryCarriesNameAndTitle()
    {
        var plate = Assert.Single(GraphicsTileNames.Resolve([Person("a", 4, "Ada", title: "CTO")], None).Plates);
        Assert.True(plate.HasTitle);
        var entry = GraphicsTileNames.Entry(new GraphicsPlaylistRow { Id = "tn", Kind = GraphicsPlaylistRow.TileNames, Name = "T" }, plate);
        Assert.Equal(("tn", "a", "Ada", "CTO", (int?)4), (entry.RowId, entry.SourceId, entry.Label, entry.Title, entry.SlotNumber));
        Assert.False(Assert.Single(GraphicsTileNames.Resolve([Person("b", 1, null, "Bo")], None).Plates).HasTitle);
    }

    private static NativeGraphicsTemplate T(string id, string pack, string tile = "") => new()
    {
        TemplateId = id, TemplateVersion = 2, Family = "lower-third", Pack = pack.Length == 0 ? null : new NativeGraphicsTemplatePack { Id = pack }, TileName = tile,
    };

    [Fact]
    public void TemplatesUseThePackPairAndFlagUnchosen()
    {
        NativeGraphicsTemplate[] catalog = [T("talk-studio-lower-third", "talk-studio"), T("talk-studio-tile-name", "talk-studio", "full"), T("talk-studio-tile-name-compact", "talk-studio", "compact"),
            T("news-signal-tile-name", "news-signal", "full"), T("news-signal-tile-name-compact", "news-signal", "compact"),
            T("minimal-line-tile-name", "minimal-line", "full"), T("minimal-line-tile-name-compact", "minimal-line", "compact"), T("curated", "")];
        GraphicsPlaylistRow Row(string id) => new() { Id = "tn", Kind = GraphicsPlaylistRow.TileNames, Name = "T", TemplateId = id, TemplateVersion = id.Length == 0 ? 0 : 2 };
        var talk = GraphicsTileNames.Templates(Row("talk-studio-lower-third"), catalog);
        Assert.Equal(("talk-studio-tile-name", "talk-studio-tile-name-compact", false), (talk.Full, talk.Compact, talk.Chosen));
        var news = GraphicsTileNames.Templates(Row("news-signal-tile-name"), catalog);
        Assert.Equal(("news-signal-tile-name", 2, "news-signal-tile-name-compact", 2, true), (news.Full, news.FullVersion, news.Compact, news.CompactVersion, news.Chosen));
        var curated = GraphicsTileNames.Templates(Row("curated"), catalog);
        Assert.Equal(("minimal-line-tile-name", "minimal-line-tile-name-compact", false), (curated.Full, curated.Compact, curated.Chosen));
        Assert.False(GraphicsTileNames.Templates(Row(""), catalog).Chosen);
    }

    [Fact]
    public void HiddenSourceIdsRoundTripThroughShowFileHooks()
    {
        var row = new GraphicsPlaylistRow { Id = "tn", Kind = GraphicsPlaylistRow.TileNames, Name = "T", Slot = GraphicsSlots.TileNames, HiddenSourceIds = ["a", "b"] };
        Assert.True(row.IsValid);
        var json = JsonSerializer.Serialize(GraphicsShowPackageRows.ForExport(row), GraphicsDocumentStore.JsonOptions);
        var back = GraphicsShowPackageRows.ForImport(JsonSerializer.Deserialize<GraphicsPlaylistRow>(json, GraphicsDocumentStore.JsonOptions)!);
        Assert.Equal(["a", "b"], back.HiddenSourceIds);
        Assert.DoesNotContain("hiddenSourceIds", JsonSerializer.Serialize(row with { HiddenSourceIds = null }, GraphicsDocumentStore.JsonOptions));
    }

    [Fact]
    public void HiddenSourceIdsOnlyOnTileNames()
    {
        GraphicsPlaylistRow Tn(IReadOnlyList<string>? ids) => new() { Id = "tn", Kind = GraphicsPlaylistRow.TileNames, Name = "T", HiddenSourceIds = ids };
        Assert.True(Tn(["a"]).IsValid); Assert.True(Tn(null).IsValid);
        Assert.False(new GraphicsPlaylistRow { Id = "t", Kind = GraphicsPlaylistRow.Title, Name = "T", HiddenSourceIds = ["a"] }.IsValid);
    }

    [Fact]
    public void WhitespaceOnlyTitleIsNoTitle()
    {
        var plate = Assert.Single(GraphicsTileNames.Resolve([Person("a", 1, "Ada", title: "    ")], None).Plates);
        Assert.Equal("", plate.Title); Assert.False(plate.HasTitle);
        var padded = Assert.Single(GraphicsTileNames.Resolve([Person("b", 1, " Bo ", title: " CTO ")], None).Plates);
        Assert.Equal(("Bo", "CTO"), (padded.Name, padded.Title));
    }

    [Fact]
    public void HiddenListIsBoundedAndNeverMakesTheRowUnsaveable()
    {
        var row = new GraphicsPlaylistRow { Id = "tn", Kind = GraphicsPlaylistRow.TileNames, Name = "T" };
        for (var i = 0; i < 65; i++) row = row.WithHiddenSource($"s{i}");
        Assert.Equal(64, row.HiddenSourceIds!.Count); Assert.Equal("s64", row.HiddenSourceIds[0]); Assert.DoesNotContain("s0", row.HiddenSourceIds);
        Assert.True(row.IsValid);
        Assert.Equal(64, row.WithHiddenSource("s10").HiddenSourceIds!.Count); Assert.Equal("s10", row.WithHiddenSource("s10").HiddenSourceIds![0]);
        var removed = row.WithoutHiddenSource("s64");
        Assert.Equal(63, removed.HiddenSourceIds!.Count); Assert.DoesNotContain("s64", removed.HiddenSourceIds);
        Assert.Null(new GraphicsPlaylistRow { Id = "tn", Kind = GraphicsPlaylistRow.TileNames, Name = "T" }.WithHiddenSource("a").WithoutHiddenSource("a").HiddenSourceIds);
    }

    [Fact]
    public void OverCapHiddenListLoadsTrimmedToTheNewest64AndSaves()
    {
        var ids = string.Join(",", Enumerable.Range(0, 80).Select(i => $"\"s{i}\""));
        var json = $$"""{"id":"tn","kind":"tileNames","name":"T","hiddenSourceIds":[{{ids}}]}""";
        var row = JsonSerializer.Deserialize<GraphicsPlaylistRow>(json, GraphicsDocumentStore.JsonOptions)!;
        Assert.True(row.IsValid); Assert.Equal(64, row.HiddenSourceIds!.Count);
        Assert.Equal(["s0", "s1"], row.HiddenSourceIds.Take(2).ToArray()); Assert.Equal("s63", row.HiddenSourceIds[^1]);
        var back = JsonSerializer.Deserialize<GraphicsPlaylistRow>(JsonSerializer.Serialize(row, GraphicsDocumentStore.JsonOptions), GraphicsDocumentStore.JsonOptions)!;
        Assert.Equal(row.HiddenSourceIds, back.HiddenSourceIds);
    }

    [Fact]
    public void ProgramShowsAZoomWindowOnlyForAScreenSourceNamedZoom()
    {
        Assert.True(GraphicsTileNames.ProgramShowsZoomWindow([(true, "Zoom Meeting"), (false, "Cam")]));
        Assert.True(GraphicsTileNames.ProgramShowsZoomWindow([(true, "my zoom window")]));
        Assert.False(GraphicsTileNames.ProgramShowsZoomWindow([(false, "Zoom Meeting")])); // not a screen source
        Assert.False(GraphicsTileNames.ProgramShowsZoomWindow([(true, "Slides")]));
        Assert.False(GraphicsTileNames.ProgramShowsZoomWindow([]));
    }
}
