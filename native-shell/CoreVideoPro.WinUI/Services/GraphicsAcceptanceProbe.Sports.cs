using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

internal sealed partial class GraphicsAcceptanceProbe
{
    private async Task<string?> SportsClockAsync()
    {
        foreach (var kind in new[] { "countdown", "Basketball", "Football", "Hockey" }) {
            var create = await _studio.CreateGraphicsDesignAsync(kind, null, 0, kind + " test", kind == "Basketball" ? 480 : null);
            if (!create.Ok) return kind + " create: " + create.Message;
            var saved = await _studio.SaveGraphicsDesignToPlaylistAsync();
            if (!saved.Ok || saved.Template is null) return kind + " save: " + saved.Message;
            var row = _studio.GraphicsPlayout.Playlist.Single(r => r.TemplateId == saved.Template.TemplateId);
            if (row.Clock?.Mode != "countdown") return kind + " lost its countdown configuration when saved.";
            if (kind == "Basketball" && row.Clock.DurationSeconds != 480) return "Custom period length was lost.";
            _studio.GraphicsDesignerOpen = false;
            var id = GraphicsPlayoutService.InstanceIdFor(row.Id, "");
            async Task<bool> Observed(Func<NativeGraphicsInstance, bool> match) =>
                await WaitForState(s => s.Instances.Any(i => i.InstanceId == id && match(i)), StepTimeout) is not null;
            var start = await Invoke("graphics.playlist.clock", row.Id, "start");
            if (!start.Ok || !await Observed(i => !OnProgram(i) && i.Clock?.State == "running")) return kind + " off-air start: " + start.Error + Describe(await GraphicsNowAsync(), id);
            var stop = await Invoke("graphics.playlist.clock", row.Id, "pause");
            if (!stop.Ok || !await Observed(i => i.Clock?.State == "paused")) return kind + " stop: " + stop.Error;
            var feed = await Invoke("graphics.playlist.clock.sync", row.Id, 87500, false);
            if (!feed.Ok || !await Observed(i => i.Clock is { State: "paused", Text: "01:28" })) return kind + " off-air time correction: " + feed.Error;
            var show = await Invoke("graphics.row.toggle", row.Id, "", GraphicsRowToggle.DirectionShow);
            if (!show.Ok || !await Observed(i => OnProgram(i) && i.FirstDrawSubmittedFrame > 0 && i.CurrentlyComposed && i.ProgramFields?.AdditionalFields?.GetValueOrDefault("time").ToString() == "01:28")) return kind + " Show: " + show.Error + Describe(await GraphicsNowAsync(), id);
            if (kind != "countdown") {
                var score = await Invoke("graphics.scoreboard.set", row.Id, 21, 17, "OT");
                if (!score.Ok || !await Observed(i => OnProgram(i) && i.ProgramFields?.AdditionalFields is { } fields &&
                    fields.GetValueOrDefault("score-a").ToString() == "21" && fields.GetValueOrDefault("score-b").ToString() == "17" &&
                    fields.GetValueOrDefault("period").ToString() == "OT" && i.Clock?.Text == "01:28")) return kind + " live score: " + score.Error + Describe(await GraphicsNowAsync(), id);
            }
            var resume = await Invoke("graphics.playlist.clock.sync", row.Id, 4000, true);
            if (!resume.Ok || !await Observed(i => OnProgram(i) && i.Clock is { State: "running", Text: "00:03" or "00:02" })) return kind + " running feed: " + resume.Error;
            if (kind != "countdown") {
                var adjusted = await _studio.GraphicsPlayout.StepScoreAsync(row.Id, true, 3);
                if (!adjusted.Accepted || !await Observed(i => i.CurrentlyComposed && i.ProgramFields?.AdditionalFields is { } fields &&
                    fields.GetValueOrDefault("score-a").ToString() == "24" && fields.GetValueOrDefault("time").ToString() == "00:00"))
                    return kind + " score during running clock: " + adjusted.Reason;
            }
            var reset = await Invoke("graphics.playlist.clock", row.Id, "reset");
            if (!reset.Ok || !await Observed(i => i.Clock?.RemainingSeconds == row.Clock.DurationSeconds && i.Clock.State == "paused")) return kind + " reset: " + reset.Error;
            var hide = await Invoke("graphics.row.toggle", row.Id, "", GraphicsRowToggle.DirectionHide);
            if (!hide.Ok || !await Observed(i => !OnProgram(i))) return kind + " hide: " + hide.Error;
            // Each synthetic game owns one template slot. Return it before the next scenario.
            var session = _studio.GraphicsWorkspace;
            var state = await GraphicsNowAsync();
            if (state is null) return kind + " missing graphics state after Hide.";
            session.Observe(state);
            if (state.Instances.Any(i => i.InstanceId == id)) {
                session.Select(id);
                if (session.SelectedId != id || !await session.RemoveAsync()) return kind + " cleanup: " + session.Status;
                if (await WaitForState(s => s.Instances.All(i => i.InstanceId != id), StepTimeout) is null) return kind + " instance survived removal.";
            }
            session.Browse(state.Templates.First(t => t.TemplateId == "centered-title"));
            var remove = await Invoke("graphics.playlist.row.remove", row.Id);
            if (!remove.Ok) return kind + " row cleanup: " + remove.Error;
            if (saved.Design is null) return kind + " saved design missing.";
            var deleted = await _studio.DeleteGraphicsDesignAsync(saved.Design.DesignId);
            if (!deleted.Ok) return kind + " design cleanup: " + deleted.Message;
        }
        return Passed("Created four designs, started and stopped them off air, corrected time, showed them, updated live scores and period, ran a simulated external clock, reset and hid each graphic.");
    }
}
