using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public sealed record GraphicsPreparedLayout(
    ShotLayout Layout, string CoreEpoch, string AttemptId, IReadOnlyList<GraphicsLayoutCue> Cues, string? PreviewStamp);

public sealed record GraphicsLayoutRowProgress(string Name, long? DataRevision, DateTimeOffset? DataReceivedAt, string State);
public sealed record GraphicsLayoutProgress(string LayoutId, string State, string Reason, IReadOnlyList<GraphicsLayoutRowProgress> Rows);

public sealed partial class GraphicsPlayoutService
{
    private CancellationTokenSource? _layoutPreparation;
    private GraphicsPreparedLayout? _preparedLayout;
    public GraphicsPreparedLayout? PreparedLayout => _preparedLayout;
    public bool LayoutPreparing => _layoutPreparation is not null;
    public GraphicsLayoutProgress? LayoutProgress { get; private set; }

    private void ReportLayoutProgress(GraphicsLayoutProgress? progress)
    {
        LayoutProgress = progress;
        Changed?.Invoke(this, EventArgs.Empty);
    }

    public bool IsPreparedLayoutCurrent(GraphicsPreparedLayout prepared, string previewStamp)
    {
        if (!ReferenceEquals(prepared, _preparedLayout) || prepared.PreviewStamp != previewStamp ||
            !ReferenceEquals(prepared.Layout, Layout(prepared.Layout.Id)) || _observe() is not { } state ||
            state.CoreEpoch != prepared.CoreEpoch) return false;
        if (!prepared.Cues.All(cue => state.Instances.Any(instance => MatchesLayoutCue(instance, prepared.AttemptId, cue)))) return false;
        // Review round 2 (task 3.5): a guarded cue keeps the Tile names design it was cued with (re-creating it would break this guard), so
        // a plate whose row has re-pinned its designs since makes the layout stale: the Take is refused and cueing the layout again
        // re-creates the plates on the new design. Never a silent Take of the old design.
        var cued = prepared.Cues.Select(cue => cue.InstanceId).ToHashSet(StringComparer.Ordinal);
        return !state.Instances.Any(instance => cued.Contains(instance.InstanceId) && RowOf(instance.InstanceId) is { } row && IsTileNamesRow(row) &&
            PlateOffPinnedPair(instance, row, state));
    }

    public void ConfirmLayoutTake(string attemptId)
    {
        if (_preparedLayout is not { } prepared || prepared.AttemptId != attemptId) return;
        _preparedLayout = null;
        LayoutProgress = null;
        if (prepared.Layout.PlayOutOthers)
        {
            var carried = prepared.Cues.Select(cue => cue.InstanceId).ToHashSet(StringComparer.Ordinal);
            foreach (var instance in Strip.OnProgram)
                if (!carried.Contains(instance.InstanceId)) CancelAutoOut(instance.InstanceId);
        }
        Changed?.Invoke(this, EventArgs.Empty);
    }

    public async Task<NativeGraphicsOperationResult> CancelLayoutAsync()
    {
        _layoutPreparation?.Cancel();
        return await Run(async () =>
        {
            var cleared = "";
            if (_preparedLayout is { } prepared)
            {
                _preparedLayout = null;
                await ReleaseLayoutCues(prepared.CoreEpoch, prepared.AttemptId, prepared.Cues);
                if (prepared.Layout.SceneId.Length > 0 && _observe()?.CoreEpoch == prepared.CoreEpoch) cleared = await ClearCutTiesAsync();
            }
            ReportLayoutProgress(null);
            return new() { Accepted = true, Reason = "Shot Layout cue cancelled." + cleared };
        });
    }

    private async Task<NativeGraphicsOperationResult> PrepareLayout(
        ShotLayout layout, IReadOnlyList<GraphicsPlaylistEntry> entries,
        IReadOnlyList<GraphicsLayoutResolver.ResolvedRow?> rows,
        Func<string, CancellationToken, Task<bool>> sceneSelect, CancellationToken cancellation, Func<string>? previewStamp)
    {
        if (_preparedLayout is not null) return Refuse("Cancel the prepared Shot Layout before cueing another.");
        var state = Available();
        var instanceIds = entries.Select(InstanceIdFor).ToHashSet(StringComparer.Ordinal);
        if (state.Instances.Any(instance => instanceIds.Contains(instance.InstanceId) && (instance.Cued || instance.CuePending || IsOnPreview(instance))))
            return Refuse($"{layout.Name}: a required graphic already has a Preview cue. Clear it before cueing this layout.");

        var epoch = state.CoreEpoch;
        var attemptId = "layout-" + Guid.NewGuid().ToString("N");
        var cues = new List<GraphicsLayoutCue>(entries.Count);
        using var preparation = CancellationTokenSource.CreateLinkedTokenSource(cancellation);
        _layoutPreparation = preparation;
        var progress = rows.Select((row, i) => new GraphicsLayoutRowProgress(row?.Row.Name ?? Row(entries[i].RowId)?.Name ?? entries[i].RowId, row?.DataRevision, row?.DataReceivedAt, "Waiting")).ToArray();
        void Report(string state) => ReportLayoutProgress(new(layout.Id, state, "", progress.ToArray()));
        Report("Preparing");
        var token = preparation.Token;
        var armedTies = false;
        try
        {
            if (layout.SceneId.Length > 0 && !await sceneSelect(layout.SceneId, token))
                return Refuse($"{layout.Name}: the selected scene is unavailable.");
            if (await ArmCutTiesAsync(layout, token) is { } tiesRefused) return tiesRefused;
            armedTies = layout.SceneId.Length > 0;
            var stamp = previewStamp?.Invoke();
            var deadline = _utcNow().AddSeconds(5);
            for (var index = 0; index < entries.Count; index++)
            {
                token.ThrowIfCancellationRequested();
                Current(epoch);
                progress[index] = progress[index] with { State = "Preparing" };
                Report("Preparing");
                var cued = await Cue(entries[index], token, rows[index], attemptId, deadline, cues);
                if (!cued.Accepted)
                {
                    progress[index] = progress[index] with { State = "Blocked" };
                    Report("Blocked");
                    return Refuse($"{layout.Name}: {progress[index].Name}: {cued.Reason}");
                }
                progress[index] = progress[index] with { State = "Ready" };
            }
            token.ThrowIfCancellationRequested();
            var latest = Current(epoch);
            if (cues.Any(cue => !latest.Instances.Any(instance => MatchesLayoutCue(instance, attemptId, cue))))
                return Refuse($"{layout.Name}: a prepared graphic changed. Cue the layout again.");
            if (stamp != previewStamp?.Invoke())
                return Refuse($"{layout.Name}: Preview changed during preparation. Cue the layout again.");
            _preparedLayout = new(layout, epoch, attemptId, cues.ToArray(), stamp);
            Report("Ready for Take");
            return new() { Accepted = true, Reason = $"{layout.Name} ready for Take." };
        }
        finally
        {
            if (_preparedLayout?.AttemptId != attemptId)
            {
                await ReleaseLayoutCues(epoch, attemptId, cues);
                if (armedTies && _observe()?.CoreEpoch == epoch) await ClearCutTiesAsync();
            }
            _layoutPreparation = null;
        }
    }

    private static bool MatchesLayoutCue(NativeGraphicsInstance instance, string owner, GraphicsLayoutCue cue) =>
        instance.InstanceId == cue.InstanceId && instance.CueOwner == owner && instance.CueRevision == cue.CueRevision &&
        instance.Cued && !instance.CuePending && instance.CuePreparation != "failed";

    private async Task ReleaseLayoutCues(string epoch, string attemptId, IReadOnlyList<GraphicsLayoutCue> cues)
    {
        if (_observe()?.CoreEpoch != epoch) return;
        _epoch = epoch;
        foreach (var cue in cues)
        {
            try
            {
                await Send("graphics.instance.trigger", new()
                {
                    ["instanceId"] = cue.InstanceId, ["expectedRevision"] = cue.CueRevision,
                    ["cueOwner"] = attemptId, ["action"] = "uncue"
                }, CancellationToken.None);
            }
            catch (Exception ex) when (ex is InvalidOperationException or OperationCanceledException)
            {
                // The guarded command can never clear another attempt's cue.
            }
        }
    }
}
