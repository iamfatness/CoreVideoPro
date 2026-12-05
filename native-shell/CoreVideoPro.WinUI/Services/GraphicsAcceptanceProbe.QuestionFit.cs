using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.Services;

internal sealed partial class GraphicsAcceptanceProbe
{
    private async Task<string?> QuestionFitOnPreviewAsync()
    {
        const string longQuestion = "When the opening shot changes just before we go live, how does the director keep the panel, the audience question, and the next camera cue in sync?";
        var originalScene = _studio.ActiveSceneId;
        var library = _studio.GraphicsLibrary;
        await library.LoadAsync();
        var previousRows = library.Document.Playlist.ToArray();
        var session = _studio.GraphicsWorkspace;
        await session.RefreshCatalogAsync();
        var template = session.State?.Templates.FirstOrDefault(t => t.TemplateId == "studio-hour-qa-question");
        if (template is null) return "The installed Studio Hour Q&A template was unavailable for fit checks.";
        var row = new GraphicsPlaylistRow {
            Id = "rehearsal-question", Name = "Rehearsal questions", Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.QuestionFeed,
            TemplateId = template.TemplateId, TemplateVersion = template.TemplateVersion, Slot = GraphicsSlots.LowerThird,
            Fields = new Dictionary<string, JsonElement> { ["name"] = JsonSerializer.SerializeToElement("Why?"), ["title"] = JsonSerializer.SerializeToElement("from Avery") },
            Questions = new() { CurrentId = "current", Items = [new() { Id = "current", Text = "Why?", Asker = "Avery" },
                new() { Id = "long", Text = longQuestion, Asker = "Avery" }] }
        };
        if (!await library.SavePlaylistAsync([.. previousRows.Where(r => r.Feed != GraphicsPlaylistRow.QuestionFeed), row])) return library.Status;
        try {
            if (await _studio.OpenRowRehearsalAsync(row.Id) is { } refused) return refused;
            var copies = session.QuestionFitCopies();
            if (copies.Count != 2 || copies[1].Text != longQuestion) return "The private check did not use the current and waiting questions.";
            var editor = new ColorGradeEditorViewModel("preview:lower-third", "Check questions", new() { Lut = "none" }) { LiveEditing = false };
            var gate = new object();
            var id = GraphicsPlayoutService.InstanceIdFor(row.Id, "");
            using var monitor = new GradePreviewCoordinator(_bridge, editor, work => { lock (gate) work(); });
            async Task<GraphicsFitReceipt?> Check()
            {
                var request = new GraphicsFitRequest(Guid.NewGuid().ToString("N"), copies);
                var preview = session.Preview!.ForPreview(null, session.Palette) with { FitCheck = request };
                lock (gate) editor.SetLowerThirdPreview(new(null, Graphics: preview) { RehearsalReplace = [id] });
                var state = await WaitForState(s => s.Authoring?.Layout?.FitCheck?.Token == request.Token, TimeSpan.FromSeconds(20));
                if (state is null) return null;
                // The workspace keeps the hydrated catalog from graphics.template.list.
                session.Observe(session.State! with { Authoring = state.Authoring });
                var receipt = session.AuthoringLayout?.FitCheck;
                return receipt?.Token == request.Token ? receipt : null;
            }
            var factory = await Check();
            if (factory?.Items.Count != 2 || factory.Items[0] != new GraphicsFitResult("fits", "fits") ||
                factory.Items[1] != new GraphicsFitResult("clips", "fits"))
                return "The native fit check did not distinguish the short and long copies in the factory card: " + JsonSerializer.Serialize(factory) + " " + editor.PreviewStatus;
            session.EditTemplate(s => GraphicsTemplateEditor.ResizeGraphic(s, 1700, 430));
            var wide = await Check();
            if (wide?.Items.Count != 2 || wide.Items.Any(i => i != new GraphicsFitResult("fits", "fits")))
                return "The native fit check did not accept both questions in the wider private design: " + JsonSerializer.Serialize(wide);
            if (!session.PreviewQueueCopy(copies[1]) || session.Preview?.Fields.GetProperty("name").GetString() != longQuestion)
                return "Inspecting the waiting question did not change the private monitor copy.";
            if (library.Document.Playlist.Single(r => r.Id == row.Id).Questions?.CurrentId != "current" ||
                _studio.ActiveSceneId != originalScene || (await GraphicsNowAsync())?.Instances.Any(i => i.InstanceId == id) == true)
                return "The private check changed the queue, Program scene or playout instances.";
            await File.WriteAllTextAsync(Path.Combine(_evidence, "question-fit.json"), JsonSerializer.Serialize(new { factory, wide }));
            session.SetPreviewSample("current");
            var saved = await _studio.SaveGraphicsDesignToPlaylistAsync();
            if (!saved.Ok || saved.Template is null) return "Saving the resized Q&A card: " + saved.Message;
            var savedRow = library.Document.Playlist.Single(r => r.Id == row.Id);
            if (savedRow.TemplateId != saved.Template.TemplateId || savedRow.TemplateId == template.TemplateId)
                return "The Q&A row did not pin the resized design.";
            var show = await Invoke("graphics.playIn", row.Id);
            bool Composed(NativeGraphicsState state, string copy) => state.Instances.Any(i => i.InstanceId == id &&
                i.TemplateId == savedRow.TemplateId && i.ProgramTemplateVersion == savedRow.TemplateVersion &&
                i.CurrentlyComposed && i.FirstDrawSubmittedFrame > 0 && ProgramText(i).Contains(copy));
            if (!show.Ok || await WaitForState(s => Composed(s, "Why?"), StepTimeout) is null)
                return "Showing the saved card on Program: " + Describe(await GraphicsNowAsync(), id);
            var next = await _studio.GraphicsPlayout.NextQuestionAsync();
            var update = await _studio.GraphicsPlayout.UpdateRowOnAirAsync(row.Id);
            if (!next.Accepted || !update.Accepted || await WaitForState(s => Composed(s, longQuestion), StepTimeout) is null)
                return $"Updating the long question on the resized Program card: {next.Reason} / {update.Reason}. " + Describe(await GraphicsNowAsync(), id);
            return Passed("The long question clipped at factory size and fit at 1700 × 430. After the private rehearsal, Save and Show composed the resized Studio Hour design on Program. Next and Update composed the long question on the same row.");
        } finally {
            session.SetPreviewSample("current");
            if (_studio.GraphicsPlayout.RowUp(row.Id).Count > 0)
                await Invoke("graphics.row.toggle", row.Id, "", GraphicsRowToggle.DirectionHide);
            _studio.GraphicsDesignerOpen = false;
            await library.SavePlaylistAsync(previousRows);
        }
    }
}
