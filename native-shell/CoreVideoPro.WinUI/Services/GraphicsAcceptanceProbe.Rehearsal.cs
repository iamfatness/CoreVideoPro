using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.Services;

internal sealed partial class GraphicsAcceptanceProbe
{
    private async Task<string?> RehearseNewGraphicAsync()
    {
        const string showCopy = "Inside tonight's control room";
        const string rehearsalCopy = "Private alternate headline";
        var originalScene = _studio.ActiveSceneId;
        var previewScene = _studio.Scenes.First(scene => scene.Id != originalScene);
        var select = await Invoke("scene.select", previewScene.Id);
        if (!select.Ok) return select.Error;
        var create = await _studio.CreateGraphicsDesignAsync("title", null, 0, "Panel opener");
        if (!create.Ok || create.Template is null) return "New graphic: " + create.Message;
        var session = _studio.GraphicsWorkspace;
        session.EditTemplate(DesignPanelOpener);
        session.EditTemplate(s => GraphicsTemplateEditor.SetOperatorField(s, "heading", "Panel headline", true));
        session.EditTemplate(s => GraphicsTemplateEditor.SetOperatorField(s, "subheading", "House strap", false));
        session.SetField("heading", JsonSerializer.SerializeToElement(showCopy));
        session.SetField("subheading", JsonSerializer.SerializeToElement("STUDIO HOUR     /     PRODUCER ROUNDTABLE"));
        var save = await _studio.SaveGraphicsDesignToPlaylistAsync();
        if (!save.Ok || save.Template is null) return "Save to playlist: " + save.Message;
        var row = _studio.GraphicsPlayout.Playlist.Single(r => r.TemplateId == save.Template.TemplateId);
        var id = GraphicsPlayoutService.InstanceIdFor(row.Id, "");
        try {
            if (await _studio.OpenRowRehearsalAsync(row.Id) is { } refused) return refused;
            if (session.TemplateDocument is not { } saved) return "The saved row could not reopen its design.";
            var descriptors = GraphicsTemplateEditor.TemplateFields(saved);
            var heading = descriptors.Single(f => f.Id == "heading");
            if (GraphicsOperatorFields.Label(heading, false) != "Panel headline" || GraphicsOperatorFields.Visible(descriptors.Single(f => f.Id == "subheading")))
                return "The saved operator form lost its field label or exposed a hidden field.";
            var file = Path.Combine(_evidence, "Studio Hour Panel Opener" + GraphicsShowPackageFormat.Extension);
            var export = await _studio.GraphicsShowFile.ExportAsync(new("Studio Hour Panel Opener", [row.Id]), file, overwrite: true, withoutFonts: true);
            if (!export.Ok) return "Exporting the panel opener: " + export.Message;
            var import = await _studio.GraphicsShowFile.PreviewAsync(file, null);
            if (!import.Ok) return "Reopening the exported panel opener: " + import.Message;
            session.SetOperatorTest(true);
            if (!session.TryOperatorValue(heading, JsonSerializer.SerializeToElement(rehearsalCopy))) return "Operator form refused private copy.";
            session.PlayPreview("cycle");
            if (session.Preview?.Fields.GetProperty("heading").GetString() != rehearsalCopy || session.Draft?.Fields.GetProperty("heading").GetString() != showCopy)
                return "Private operator text crossed into the authored values.";
            var editor = new ColorGradeEditorViewModel("preview:lower-third", "Operator rehearsal", new() { Lut = "none" }) { LiveEditing = false };
            var gate = new object();
            using (var monitor = new GradePreviewCoordinator(_bridge, editor, work => { lock (gate) work(); })) {
                lock (gate) editor.SetLowerThirdPreview(new(null, Graphics: session.Preview.ForPreview(session.PreviewPlay, session.Palette)) { RehearsalReplace = [id] });
                if (!await Until(() => { lock (gate) return editor.HasPreview; }, TimeSpan.FromSeconds(15)))
                    return "The private scene monitor has no native texture: " + editor.PreviewStatus;
            }
            if (_studio.ActiveSceneId != originalScene || (await GraphicsNowAsync())?.Instances.Any(i => i.InstanceId == id && OnProgram(i)) == true)
                return "Testing the design changed Program.";
            session.SetOperatorTest(false);
            _studio.GraphicsDesignerOpen = false;
            var cue = await Invoke("graphics.toPreview", row.Id);
            if (!cue.Ok || await WaitForState(s => s.Instances.Any(i => i.InstanceId == id && i.Cued && !OnProgram(i)), StepTimeout) is null)
                return "The saved row did not cue privately: " + cue.Error;
            if (await TakeAsync(previewScene.Id, cued: true) is { } takeError) return takeError;
            if (await WaitForState(s => s.Instances.Any(i => i.InstanceId == id && OnProgram(i) &&
                i.ProgramFields?.AdditionalFields?.GetValueOrDefault("heading") is { ValueKind: JsonValueKind.String } headline &&
                headline.GetString() == showCopy), StepTimeout) is null)
                return "Program did not take the saved graphic with the intended headline. " + Describe(await GraphicsNowAsync(), id);
            var hide = await Invoke("graphics.row.toggle", row.Id, "", GraphicsRowToggle.DirectionHide);
            if (!hide.Ok || await WaitForState(s => !s.Instances.Any(i => i.InstanceId == id && OnProgram(i)), StepTimeout) is null)
                return "The Studio row did not hide the graphic: " + hide.Error;
            return Passed($"Created a title, published Panel headline, hid House strap, reopened the row and tested alternate copy and motion over {previewScene.Name} on a native private texture. The take showed the saved headline; the Studio row hid it.");
        } finally {
            session.SetOperatorTest(false);
            _studio.GraphicsDesignerOpen = false;
            if (originalScene is not null && _studio.ActiveSceneId != originalScene) await TakeAsync(originalScene);
        }
    }

    private static NativeGraphicsScratch DesignPanelOpener(NativeGraphicsScratch draft)
    {
        void Set(string layer, string property, object value) =>
            draft = GraphicsTemplateEditor.Set(draft, layer, property, JsonSerializer.SerializeToElement(value));
        Set("plate", "fill", "#162B40");
        Set("heading-label", "align", "left");
        Set("heading-label", "x", 104);
        Set("heading-label", "width", 1272);
        Set("heading-label", "y", 115);
        Set("heading-label", "fontSize", 72);
        Set("heading-label", "color", "#F4F7F5");
        Set("subheading-label", "align", "left");
        Set("subheading-label", "x", 104);
        Set("subheading-label", "width", 1272);
        Set("subheading-label", "y", 64);
        Set("subheading-label", "fontSize", 28);
        Set("subheading-label", "color", "#7DE0CF");
        draft = GraphicsTemplateEditor.Add(draft, "rect");
        var accent = GraphicsTemplateEditor.Layers(draft).Single(layer => layer.Type == "rect" && layer.Id != "plate").Id;
        draft = GraphicsTemplateEditor.SetLabel(draft, accent, "Studio Hour rule");
        Set(accent, "x", 56);
        Set(accent, "y", 64);
        Set(accent, "width", 8);
        Set(accent, "height", 152);
        Set(accent, "cornerRadius", 0);
        Set(accent, "fill", "#7DE0CF");
        return draft;
    }
}
