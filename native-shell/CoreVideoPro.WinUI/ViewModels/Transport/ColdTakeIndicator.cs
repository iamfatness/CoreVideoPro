using CommunityToolkit.Mvvm.ComponentModel;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels.Transport;

/// <summary>What one observation asks the owner to do. <see cref="CommandStatus"/> null = leave the
/// status alone; <see cref="ProgramTallyChanged"/> = rebuild the scene rail's Program tally.</summary>
public readonly record struct ColdTakeStep(string? CommandStatus, bool ProgramTallyChanged);

/// <summary>
/// Lossless cold cut Task 7 (owner ruling 2026-12-11: "Hold the previous shot until the clip is
/// ready"). The shell's Take swaps <c>ActiveSceneId</c> at the press, but the core may hold the
/// outgoing shot for up to 750 ms while a cold clip opens. This type turns the snapshot's two facts
/// into operator state: <c>takeTransition.status == "warming"</c> -> the Take button reads
/// "Taking…" and the status names the clip the core lists in <c>takeTransition.coldSourceIds</c>; <c>onAirSceneId</c> -> the scene rail's red Program
/// tally (older cores send none, so the tally falls back to <c>ActiveSceneId</c>).
///
/// It does not change <c>ActiveSceneId</c>, the Take, or its rollback. The owner is the
/// StudioViewModel snapshot apply, which runs on the UI thread through <c>LatestUiDelivery</c>
/// (the 0xc000027b rule), so every bound write here happens on the UI thread. Strangler rule:
/// the state lives here, not on the god file; StudioViewModel only forwards.
/// </summary>
public sealed partial class ColdTakeIndicator : ObservableObject
{
    public const string TakeLabel = "Take";
    public const string TakingLabel = "Taking…";
    public const string UnnamedWaitingStatus = "Waiting for media to be ready";

    private string? _statusShown;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(TakeButtonLabel))]
    private bool _isTakeWarming;

    public string TakeButtonLabel => IsTakeWarming ? TakingLabel : TakeLabel;

    /// <summary>The scene the core last reported on air, or null when it reports none.</summary>
    public string? CoreOnAirSceneId { get; private set; }

    /// <summary>The scene the rail tallies red: what the core reports on air, else (older core,
    /// core stopped) the shell's <paramref name="activeSceneId"/>.</summary>
    public string ProgramTallySceneId(string activeSceneId) => CoreOnAirSceneId ?? activeSceneId;

    /// <summary>Names exactly the sources the core reports it is waiting for
    /// (<c>takeTransition.coldSourceIds</c>). The first one the shell can name leads; every other
    /// source, named or not, counts toward "and N more". When none can be named (or an older core
    /// sends no list) it says "Waiting for media to be ready". Plain words, never a guess.</summary>
    public static string WaitingStatus(IReadOnlyList<string> coldSourceIds, Func<string, string?> assetName)
    {
        var first = coldSourceIds
            .Select(id => AssetIdOf(id) is { } assetId ? assetName(assetId) : null)
            .FirstOrDefault(name => !string.IsNullOrWhiteSpace(name));
        if (first is null) return UnnamedWaitingStatus;
        return coldSourceIds.Count <= 1
            ? $"Waiting for {first} to be ready"
            : $"Waiting for {first} and {coldSourceIds.Count - 1} more to be ready";
    }

    /// <summary>The media asset id in a core cold source id: "media:&lt;asset&gt;" (a clip or bed) or
    /// "background:&lt;asset&gt;" (a scene background, named like any media). Null for anything else.</summary>
    public static string? AssetIdOf(string sourceId)
    {
        const string background = "background:";
        if (ShowInputRosterService.TryGetMediaAssetId(sourceId, out var mediaAssetId)) return mediaAssetId;
        return sourceId.StartsWith(background, StringComparison.Ordinal) && sourceId.Length > background.Length
            ? sourceId[background.Length..]
            : null;
    }

    /// <summary>Applies one core snapshot. While the Take is warming the status names the sources the
    /// core lists; the core narrows that list as sources become ready, so the text follows it, but only
    /// while the status is still the one this type set. <paramref name="currentCommandStatus"/> also lets
    /// a release clear only that text.</summary>
    public ColdTakeStep Observe(
        NativeMediaCoreStateSnapshot snapshot,
        Func<string, string?> assetName,
        string currentCommandStatus)
    {
        var onAir = string.IsNullOrEmpty(snapshot.OnAirSceneId) ? null : snapshot.OnAirSceneId;
        var tallyChanged = !string.Equals(onAir, CoreOnAirSceneId, StringComparison.Ordinal);
        CoreOnAirSceneId = onAir;

        if (snapshot.TakeTransition is { IsWarming: true } take)
        {
            var text = WaitingStatus(take.ColdSourceIds, assetName);
            var entering = !IsTakeWarming;
            var stillOurs = _statusShown is not null && string.Equals(currentCommandStatus, _statusShown, StringComparison.Ordinal);
            IsTakeWarming = true;
            if (!entering && (!stillOurs || string.Equals(text, _statusShown, StringComparison.Ordinal)))
                return new(null, tallyChanged);
            _statusShown = text;
            return new(text, tallyChanged);
        }

        return new(IsTakeWarming ? Release(currentCommandStatus) : null, tallyChanged);
    }

    /// <summary>The core stopped (or is not running): no hold can be up and no on-air fact stands.</summary>
    public ColdTakeStep Reset(string currentCommandStatus)
    {
        var tallyChanged = CoreOnAirSceneId is not null;
        CoreOnAirSceneId = null;
        return new(IsTakeWarming ? Release(currentCommandStatus) : null, tallyChanged);
    }

    private string? Release(string currentCommandStatus)
    {
        IsTakeWarming = false;
        var ours = _statusShown is not null && string.Equals(currentCommandStatus, _statusShown, StringComparison.Ordinal);
        _statusShown = null;
        return ours ? string.Empty : null;
    }
}

/// <summary>The scene rail's tally lights for one scene (#1416: <c>StudioViewModel.RefreshSceneItems</c> reads them
/// here, so the rule is tested without a view model). Red follows the scene the core reports on air
/// (<see cref="ColdTakeIndicator.ProgramTallySceneId"/>: the OUTGOING scene while a cold Take holds), green the Preview scene.</summary>
public readonly record struct SceneRailTally(bool IsOnProgram, bool IsOnPreview)
{
    public static SceneRailTally Of(string sceneId, ColdTakeIndicator coldTake, string activeSceneId, string previewSceneId) =>
        new(string.Equals(sceneId, coldTake.ProgramTallySceneId(activeSceneId), StringComparison.Ordinal),
            string.Equals(sceneId, previewSceneId, StringComparison.Ordinal));
}
