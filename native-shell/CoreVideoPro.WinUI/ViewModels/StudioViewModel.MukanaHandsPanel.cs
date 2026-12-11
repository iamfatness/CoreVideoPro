using System.Collections.ObjectModel;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>Operator panel for a Tiles scene in Mukana raised-hands mode (strangler partial): header, rows, link/unlink.
/// Rows are rebuilt wholesale on the UI thread whenever hands, links, the Preview scene or its mode change.</summary>
public sealed partial class StudioViewModel
{
    private ObservableCollection<MukanaHandRowViewModel> _mukanaHandRowItems = [];
    private string _mukanaHandsMessage = "";
    private int _mukanaWallCount;

    public ObservableCollection<MukanaHandRowViewModel> MukanaHandRowItems => _mukanaHandRowItems;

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
                if (ShowMukanaHandsPanel)
                {
                    var choices = MukanaLinkChoices();
                    var matches = MukanaHandRows;
                    _mukanaWallCount = PreviewScene.DynamicGallery is { } wall
                        ? ViewModels.MukanaHandsHeader.WallCount(wall, matches, TilesIdentityRoster(), CurrentTilesMeetingId()) : 0;
                    foreach (var match in matches)
                    {
                        var name = match.SourceId is null ? null : choices.FirstOrDefault(c => c.Id == match.SourceId)?.Name;
                        rows.Add(new MukanaHandRowViewModel(match, name));
                    }
                }
                if (!ShowMukanaHandsPanel) _mukanaWallCount = 0;
                _mukanaHandRowItems = rows;
            }
            catch (Exception ex)
            {
                LaunchLog.WriteException("mukana-hands: panel rebuild failed", ex);
                _mukanaHandRowItems = [];
                _mukanaWallCount = 0;
            }
            OnPropertyChanged(nameof(ShowMukanaHandsPanel));
            OnPropertyChanged(nameof(MukanaHandRowItems));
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
