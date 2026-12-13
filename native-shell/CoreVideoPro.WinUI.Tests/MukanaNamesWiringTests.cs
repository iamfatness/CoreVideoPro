using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>The pure helpers the Studio view model's Mukana names partial is built on (#1425, Task 6). The view model
/// itself is not constructible in tests.</summary>
public sealed class MukanaNamesWiringTests
{
    private const string BillRaw = "Bill Davis | 1685 | Austin";

    private static MukanaPanelist? Reg(int pin) =>
        pin == 1685 ? new MukanaPanelist(1685, "Bill Davis", "Austin", true) : null;

    private static Participant Guest(string id, string name, bool me = false) => new() { Id = id, Name = name, IsMe = me };

    [Fact]
    public void Typed_names_never_include_mukana_values()
    {
        var candidates = MukanaNameCandidates.From([Guest("1", BillRaw)], []);
        var book = OnAirNames.Build(candidates, MukanaNames.Resolve(candidates, new Dictionary<int, string>(), Reg), enabled: true);
        var typed = new Dictionary<string, string>(StringComparer.Ordinal) { ["capture:cam"] = "Main camera" };

        var effective = book.Effective(typed);

        Assert.Equal("Bill Davis", effective["zoom:1"]);
        Assert.NotSame(typed, effective);
        Assert.Single(typed);
        Assert.Equal("Main camera", typed["capture:cam"]);
        Assert.False(typed.ContainsKey("zoom:1"));
    }

    [Fact]
    public void Hand_candidates_keep_raw_zoom_name()
    {
        var candidates = MukanaNameCandidates.From([Guest("1", BillRaw), Guest("2", "Ann Lee")], [("capture:cam", "USB Capture")]);

        Assert.Equal(BillRaw, candidates.Single(c => c.SourceId == "zoom:1").RawName);
        Assert.True(candidates.Single(c => c.SourceId == "zoom:1").IsZoom);
        Assert.False(candidates.Single(c => c.SourceId == "capture:cam").IsZoom);

        // The hands wall reads the same raw names, so a PIN in the Zoom name still matches its hand.
        var hands = candidates.Select(c => new MukanaHandCandidate(c.SourceId, c.RawName, true)).ToList();
        var (hit, kind, _) = MukanaHandsMatcher.ResolveOne(new MukanaHand("Bill Davis", 1685, "Austin", MukanaHandStatus.Raised),
            new Dictionary<int, string>(), hands, MukanaHandsMatcher.NormalizeAll(hands));
        Assert.Equal("zoom:1", hit?.SourceId);
        Assert.Equal(MukanaMatchKind.NumberInName, kind);
    }

    [Fact]
    public void Candidates_include_self_skip_blank_ids_and_keep_first_local()
    {
        var candidates = MukanaNameCandidates.From([Guest("me", "Operator", me: true), Guest("", "Ghost")],
            [("capture:a", "Cam A"), ("capture:a", "Cam A again")]);

        Assert.Equal(["zoom:me", "capture:a"], candidates.Select(c => c.SourceId));
        Assert.Equal("Cam A", candidates[1].RawName);
    }

    [Fact]
    public void Default_name_cleans_a_zoom_input_the_book_has_not_seen()
    {
        var book = OnAirNameBook.Empty;

        Assert.Equal("Bill Davis", OnAirNames.DefaultNameOrCleaned(book, "zoom:9", BillRaw));
        Assert.Equal("USB | Capture", OnAirNames.DefaultNameOrCleaned(book, "capture:cam", "USB | Capture"));
        Assert.Equal(BillRaw, OnAirNames.DefaultNameOrCleaned(book, null, BillRaw));
    }

    [Fact]
    public void Default_name_uses_the_book_for_a_known_input()
    {
        var candidates = MukanaNameCandidates.From([Guest("1", "Will | 1685")], []);
        var book = OnAirNames.Build(candidates, MukanaNames.Resolve(candidates, new Dictionary<int, string>(), Reg), enabled: true);

        Assert.Equal("Bill Davis", OnAirNames.DefaultNameOrCleaned(book, "zoom:1", "Will | 1685"));
        // Idempotent when the caller already holds the default.
        Assert.Equal("Bill Davis", OnAirNames.DefaultNameOrCleaned(book, "zoom:1", "Bill Davis"));
    }

    [Fact]
    public void Secondary_text_takes_the_mukana_location_only_without_a_stored_line()
    {
        var candidates = MukanaNameCandidates.From([Guest("1", BillRaw)], []);
        var book = OnAirNames.Build(candidates, MukanaNames.Resolve(candidates, new Dictionary<int, string>(), Reg), enabled: true);

        Assert.Equal(("Austin", ""), OnAirNames.DefaultTitleOrg(book, "zoom:1", "Panelist", "Room 1"));
        Assert.Equal(("Panelist", "Room 1"), OnAirNames.DefaultTitleOrg(book, "zoom:2", "Panelist", "Room 1"));
        Assert.Equal(("Panelist", "Room 1"), OnAirNames.DefaultTitleOrg(OnAirNameBook.Empty, "zoom:1", "Panelist", "Room 1"));
    }

    // #1425 review C1/I1: a default name or line (Mukana, cleaned Zoom, or one shown when a dialog opened) is never typed text.
    [Fact]
    public void IsDefaultText_recognises_the_mukana_name_the_cleaned_zoom_name_and_the_open_time_default()
    {
        var candidates = MukanaNameCandidates.From([Guest("1", BillRaw)], []);
        var book = OnAirNames.Build(candidates, MukanaNames.Resolve(candidates, new Dictionary<int, string>(), Reg), enabled: true);
        var mukanaDefault = OnAirNames.DefaultNameOrCleaned(book, "zoom:1", BillRaw);
        var cleanedDefault = OnAirNames.DefaultNameOrCleaned(OnAirNameBook.Empty, "zoom:1", BillRaw);

        Assert.True(OnAirNames.IsDefaultText("Bill Davis", mukanaDefault));      // Fix name... saved unedited
        Assert.True(OnAirNames.IsDefaultText(" Bill Davis ", cleanedDefault));   // no match: the cleaned Zoom name
        Assert.True(OnAirNames.IsDefaultText("William Davis", "William Davis", "Bill Davis"));   // open-time default, book since changed
        Assert.False(OnAirNames.IsDefaultText("Billy", mukanaDefault, null));
        Assert.False(OnAirNames.IsDefaultText("", mukanaDefault));
        Assert.False(OnAirNames.IsDefaultText(null, mukanaDefault));
    }
}
