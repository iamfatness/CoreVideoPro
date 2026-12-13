using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class MukanaPanelistLinksTests : IDisposable
{
    private readonly DirectoryInfo _dir = Directory.CreateTempSubdirectory("mukana-links-");

    private bool _blocked;

    public void Dispose()
    {
        if (_blocked) { File.Delete(_dir.FullName); return; }
        _dir.Delete(true);
    }

    private static TilesIdentityPolicy.Person Guest(string id, string name, string? pid) => new($"zoom:{id}", name, pid);

    [Fact]
    public void LinkSurvivesRejoinWithinTheMeeting()
    {
        var links = new MukanaPanelistLinks();
        links.Load(_dir.FullName);
        links.Link(1180, "zoom:5", [Guest("5", "Ann", "P")], "111");

        var reloaded = new MukanaPanelistLinks();
        reloaded.Load(_dir.FullName);
        var resolved = reloaded.Resolve([Guest("9", "Ann", "P")], "111");

        Assert.Equal("zoom:9", resolved[1180]);
    }

    [Fact]
    public void LinksFromAnotherMeetingAreDropped()
    {
        var links = new MukanaPanelistLinks();
        links.Load(_dir.FullName);
        links.Link(1180, "zoom:5", [Guest("5", "Ann", "P")], "111");

        var reloaded = new MukanaPanelistLinks();
        reloaded.Load(_dir.FullName);

        Assert.Empty(reloaded.Resolve([Guest("5", "Ann", "P")], "222"));
    }

    [Fact]
    public void LocalInputLinksPersistUnchanged()
    {
        var links = new MukanaPanelistLinks();
        links.Load(_dir.FullName);
        links.Link(1442, "capture:ndi-edge-1", [], "111");

        var reloaded = new MukanaPanelistLinks();
        reloaded.Load(_dir.FullName);

        Assert.Equal("capture:ndi-edge-1", reloaded.Resolve([], "111")[1442]);
    }

    [Fact]
    public void UnlinkRemovesAndSaves()
    {
        var links = new MukanaPanelistLinks();
        links.Load(_dir.FullName);
        var changes = 0;
        links.Changed += () => changes++;
        links.Link(7, "capture:cam", [], "111");
        links.Unlink(7);

        var reloaded = new MukanaPanelistLinks();
        reloaded.Load(_dir.FullName);

        Assert.Equal(2, changes);
        Assert.Empty(links.Resolve([], "111"));
        Assert.Empty(reloaded.Resolve([], "111"));
    }

    [Fact]
    public void ALinkWhoseSaveFailsDoesNotTakeEffect()
    {
        var links = new MukanaPanelistLinks();   // never loaded: Save throws
        var changes = 0;
        links.Changed += () => changes++;

        Assert.Throws<InvalidOperationException>(() => links.Link(1180, "zoom:5", [Guest("5", "Ann", "P")], "111"));

        Assert.Empty(links.Resolve([Guest("5", "Ann", "P")], "111"));
        Assert.Equal(0, changes);
    }

    [Fact]
    public void ALinkInANewMeetingWhoseSaveFailsKeepsTheOldMeetingsLinks()
    {
        var links = new MukanaPanelistLinks();
        links.Load(_dir.FullName);
        links.Link(7, "capture:cam", [], "111");
        BlockFolder();

        Assert.Throws<IOException>(() => links.Link(8, "capture:other", [], "222"));

        Assert.Equal("capture:cam", links.Resolve([], "111")[7]);
        Assert.Empty(links.Resolve([], "222"));
    }

    [Fact]
    public void AnUnlinkWhoseSaveFailsKeepsTheLink()
    {
        var links = new MukanaPanelistLinks();
        links.Load(_dir.FullName);
        links.Link(7, "capture:cam", [], "111");
        BlockFolder();

        Assert.Throws<IOException>(() => links.Unlink(7));

        Assert.Equal("capture:cam", links.Resolve([], "111")[7]);
    }

    /// <summary>Replaces the links folder with a file of the same name, so the next save cannot create it.</summary>
    private void BlockFolder()
    {
        _dir.Delete(true);
        File.WriteAllText(_dir.FullName, "blocked");
        _blocked = true;
    }

    [Fact]
    public void CorruptFileLoadsAsEmpty()
    {
        File.WriteAllText(Path.Combine(_dir.FullName, "mukana-panelist-links.json"), "{ not json");
        var links = new MukanaPanelistLinks();
        links.Load(_dir.FullName);

        Assert.Empty(links.Resolve([], "111"));
    }

    [Fact]
    public void LinkedElsewhere_NamesTheOtherInputOnly()
    {
        var resolved = new Dictionary<int, string> { [1180] = "zoom:5" };
        Assert.Null(MukanaPanelistLinks.LinkedElsewhere(1180, "zoom:5", resolved));
        Assert.Null(MukanaPanelistLinks.LinkedElsewhere(999, "zoom:5", resolved));
        Assert.Equal("zoom:5", MukanaPanelistLinks.LinkedElsewhere(1180, "zoom:9", resolved));
    }

    [Fact]
    public void TryLink_RefusesAPinOfAnotherInputAndChangesNothing()
    {
        var links = new MukanaPanelistLinks();
        links.Load(_dir.FullName);
        var roster = new[] { Guest("5", "Ann", "P"), Guest("9", "Bee", "Q") };
        Assert.Null(links.TryLink(1180, "zoom:5", roster, "111"));
        Assert.Equal("zoom:5", links.TryLink(1180, "zoom:9", roster, "111"));
        Assert.Equal("zoom:5", links.Resolve(roster, "111")[1180]);
        Assert.Null(links.TryLink(1180, "zoom:5", roster, "111"));
    }

    [Fact]
    public void PinLinkedElsewhereSentence()
    {
        Assert.Equal("PIN 1180 is linked to Ann. Unlink it there first.", SourceNameWords.PinLinkedElsewhere(1180, "Ann"));
    }
}
