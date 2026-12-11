using System.Collections.ObjectModel;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Operator panel for a Tiles scene in Mukana raised-hands mode (strangler partial): header, hand rows with link/unlink,
/// the Pinned list, the "On the wall" list with reasons, and the pin / unpin / add / remove edits (<see cref="MukanaHandsEditor"/>).
/// Rows are rebuilt wholesale on the UI thread whenever hands, links, the session, the Preview scene or its mode change.</summary>
public sealed partial class StudioViewModel : IMukanaHandsEditHost, IMukanaHandsControlHost
{
    private ObservableCollection<MukanaHandRowViewModel> _mukanaHandRowItems = [];
    private ObservableCollection<MukanaWallPersonViewModel> _mukanaWallPersonItems = [];
    private ObservableCollection<MukanaPinnedRowViewModel> _mukanaPinnedItems = [];
    private string _mukanaHandsMessage = "";
    private int _mukanaWallCount;
    private MukanaHandsEditor? _handsEditor;

    public ObservableCollection<MukanaHandRowViewModel> MukanaHandRowItems => _mukanaHandRowItems;
    /// <summary>Everyone the Preview wall considered, with the reason, plus Program-held members ("Held until the cut").</summary>
    public ObservableCollection<MukanaWallPersonViewModel> MukanaWallPersonItems => _mukanaWallPersonItems;
    /// <summary>The Preview scene's saved pinned people, in order.</summary>
    public ObservableCollection<MukanaPinnedRowViewModel> MukanaPinnedItems => _mukanaPinnedItems;
    public bool HasMukanaPinned => _mukanaPinnedItems.Count > 0;
    public bool HasNoMukanaPinned => !HasMukanaPinned;
    public bool HasMukanaWallPeople => _mukanaWallPersonItems.Count > 0;
    /// <summary>The panel's scene is on Program: pin, add and remove edits wait for the next Take.</summary>
    public bool MukanaHandsOnProgram => ShowMukanaHandsPanel && PreviewScene.Id == ActiveSceneId;

    private MukanaHandsEditor HandsEditor => _handsEditor ??= new MukanaHandsEditor(this);

    public bool ShowMukanaHandsPanel => UsesMukanaHands(PreviewScene);

    public string MukanaHandsHeader
    {
        get
        {
            // Counts come from the last rebuild (pure matcher output); reading the header never advances the freeze state.
            return MukanaHandsHeaderText.Compose(PreviewScene.Id == ActiveSceneId, MukanaQuestions, _mukanaHandRowItems.Count, _mukanaWallCount);
        }
    }

    /// <summary>Inline result of the last link attempt ("Could not save the link."), empty when fine.</summary>
    public string MukanaHandsMessage
    {
        get => _mukanaHandsMessage;
        private set { if (SetProperty(ref _mukanaHandsMessage, value)) OnPropertyChanged(nameof(HasMukanaHandsMessage)); }
    }
    public bool HasMukanaHandsMessage => _mukanaHandsMessage.Length > 0;

    /// <summary>The picker's choices: Zoom participants (video on or off) then in-show local sources.</summary>
    internal IReadOnlyList<GalleryMemberChoice> MukanaLinkChoices() =>
        TilesMemberChoicePolicy.Build(RoomParticipantsForInputs, TilesLocalVideoSources());

    /// <summary>Rebuilds the rows and header. Safe to call from any hook; rows are replaced, never mutated in place.</summary>
    internal void RefreshMukanaHandsPanel(bool clearMessage = false)
    {
        if (clearMessage) MukanaHandsMessage = "";
        RunOnUiThread(() =>
        {
            try
            {
                var rows = new ObservableCollection<MukanaHandRowViewModel>();
                var wallRows = new ObservableCollection<MukanaWallPersonViewModel>();
                var pinnedRows = new ObservableCollection<MukanaPinnedRowViewModel>();
                _mukanaWallCount = 0;
                if (ShowMukanaHandsPanel)
                {
                    var choices = MukanaLinkChoices();
                    var matches = MukanaHandRows;
                    foreach (var match in matches)
                    {
                        var name = match.SourceId is null ? null : choices.FirstOrDefault(c => c.Id == match.SourceId)?.Name;
                        rows.Add(new MukanaHandRowViewModel(match, name));
                    }
                    var preview = PreviewScene;
                    // The same build the sync uses (held on Program); the count is what the wall seats.
                    var members = MukanaHandMembersFor(preview) ?? [];
                    _mukanaWallCount = members.Count;
                    var pinned = preview.DynamicGallery?.PinnedPeople ?? [];
                    var pinnedKeys = pinned.Select(p => "name:" + MukanaHandsMatcher.NormalizeName(p.DisplayName ?? "")).ToHashSet(StringComparer.Ordinal);
                    var names = CandidateNames(MukanaHandCandidates().Candidates);
                    foreach (var row in MukanaWallPanelRows.Build(_handsWall.People(preview.Id), members, names, pinnedKeys)) wallRows.Add(row);
                    foreach (var person in pinned) pinnedRows.Add(new MukanaPinnedRowViewModel(person));
                }
                _mukanaHandRowItems = rows;
                _mukanaWallPersonItems = wallRows;
                _mukanaPinnedItems = pinnedRows;
            }
            catch (Exception ex)
            {
                LaunchLog.WriteException("mukana-hands: panel rebuild failed", ex);
                _mukanaHandRowItems = [];
                _mukanaWallPersonItems = [];
                _mukanaPinnedItems = [];
                _mukanaWallCount = 0;
            }
            OnPropertyChanged(nameof(ShowMukanaHandsPanel));
            OnPropertyChanged(nameof(MukanaHandRowItems));
            OnPropertyChanged(nameof(MukanaWallPersonItems));
            OnPropertyChanged(nameof(MukanaPinnedItems));
            OnPropertyChanged(nameof(HasMukanaPinned));
            OnPropertyChanged(nameof(HasNoMukanaPinned));
            OnPropertyChanged(nameof(HasMukanaWallPeople));
            OnPropertyChanged(nameof(MukanaHandsOnProgram));
            OnPropertyChanged(nameof(MukanaHandsHeader));
        });
    }

    internal void LinkMukanaPanelist(int pin, string sourceId)
    {
        var meetingId = CurrentTilesMeetingId();
        if (string.IsNullOrEmpty(meetingId))
        {
            // Linking without a meeting id would wipe the saved links.
            MukanaHandsMessage = "Join the Zoom meeting to link panelists.";
            return;
        }
        if (TrySaveMukanaLink(() => PanelistLinks.Link(pin, sourceId, TilesIdentityRoster(), meetingId), "link")) MukanaHandsMessage = "";
    }

    internal void UnlinkMukanaPanelist(int pin)
    {
        if (TrySaveMukanaLink(() => PanelistLinks.Unlink(pin), "unlink")) MukanaHandsMessage = "";
    }

    /// <summary>The Pin and Add pickers' choices: Zoom participants other than CoreVideo itself, by display name.</summary>
    internal IReadOnlyList<string> MukanaPersonChoices() =>
        RoomParticipantsForInputs.Where(p => !p.IsMe && !string.IsNullOrWhiteSpace(p.Name)).Select(p => p.Name.Trim())
            .Distinct(StringComparer.OrdinalIgnoreCase).OrderBy(n => n, StringComparer.CurrentCultureIgnoreCase).ToList();

    /// <summary>Pins a person (label Host, Reader or free text) on a hands-wall scene; saved with the show.</summary>
    public bool PinHandsPerson(string sceneId, string label, string displayName) => HandsEdit(e => e.Pin(sceneId, label, displayName));
    public bool UnpinHandsPerson(string sceneId, string displayName) => HandsEdit(e => e.Unpin(sceneId, displayName));
    /// <summary>Moves a pinned person to a new place in the wall's pinned order (index clamped).</summary>
    public bool MoveHandsPin(string sceneId, string displayName, int newIndex) => HandsEdit(e => e.Move(sceneId, displayName, newIndex));
    /// <summary>Adds a person to every hands wall for this show (until removed or the meeting changes).</summary>
    public bool AddHandsPerson(string displayName) => HandsEdit(e => e.Add(displayName));
    /// <summary>Removes an added person, or a Mukana person for the current question, by wall key.</summary>
    public bool RemoveHandsPerson(string key) => HandsEdit(e => e.Remove(key));

    /// <summary>A fresh per-person view of a hands-wall scene (empty for an unknown or non-hands scene).</summary>
    public IReadOnlyList<MukanaWallPerson> HandsWallPeople(string sceneId) => HandsWallQuery(sceneId).People;

    /// <summary>Program-held members of the scene that the current build no longer considers.</summary>
    public IReadOnlyList<(string SourceId, string Name, string Key)> HandsWallHeld(string sceneId)
    {
        var (people, members) = HandsWallQuery(sceneId);
        return MukanaWallHeld.Find(people, members, CandidateNames(MukanaHandCandidates().Candidates))
            .Select(h => (h.SourceId, h.Name, _handsWall.KeyFor(sceneId, h.SourceId) ?? "")).ToList();
    }

    /// <summary>A read-only build for a query. Only a scene on Preview or Program writes membership log lines (its builds are
    /// real wall changes); any other scene is a what-if and logs nothing.</summary>
    private (IReadOnlyList<MukanaWallPerson> People, IReadOnlyList<string> Members) HandsWallQuery(string sceneId)
    {
        var scene = HandsScene(sceneId);
        if (scene is null) return ([], []);
        var live = sceneId == PreviewSceneId || sceneId == ActiveSceneId;
        var members = MukanaHandMembersFor(scene, log: live);
        return members is null ? ([], []) : (_handsWall.People(sceneId), members);
    }

    private bool HandsEdit(Func<MukanaHandsEditor, bool> edit)
    {
        bool ok;
        try { ok = edit(HandsEditor); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidOperationException)
        {
            LaunchLog.WriteException("mukana-hands: edit failed", ex);
            MukanaHandsMessage = "Could not save the change.";
            return false;
        }
        MukanaHandsMessage = HandsEditor.Message;
        return ok;
    }

    /// <summary>The scene by id (the Preview draft when it is the Preview scene) when it is a hands wall, else null.</summary>
    private Scene? HandsScene(string sceneId)
    {
        if (string.IsNullOrEmpty(sceneId)) return null;
        var scene = sceneId == PreviewSceneId ? PreviewScene : _scenes.FirstOrDefault(s => s.Id == sceneId);
        return scene is not null && UsesMukanaHands(scene) ? scene : null;
    }

    bool IMukanaHandsEditHost.IsBuiltInScene(string sceneId) => SceneCatalogPolicy.IsCatalogScene(sceneId);

    bool IMukanaHandsControlHost.SceneExists(string sceneId) => !string.IsNullOrEmpty(sceneId) && (sceneId == PreviewSceneId || _scenes.Any(s => s.Id == sceneId));
    bool IMukanaHandsControlHost.IsHandsScene(string sceneId) => HandsScene(sceneId) is not null;
    string IMukanaHandsControlHost.HandsMessage => MukanaHandsMessage;

    DynamicGallerySettings? IMukanaHandsEditHost.HandsWall(string sceneId) => HandsScene(sceneId)?.DynamicGallery;

    bool IMukanaHandsEditHost.HandsWallOnProgram(string? sceneId) =>
        (sceneId is null || sceneId == ActiveSceneId) && UsesMukanaHands(ProgramScene);

    /// <summary>Writes the pinned list into every copy of the scene (the Preview draft, the stored scene and a saved draft) and
    /// saves the show, so a pin survives a restart without an explicit Save and never waits for the Take.</summary>
    void IMukanaHandsEditHost.PersistPinned(string sceneId, List<PinnedPerson> pinned)
    {
        List<PinnedPerson> Copy() => pinned.Select(p => p.Clone()).ToList();
        if (_workspacePreviewScene is { } draft && draft.Id == sceneId && draft.DynamicGallery is { } draftWall) draftWall.PinnedPeople = Copy();
        if (_scenes.FirstOrDefault(s => s.Id == sceneId)?.DynamicGallery is { } stored) stored.PinnedPeople = Copy();
        if (_workspaceSavedScenes.TryGetValue(sceneId, out var saved) && saved.DynamicGallery is { } savedWall) savedWall.PinnedPeople = Copy();
        SaveProductionOutputPreferences();
        // No inline workspace notification: this runs inside a panel Click; ResyncHands rebuilds on a later dispatcher turn.
    }

    void IMukanaHandsEditHost.ResyncHands() => DeferMukanaHandsChanged();

    MukanaHandsSession IMukanaHandsEditHost.Session => HandsFeed.Session;

    private bool TrySaveMukanaLink(Action save, string what)
    {
        try { save(); return true; }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidOperationException)
        {
            LaunchLog.WriteException($"mukana-hands: panelist {what} failed", ex);
            MukanaHandsMessage = "Could not save the link.";
            return false;
        }
    }
}

internal static class MukanaHandsHeaderText
{
    public static string Compose(bool frozen, MukanaQuestionSource source, int handCount, int wallCount) =>
        // Only a MukanaAPI server carries hands: a legacy question feed reads as "Connect Mukana (MukanaAPI)", never "paused".
        MukanaHandsHeader.Text(frozen, source.IsApi, source.Status, source.HandsLive, source.HandsIncludeRaised, handCount, wallCount);
}
