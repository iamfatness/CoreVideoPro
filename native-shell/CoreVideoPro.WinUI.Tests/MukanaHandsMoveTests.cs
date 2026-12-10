using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Reordering pinned people and the built-in scene note (controller ruling 5).</summary>
public sealed class MukanaHandsMoveTests
{
    private sealed class Host : IMukanaHandsEditHost
    {
        public Dictionary<string, DynamicGallerySettings> Walls { get; } = new(StringComparer.Ordinal);
        public HashSet<string> BuiltIn { get; } = new(StringComparer.Ordinal);
        public int Persists { get; private set; }
        public int Resyncs { get; private set; }
        public MukanaHandsSession Session { get; } = new();
        public DynamicGallerySettings? HandsWall(string sceneId) => Walls.GetValueOrDefault(sceneId);
        public bool IsBuiltInScene(string sceneId) => BuiltIn.Contains(sceneId);
        public bool HandsWallOnProgram(string? sceneId) => false;
        public void PersistPinned(string sceneId, List<PinnedPerson> pinned) { Persists++; Walls[sceneId].PinnedPeople = pinned; }
        public void ResyncHands() => Resyncs++;
    }

    private static (Host, MukanaHandsEditor) Three()
    {
        var host = new Host();
        host.Walls["custom-w"] = new DynamicGallerySettings { MembershipMode = "mukana-hands" };
        var editor = new MukanaHandsEditor(host);
        foreach (var n in new[] { "Ann", "Bob", "Cy" }) editor.Pin("custom-w", "", n);
        return (host, editor);
    }

    private static string[] Names(Host h) => h.Walls["custom-w"].PinnedPeople.Select(p => p.DisplayName!).ToArray();

    [Fact]
    public void MoveReordersPersistsAndResyncs()
    {
        var (host, editor) = Three();
        var persists = host.Persists; var resyncs = host.Resyncs;
        Assert.True(editor.Move("custom-w", "cy", 0));
        Assert.Equal(new[] { "Cy", "Ann", "Bob" }, Names(host));
        Assert.Equal(persists + 1, host.Persists);
        Assert.Equal(resyncs + 1, host.Resyncs);
        Assert.True(editor.Move("custom-w", "Cy", 1));
        Assert.Equal(new[] { "Ann", "Cy", "Bob" }, Names(host));
    }

    [Fact]
    public void MoveClampsTheIndex()
    {
        var (host, editor) = Three();
        Assert.True(editor.Move("custom-w", "Ann", 99));
        Assert.Equal(new[] { "Bob", "Cy", "Ann" }, Names(host));
        Assert.True(editor.Move("custom-w", "Ann", -5));
        Assert.Equal(new[] { "Ann", "Bob", "Cy" }, Names(host));
    }

    [Fact]
    public void MoveRefusesUnknownPersonAndScene()
    {
        var (host, editor) = Three();
        var persists = host.Persists;
        Assert.False(editor.Move("custom-w", "Nobody", 0));
        Assert.Contains("not pinned", editor.Message);
        Assert.False(editor.Move("nope", "Ann", 0));
        Assert.Contains("not a raised-hands wall", editor.Message);
        Assert.False(editor.Move("custom-w", " ", 0));
        Assert.Equal(persists, host.Persists);
    }

    [Fact]
    public void MoveToTheSamePlaceSucceedsWithoutASave()
    {
        var (host, editor) = Three();
        var persists = host.Persists;
        Assert.True(editor.Move("custom-w", "Ann", 0));
        Assert.Equal(persists, host.Persists);
    }

    [Fact]
    public void BuiltInSceneNoteOnPinMoveAndUnpin()
    {
        var (host, editor) = Three();
        Assert.DoesNotContain(MukanaHandsEditor.BuiltInNote, editor.Message);
        host.BuiltIn.Add("custom-w");
        Assert.True(editor.Pin("custom-w", "Host", "Dee"));
        Assert.EndsWith("Built-in scene: pins last until restart. Save a copy of the scene to keep them.", editor.Message);
        Assert.True(editor.Move("custom-w", "Dee", 0));
        Assert.Contains(MukanaHandsEditor.BuiltInNote, editor.Message);
        Assert.True(editor.Unpin("custom-w", "Dee"));
        Assert.Contains(MukanaHandsEditor.BuiltInNote, editor.Message);
        Assert.True(editor.Add("Al"));
        Assert.DoesNotContain(MukanaHandsEditor.BuiltInNote, editor.Message);
    }

    [Fact]
    public void PinnedRowsOfferMoveUpAndDownThatNeverRebuildInline()
    {
        var xaml = File.ReadAllText(Find(Path.Combine("native-shell", "CoreVideoPro.WinUI", "Views", "SourcesPage.xaml")));
        Assert.Contains("AutomationProperties.AutomationId=\"MukanaPinnedMoveUp\"", xaml);
        Assert.Contains("AutomationProperties.AutomationId=\"MukanaPinnedMoveDown\"", xaml);
        var code = File.ReadAllText(Find(Path.Combine("native-shell", "CoreVideoPro.WinUI", "Views", "SourcesPage.xaml.cs")));
        Assert.Contains("viewModel.MoveHandsPin(", code);
        // The edit's resync is deferred by the view model (ResyncHands => DeferMukanaHandsChanged), never inline in the Click.
        var vm = File.ReadAllText(Find(Path.Combine("native-shell", "CoreVideoPro.WinUI", "ViewModels", "StudioViewModel.MukanaHandsPanel.cs")));
        Assert.Contains("void IMukanaHandsEditHost.ResyncHands() => DeferMukanaHandsChanged();", vm);
    }

    private static string Find(string relative)
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            var candidate = Path.Combine(dir.FullName, relative);
            if (File.Exists(candidate)) return candidate;
        }
        throw new FileNotFoundException(relative);
    }

    [Fact]
    public void ANoOpMoveSaysAlreadyAtPosition()
    {
        var (host, editor) = Three();
        var persists = host.Persists;
        Assert.True(editor.Move("custom-w", "Bob", 1));
        Assert.Equal("Already at position 2.", editor.Message);
        Assert.Equal(persists, host.Persists);
        Assert.True(editor.Move("custom-w", "Ann", -3));   // clamps onto its own place
        Assert.Equal("Already at position 1.", editor.Message);
    }
}
