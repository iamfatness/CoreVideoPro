using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace CoreVideoPro.WinUI.Services;

internal static partial class GraphicsWorkspaceLayoutProbe
{
    private static async Task CheckQuestionCardAsync(OverlaysPage page, StudioViewModel studio, List<string> checks, string directory)
    {
        const string question = "When the opening shot changes just before we go live, how does the director keep the panel, the audience question, and the next camera cue in sync?";
        const string waiting = "What changes for the director when two panelists ask for the same slide at once?";
        var roots = new[] { AppContext.BaseDirectory, Environment.CurrentDirectory };
        var packs = roots.SelectMany(root => new[] { Path.Combine(root, "packs"), DesignerPreviewProbe.PacksDirectory(Path.Combine(root, "corevideo-native.exe")) })
            .First(path => path is not null && File.Exists(Path.Combine(path, "studio-hour", "templates", "qa-question.json")))!;
        using var original = JsonDocument.Parse(await File.ReadAllTextAsync(Path.Combine(packs, "studio-hour", "templates", "qa-question.json")));
        var definition = original.RootElement;
        var template = NativeGraphicsTemplateCatalogConverter.FromDocument(definition, NativeGraphicsScratch.From(definition).Hash, "",
            new JsonSerializerOptions(JsonSerializerDefaults.Web), new NativeGraphicsTemplate { BuiltIn = true, Family = "lower-third" }) with { BodyFromPin = false, Definition = definition.Clone(), Pack = new() { Id = "studio-hour" } };
        var session = studio.GraphicsWorkspace;
        var library = studio.GraphicsLibrary;
        var state = session.State!;
        var rows = library.Document.Playlist.ToArray();
        var designs = library.Document.Designs.ToArray();
        var core = new TileDesignProbeCore(state with { Templates = [.. state.Templates.Where(t => t.TemplateId != template.TemplateId), template] });
        var originalWidth = page.Width;
        var originalHeight = page.Height;
        var row = new GraphicsPlaylistRow {
            Id = "qa-card-probe", Name = "Audience question", Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.QuestionFeed,
            Slot = GraphicsSlots.LowerThird, Hotkey = "F8", TemplateId = template.TemplateId, TemplateVersion = template.TemplateVersion,
            Placement = new() { Anchor = "lower-left", X = 64, Y = -40, Scale = 1 },
            Fields = new Dictionary<string, JsonElement> { ["name"] = JsonSerializer.SerializeToElement(question), ["title"] = JsonSerializer.SerializeToElement("From Avery") },
            Questions = new() { CurrentId = "first", Items = [new() { Id = "first", Text = question, Asker = "Avery" },
                new() { Id = "next", Text = waiting, Asker = "Sam" }, new() { Id = "short", Text = "Why?", Asker = "Avery" }] }
        };
        studio.GraphicsDesignCoreForProbe = (core.InvokeAsync, () => core.State);
        try {
            session.Observe(core.State);
            Require(await library.SavePlaylistAsync([row]), "Could not create the isolated Q&A row: " + library.Status);
            var manage = Descendants(page).OfType<GraphicsPlayoutControl>().Single(c => c.Mode == GraphicsPlayoutMode.Manage);
            var designer = Descendants(page).OfType<GraphicsDesignerControl>().Single();
            studio.GraphicsDesignerOpen = false;
            studio.GraphicsMode = StudioViewModel.GraphicsModeManage;
            manage.SelectRow(row.Id);
            // The row is known, but the full template can arrive after the operator has clicked Design.
            var cold = core.State with { Templates = core.State.Templates.Where(t => t.TemplateId != template.TemplateId).ToArray(), TemplatesComplete = false };
            session.Observe(cold);
            Invoke((Button)page.FindName("DesignModeButton"));
            await Eventually(() => studio.GraphicsDesignRowId == row.Id && Descendants(page).OfType<TextBlock>().Any(t =>
                VisibleInTree(t) && t.Text.Contains("Loading the look for " + row.Name)), "Manage → Design lost the pending Q&A row");
            session.Observe(core.State);
            await Eventually(() => studio.IsGraphicsDesignerVisible && studio.DesignerPlaylistRowId == row.Id &&
                session.Draft?.TemplateId == template.TemplateId && session.Draft.TemplateVersion == template.TemplateVersion &&
                session.Draft.Fields.TryGetProperty("name", out var name) && name.GetString() == question,
                "Manage → Design lost the selected question, text or pinned template version");
            Require(Descendants(designer).OfType<TextBlock>().Any(t => VisibleInTree(t) && t.Text.Contains(row.Name) && t.Text.Contains("next Show")),
                "The edit status does not name the row or explain when it uses the saved look");
            NumberBox Box(string id) => Descendants(designer).OfType<NumberBox>().Single(box => AutomationProperties.GetAutomationId(box) == id);
            var width = Box("DesignerGraphicWidth");
            var height = Box("DesignerGraphicHeight");
            Require((width.Value, height.Value) == (971, 339), "Editor did not read the Studio Hour graphic's authored size");
            var placement = session.Draft!.Placement;
            Require(Equals(placement, row.Placement), "Opening a shipped question changed its saved placement.");
            Button Sample(string id) => Descendants(designer).OfType<Button>().Single(b => AutomationProperties.GetAutomationId(b) == id);
            void RequireValidPreview() => Require(session.PreviewValidation.Length == 0 &&
                session.Preview!.Fields.GetProperty("label").GetString() == "Your questions",
                "Studio Hour's sparse Q&A row did not resolve its default label on the monitor: " + session.PreviewValidation);
            async Task CheckSamples()
            {
                RequireValidPreview();
                Invoke(Sample("DesignerSampleLongestWaiting"));
                await Eventually(() => session.Preview?.Fields.GetProperty("name").GetString() == waiting, "Longest waiting did not use the actual Q&A queue");
                RequireValidPreview();
                Invoke(Sample("DesignerSampleNoAttribution"));
                await Eventually(() => session.Preview?.Fields.GetProperty("title").GetString() == "", "No attribution still showed the author");
                RequireValidPreview();
                Invoke(Sample("DesignerSampleCurrent"));
                await Eventually(() => session.Preview?.Fields.GetProperty("name").GetString() == question, "Current question failed to restore the row text");
                RequireValidPreview();
            }
            await CheckSamples();
            await CheckQueueFitDialogAsync(page, studio, designer, row, waiting, checks, directory);
            var before = session.TemplateDocument!;
            await File.WriteAllTextAsync(Path.Combine(directory, "question-card-before.json"), before.Manifest);
            width.Value = 1700;
            await Eventually(() => GraphicsTemplateEditor.GraphicSize(session.TemplateDocument!) == (1700, 339), "Width changed the graphic height or failed to commit");
            height.Value = 430;
            await Eventually(() => GraphicsTemplateEditor.GraphicSize(session.TemplateDocument!) == (1700, 430), "Height changed the graphic width or failed to commit");
            var edited = session.TemplateDocument!;
            await CheckSamples();
            if (Descendants(designer).OfType<Button>().FirstOrDefault(b => b.Content as string == "Hide motion") is { } hideMotion)
                Invoke(hideMotion);
            var frameMode = Descendants(designer).OfType<ToggleButton>().Single(b => AutomationProperties.GetName(b) == "Edit graphic frame");
            var canvas = Descendants(designer).OfType<GraphicsAuthoringCanvas>().Single();
            frameMode.IsChecked = true;
            foreach (var horizontal in new[] { true, false }) {
                Require(canvas.ProbeBeginFrameEdgeDrag(horizontal), "The graphic frame grip could not be selected");
                canvas.ProbeMoveBy(23, -19);
                canvas.ProbeMoveBy(51, -37);
                canvas.ProbeRelease();
                var size = GraphicsTemplateEditor.GraphicSize(session.TemplateDocument!) ?? throw new InvalidOperationException("Frame drag lost the graphic bounds");
                Require((horizontal ? size.Width != 1700 && size.Height == 430 : size.Width == 1700 && size.Height != 430) &&
                    Equals(session.Draft!.Placement, placement), "Dragging a frame grip changed the wrong axis or anchor");
                session.Undo();
                Require(session.TemplateDocument!.Hash == edited.Hash, "One Undo did not restore the entire frame gesture");
            }
            using var manifest = JsonDocument.Parse(edited.Manifest);
            static JsonElement Body(JsonElement doc) => doc.GetProperty("layers").EnumerateArray().Single(l => l.GetProperty("id").GetString() == "name-text");
            var body = Body(manifest.RootElement);
            Require(body.GetProperty("fontSize").GetDouble() == Body(definition).GetProperty("fontSize").GetDouble() &&
                body.GetProperty("width").GetDouble() > 1500 && body.GetProperty("maxLines").GetInt32() == 3 &&
                Equals(session.Draft!.Placement, placement), "Reshaping scaled the font or placement, or left insufficient space for three lines");
            session.SelectLayer("name-text");
            foreach (var (w, h, suffix) in new[] { (1560, 772, "1600x900"), (1320, 640, "1360x768") }) {
                page.Width = w; page.Height = h;
                await Task.Delay(160); page.UpdateLayout();
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"question-card-editor-{suffix}.png"));
            }
            var compare = Descendants(designer).OfType<ToggleButton>().Single(t => AutomationProperties.GetAutomationId(t) == "DesignerCompareOriginal");
            compare.IsChecked = true;
            await Eventually(() => session.CompareOriginal && compare.Content?.ToString() == "Viewing original", "Original comparison did not engage");
            RequireValidPreview();
            await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "question-card-editor-original.png"));
            compare.IsChecked = false;
            await Eventually(() => !session.CompareOriginal && session.TemplateDocument == edited, "Returning from comparison changed the draft");
            var save = Descendants(designer).OfType<Button>().Single(b => AutomationProperties.GetAutomationId(b) == "DesignerSaveDesign");
            Require(save.Content?.ToString() == "Save to row" && AutomationProperties.GetName(save) == "Save to row",
                "Primary save does not identify the row as its destination");
            Invoke(save);
            await Eventually(() => library.Document.Playlist.SingleOrDefault()?.TemplateId != row.TemplateId &&
                library.Document.Playlist.SingleOrDefault()?.Id == row.Id, () => "The original Q&A row did not receive the edit: " + library.Status);
            var saved = library.Document.Playlist.Single();
            var installed = core.State.Templates.Single(t => t.TemplateId == saved.TemplateId && t.TemplateVersion == saved.TemplateVersion);
            Require(saved.Feed == row.Feed && saved.Slot == row.Slot && saved.Hotkey == row.Hotkey && Equals(saved.Placement, row.Placement) &&
                saved.Questions?.Items.Count == 3 && saved.Questions.Current?.Text == question && saved.Questions.Waiting.Select(q => q.Text).SequenceEqual([waiting, "Why?"]) &&
                !saved.Fields.ContainsKey("label") && saved.Fields["name"].GetString() == question &&
                Body(installed.Definition!.Value).GetProperty("width").GetDouble() == body.GetProperty("width").GetDouble(),
                $"Saving the reshaped question changed the row: slot={saved.Slot}, hotkey={saved.Hotkey}, placement={saved.Placement}, expected={row.Placement}, fields={string.Join(",",saved.Fields.Keys)}, queue={saved.Questions?.Items.Count}, width={Body(installed.Definition!.Value).GetProperty("width")} expected={body.GetProperty("width")}");
            await File.WriteAllTextAsync(Path.Combine(directory, "question-card-saved.json"), installed.Definition.Value.GetRawText());
            await File.WriteAllTextAsync(Path.Combine(directory, "question-card-fields.json"), JsonSerializer.Serialize(saved.Fields));
            await File.WriteAllTextAsync(Path.Combine(directory, "question-card-placement.json"), JsonSerializer.Serialize(saved.Placement, new JsonSerializerOptions(JsonSerializerDefaults.Web)));
            studio.GraphicsMode = StudioViewModel.GraphicsModeManage;
            manage.SelectRow(saved.Id);
            session.Observe(core.State);
            Invoke(Button(manage, "Open in Design"));
            await Eventually(() => studio.IsGraphicsDesignerVisible && studio.DesignerPlaylistRowId == saved.Id &&
                session.Draft?.TemplateId == saved.TemplateId && session.Draft.TemplateVersion == saved.TemplateVersion &&
                session.TemplateDocument is { } reopened && GraphicsTemplateEditor.GraphicSize(reopened) == GraphicsTemplateEditor.GraphicSize(edited),
                "The inspector reopened a different design after Save to row");
            var classic = new NativeGraphicsTemplate { TemplateId = "compact-solid", TemplateVersion = 1, Name = "Compact solid", Family = "lower-third", Runtime = "compatibility" };
            session.Observe(core.State with { Templates = [.. core.State.Templates.Where(t => t.TemplateId != classic.TemplateId), classic] });
            var legacy = row with { TemplateId = classic.TemplateId, TemplateVersion = 1 };
            Require(await library.SavePlaylistAsync([legacy]), "Could not seed the legacy question row");
            studio.GraphicsMode = StudioViewModel.GraphicsModeManage;
            Invoke(Button(manage, "Open in Design"));
            var builder = Descendants(page).OfType<GraphicsBuilderControl>().Single();
            await Eventually(() => studio.IsGraphicsBuilderVisible && session.Draft?.TemplateId == classic.TemplateId, "Classic question did not open on its own look");
            var convert = Button(builder, "Edit look layers");
            Require(convert.IsEnabled && convert.Content?.ToString() == $"Use {template.Name}…", "A classic question did not offer the editable Q&A look");
            Invoke(convert);
            await Eventually(() => studio.IsGraphicsDesignerVisible && session.Draft?.TemplateId == template.TemplateId && studio.DesignerPlaylistRowId == legacy.Id,
                "The editable copy lost the classic question row");
            Require(library.Document.Playlist.Single().TemplateId == classic.TemplateId && session.Draft!.Fields.GetProperty("name").GetString() == question,
                "Opening the editable look modified the playlist or dropped the question");
            checks.Add("Manage’s Design tab waits for the selected question’s exact template. Open in Design reopens the saved shape on the same row. A classic question offers an explicit editable copy with its text and placement.");
            Require(core.Actions.All(a => a is "graphics.template.install" or "graphics.template.list" or "graphics.template.remove"), "Question editing sent a playout command");
            checks.Add("Question card: preview current and waiting questions with and without attribution, reshape the shipped Studio Hour graphic by dimensions and frame handles, undo each gesture, compare its original, and save three-line geometry to the same row with its placement, queue, hotkey and slot intact.");
        } finally {
            page.Width = originalWidth; page.Height = originalHeight;
            studio.GraphicsDesignerOpen = false;
            studio.GraphicsDesignCoreForProbe = null;
            await library.SavePlaylistAsync(rows);
            await library.SaveDesignsAsync(designs, "Probe designs restored.");
            session.Observe(state);
        }
    }
}
