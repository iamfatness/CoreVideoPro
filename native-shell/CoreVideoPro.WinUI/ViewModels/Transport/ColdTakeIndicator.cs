using CommunityToolkit.Mvvm.ComponentModel;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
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
/// "Taking…" and the status names the clip; <c>onAirSceneId</c> -> the scene rail's red Program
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

    /// <summary>Plain operator language; names only what the shell resolved, never a guess.</summary>
    public static string WaitingStatus(IReadOnlyList<string> clipNames) => clipNames.Count switch
    {
        0 => UnnamedWaitingStatus,
        1 => $"Waiting for {clipNames[0]} to be ready",
        _ => $"Waiting for {clipNames[0]} and {clipNames.Count - 1} more to be ready"
    };

    /// <summary>The names of the media assets on the incoming scene's resolved routes that are not on
    /// the scene still on air (a clip already rolling there is not what the core waits for). Distinct,
    /// in layer order; an asset the bin cannot name is left out rather than guessed.</summary>
    public static IReadOnlyList<string> ColdClipNames(
        IEnumerable<SourceRoute> incomingRoutes,
        IEnumerable<SourceRoute> onAirRoutes,
        Func<string, string?> assetName)
    {
        var onAir = onAirRoutes.Select(MediaAssetId).OfType<string>().ToHashSet(StringComparer.Ordinal);
        var seen = new HashSet<string>(StringComparer.Ordinal);
        var names = new List<string>();
        foreach (var assetId in incomingRoutes.Select(MediaAssetId).OfType<string>())
        {
            if (onAir.Contains(assetId) || !seen.Add(assetId)) continue;
            if (assetName(assetId) is { Length: > 0 } name) names.Add(name);
        }
        return names;
    }

    private static string? MediaAssetId(SourceRoute route) =>
        route.Mode == SourceRouteMode.Fixed && ShowInputRosterService.TryGetMediaAssetId(route.ParticipantId, out var id)
            ? id
            : null;

    /// <summary>Applies one core snapshot. <paramref name="coldClipNames"/> is asked once, when a hold
    /// starts, for the media names on the incoming scene (the snapshot's <c>sceneId</c>) that are not on
    /// the scene still on air. <paramref name="currentCommandStatus"/> lets a release clear only the
    /// text this type set.</summary>
    public ColdTakeStep Observe(
        NativeMediaCoreStateSnapshot snapshot,
        Func<string, string?, IReadOnlyList<string>> coldClipNames,
        string currentCommandStatus)
    {
        var onAir = string.IsNullOrEmpty(snapshot.OnAirSceneId) ? null : snapshot.OnAirSceneId;
        var tallyChanged = !string.Equals(onAir, CoreOnAirSceneId, StringComparison.Ordinal);
        CoreOnAirSceneId = onAir;

        var warming = snapshot.TakeTransition?.IsWarming == true;
        if (warming == IsTakeWarming) return new(null, tallyChanged);
        if (warming)
        {
            IsTakeWarming = true;
            _statusShown = WaitingStatus(coldClipNames(snapshot.SceneId ?? string.Empty, onAir));
            return new(_statusShown, tallyChanged);
        }

        return new(Release(currentCommandStatus), tallyChanged);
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
