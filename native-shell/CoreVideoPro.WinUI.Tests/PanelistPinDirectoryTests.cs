using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class PanelistPinDirectoryTests
{
    private static readonly IReadOnlyDictionary<int, string> NoLinks = new Dictionary<int, string>();

    private static PanelistPinDirectory Zoom(params (string id, string name)[] p) =>
        PanelistPinDirectory.Build(p.Select(x => new PinPerson(x.id, x.name)).ToList(), [], [], NoLinks);

    [Fact]
    public void PinMatchesWholeNumbersOnly()
    {
        var d = Zoom(("zoom:1", "Dana 1685"), ("zoom:2", "Lee 16850"), ("zoom:3", "Dana 2024"));
        Assert.Equal(new[] { "zoom:1" }, d.SourcesByPin[1685]);
        Assert.Equal(new[] { "zoom:2" }, d.SourcesByPin[16850]);
        Assert.Equal(new[] { "zoom:3" }, d.SourcesByPin[2024]);
    }

    [Fact]
    public void TwoDevicesOnePinBothCount()
    {
        var d = Zoom(("zoom:1", "Dana 1685"), ("zoom:2", "Dana phone 1685"));
        Assert.Equal(2, d.SourcesByPin[1685].Count);
        Assert.Equal(2, d.PeopleFor(1685).Count);
        var r = PanelistTallyReducer.Reduce(d, new HashSet<string> { "zoom:2" }, new HashSet<string>());
        Assert.Equal(new[] { 1685 }, r.Program);
    }

    [Fact]
    public void LinkedLocalInputGetsPin()
    {
        var d = PanelistPinDirectory.Build([], [new PinPerson("capture:cam-1", "Cam 1")], [1685],
            new Dictionary<int, string> { [1685] = "capture:cam-1" });
        Assert.Equal(new[] { "capture:cam-1" }, d.SourcesByPin[1685]);
        Assert.Equal("Cam 1", d.PeopleFor(1685)[0].Name);
    }

    [Fact]
    public void UnlinkedLocalInputGetsNoPin()
    {
        var d = PanelistPinDirectory.Build([], [new PinPerson("capture:cam-1", "Cam 1685")], [1685], NoLinks);
        Assert.Empty(d.SourcesByPin);
    }

    [Fact]
    public void LinkAddsToNameMatchesBothCount()
    {
        var d = PanelistPinDirectory.Build([new PinPerson("zoom:1", "Dana 1685")], [], [1685],
            new Dictionary<int, string> { [1685] = "zoom:9" });
        Assert.Equal(new[] { "zoom:1", "zoom:9" }, d.SourcesByPin[1685].OrderBy(x => x).ToArray());
    }

    [Fact]
    public void NameMatchedSourceOnProgramReadsProgramEvenWhenLinkedOneIsNot()
    {
        var d = PanelistPinDirectory.Build(
            [new PinPerson("zoom:1", "Dana 1685")], [new PinPerson("capture:phone", "Phone")], [1685],
            new Dictionary<int, string> { [1685] = "capture:phone" });
        var r = PanelistTallyReducer.Reduce(d, new HashSet<string> { "zoom:1" }, new HashSet<string>());
        Assert.Equal(new[] { 1685 }, r.Program);
    }

    [Fact]
    public void MukanaPinWithNoParticipantIsNotKnown()
    {
        var d = PanelistPinDirectory.Build([new PinPerson("zoom:1", "Dana 1685")], [], [1685, 7777], NoLinks);
        var r = PanelistTallyReducer.Reduce(d, new HashSet<string>(), new HashSet<string>());
        Assert.Contains(1685, r.Known);
        Assert.DoesNotContain(7777, r.Known);
        Assert.Empty(d.PeopleFor(7777));
    }

    [Fact]
    public void ProgramWinsOverPreview()
    {
        var d = Zoom(("zoom:1", "Dana 1685"), ("zoom:2", "Lee 2024"));
        var r = PanelistTallyReducer.Reduce(d, new HashSet<string> { "zoom:1" }, new HashSet<string> { "zoom:1", "zoom:2" });
        Assert.Equal(new[] { 1685 }, r.Program);
        Assert.Equal(new[] { 2024 }, r.Preview);
        Assert.Equal(new[] { 1685, 2024 }, r.Known);
    }

    [Fact]
    public void CandidatePinsAre3To8Digits()
    {
        var d = Zoom(("zoom:1", "Room 12"), ("zoom:2", "123456789"), ("zoom:3", "Eight 12345678"));
        Assert.Equal(new[] { 12345678 }, d.SourcesByPin.Keys.ToArray());
    }
}
