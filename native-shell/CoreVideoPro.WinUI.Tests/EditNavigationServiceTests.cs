using CoreVideoPro.Control;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 2: edit:// navigation, the one return point, and the pending reveal.</summary>
public sealed class EditNavigationServiceTests
{
    private sealed class FakeHost : IEditNavigationHost
    {
        private StudioTab _tab = StudioTab.Studio;
        public StudioTab ActiveTab { get => _tab; set { if (_tab == value) return; _tab = value; ActiveTabChanged?.Invoke(value); } }
        public string GraphicsMode { get; set; } = "manage";
        public string AudioTabMode { get; private set; } = "show";
        public void SetAudioTabMode(string mode) => AudioTabMode = mode;
        public string PreviewSceneId { get; set; } = "A";
        public string ActiveSceneId { get; set; } = "P";
        public HashSet<string> Scenes { get; } = ["A", "B", "C", "P"];
        public HashSet<string> Rows { get; } = ["row-1"];
        public HashSet<string> Designs { get; } = ["d-1"];
        public List<(int Slot, string? SourceId)> Inputs { get; } = [(1, "zoom:a"), (2, "capture:cam")];
        public List<string> Channels { get; } = ["a", "mic-1"];
        public List<string> Status { get; } = [];
        public List<string> Cued { get; } = [];
        public List<string> OpenedDesigns { get; } = [];
        // Like SelectScene: a cue is an operator Preview choice, which pauses Set & Forget (MagicScene.NotifyManualSceneSelection).
        public void CueScene(string sceneId) { Cued.Add(sceneId); PreviewSceneId = sceneId; AutomationRunning = false; }
        public bool AutomationRunning { get; set; }
        public int Resumed { get; private set; }
        public void ResumeAutomation() { Resumed++; AutomationRunning = true; }
        public bool SceneExists(string id) => Scenes.Contains(id);
        public bool RowExists(string id) => Rows.Contains(id);
        public Task<string?> OpenDesignAsync(string designId)
        {
            if (!Designs.Contains(designId)) return Task.FromResult<string?>($"No design '{designId}'.");
            OpenedDesigns.Add(designId); GraphicsMode = "design";
            return Task.FromResult<string?>(null);
        }
        public int? ResolveSourceSlot(string id) => EditTargetResolver.SourceSlot(id, Inputs);
        public string? ResolveAudioChannel(string id) => EditTargetResolver.AudioChannel(id, Channels);
        public void SetStatus(string text) => Status.Add(text);
        public event Action<StudioTab>? ActiveTabChanged;
    }

    private sealed class FakeSurface(EditTargetKind kind, string? refusal = null) : IEditRevealSurface
    {
        public EditTargetKind Kind { get; } = kind;
        public List<string> Revealed { get; } = [];
        public Task<string?> RevealAsync(string id) { Revealed.Add(id); return Task.FromResult(refusal); }
    }

    [Fact]
    public async Task OpenSourceSwitchesToInputsAndRevealsTheIdOnce()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        var surface = new FakeSurface(EditTargetKind.Source); nav.Register(surface);
        var result = await nav.OpenAsync(new EditLink(EditTargetKind.Source, "zoom:a"));
        Assert.True(result.Ok, result.Error);
        Assert.Equal(StudioTab.Inputs, host.ActiveTab);
        Assert.Equal(["input-1"], surface.Revealed);
        Assert.True(nav.CanGoBack);
        Assert.Equal("Back to Studio", nav.BackLabel);
    }

    [Fact]
    public async Task BackRestoresTabGraphicsModeAndAudioModeExactly()
    {
        var host = new FakeHost { GraphicsMode = "design" }; host.SetAudioTabMode("routing");
        var nav = new EditNavigationService(host);
        Assert.True((await nav.OpenAsync(new EditLink(EditTargetKind.Audio, "mic-1"))).Ok);
        Assert.Equal(StudioTab.Audio, host.ActiveTab); Assert.Equal("show", host.AudioTabMode);
        Assert.True(nav.Back().Ok);
        Assert.Equal(StudioTab.Studio, host.ActiveTab);
        Assert.Equal("design", host.GraphicsMode);
        Assert.Equal("routing", host.AudioTabMode);
        Assert.False(nav.CanGoBack);
        Assert.Equal("", nav.BackLabel);
        Assert.Null(nav.ReturnPoint);
    }

    [Fact]
    public async Task EditSceneCuesPreviewAndBackRecuesThePreviousPreview()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        Assert.True((await nav.OpenAsync(new EditLink(EditTargetKind.Scene, "B"))).Ok);
        Assert.Equal(StudioTab.Sources, host.ActiveTab);
        Assert.Equal("B", host.PreviewSceneId); Assert.Equal("P", host.ActiveSceneId);
        Assert.True(nav.Back().Ok);
        Assert.Equal("A", host.PreviewSceneId); Assert.Equal("P", host.ActiveSceneId);
        Assert.Equal(StudioTab.Studio, host.ActiveTab);
    }

    [Fact]
    public async Task BackDoesNotRecueWhenPreviewChangedMeanwhile()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Scene, "B"));
        host.CueScene("C");
        Assert.True(nav.Back().Ok);
        Assert.Equal("C", host.PreviewSceneId);
        Assert.Equal(["B", "C"], host.Cued);
    }

    [Fact]
    public async Task EditOfTheSceneAlreadyOnPreviewDoesNotCueOrRecue()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Scene, "A"));
        Assert.Empty(host.Cued);
        Assert.Null(nav.ReturnPoint!.SceneCuedByEdit);
        nav.Back();
        Assert.Empty(host.Cued);
    }

    [Theory]
    [InlineData(EditTargetKind.Scene, "nope", "No scene 'nope'.")]
    [InlineData(EditTargetKind.GraphicRow, "nope", "No graphics row 'nope'.")]
    [InlineData(EditTargetKind.Design, "nope", "No design 'nope'.")]
    [InlineData(EditTargetKind.Source, "zoom:nope", "No Show Input holds 'zoom:nope'.")]
    [InlineData(EditTargetKind.Source, "input-17", "No Show Input holds 'input-17'.")]
    [InlineData(EditTargetKind.Audio, "nope", "No audio channel 'nope'.")]
    public async Task UnknownIdsAreRefusedWithReasonAndChangeNothing(EditTargetKind kind, string id, string error)
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        var surface = new FakeSurface(kind); nav.Register(surface);
        var result = await nav.OpenAsync(new EditLink(kind, id));
        Assert.False(result.Ok);
        Assert.Equal(error, result.Error);
        Assert.Equal(StudioTab.Studio, host.ActiveTab);
        Assert.Null(nav.ReturnPoint);
        Assert.False(nav.CanGoBack);
        Assert.Equal("A", host.PreviewSceneId);
        Assert.Equal("manage", host.GraphicsMode);
        Assert.Empty(surface.Revealed);
    }

    [Fact]
    public async Task OpeningFromTheTargetTabRevealsInPlaceWithoutAReturnPoint()
    {
        var host = new FakeHost { ActiveTab = StudioTab.Inputs }; var nav = new EditNavigationService(host);
        var surface = new FakeSurface(EditTargetKind.Source); nav.Register(surface);
        Assert.True((await nav.OpenAsync(new EditLink(EditTargetKind.Source, "input-2"))).Ok);
        Assert.Equal(["input-2"], surface.Revealed);
        Assert.Null(nav.ReturnPoint);
        Assert.False(nav.CanGoBack);
        Assert.Equal("Nothing to go back to.", nav.Back().Error);
    }

    [Fact]
    public async Task ASecondEditFromATargetTabKeepsTheOriginalReturnPoint()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Source, "zoom:a"));
        await nav.OpenAsync(new EditLink(EditTargetKind.Audio, "zoom:a"));
        Assert.Equal(StudioTab.Audio, host.ActiveTab);
        Assert.Equal(StudioTab.Studio, nav.ReturnPoint!.Tab);
        Assert.Equal("Back to Studio", nav.BackLabel);
        nav.Back();
        Assert.Equal(StudioTab.Studio, host.ActiveTab);
    }

    [Fact]
    public async Task BackLabelNamesTheOriginTab()
    {
        var host = new FakeHost { ActiveTab = StudioTab.Overlays }; var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Source, "zoom:a"));
        Assert.Equal("Back to Graphics", nav.BackLabel);
    }

    [Fact]
    public async Task ManualTabChangeElsewhereClearsBack()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Source, "zoom:a"));
        host.ActiveTab = StudioTab.Inputs; // the current target: kept
        Assert.True(nav.CanGoBack);
        host.ActiveTab = StudioTab.Media;
        Assert.False(nav.CanGoBack);
        Assert.Null(nav.ReturnPoint);
        Assert.Equal("Nothing to go back to.", nav.Back().Error);
        Assert.Equal(StudioTab.Media, host.ActiveTab);
    }

    [Fact]
    public async Task ManualReturnToTheOriginKeepsBack()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Source, "zoom:a"));
        host.ActiveTab = StudioTab.Studio;
        Assert.True(nav.CanGoBack);
    }

    [Fact]
    public async Task PendingSourceRevealSurvivesTheSourceIdVanishingBeforeTheSurfaceRegisters()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        Assert.True((await nav.OpenAsync(new EditLink(EditTargetKind.Source, "capture:cam"))).Ok);
        host.Inputs[1] = (2, null); // a roster refresh drops the source while Sources is still loading
        var surface = new FakeSurface(EditTargetKind.Source); nav.Register(surface);
        Assert.Equal(["input-2"], surface.Revealed);
    }

    [Fact]
    public async Task PendingIdIsDeliveredOnRegisterAndOnlyOnce()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        Assert.True((await nav.OpenAsync(new EditLink(EditTargetKind.Source, "zoom:a"))).Ok);
        var audio = new FakeSurface(EditTargetKind.Audio); nav.Register(audio);
        Assert.Empty(audio.Revealed); // another kind does not consume it
        var surface = new FakeSurface(EditTargetKind.Source);
        nav.Register(surface);
        Assert.Equal(["input-1"], surface.Revealed);
        nav.Unregister(surface);
        nav.Register(surface);
        var other = new FakeSurface(EditTargetKind.Source); nav.Register(other);
        Assert.Equal(["input-1"], surface.Revealed);
        Assert.Empty(other.Revealed);
    }

    [Fact]
    public async Task ANewerLinkReplacesThePendingId()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Source, "zoom:a"));
        await nav.OpenAsync(new EditLink(EditTargetKind.GraphicRow, "row-1"));
        var surface = new FakeSurface(EditTargetKind.Source); nav.Register(surface);
        Assert.Empty(surface.Revealed);
    }

    [Fact]
    public async Task SurfaceRefusalIsReturnedAndKeepsBack()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        nav.Register(new FakeSurface(EditTargetKind.GraphicRow, "Row is filtered out."));
        var result = await nav.OpenAsync(new EditLink(EditTargetKind.GraphicRow, "row-1"));
        Assert.False(result.Ok);
        Assert.Equal("Row is filtered out.", result.Error);
        Assert.Contains("Row is filtered out.", host.Status);
        Assert.Equal(StudioTab.Overlays, host.ActiveTab);
        Assert.Equal("manage", host.GraphicsMode);
        Assert.True(nav.CanGoBack);
    }

    [Fact]
    public async Task DesignOpensInTheDesignerOnTheGraphicsTab()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        Assert.True((await nav.OpenAsync(new EditLink(EditTargetKind.Design, "d-1"))).Ok);
        Assert.Equal(["d-1"], host.OpenedDesigns);
        Assert.Equal(StudioTab.Overlays, host.ActiveTab);
        Assert.Equal("design", host.GraphicsMode);
        nav.Back();
        Assert.Equal("manage", host.GraphicsMode);
        Assert.Equal(StudioTab.Studio, host.ActiveTab);
    }

    [Fact]
    public async Task GraphicRowLandsInManageMode()
    {
        var host = new FakeHost { GraphicsMode = "design" }; var nav = new EditNavigationService(host);
        var surface = new FakeSurface(EditTargetKind.GraphicRow); nav.Register(surface);
        Assert.True((await nav.OpenAsync(new EditLink(EditTargetKind.GraphicRow, "row-1"))).Ok);
        Assert.Equal(StudioTab.Overlays, host.ActiveTab);
        Assert.Equal("manage", host.GraphicsMode);
        Assert.Equal(["row-1"], surface.Revealed);
    }

    [Fact]
    public async Task AudioZoomIdRevealsTheRawChannel()
    {
        var host = new FakeHost(); var nav = new EditNavigationService(host);
        var surface = new FakeSurface(EditTargetKind.Audio); nav.Register(surface);
        await nav.OpenAsync(new EditLink(EditTargetKind.Audio, "zoom:a"));
        Assert.Equal(["a"], surface.Revealed);
    }

    [Fact]
    public async Task EditSceneUnderSetAndForgetSaysAutomationPausedAndBackRestoresIt()
    {
        var host = new FakeHost { AutomationRunning = true }; var nav = new EditNavigationService(host);
        Assert.True((await nav.OpenAsync(new EditLink(EditTargetKind.Scene, "B"))).Ok);
        Assert.False(host.AutomationRunning);
        Assert.Equal(EditNavigationService.AutomationPausedStatus, host.Status[^1]);
        Assert.True(nav.ReturnPoint!.ResumeAutomation);
        Assert.True(nav.Back().Ok);
        Assert.Equal("A", host.PreviewSceneId);
        Assert.True(host.AutomationRunning);
        Assert.Equal(1, host.Resumed);
        Assert.Equal(EditNavigationService.AutomationResumedStatus, host.Status[^1]);
    }

    [Fact]
    public async Task ManualModeStaysManualThroughEditAndBackWithNoAutomationStatus()
    {
        var host = new FakeHost { AutomationRunning = false }; var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Scene, "B"));
        Assert.False(nav.ReturnPoint!.ResumeAutomation);
        nav.Back();
        Assert.False(host.AutomationRunning);
        Assert.Equal(0, host.Resumed);
        Assert.DoesNotContain(host.Status, t => t.Contains("Automation", StringComparison.Ordinal) || t.Contains("Set & Forget", StringComparison.Ordinal));
    }

    [Fact]
    public async Task BackDoesNotResumeAutomationWhenTheOperatorChosePreviewAfterTheEdit()
    {
        var host = new FakeHost { AutomationRunning = true }; var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Scene, "B"));
        host.CueScene("C"); // the operator's own choice
        nav.Back();
        Assert.Equal("C", host.PreviewSceneId);
        Assert.False(host.AutomationRunning);
        Assert.Equal(0, host.Resumed);
        Assert.Equal(EditNavigationService.AutomationStaysPausedStatus, host.Status[^1]);
    }

    [Fact]
    public async Task EditSceneWithoutAReturnPointStillSaysAutomationPaused()
    {
        var host = new FakeHost { AutomationRunning = true, ActiveTab = StudioTab.Sources }; var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Scene, "B"));
        Assert.Null(nav.ReturnPoint);
        Assert.Equal(EditNavigationService.AutomationPausedNoBackStatus, host.Status[^1]);
    }

    [Fact]
    public async Task EditOfTheSceneAlreadyOnPreviewLeavesAutomationRunning()
    {
        var host = new FakeHost { AutomationRunning = true }; var nav = new EditNavigationService(host);
        await nav.OpenAsync(new EditLink(EditTargetKind.Scene, "A"));
        Assert.True(host.AutomationRunning);
        Assert.Empty(host.Status);
        nav.Back();
        Assert.True(host.AutomationRunning);
        Assert.Equal(0, host.Resumed);
    }

    [Fact]
    public void TheHostCannotChangeProgram()
    {
        var names = typeof(IEditNavigationHost).GetMembers().Select(m => m.Name).ToArray();
        Assert.DoesNotContain(names, n => n.Contains("Take", StringComparison.OrdinalIgnoreCase)
            || n.Contains("Show", StringComparison.Ordinal) || n.Contains("Hide", StringComparison.Ordinal)
            || n.Contains("Program", StringComparison.OrdinalIgnoreCase));
        Assert.DoesNotContain(typeof(IEditNavigationHost).GetProperties(), p => p.Name == nameof(IEditNavigationHost.ActiveSceneId) && p.CanWrite);
    }
}
