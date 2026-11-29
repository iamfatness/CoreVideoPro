using CoreVideoPro.Control;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels.MagicScene;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 final review I3 against the REAL Magic Scene coordinator: an Edit scene… cue under Set &amp; Forget pauses automation
/// visibly, and Back puts back exactly the mode the operator had. The host adapter mirrors <c>StudioEditNavigationHost</c>: its
/// CueScene does what <c>SelectScene</c> does (NotifyManualSceneSelection, Preview, "queued on preview").</summary>
public sealed partial class MagicSceneCoordinatorTests
{
    private sealed class EditHost(MagicSceneCoordinator magic, FakeMagicSceneHost studio) : IEditNavigationHost
    {
        private StudioTab _tab = StudioTab.Studio;
        public List<string> Status { get; } = [];
        public StudioTab ActiveTab { get => _tab; set { if (_tab == value) return; _tab = value; ActiveTabChanged?.Invoke(value); } }
        public string GraphicsMode { get; set; } = "manage";
        public string AudioTabMode => "show";
        public void SetAudioTabMode(string mode) { }
        public string PreviewSceneId => studio.PreviewSceneId;
        public string ActiveSceneId => studio.ActiveSceneId;
        public void CueScene(string sceneId)
        {
            magic.NotifyManualSceneSelection();
            studio.PreviewSceneId = sceneId;
            Status.Add(sceneId + " queued on preview");
        }
        public bool AutomationRunning => magic.ProductionMode == ProductionMode.SetAndForget;
        public void ResumeAutomation() => magic.ResumeSetAndForget();
        public bool SceneExists(string id) => studio.Scenes.Any(s => s.Id == id);
        public bool RowExists(string id) => false;
        public Task<string?> OpenDesignAsync(string designId) => Task.FromResult<string?>("n/a");
        public int? ResolveSourceSlot(string id) => null;
        public string? ResolveAudioChannel(string id) => null;
        public void SetStatus(string text) => Status.Add(text);
        public event Action<StudioTab>? ActiveTabChanged;
    }

    [Fact]
    public async Task EditNav_SetAndForgetIsPausedVisiblyByTheEditCueAndRestoredByBack()
    {
        var studio = new FakeMagicSceneHost { Scenes = Scenes };
        var magic = new MagicSceneCoordinator(studio, null, sceneAutomationAvailable: true) { ProductionMode = ProductionMode.SetAndForget };
        var host = new EditHost(magic, studio);
        var nav = new EditNavigationService(host);
        var before = magic.ProductionMode;

        Assert.True((await nav.OpenAsync(new EditLink(EditTargetKind.Scene, "interview"))).Ok);
        Assert.Equal(ProductionMode.Manual, magic.ProductionMode);
        Assert.Equal(EditNavigationService.AutomationPausedStatus, host.Status[^1]); // not overwritten by "queued on preview"

        Assert.True(nav.Back().Ok);
        Assert.Equal("intro", studio.PreviewSceneId);
        Assert.Equal(before, magic.ProductionMode);
        Assert.Equal(EditNavigationService.AutomationResumedStatus, host.Status[^1]);
    }

    [Fact]
    public async Task EditNav_ManualStaysManual()
    {
        var studio = new FakeMagicSceneHost { Scenes = Scenes };
        var magic = new MagicSceneCoordinator(studio, null, sceneAutomationAvailable: true);
        var nav = new EditNavigationService(new EditHost(magic, studio));
        await nav.OpenAsync(new EditLink(EditTargetKind.Scene, "interview"));
        nav.Back();
        Assert.Equal(ProductionMode.Manual, magic.ProductionMode);
    }

    [Fact]
    public void EditNav_ResumeDoesNothingWhenSceneAutomationIsUnavailable()
    {
        var studio = new FakeMagicSceneHost { Scenes = Scenes };
        var magic = new MagicSceneCoordinator(studio);
        magic.ResumeSetAndForget();
        Assert.Equal(ProductionMode.Manual, magic.ProductionMode);
    }
}
