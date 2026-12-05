using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.ShowEngine;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Dispatching;

namespace CoreVideoPro.WinUI.Services;

internal sealed partial class GraphicsAcceptanceProbe
{
    private async Task<string?> MukanaQuestionAsync()
    {
        var link = Environment.GetEnvironmentVariable("COREVIDEO_QA_MUKANA_LINK");
        if (string.IsNullOrEmpty(link)) return "Set COREVIDEO_QA_MUKANA_LINK to a read-only question feed or attendee link.";
        var store = new ShowConfigStore(_evidence);
        var vm = new OhgSettingsViewModel(store, () => _studio.Scenes.Select(s => s.Id).ToHashSet(),
            () => [], _ => Task.FromResult<string?>(null), false)
        {
            QuestionFeedEnabled = true, MukanaBaseUrl = link,
            MukanaEvent = Environment.GetEnvironmentVariable("COREVIDEO_QA_MUKANA_EVENT") ?? ""
        };
        await vm.SaveCommand.ExecuteAsync(null);
        if (!store.Exists) return "Question-only settings did not save: " + vm.ValidationMessage + " " + vm.SaveStatus;
        var config = store.Load(out var loadError);
        if (config is null) return loadError ?? "Saved settings could not be loaded.";
        var configPath = Path.Combine(_evidence, "effective.json");
        File.WriteAllText(configPath, store.MaterializeEngineConfig(config));
        var paths = ShowEnginePaths.Resolve(File.Exists, AppContext.BaseDirectory, MediaCorePaths.RepoRoot,
            Environment.GetEnvironmentVariable, () => null);
        if (paths is null || config.Shell.DriveHost) return "Missing show engine or shadow mode is disabled.";
        using var supervisor = new ShowEngineSupervisor(new ProcessShowEngineChildFactory(), new ShowEngineRestartPolicy(),
            Task.Delay, () => DateTimeOffset.UtcNow);
        using var bridge = new ShowEngineBridge(supervisor, OscExposure.LoopbackOnly);
        var dispatcher = DispatcherQueue.GetForCurrentThread();
        StudioOhgFeedRows.Attach(_studio, bridge, config, action => UiDispatch.Run(dispatcher, action, "mukana-qa"));
        try
        {
            var playout = _studio.GraphicsPlayout;
            if (await playout.EnsureFeedRowsAsync() is { } missing) return missing;
            var row = playout.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
            await bridge.StartAsync(new ShowEngineSpawnRequest(paths.NodeExe, paths.EntryScript, configPath,
                paths.WorkingDirectory, new Dictionary<string, string>()), CancellationToken.None);
            if (!await Until(() => playout.NextQuestion is not null, TimeSpan.FromSeconds(45)))
                return $"No question reached approval. Engine {bridge.Health}, feed {_studio.OhgShow?.QuestionLamp}.";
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
                return Passed("Show composed the first approved question and asker. The second arrival and approval preserved the first on Program; Update composed the second question and asker without another entrance.");
            }
            return Passed($"Question received ({question.Text.Length} characters); arrival and approval left the row off air; Show composed matching question and attribution on Program.");
        }
        finally
        {
            _studio.OhgShow?.Dispose();
            _studio.OhgShow = null;
            await bridge.StopAsync();
        }
    }
}
