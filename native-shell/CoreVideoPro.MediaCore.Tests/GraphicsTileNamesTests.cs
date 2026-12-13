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

    private static GraphicsTileNameCandidate Reg(string id, int slot, string? registered, string? sources = null, string? zoom = null, bool needsSources = false, string title = "") =>
        new(id, slot, true, needsSources, sources, title, zoom, RegisteredName: registered);

    [Fact]
    public void Registered_name_used_when_no_sources_name()
    {
        var plate = Assert.Single(GraphicsTileNames.Resolve([Reg("a", 1, "Bill Davis", zoom: "Bill Davis | 1685 | Austin", title: "Austin")], None).Plates);
        Assert.Equal(("Bill Davis", "Austin", "mukana"), (plate.Name, plate.Title, plate.Origin));
        Assert.True(plate.HasTitle);
    }

    [Fact]
    public void Sources_name_beats_registered()
    {
        var plate = Assert.Single(GraphicsTileNames.Resolve([Reg("a", 1, "Bill Davis", sources: "Bill D.", zoom: "x", title: "CTO")], None).Plates);
        Assert.Equal(("Bill D.", "CTO", "sources"), (plate.Name, plate.Title, plate.Origin));
    }

    [Fact]
    public void Registered_name_names_a_local_input()
    {
        var plate = Assert.Single(GraphicsTileNames.Resolve([Reg("cam", 1, "Bill Davis", zoom: "Logitech BRIO", needsSources: true)], None).Plates);
        Assert.Equal(("Bill Davis", "mukana"), (plate.Name, plate.Origin));
    }

    [Fact]
    public void Zoom_fallback_still_has_no_title()
    {
        var plate = Assert.Single(GraphicsTileNames.Resolve([Reg("a", 1, null, zoom: "Ana", title: "X")], None).Plates);
        Assert.Equal(("zoom", ""), (plate.Origin, plate.Title));
    }

    [Fact]
    public void Person_origin_text_mukana()
    {
        var person = Assert.Single(GraphicsTileNames.People([Reg("a", 1, "Bill Davis")], None, new Dictionary<string, string>(), _ => ""));
        Assert.Equal("from Mukana", person.OriginText);
    }

    [Fact]
    public void SourcesNameWinsThenZoomThenNoPlate()
    {
        var r = GraphicsTileNames.Resolve([Person("a", 1, "Ada", "Zed", title: "CTO"), Person("b", 2, null, "Bo"), Person("c", 3)], None);
        Assert.Equal(2, r.Plates.Count);
        Assert.Equal(("Ada", "CTO", "sources"), (r.Plates[0].Name, r.Plates[0].Title, r.Plates[0].Origin));
        Assert.Equal(("Bo", "zoom"), (r.Plates[1].Name, r.Plates[1].Origin));
        Assert.Equal(("c", "no-name"), (r.Skipped[0].SourceId, r.Skipped[0].Reason));
    }

    [Theory]
    [InlineData("J.J. Mc Kenna | 1383 | Santa Venetia, CA", "J.J. Mc Kenna")]
    [InlineData("Ana|1234", "Ana")]
    [InlineData("Ana | Oslo", "Ana")]
    [InlineData("Ana / 1234 / Oslo", "Ana")]
    [InlineData("AC/DC Fan", "AC/DC Fan")]
    [InlineData("Ana / Interpreter", "Ana / Interpreter")]
    [InlineData("| 1234 | Oslo", "| 1234 | Oslo")]
    [InlineData("Plain Name", "Plain Name")]
    [InlineData("Ana / ١٢٣٤", "Ana / ١٢٣٤")] // final fix wave M6: a PIN is four ASCII digits, not any Unicode digits
    public void NameOnlyKeepsOnlyTheName(string zoom, string expected) => Assert.Equal(expected, GraphicsTileNames.NameOnly(zoom));

    [Fact]
    public void ResolveShowsTheZoomNameOnly()
    {
        var plate = Assert.Single(GraphicsTileNames.Resolve([Person("z", 1, null, "J.J. Mc Kenna | 1383 | Santa Venetia, CA")], None).Plates);
        Assert.Equal(("J.J. Mc Kenna", "zoom"), (plate.Name, plate.Origin));
        var person = Assert.Single(GraphicsTileNames.People([Person("z", 1, null, "J.J. Mc Kenna | 1383 | Santa Venetia, CA")], None, new Dictionary<string, string>(), _ => ""));
        Assert.Equal("J.J. Mc Kenna", person.Name);
    }

    /// <summary>Final fix wave M7: the junk flags judge the stripped name, so a long place or an email after the PIN raises nothing.</summary>
    [Fact]
    public void JunkFlagsJudgeTheNameOnlyNotThePlaceOrEmail()
    {
        const string zoom = "Ana Lee | 1383 | ana.lee@example.com, Llanfairpwllgwyngyllgogerychwyrndrobwllllantysiliogogogoch, Wales";
        var plate = Assert.Single(GraphicsTileNames.Resolve([Person("z", 1, null, zoom)], None).Plates);
        Assert.Equal("Ana Lee", plate.Name);
        Assert.Empty(plate.Flags);
        var person = Assert.Single(GraphicsTileNames.People([Person("z", 1, null, zoom)], None, new Dictionary<string, string>(), _ => ""));
        Assert.Empty(person.Flags);
    }

    [Fact]
    public void SourcesNameIsNeverStripped()
    {
        var plate = Assert.Single(GraphicsTileNames.Resolve([Person("a", 1, "Ana | Producer", "Zed")], None).Plates);
        Assert.Equal(("Ana | Producer", "sources"), (plate.Name, plate.Origin));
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
        var talk = GraphicsTileNames.Templates(Row("talk-studio-lower-third"), catalog, []);
        Assert.Equal(("talk-studio-tile-name", "talk-studio-tile-name-compact", false), (talk.Full, talk.Compact, talk.Chosen));
        var news = GraphicsTileNames.Templates(Row("news-signal-tile-name"), catalog, []);
        Assert.Equal(("news-signal-tile-name", 2, "news-signal-tile-name-compact", 2, true), (news.Full, news.FullVersion, news.Compact, news.CompactVersion, news.Chosen));
        var curated = GraphicsTileNames.Templates(Row("curated"), catalog, []);
        Assert.Equal(("minimal-line-tile-name", "minimal-line-tile-name-compact", false), (curated.Full, curated.Compact, curated.Chosen));
        Assert.False(GraphicsTileNames.Templates(Row(""), catalog, []).Chosen);
    }

    // Task 8.1 (owner ruling 2026-12-03): a Tile names row's look is (a) its own, else (b) the show's (the pack of its guest or lower
    // third row), else (c) its saved style on the fallback plates, and only last (d) the minimal-line default. Never bare text.
    private static NativeGraphicsTemplate[] LookCatalog() => [
        T("talk-studio-lower-third", "talk-studio"), T("talk-studio-tile-name", "talk-studio", "full"), T("talk-studio-tile-name-compact", "talk-studio", "compact"),
        T("news-signal-lower-third", "news-signal"), T("news-signal-tile-name", "news-signal", "full"), T("news-signal-tile-name-compact", "news-signal", "compact"),
        T("minimal-line-tile-name", "minimal-line", "full"), T("minimal-line-tile-name-compact", "minimal-line", "compact"),
        T("pairless-lower-third", "pairless"), T("design-guest-a1b2c3", ""), T("centered-title", "") with { Family = "title" }];
    private static GraphicsPlaylistRow TileRow(string templateId = "") =>
        new() { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", TemplateId = templateId, TemplateVersion = templateId.Length == 0 ? 0 : 2 };
    private static GraphicsPlaylistRow ShowRow(string id, string kind, string templateId) =>
        new() { Id = id, Kind = kind, Name = id, TemplateId = templateId, TemplateVersion = 2 };

    [Fact]
    public void ARowWithNoLookFollowsTheShowsGuestLowerThirdPack()
    {
        var tile = TileRow();
        GraphicsPlaylistRow[] show = [ShowRow("title", GraphicsPlaylistRow.Title, "centered-title"), ShowRow("guest", GraphicsPlaylistRow.Guest, "talk-studio-lower-third"), tile];
        var pair = GraphicsTileNames.Templates(tile, LookCatalog(), show);
        Assert.Equal(("talk-studio-tile-name", 2, "talk-studio-tile-name-compact", 2, false, "talk-studio", GraphicsTileNames.LookShow),
            (pair.Full, pair.FullVersion, pair.Compact, pair.CompactVersion, pair.Chosen, pair.Pack, pair.Look));
        // The row's saved style (every row carries one) does not recolour a show look: the show's palette does.
        Assert.True(tile.Style.IsValid);
        Assert.Null(GraphicsTileNames.Overrides(tile, LookCatalog(), show));
    }

    [Fact]
    public void TheRowsOwnLookWinsOverTheShow()
    {
        GraphicsPlaylistRow[] show = [ShowRow("guest", GraphicsPlaylistRow.Guest, "talk-studio-lower-third")];
        var chosen = GraphicsTileNames.Templates(TileRow("news-signal-tile-name"), LookCatalog(), show);
        Assert.Equal(("news-signal-tile-name", "news-signal-tile-name-compact", true, "news-signal", GraphicsTileNames.LookRow), (chosen.Full, chosen.Compact, chosen.Chosen, chosen.Pack, chosen.Look));
        var packTemplate = GraphicsTileNames.Templates(TileRow("news-signal-lower-third"), LookCatalog(), show);
        Assert.Equal(("news-signal-tile-name", "news-signal-tile-name-compact", false, GraphicsTileNames.LookRow), (packTemplate.Full, packTemplate.Compact, packTemplate.Chosen, packTemplate.Look));
        var designed = GraphicsTileNames.Templates(TileRow() with { TemplateId = "design-plate-a1b2c3", TemplateVersion = 3, TileCompact = new("design-plate-compact-d4e5f6", 2) }, LookCatalog(), show);
        Assert.Equal(("design-plate-a1b2c3", "design-plate-compact-d4e5f6", GraphicsTileNames.LookRow), (designed.Full, designed.Compact, designed.Look));
    }

    [Fact]
    public void GuestAndLowerThirdRowsCountAndALookWithoutAPairIsSkipped()
    {
        var tile = TileRow();
        GraphicsPlaylistRow[] show = [ShowRow("named", GraphicsPlaylistRow.Title, "news-signal-lower-third"), ShowRow("designed", GraphicsPlaylistRow.Guest, "design-guest-a1b2c3"),
            ShowRow("pairless", GraphicsPlaylistRow.Guest, "pairless-lower-third"), ShowRow("guest", GraphicsPlaylistRow.Guest, "talk-studio-lower-third"), tile];
        // One news lower third and one talk guest: a tie, broken by pack id. The design (no pack) and the pack with no pair do not count.
        Assert.Equal("news-signal", GraphicsTileNames.Templates(tile, LookCatalog(), show).Pack);
        var noGuestPack = show.Where(r => r.Id != "guest").ToArray();
        var fromLowerThird = GraphicsTileNames.Templates(tile, LookCatalog(), noGuestPack);
        Assert.Equal(("news-signal-tile-name-compact", GraphicsTileNames.LookShow), (fromLowerThird.Compact, fromLowerThird.Look));
        Assert.Equal("news-signal", GraphicsTileNames.ShowPack(noGuestPack, LookCatalog()));
        Assert.Null(GraphicsTileNames.ShowPack([ShowRow("title", GraphicsPlaylistRow.Title, "centered-title"), tile], LookCatalog()));
    }

    // Fix round 1, I3 (coordinator ruling): one row-order-independent rule for the show's look: the pack most guest / lower third rows
    // use, ties by pack id.
    [Fact]
    public void TheShowsLookIsTheMostUsedPackAndReorderingRowsNeverChangesIt()
    {
        var tile = TileRow();
        GraphicsPlaylistRow[] show = [ShowRow("guest-talk", GraphicsPlaylistRow.Guest, "talk-studio-lower-third"), ShowRow("guest-news", GraphicsPlaylistRow.Guest, "news-signal-lower-third"),
            ShowRow("lt-news", GraphicsPlaylistRow.Title, "news-signal-lower-third"), ShowRow("title", GraphicsPlaylistRow.Title, "centered-title"), tile];
        Assert.Equal("news-signal", GraphicsTileNames.ShowPack(show, LookCatalog()));
        Assert.Equal("news-signal", GraphicsTileNames.ShowPack([.. show.Reverse()], LookCatalog()));
        Assert.Equal("news-signal", GraphicsTileNames.Templates(tile, LookCatalog(), [.. show.Reverse()]).Pack);
        // A tie (one talk guest, one news guest) is the same in either order.
        GraphicsPlaylistRow[] tie = [show[0], show[1], tile];
        Assert.Equal("news-signal", GraphicsTileNames.ShowPack(tie, LookCatalog()));
        Assert.Equal("news-signal", GraphicsTileNames.ShowPack([tie[1], tie[0], tile], LookCatalog()));
        // Reordering is not a look change, so it never re-syncs the plates.
        Assert.Equal(GraphicsTileNamesLook.ShowSignature(show), GraphicsTileNamesLook.ShowSignature([.. show.Reverse()]));
    }

    // Fix round 1, I1 (coordinator ruling): a plate's band is never less than 25 % opaque, whatever the style, the show palette or the row's
    // overrides; the colour is kept and only its alpha is raised.
    private static int Alpha(string colour) => Convert.ToInt32(colour[7..9], 16);

    [Fact]
    public void APlatesBandIsNeverUnder25PercentWhateverTheStyleOrPalette()
    {
        var accent = TileRow() with { Style = LowerThirdAppearance.FromPreset("minimal-accent") }; // background opacity 0
        Assert.Equal(0, accent.Style.BackgroundOpacity);
        var styled = GraphicsTileNames.PlatePalette(GraphicsPalette.Default, accent, LookCatalog(), [accent]);
        Assert.Equal("#0C111840", styled[GraphicsPalette.Primary]);
        Assert.Equal("#0C111840", styled[GraphicsPalette.Surface]);
        var clear = GraphicsPalette.Default.With(GraphicsPalette.Primary, "#11223300").With(GraphicsPalette.Surface, "#11223310");
        GraphicsPlaylistRow[] show = [ShowRow("guest", GraphicsPlaylistRow.Guest, "talk-studio-lower-third"), TileRow()];
        var fromShow = GraphicsTileNames.PlatePalette(clear, TileRow(), LookCatalog(), show);
        Assert.Equal("#11223340", fromShow[GraphicsPalette.Primary]);
        Assert.Equal("#11223340", fromShow[GraphicsPalette.Surface]);
        var overridden = TileRow() with { BrandOverrides = new Dictionary<string, string> { [GraphicsPalette.Primary] = "#FF000000", [GraphicsPalette.Accent] = "#00FF0020" } };
        var fromRow = GraphicsTileNames.PlatePalette(GraphicsPalette.Default, overridden, LookCatalog(), show);
        Assert.Equal("#FF000040", fromRow[GraphicsPalette.Primary]);
        Assert.Equal("#00FF0040", fromRow[GraphicsPalette.Accent]);
        // Opaque enough colours are untouched.
        Assert.Equal(GraphicsPalette.Default.Resolve()[GraphicsPalette.Primary], GraphicsTileNames.PlatePalette(GraphicsPalette.Default, TileRow(), LookCatalog(), show)[GraphicsPalette.Primary]);
        Assert.All(new[] { styled, fromShow, fromRow }, palette => Assert.All(palette.Where(p => p.Key is not (GraphicsPalette.OnPrimary or GraphicsPalette.OnPrimaryMuted or GraphicsPalette.OnSecondary or GraphicsPalette.OnAccent)),
            p => Assert.True(Alpha(p.Value) >= 0x40, $"{p.Key} = {p.Value}")));
    }

    // Fix round 1, I2 (coordinator ruling): a style counts only when it differs from the style a new row gets; otherwise the show palette
    // colours minimal-line's plates.
    [Fact]
    public void ADefaultStyleWithNoShowLookUsesTheShowPalette()
    {
        GraphicsPlaylistRow[] Show(GraphicsPlaylistRow tile) => [ShowRow("title", GraphicsPlaylistRow.Title, "centered-title"), tile];
        var showPalette = GraphicsPalette.Default.With(GraphicsPalette.Primary, "#AA1122E6");
        var explicitDefault = TileRow() with { Style = new LowerThirdAppearance { Preset = "compact-solid", Anchor = "lower-left", FontFamily = "Segoe UI", NameSize = 42, TitleSize = 28,
            NameColor = "#F4F7FA", TitleColor = "#44C1A1", BackgroundColor = "#0C1118", AccentColor = "#44C1A1", BackgroundOpacity = 0.9 } };
        foreach (var tile in new[] { TileRow(), explicitDefault })
        {
            var pair = GraphicsTileNames.Templates(tile, LookCatalog(), Show(tile));
            Assert.Equal(("minimal-line-tile-name-compact", "minimal-line", GraphicsTileNames.LookFallback), (pair.Compact, pair.Pack, pair.Look));
            Assert.Null(GraphicsTileNames.Overrides(tile, LookCatalog(), Show(tile)));
            Assert.Equal("#AA1122E6", GraphicsTileNames.PlatePalette(showPalette, tile, LookCatalog(), Show(tile))[GraphicsPalette.Primary]);
        }
        Assert.False(GraphicsTileNames.IsCustomStyle(new LowerThirdAppearance()));
        Assert.True(GraphicsTileNames.IsCustomStyle(new LowerThirdAppearance { BackgroundColor = "#202A36" }));
        Assert.False(GraphicsTileNames.IsCustomStyle(new LowerThirdAppearance { Preset = "not-a-preset" }));
    }

    [Fact]
    public void WithNoShowLookTheRowsSavedStyleColoursTheFallbackPlates()
    {
        var tile = TileRow() with { Style = new LowerThirdAppearance { BackgroundColor = "#202A36", BackgroundOpacity = .9, NameColor = "#F4F7FA", TitleColor = "#44C1A1", AccentColor = "#44C1A1" } };
        GraphicsPlaylistRow[] show = [ShowRow("title", GraphicsPlaylistRow.Title, "centered-title"), tile];
        var pair = GraphicsTileNames.Templates(tile, LookCatalog(), show);
        Assert.Equal(("minimal-line-tile-name", "minimal-line-tile-name-compact", "minimal-line", GraphicsTileNames.LookStyle), (pair.Full, pair.Compact, pair.Pack, pair.Look));
        var overrides = GraphicsTileNames.Overrides(tile, LookCatalog(), show)!;
        Assert.Equal("#202A36E6", overrides[GraphicsPalette.Primary]);
        Assert.Equal("#202A36E6", overrides[GraphicsPalette.Surface]); // a band on brand.surface (minimal-line) takes the style's background too
        Assert.Equal("#F4F7FAFF", overrides[GraphicsPalette.OnPrimary]);
        Assert.Equal("#44C1A1FF", overrides[GraphicsPalette.OnPrimaryMuted]);
        Assert.Equal("#44C1A1FF", overrides[GraphicsPalette.Accent]);
        // The row's own palette overrides still win over its saved style.
        var red = GraphicsTileNames.Overrides(tile with { BrandOverrides = new Dictionary<string, string> { [GraphicsPalette.Accent] = "#FF0000FF" } }, LookCatalog(), show)!;
        Assert.Equal("#FF0000FF", red[GraphicsPalette.Accent]);
        Assert.Equal("#202A36E6", red[GraphicsPalette.Primary]);
    }

    [Fact]
    public void WithNoShowLookAndNoUsableStyleThePlatesAreTheMinimalLineDefault()
    {
        var tile = TileRow() with { Style = new LowerThirdAppearance { Preset = "not-a-preset" } };
        var pair = GraphicsTileNames.Templates(tile, LookCatalog(), [tile]);
        Assert.Equal(("minimal-line-tile-name-compact", GraphicsTileNames.LookFallback), (pair.Compact, pair.Look));
        Assert.Null(GraphicsTileNames.Overrides(tile, LookCatalog(), [tile]));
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
