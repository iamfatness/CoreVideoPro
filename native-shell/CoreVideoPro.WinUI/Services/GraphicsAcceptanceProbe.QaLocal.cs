using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Task 8.3 (owner ruling 2026-12-03): Q&amp;A without the OHG show engine, on the real core. This probe has no show engine, so the
/// shell's OHG view model is null, which is the owner's real case. Manage's Add Q&amp;A question adds the row (on the template the pack system
/// resolves for it), two questions are added to its queue as the DATA card adds them, the row's Show through the control surface's row toggle
/// puts the first question on Program, Next on air leaves Program alone and marks the row for Update, Update carries the second question with
/// no entrance, and Next with nothing waiting is refused. Judged on the core's graphics snapshot.</summary>
internal sealed partial class GraphicsAcceptanceProbe
{
    private const string FirstQuestion = "Ada Probe asks: what is the first question?", SecondQuestion = "What comes second?";

    private async Task<string?> QaLocalAsync()
    {
        if (_studio.OhgShow is not null) return "the probe has the OHG show engine configured; this case is the OHG-off path";
        // The kinds run leaves an OHG-shaped Q&A row behind; start from a show without one, as the owner's is.
        var playout = _studio.GraphicsPlayout;
        await _studio.GraphicsLibrary.LoadAsync();
        if (playout.FeedRow(GraphicsPlaylistRow.QuestionFeed) is { } old)
        {
            if (playout.RowUp(old.Id).Any()) await Invoke("graphics.row.toggle", old.Id);
            if (await SavePlaylistAsync([.. playout.Playlist.Where(r => r.Id != old.Id)]) is { } failure) return "could not remove the earlier Q&A row: " + failure;
        }
        var added = await playout.AddQuestionRowAsync();
        if (!added.Accepted) return "Add Q&A question refused: " + added.Reason;
        var row = playout.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        var template = row.TemplateId;
        var queued = await playout.AddQuestionsAsync(GraphicsQuestionQueue.Parse($"Ada: {FirstQuestion}\n{SecondQuestion}").Drafts);
        if (!queued.Accepted) return "adding two questions refused: " + queued.Reason;
        var instanceId = GraphicsPlayoutService.InstanceIdFor(row.Id, "");

        // Show: the row's normal toggle, through the control surface (the HTTP /invoke method); it loads the first waiting question first.
        var show = await Invoke("graphics.row.toggle", row.Id);
        if (!show.Ok) return "graphics.row.toggle (Show) refused: " + show.Error;
        var shown = await WaitForState(s => s.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is { } i && OnProgram(i) && ProgramText(i).Contains(FirstQuestion), TimeSpan.FromSeconds(15));
        if (shown is null) return $"Show did not put the first question on Program ({Describe(await GraphicsNowAsync(), instanceId)})";
        var before = shown.Instances.Single(i => i.InstanceId == instanceId);
        if (!ProgramText(before).Contains("from Ada")) return $"the asker line is not on Program ({Brief(before)})";
        await Task.Delay(800); // the entrance is over before Next and Update are judged

        // Next on air: the row's text changes; Program does not until Update (amber).
        var next = await playout.NextQuestionAsync();
        if (!next.Accepted) return "Next refused with a question waiting: " + next.Reason;
        await Task.Delay(500);
        var held = (await GraphicsNowAsync())?.Instances.FirstOrDefault(i => i.InstanceId == instanceId);
        if (held is null || !ProgramText(held).Contains(FirstQuestion) || ProgramText(held).Contains(SecondQuestion))
            return $"Next on air changed Program before Update ({(held is null ? "instance gone" : Brief(held))})";
        playout.Observe(await GraphicsNowAsync());
        if (!playout.DirtyFieldsOnAir(row.Id).Contains(GraphicsPlaylistEntry.NameVariable)) return "after Next on air the row is not marked for Update (no amber)";
        var entrances = held.Entrances;

        // Update: the second question on Program, no entrance replay.
        var update = await Invoke("graphics.row.update", row.Id);
        if (!update.Ok) return "graphics.row.update refused: " + update.Error;
        var updated = await WaitForState(s => s.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is { } i && ProgramText(i).Contains(SecondQuestion), TimeSpan.FromSeconds(15));
        if (updated is null) return $"Update did not put the second question on Program ({Describe(await GraphicsNowAsync(), instanceId)})";
        await Task.Delay(600);
        var after = (await GraphicsNowAsync())!.Instances.Single(i => i.InstanceId == instanceId);
        if (after.Entrances != entrances) return $"Update replayed the entrance: entrances {entrances} -> {after.Entrances}";
        if (!OnProgram(after)) return $"after Update the row is not on Program ({Brief(after)})";

        // Exhausted: Next is refused and the row keeps the second question.
        var none = await playout.NextQuestionAsync();
        if (none.Accepted) return "Next with nothing waiting was accepted (it must not loop)";
        var queue = playout.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Questions!;
        if (queue.Waiting.Count != 0 || queue.Items.Count(q => q.Answered) != 2) return $"the queue is not 0 waiting / 2 answered after two questions were up ({queue.Waiting.Count} waiting)";
        var hide = await Invoke("graphics.row.toggle", row.Id);
        var gone = await WaitForState(s => s.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is not { } i || !OnProgram(i), TimeSpan.FromSeconds(10));
        return Passed($"Add Q&A question with no OHG: row '{row.Id}' on {template}; Show (graphics.row.toggle) put \"{FirstQuestion}\" with \"from Ada\" on Program; " +
            $"Next on air left Program alone and marked name for Update; graphics.row.update put \"{SecondQuestion}\" on Program with entrances {entrances} -> {after.Entrances}; " +
            $"Next with none waiting refused (\"{none.Reason}\"); hide {(hide.Ok && gone is not null ? "ok" : "not confirmed: " + hide.Error)}");
    }

    private static string Describe(NativeGraphicsState? state, string instanceId) =>
        state?.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is { } i ? Brief(i) : "no instance";
}
