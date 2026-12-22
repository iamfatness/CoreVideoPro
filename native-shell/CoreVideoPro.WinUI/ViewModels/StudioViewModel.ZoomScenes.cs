using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class StudioViewModel
{
    [ObservableProperty] private string _zoomShareMessage = "";
    [ObservableProperty] private string _zoomShareCueLabel = "";
    [ObservableProperty] private bool _hasZoomSharePrompt;
    [ObservableProperty] private bool _canCueZoomShare;
    private string? _shareCueSceneId;

    internal sealed record SpeakerGuest(string Id, string Name, long Generation, string Epoch)
    {
        public override string ToString() => Name;
    }

    internal bool ReserveHostInput => ShowInputs.Any(s => s.SlotNumber == 1 && s.ExcludeFromSpeakerDirector);
    internal void SetReserveHostInput(bool value)
    {
        if (ShowInputs.FirstOrDefault(s => s.SlotNumber == 1) is not { } slot ||
            slot.ExcludeFromSpeakerDirector == value) return;
        slot.ExcludeFromSpeakerDirector = value;
        SaveShowInputRoster();
    }

    internal string[] ReservedSpeakerParticipants() => ShowInputs
        .Where(s => s.ExcludeFromSpeakerDirector && s.Kind == ShowInputKind.ZoomParticipant && !string.IsNullOrEmpty(s.ParticipantId))
        .Select(s => s.ParticipantId!).Distinct(StringComparer.Ordinal).ToArray();

    private Dictionary<string, object?>? _speakerControlRequest;
    internal NativeMediaCoreStateSnapshot? SpeakerSnapshot => _bridge.LastSnapshot;

    internal IReadOnlyList<SpeakerGuest> SpeakerGuests(NativeMediaCoreStateSnapshot? snapshot) =>
        snapshot is { MeetingState: "in_meeting", RosterEpoch: { Length: > 0 } epoch }
            ? snapshot.Participants.Where(p => p.SourceGeneration > 0 && p.IsMe != true && !string.Equals(p.Role, "host", StringComparison.OrdinalIgnoreCase) &&
                  !p.DirectorExcluded && p.Muted != true && p.VideoOn == true && _zoomAudioSourceIds.Contains(p.UserId))
                .Select(p => new SpeakerGuest(p.UserId, p.DisplayName, p.SourceGeneration, epoch)).ToList()
            : [];

    internal static IReadOnlyList<SpeakerGuest> ExclusionGuests(NativeMediaCoreStateSnapshot? snapshot) =>
        snapshot is { MeetingState: "in_meeting", RosterEpoch: { Length: > 0 } epoch }
            ? snapshot.Participants.Where(p => p.SourceGeneration > 0 && p.IsMe != true &&
                  !string.Equals(p.Role, "host", StringComparison.OrdinalIgnoreCase))
                .Select(p => new SpeakerGuest(p.UserId, p.DisplayName, p.SourceGeneration, epoch)).ToList()
            : [];

    internal long RequestSpeakerControl(string action, SpeakerGuest? guest, int sensitivity, int hold)
    {
        var snapshot = SpeakerSnapshot;
        if (snapshot is not { MeetingState: "in_meeting", RosterEpoch: { Length: > 0 } epoch, SpeakerControl: { } status })
            return 0;
        uint participant = 0;
        if (action is "hold" or "exclude" or "include")
        {
            var choices = action == "hold" ? SpeakerGuests(snapshot) : ExclusionGuests(snapshot);
            if (guest is null || !choices.Contains(guest) || !uint.TryParse(guest.Id, out participant)) return 0;
        }
        var previous = _speakerControlRequest?["serial"] as long? ?? 0;
        var serial = Math.Max(DateTimeOffset.UtcNow.ToUnixTimeMilliseconds(), Math.Max(previous, status.Serial) + 1);
        _speakerControlRequest = new()
        {
            ["serial"] = serial, ["expiresAtMs"] = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + 8000, ["rosterEpoch"] = epoch, ["action"] = action,
            ["participant"] = participant, ["sourceGeneration"] = guest?.Generation ?? 0,
            ["sensitivityMs"] = sensitivity, ["holdMs"] = hold
        };
        return serial;
    }

    private void AddSpeakerControlRequest(Dictionary<string, object?> payload, NativeMediaCoreStateSnapshot? snapshot)
    {
        if (_speakerControlRequest is not { } request) return;
        if (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() > (long)request["expiresAtMs"]! ||
            !Equals(request["rosterEpoch"], snapshot?.RosterEpoch) ||
            snapshot?.SpeakerControl?.Serial >= (long)request["serial"]!)
            _speakerControlRequest = null;
        else
            payload["speakerControl"] = request;
    }

    private bool HoldingProgramShare(string sceneId) =>
        sceneId == ActiveSceneId && _bridge.LastSnapshot?.ScreenShare is { Holding: true } share &&
        share.HeldSceneId == sceneId;

    private bool _wasHoldingShare;
    private void ObserveShareHold()
    {
        var held = HoldingProgramShare(ActiveSceneId);
        if (held == _wasHoldingShare) return;
        _wasHoldingShare = held;
        RefreshShareCue();
    }

    private void RefreshShareCue()
    {
        var sharer = RoomParticipantsForInputs.FirstOrDefault(p => p.IsScreenSharing);
        var target = sharer is null ? null : FindZoomShareCueScene(VisibleScenes, GetMutableRoutes, ShowInputs);
        _shareCueSceneId = target?.Id;
        HasZoomSharePrompt = sharer is not null || HoldingProgramShare(ActiveSceneId);
        ZoomShareMessage = sharer is not null ? $"{sharer.Name} is sharing" :
            HasZoomSharePrompt ? "Share ended. Program is holding the last picture." : "";
        CanCueZoomShare = target is not null;
        ZoomShareCueLabel = target is not null ? $"Cue {target.Name}" : "";
        if (sharer is not null && target is null)
            ZoomShareMessage += ". Add a Zoom screen share layer in Scenes.";
    }

    /// <summary>The first scene with a visible layer showing the Zoom screen share: the
    /// Automatic - Screen Share mode OR a layer bound to the "Zoom screen share" Show Input
    /// (#1460 review; stored as Fixed + slot, so the stored mode alone misses it).</summary>
    internal static Scene? FindZoomShareCueScene(
        IEnumerable<Scene> scenes,
        Func<string, IReadOnlyList<SourceRoute>> routesFor,
        IReadOnlyList<ShowInputSlot> showInputs) =>
        scenes.FirstOrDefault(scene => routesFor(scene.Id).Any(route =>
            route.Visible && Services.ShowInputRosterService.IsZoomScreenShareLayer(route, showInputs)));

    [RelayCommand]
    private void CueZoomShare()
    {
        RefreshShareCue();
        if (_shareCueSceneId is { } id) SelectScene(id);
    }
}
