using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Task 8.3 fix round 1 (review Important 1 and 2): Manage's Show (<c>graphics.playIn</c>) and Cue (<c>graphics.toPreview</c>, the rail's
/// Ctrl+click and Ctrl+F) on a fresh Q&amp;A row with no OHG, on the real core. With questions waiting, Show puts the first one up and answers
/// it; Next off air answers nothing; Cue then the Take carries the next one and the Take answers it. With none waiting, Show and Cue are
/// refused and nothing reaches Program or Preview. Judged on the core's graphics snapshot.</summary>
internal sealed partial class GraphicsAcceptanceProbe
{
    private const string ManageFirst = "Manage probe: who goes first?", ManageSecond = "And who goes second in the Manage probe?";

    private async Task<string?> QaManageShowCueAsync()
    {
        if (_studio.OhgShow is not null) return "the probe has the OHG show engine configured; this case is the OHG-off path";
        var playout = _studio.GraphicsPlayout;
        await _studio.GraphicsLibrary.LoadAsync();
        if (playout.FeedRow(GraphicsPlaylistRow.QuestionFeed) is { } old)
        {
            if (playout.RowUp(old.Id).Any()) await Invoke("graphics.row.toggle", old.Id);
            await WaitForState(s => !s.Instances.Any(i => i.InstanceId == GraphicsPlayoutService.InstanceIdFor(old.Id, "") && OnProgram(i)), StepTimeout);
            if (await SavePlaylistAsync([.. playout.Playlist.Where(r => r.Id != old.Id)]) is { } failure) return "could not remove the earlier Q&A row: " + failure;
        }
        var added = await playout.AddQuestionRowAsync();
        if (!added.Accepted) return "Add Q&A question refused: " + added.Reason;
        var row = playout.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        // Start with a compatibility instance, as in shows created before pack-based Q&A.
        row = row with { TemplateId = "compact-solid", TemplateVersion = 1 };
        if (await SavePlaylistAsync(GraphicsBuilder.Upsert(playout.Playlist, row)) is { } seedFailure) return seedFailure;
        var id = GraphicsPlayoutService.InstanceIdFor(row.Id, "");
        GraphicsQuestionQueue? Queue() => playout.FeedRow(GraphicsPlaylistRow.QuestionFeed)?.Questions;

        // None waiting: Manage's Show and Cue are refused, nothing goes to Program or Preview.
        var emptyShow = await Invoke("graphics.playIn", row.Id);
        var emptyCue = await Invoke("graphics.toPreview", row.Id);
        if (emptyShow.Ok || emptyCue.Ok) return $"with no question waiting, Show ({Describe(emptyShow)}) or Cue ({Describe(emptyCue)}) was accepted";
        await Task.Delay(500);
        if ((await GraphicsNowAsync())?.Instances.FirstOrDefault(i => i.InstanceId == id) is { } empty && (OnProgram(empty) || empty.Cued))
            return $"with no question waiting a Q&A plate reached Program or Preview ({Brief(empty)})";

        var queued = await playout.AddQuestionsAsync(GraphicsQuestionQueue.Parse($"Ada: {ManageFirst}\n{ManageSecond}").Drafts);
        if (!queued.Accepted) return "adding two questions refused: " + queued.Reason;

        // Manage's Show (graphics.playIn) on a row with no text yet: the first question goes up, and the Show answers it.
        var show = await Invoke("graphics.playIn", row.Id);
        if (!show.Ok) return "graphics.playIn refused with questions waiting: " + show.Error;
        if (await WaitForState(s => s.Instances.FirstOrDefault(i => i.InstanceId == id) is { } i && OnProgram(i) && ProgramText(i).Contains(ManageFirst), TimeSpan.FromSeconds(15)) is null)
            return $"Manage's Show did not put the first question on Program ({Describe(await GraphicsNowAsync(), id)})";
        if (!await Until(() => Queue()?.Items.FirstOrDefault(q => q.Text == ManageFirst)?.Answered == true, StepTimeout)) return "the shown question is not marked answered";
        // Rehearsal already follows the saved row. Exercise the more difficult case: Program
        // has a deployed instance on a different template when the operator saves the new look.
        var placement = new NativeGraphicsPlacement { Anchor = "lower-left", X = 240, Y = -54, Scale = 1.1 };
        var redesigned = playout.Row(row.Id)! with { TemplateId = "studio-hour-qa-question", TemplateVersion = 1, Placement = placement };
        if (await SavePlaylistAsync(GraphicsBuilder.Upsert(playout.Playlist, redesigned)) is { } pinFailure) return pinFailure;
        var update = await playout.UpdateRowOnAirAsync(row.Id);
        if (update.Accepted || !playout.RowDesignChangedOnAir(row.Id)) return "the live question did not report that its saved design needs a new Show";
        if (await WaitForState(s => s.Instances.Any(i => i.InstanceId == id && i.TemplateId == "compact-solid" && OnProgram(i) && ProgramText(i).Contains(ManageFirst)), StepTimeout) is null)
            return "saving the replacement design disturbed the question already on Program";
        var hide = await Invoke("graphics.row.toggle", row.Id);
        if (await WaitForState(s => s.Instances.FirstOrDefault(i => i.InstanceId == id) is not { } i || !OnProgram(i), StepTimeout) is null) return "the row did not leave Program: " + Describe(hide);

        // Next off air answers nothing; Cue (graphics.toPreview) then the Take carries it, and only the Take answers it.
        var next = await playout.NextQuestionAsync();
        if (!next.Accepted) return "Next refused: " + next.Reason;
        if (Queue()?.Current is not { Text: ManageSecond, Answered: false })
            return $"Next off air marked the second question answered, or did not load it (Next: {next.Reason}; queue: {string.Join(", ", Queue()?.Items.Select(q => $"{q.Text}{(q.Id == Queue()?.CurrentId ? " [current]" : "")}{(q.Answered ? " [answered]" : "")}") ?? [])})";
        var cue = await Invoke("graphics.toPreview", row.Id);
        if (!cue.Ok) return "graphics.toPreview refused: " + cue.Error;
        if (await WaitForState(s => s.Instances.FirstOrDefault(i => i.InstanceId == id) is { Cued: true } i && JsonFields(i).Contains(ManageSecond), TimeSpan.FromSeconds(15)) is null)
            return $"Cue did not put the second question on Preview ({Describe(await GraphicsNowAsync(), id)})";
        if (Queue()?.Current?.Answered != false) return "Cue (Preview only) marked the question answered";
        var program = _studio.ActiveSceneId!;
        var other = _studio.Scenes.First(s => s.Id != program).Id;
        if (await TakeAsync(other) is { } takeFailed) return takeFailed;
        var taken = await WaitForState(s => s.Instances.FirstOrDefault(i => i.InstanceId == id) is { CurrentlyComposed: true, FirstDrawSubmittedFrame: > 0 } i &&
            OnProgram(i) && i.TemplateId == redesigned.TemplateId && GraphicsBuilder.PlacementEquals(i.ProgramPlacement, placement) && ProgramText(i).Contains(ManageSecond), TimeSpan.FromSeconds(15));
        var answered = await Until(() => Queue()?.Current is { Text: ManageSecond, Answered: true }, StepTimeout);
        // Leave the show as the later cases expect it: the Q&A row hidden, the original scene on Program.
        await Invoke("graphics.row.toggle", row.Id);
        await WaitForState(s => s.Instances.FirstOrDefault(i => i.InstanceId == id) is not { } i || !OnProgram(i), StepTimeout);
        var back = await TakeAsync(program);
        if (taken is null) return $"the Take did not carry the cued second question to Program ({Describe(await GraphicsNowAsync(), id)})";
        if (!answered) return "the Take carried the question to Program but it is not marked answered";
        return Passed($"no OHG, fresh Q&A row: with none waiting graphics.playIn and graphics.toPreview were refused (\"{emptyShow.Error}\") and nothing reached Program or Preview; " +
            $"graphics.playIn put \"{ManageFirst}\" on Program and answered it; Next off air loaded \"{ManageSecond}\" unanswered; graphics.toPreview cued it, " +
            $"still unanswered; transport.take to {other} composed the saved Studio Hour design and placement on Program and answered it{(back is null ? "" : $" (returning to {program}: {back})")}");
    }

    private static string JsonFields(NativeGraphicsInstance instance) => System.Text.Json.JsonSerializer.Serialize(instance.Fields);
}
