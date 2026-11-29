using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>P6 jump-to-edit: the one <see cref="EditNavigationService"/> every Edit… item, Back, Companion and
/// <c>ui.edit.*</c> share. The decisions live in the service (tested over a fake host); this partial only adapts
/// the view model to <see cref="IEditNavigationHost"/>.</summary>
public sealed partial class StudioViewModel
{
    private EditNavigationService? _editNavigation;

    public EditNavigationService EditNavigation => _editNavigation ??= new EditNavigationService(new StudioEditNavigationHost(this));

    /// <summary>"show", "routing" or "setup" (read side of <see cref="SetAudioTabMode"/>).</summary>
    public string AudioTabMode => _audioTabMode;

    /// <summary>Raised from <c>OnActiveTabChanged</c> for every tab that actually became active.</summary>
    private event Action<StudioTab>? EditNavigationTabChanged;

    private sealed class StudioEditNavigationHost(StudioViewModel vm) : IEditNavigationHost
    {
        public StudioTab ActiveTab { get => vm.ActiveTab; set => vm.ActiveTab = value; }
        public string GraphicsMode { get => vm.GraphicsMode; set => vm.GraphicsMode = value; }
        public string AudioTabMode => vm.AudioTabMode;
        public void SetAudioTabMode(string mode) => vm.SetAudioTabMode(mode);
        public string PreviewSceneId => vm.PreviewSceneId;
        public string ActiveSceneId => vm.ActiveSceneId;
        public void CueScene(string sceneId) => vm.SelectSceneCommand.Execute(sceneId);
        public bool AutomationRunning => vm.MagicScene.ProductionMode == ProductionMode.SetAndForget;
        public void ResumeAutomation() => vm.MagicScene.ResumeSetAndForget();
        public bool SceneExists(string id) => vm.Scenes.Any(s => string.Equals(s.Id, id, StringComparison.Ordinal));
        public bool RowExists(string id) => vm.GraphicsLibrary.Document.Playlist.Any(r => string.Equals(r.Id, id, StringComparison.Ordinal));

        public async Task<string?> OpenDesignAsync(string designId)
        {
            var design = vm.GraphicsLibrary.Document.Designs.FirstOrDefault(d => string.Equals(d.DesignId, designId, StringComparison.Ordinal));
            if (design is null) return $"No design '{designId}'.";
            var result = await vm.OpenGraphicsDesignInDesignerAsync(design);
            return result.Ok ? null : result.Message;
        }

        public int? ResolveSourceSlot(string id) =>
            EditTargetResolver.SourceSlot(id, vm.ShowInputEditors.Select(e => (e.SlotNumber, e.SourceId)).ToList());

        public string? ResolveAudioChannel(string id) =>
            EditTargetResolver.AudioChannel(id, vm.AudioParticipantRows.Select(r => r.Id).ToList());

        public void SetStatus(string text) => vm.CommandStatus = text;

        public event Action<StudioTab>? ActiveTabChanged
        {
            add => vm.EditNavigationTabChanged += value;
            remove => vm.EditNavigationTabChanged -= value;
        }
    }
}
