using System.Globalization;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public sealed partial class GraphicsPlayoutService
{
    public static bool IsScoreboard(GraphicsPlaylistRow row) =>
        row.Fields.ContainsKey("score-a") && row.Fields.ContainsKey("score-b") && row.Fields.ContainsKey("period");

    private readonly SemaphoreSlim _scoreChanges = new(1, 1);

    // Absolute feed values and relative operator presses serialize together. The on-air
    // update uses the normal row path, so an off-air edit never starts an entrance.
    public Task<NativeGraphicsOperationResult> SetScoreAsync(string rowId, int home, int away, string period) =>
        EditScoreAsync(rowId, _ => (home, away, period));

    public Task<NativeGraphicsOperationResult> StepScoreAsync(string rowId, bool home, int delta) =>
        EditScoreAsync(rowId, row => {
            if (!int.TryParse(GraphicsRowFields.Text(row, "score-a"), out var a) ||
                !int.TryParse(GraphicsRowFields.Text(row, "score-b"), out var b)) return null;
            return (home ? a + delta : a, home ? b : b + delta, GraphicsRowFields.Text(row, "period"));
        });

    private async Task<NativeGraphicsOperationResult> EditScoreAsync(string rowId,
        Func<GraphicsPlaylistRow, (int Home, int Away, string Period)?> edit)
    {
        await _scoreChanges.WaitAsync();
        try {
            await _library.LoadAsync();
            if (Row(rowId) is not { } row || !IsScoreboard(row)) return Refuse("Choose a scoreboard row.");
            if (edit(row) is not { } score || score.Home is < 0 or > 999 || score.Away is < 0 or > 999 ||
                string.IsNullOrWhiteSpace(score.Period) || score.Period.Length > 8 || score.Period.Any(char.IsControl))
                return Refuse("Use scores from 0 to 999 and a period of 1–8 characters.");
            var next = row;
            foreach (var (key, value) in new[] { ("score-a", score.Home.ToString(CultureInfo.InvariantCulture)),
                ("score-b", score.Away.ToString(CultureInfo.InvariantCulture)), ("period", score.Period) })
                if (GraphicsRowFields.Text(next, key) != value) next = GraphicsRowFields.WithText(next, key, value);
            if (next != row && !await _library.SavePlaylistAsync(GraphicsBuilder.Upsert(Playlist, next))) return Refuse(_library.Status);
            if (Strip.OnProgram.Any(i => i.RowId == rowId)) return await UpdateRowOnAirAsync(rowId);
            if (Strip.OnPreview.Any(i => i.RowId == rowId)) return await RefreshRowCueAsync(rowId);
            return new() { Accepted = true, Reason = "Score saved." };
        } finally { _scoreChanges.Release(); }
    }

    // One native controller command sets both the authoritative time and running state.
    // A clock correction never persists venue packets in the show or takes a graphic.
    public Task<NativeGraphicsOperationResult> SyncGameClockAsync(string rowId, int milliseconds, bool running) => Run(async () => {
        await _library.LoadAsync();
        if (Row(rowId) is not { Clock: { Mode: "countdown" } clock } row) return Refuse("Choose a countdown or scoreboard row.");
        if (milliseconds < 0 || milliseconds > clock.DurationSeconds * 1000) return Refuse("Time is outside the configured period length.");
        var id = InstanceIdFor(rowId, "");
        if (_observe()?.Instances.FirstOrDefault(i => i.InstanceId == id) is not { } instance) {
            var ready = await Ensure(EntryFor(row), default, releaseIdle: true);
            if (!ready.Accepted) return ready;
            instance = _observe()?.Instances.FirstOrDefault(i => i.InstanceId == id);
        }
        if (instance is null) return Refuse("The clock is still preparing. Retry the sample.");
        return await Send("graphics.clock.control", new() {
            ["instanceId"] = id, ["expectedRevision"] = instance.Revision, ["expectedClockRevision"] = Math.Max(1, instance.ClockConfigurationRevision),
            ["action"] = "configure", ["configuration"] = new { clock.Mode, clock.Zone, clock.Format, clock.Finish, clock.OffsetMinutes, clock.DurationSeconds,
                RestoreRemainingSeconds = milliseconds / 1000.0, RestoreRunning = running }
        }, default);
    }, InstanceIdFor(rowId, ""));
}
