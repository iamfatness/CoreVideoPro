using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Services;

internal static partial class GraphicsWorkspaceLayoutProbe
{
    private static async Task CheckOperatorTitleAsync(OverlaysPage page, StudioViewModel studio, List<string> checks, string directory)
    {
        const string designName = "Panel question operator test";
        var session = studio.GraphicsWorkspace;
        var library = studio.GraphicsLibrary;
        var state = session.State!;
        var rows = library.Document.Playlist.ToArray();
        var designs = library.Document.Designs.ToArray();
        var originalWidth = page.Width;
        var originalHeight = page.Height;
        var core = new TileDesignProbeCore(state);
        studio.GraphicsDesignCoreForProbe = (core.InvokeAsync, () => core.State);
        try {
            studio.ActiveTab = Models.StudioTab.Overlays;
            session.Observe(core.State);
            studio.GraphicsMode = StudioViewModel.GraphicsModeDesign;
            studio.GraphicsDesignerOpen = studio.GraphicsDesignAdvanced = false;
            var builder = Descendants(page).OfType<GraphicsBuilderControl>().Single();
            var designer = Descendants(page).OfType<GraphicsDesignerControl>().Single();
            await Eventually(() => VisibleInTree(builder), "Cannot open the graphic builder for the operator test");
            Invoke(Button(builder, "New design"));
            GraphicsDesignStartDialog? dialog = null;
            await Eventually(() => (dialog = VisualTreeHelper.GetOpenPopupsForXamlRoot(page.XamlRoot).SelectMany(p => Descendants(p.Child).Prepend(p.Child))
                .OfType<GraphicsDesignStartDialog>().FirstOrDefault())?.IsLoaded == true, "New design dialog did not open");
            Descendants(dialog!).OfType<ToggleButton>().Single(b => b.Tag as string == "title").IsChecked = true;
            Descendants(dialog!).OfType<TextBox>().Single(t => t.Header as string == "Name").Text = designName;
            Invoke(Button(dialog!, "Create design"));
            await Eventually(() => studio.IsGraphicsDesignerVisible && studio.GraphicsDesignFor(session.Draft)?.Name == designName, "Could not create the blank title");
            await Eventually(() => Descendants(designer).OfType<Button>().Any(b => AutomationProperties.GetName(b) == "Variables tab" && b.IsLoaded),
                "The Variables tab did not load");
            Invoke(Button(designer, "Variables tab"));
            await Eventually(() => Descendants(designer).OfType<GraphicsVariablesPanel>().Any(v => v.IsLoaded), "The authoring fields did not load");
            var vars = Descendants(designer).OfType<GraphicsVariablesPanel>().Single();
            T Control<T>(DependencyObject start, string id) where T : FrameworkElement =>
                Descendants(start).OfType<T>().Single(e => AutomationProperties.GetAutomationId(e) == id);
            Invoke(Button(vars, "Variable heading"));
            Control<TextBox>(vars, "DesignerOperatorFieldLabel").Text = "Question";
            Control<CheckBox>(vars, "DesignerOperatorFieldVisible").IsChecked = true;
            var sample = Descendants(vars).OfType<TextBox>().Single(t => t.Header as string == "Sample value");
            sample.Text = "What changed in today's lineup?";
            Invoke(Button(vars, "Apply variable options"));
            await Eventually(() => session.Draft?.Fields.GetProperty("heading").GetString() == sample.Text, "Heading sample did not save");
            Invoke(Button(vars, "Variable subheading"));
            Control<CheckBox>(vars, "DesignerOperatorFieldVisible").IsChecked = false;
            Invoke(Button(vars, "Apply variable options"));
            await Eventually(() => !GraphicsOperatorFields.Visible(GraphicsTemplateEditor.TemplateFields(session.TemplateDocument!).Single(f => f.Id == "subheading")), "Hidden subheading was still published");
            Invoke(Control<Button>(designer, "DesignerTestAsOperator"));
            await Eventually(() => session.OperatorTestActive, "Operator test did not open");
            await Eventually(() => Descendants(designer).OfType<TextBox>().Any(t => AutomationProperties.GetAutomationId(t) == "DesignerOperatorField_heading" && t.IsLoaded),
                () => "Missing published heading in operator form; fields " + string.Join(", ", GraphicsTemplateEditor.TemplateFields(session.TemplateDocument!).Select(f => f.Id + "=" + GraphicsOperatorFields.Visible(f))) +
                    "; rendered inputs " + string.Join(", ", Descendants(designer).OfType<TextBox>().Select(t => AutomationProperties.GetAutomationId(t)).Where(id => id.Length != 0)));
            var question = Control<TextBox>(designer, "DesignerOperatorField_heading");
            Require((string?)question.Header == "Question" && question.Text == "What changed in today's lineup?" &&
                !Descendants(designer).Any(e => AutomationProperties.GetAutomationId(e) == "DesignerOperatorField_subheading"),
                "Operator form does not reflect the author's labels, visibility, or copy");
            var preview = session.Preview!;
            NativeGraphicsNodeGeometry Hit(string id, double y) => new() { Id = id, Type = "text", Visible = true,
                X = 30, Y = y, Width = 1200, Height = 60, ClipX = 30, ClipY = y, ClipWidth = 1200, ClipHeight = 60 };
            session.Observe(core.State with { Authoring = new() { Key = "operator-text-hit-test", State = "validated",
                Input = new() { TemplateId = preview.TemplateId, TemplateVersion = preview.TemplateVersion, Fields = preview.Fields,
                    ManifestHash = session.TemplateDocument!.Hash },
                Layout = new() { Width = 1440, Height = 288, Nodes = [Hit("heading-label", 24), Hit("subheading-label", 136)] } } });
            var canvas = Descendants(designer).OfType<GraphicsAuthoringCanvas>().Single();
            Require(canvas.ProbePickOperatorField("heading-label") && question.FocusState != FocusState.Unfocused &&
                !canvas.ProbePickOperatorField("subheading-label"), "Picking a published text layer did not focus its field, or a hidden field was editable");
            question.Text = "Which camera would you take for the next question?";
            await Eventually(() => session.Preview?.Fields.GetProperty("heading").GetString() == question.Text, "Typing did not reach the private monitor");
            foreach (var mode in new[] { "in", "out", "hold" }) {
                Invoke(Control<Button>(designer, "DesignerOperatorMotion_" + mode));
                await Eventually(() => session.PreviewPlay?.Mode == (mode == "hold" ? null : mode), "Private motion test failed for " + mode);
            }
            foreach (var (w, h, size) in new[] { (1320d, 640d, "1360x768"), (1560d, 772d, "1600x900") }) {
                page.Width = w; page.Height = h;
                await Task.Delay(100); page.UpdateLayout();
                var bounds = question.TransformToVisual(page).TransformPoint(new(0, 0));
                Require(question.ActualWidth > 80 && bounds.X >= 0 && bounds.X + question.ActualWidth <= page.ActualWidth + 1 &&
                    bounds.Y >= 0 && bounds.Y + question.ActualHeight <= page.ActualHeight + 1, "Published field is clipped at " + size);
                await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, "operator-title-test-" + size + ".png"));
            }
            Invoke(Control<Button>(designer, "DesignerTestAsOperator"));
            await Eventually(() => !session.OperatorTestActive && session.Preview?.Fields.GetProperty("heading").GetString() == "What changed in today's lineup?", "Testing replaced the saved copy");
            Invoke(Button(designer, "Save to playlist"));
            await Eventually(() => library.Document.Playlist.Any(r => r.Name == designName), "New title did not reach the playlist");
            var row = library.Document.Playlist.Single(r => r.Name == designName);
            Require(row.Fields["heading"].GetString() == "What changed in today's lineup?", "The saved row contains rehearsal copy");
            await Eventually(() => Button(designer, "Back to Your designs").IsEnabled, "Save did not finish");
            studio.GraphicsMode = StudioViewModel.GraphicsModeManage;
            var manage = Descendants(page).OfType<GraphicsPlayoutControl>().Single();
            manage.SelectRow(row.Id);
            TextBox? RowField() => Descendants(manage).OfType<TextBox>().FirstOrDefault(t => AutomationProperties.GetAutomationId(t) == "StudioOperatorField_heading");
            await Eventually(() => RowField() is { IsLoaded: true }, "Studio EDIT did not use the saved operator form");
            var live = RowField()!;
            Require((string?)live.Header == "Question" && live.Text == "What changed in today's lineup?" &&
                !Descendants(manage).Any(e => AutomationProperties.GetAutomationId(e) == "StudioOperatorField_subheading"), "Studio and operator test show different inputs");
            live.Focus(FocusState.Programmatic);
            live.Text = "Which shot opens the next segment?";
            await Eventually(() => manage.PendingRowFieldForProbe == row.Id + "|heading",
                () => $"Studio field change was not tracked. Owner '{manage.PendingRowFieldForProbe}', text '{live.Text}', read-only {live.IsReadOnly}, focus {live.FocusState}, current {ReferenceEquals(live, RowField())}.");
            await manage.FlushRowTextAsync();
            await Eventually(() => library.Document.Playlist.Single(r => r.Id == row.Id).Fields["heading"].GetString() == "Which shot opens the next segment?",
                () => "The Studio operator form did not save the row's new copy: " + library.Status + "; " + library.Document.Playlist.Single(r => r.Id == row.Id).Fields["heading"]);
            var menu = GraphicsRowMenuBuilder.BuildItems(row, false, false, false, canRehearse: studio.CanRehearseRow(row));
            await manage.RunRowMenuForProbeAsync(row.Id, menu.Single(i => i.ActionId == GraphicsRowMenuBuilder.Rehearse));
            await Eventually(() => session.OperatorTestActive, "The row menu did not open operator rehearsal");
            var sceneToggle = Control<ToggleButton>(designer, "DesignerPreviewScene");
            Require(sceneToggle.IsChecked == true, "Direct rehearsal did not select the Preview scene");
            Invoke(Button(designer, "Back to Manage"));
            await Eventually(() => !session.OperatorTestActive && studio.IsGraphicsManageMode && manage.SelectedRowId == row.Id &&
                sceneToggle.IsChecked != true, "Leaving rehearsal did not restore the row, Manage and the author's monitor");
            Require(core.Actions.All(a => a is "graphics.template.install" or "graphics.template.list" or "graphics.template.remove"), "Private operator workflow issued a playout command");
            checks.Add("Create a blank title, publish its Question field, hide its subtitle, pick the text from the monitor, play its In and Out privately and save to Studio with the same operator form and original copy.");
        } finally {
            page.Width = originalWidth;
            page.Height = originalHeight;
            studio.GraphicsDesignerOpen = false;
            studio.GraphicsDesignCoreForProbe = null;
            await library.SavePlaylistAsync(rows);
            await library.SaveDesignsAsync(designs, "Probe designs restored.");
            session.Observe(state);
        }
    }
}
