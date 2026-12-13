using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class SourceNameWordsTests
{
    private static MukanaNameMatch M(MukanaNameHow how, string loc = "Austin") => new("zoom:1", 1685, "Bill Davis", loc, how);
    private static SourceNameInfo Info(NameOrigin o, MukanaNameMatch? m = null, bool connected = true, bool meeting = true) =>
        new(o, m, "Bill D 1685", connected, meeting);

    [Fact] public void Caption_pin_in_name() =>
        Assert.Equal("From Mukana · PIN 1685 (in Zoom name)", SourceNameWords.Caption(Info(NameOrigin.Mukana, M(MukanaNameHow.PinInName))));

    [Fact] public void Caption_linked() =>
        Assert.Equal("From Mukana · PIN 1685 (linked)", SourceNameWords.Caption(Info(NameOrigin.Mukana, M(MukanaNameHow.Linked))));

    [Fact] public void Caption_typed_shows_mukana_name()
    {
        Assert.Equal("Typed in Sources (Mukana: Bill Davis)", SourceNameWords.Caption(Info(NameOrigin.Typed, M(MukanaNameHow.Linked))));
        Assert.Equal("Typed in Sources", SourceNameWords.Caption(Info(NameOrigin.Typed)));
    }

    [Fact] public void Caption_zoom_is_empty() => Assert.Equal("", SourceNameWords.Caption(Info(NameOrigin.Zoom)));

    [Fact] public void ZoomLine_hidden_when_same_as_shown_name()
    {
        Assert.Equal("Zoom name: Bill D 1685", SourceNameWords.ZoomLine("Bill D 1685"));
        Assert.Equal("", SourceNameWords.ZoomLine("Bill", "Bill"));
        Assert.Equal("Zoom name: Bill D 1685", SourceNameWords.ZoomLine("Bill D 1685", "Bill Davis"));
        Assert.Equal("", SourceNameWords.ZoomLine(""));
    }

    [Fact] public void DefaultModeLabel_mukana_location()
    {
        Assert.Equal("Mukana location", SourceNameWords.DefaultModeLabel(Info(NameOrigin.Mukana, M(MukanaNameHow.Linked))));
        Assert.Equal("Source default", SourceNameWords.DefaultModeLabel(Info(NameOrigin.Mukana, M(MukanaNameHow.Linked, ""))));
        Assert.Equal("Source default", SourceNameWords.DefaultModeLabel(Info(NameOrigin.Zoom)));
    }

    [Fact] public void PinRefusal_not_connected() =>
        Assert.Equal("Connect Mukana to use registered names.", SourceNameWords.PinRefusal(Info(NameOrigin.Zoom, connected: false)));

    [Fact] public void PinRefusal_no_meeting()
    {
        Assert.Equal("Join the Zoom meeting to link panelists.", SourceNameWords.PinRefusal(Info(NameOrigin.Zoom, meeting: false)));
        Assert.Null(SourceNameWords.PinRefusal(Info(NameOrigin.Zoom)));
    }

    [Fact] public void ParsePin_blank_unlinks_and_rejects_text()
    {
        Assert.Equal((true, (int?)null), SourceNameWords.ParsePin("  "));
        Assert.Equal((true, (int?)1685), SourceNameWords.ParsePin(" 1685 "));
        Assert.False(SourceNameWords.ParsePin("12a").Ok);
        Assert.False(SourceNameWords.ParsePin("1234567890").Ok);
        Assert.False(SourceNameWords.ParsePin("-5").Ok);
        Assert.False(SourceNameWords.ParsePin("١٢٣").Ok);
    }
}
