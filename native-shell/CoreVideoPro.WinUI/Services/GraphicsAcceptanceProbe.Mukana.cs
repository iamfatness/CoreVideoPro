using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

internal sealed partial class GraphicsAcceptanceProbe
{
    private async Task<string?> MukanaQuestionAsync()
    {
        var link = Environment.GetEnvironmentVariable("COREVIDEO_QA_MUKANA_LINK");
        if (string.IsNullOrEmpty(link)) return "Set COREVIDEO_QA_MUKANA_LINK to a read-only question feed or attendee link.";
        if (_studio.OhgShow is not null) return "The standalone test requires the OHG engine to be absent.";
        var source = _studio.MukanaQuestions;
        source.Load(_evidence);
        try
        {
            var playout = _studio.GraphicsPlayout;
            if (playout.FeedRow(GraphicsPlaylistRow.QuestionFeed) is null && !(await playout.AddQuestionRowAsync()).Accepted)
                return "Could not add the standalone Q&A row.";
            var row = playout.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
            source.Connect(link);
            if (!File.Exists(Path.Combine(_evidence, "mukana-question-source.json")) ||
                File.Exists(new CoreVideoPro.ShowEngine.ShowConfigStore(_evidence).FilePath) || !_studio.UsesQuestionFeed)
                return "Connection requires OHG configuration or did not save the standalone source.";
            if (!await Until(() => playout.NextQuestion is not null, TimeSpan.FromSeconds(45)))
                return $"No question reached approval. {source.Status}";
            var question = playout.NextQuestion!;
            if (playout.FeedOnAir(row.Feed)) return "The arriving question took the row to air.";
            var approved = await playout.ApproveQuestionAsync();
            if (!approved.Accepted || playout.NextQuestion is not null || playout.FeedOnAir(row.Feed)) return "Approval did not stage the question off air.";
            var shown = await Invoke("graphics.playIn", row.Id);
            if (!shown.Ok) return "Show failed: " + shown.Error;
            var id = GraphicsPlayoutService.InstanceIdFor(row.Id, "");
            var composed = await WaitForState(s => s.Instances.Any(i => i.InstanceId == id && OnProgram(i) &&
                i.CurrentlyComposed && i.FirstDrawSubmittedFrame > 0 && i.ProgramFields?.Name == question.Text &&
                i.ProgramFields.Title == question.Title), TimeSpan.FromSeconds(20));
            if (composed is null) return "Program did not compose the approved question and attribution.";
            if (Environment.GetEnvironmentVariable("COREVIDEO_QA_MUKANA_HANDOFF") == "1")
            {
                // A loopback feed fixture waits for this marker before replacing the current question.
                File.WriteAllText(Path.Combine(_evidence, "first-question-on-program"), "");
                if (!await Until(() => playout.NextQuestion is not null, TimeSpan.FromSeconds(30))) return "The second feed question did not arrive.";
                var next = playout.NextQuestion!;
                var secondApproval = await playout.ApproveQuestionAsync();
                if (!secondApproval.Accepted || next == question) return "The second question was not distinct and approved.";
                var beforeUpdate = (await GraphicsNowAsync())?.Instances.FirstOrDefault(i => i.InstanceId == id);
                if (beforeUpdate?.ProgramFields?.Name != question.Text || beforeUpdate.ProgramFields.Title != question.Title)
                    return "The second question changed Program before Update.";
                var update = await Invoke("graphics.row.update", row.Id);
                if (!update.Ok) return "On-air Update failed: " + update.Error;
                if (await WaitForState(s => s.Instances.Any(i => i.InstanceId == id && OnProgram(i) && i.CurrentlyComposed &&
                    i.ProgramFields?.Name == next.Text && i.ProgramFields.Title == next.Title &&
                    i.Entrances == beforeUpdate.Entrances), StepTimeout) is null) return "The new question and asker did not update in place.";
                source.Disconnect();
                if (_studio.UsesQuestionFeed || playout.NextQuestion is not null || !playout.FeedOnAir(row.Feed))
                    return "Disconnect did not return control to the local queue and preserve Program.";
                return Passed("Standalone source, OHG absent. Show composed the first approved question and asker. The second arrival and approval preserved the first on Program; Update composed the second question and asker without another entrance.");
            }
            return Passed($"Standalone Mukana, OHG absent. Question received ({question.Text.Length} characters); arrival and approval left the row off air; Show composed matching question and attribution on Program.");
        }
        finally
        {
            source.Dispose();
        }
    }
}
