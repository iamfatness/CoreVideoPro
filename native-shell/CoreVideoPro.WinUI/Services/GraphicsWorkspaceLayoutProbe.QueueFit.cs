using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Services;

internal static partial class GraphicsWorkspaceLayoutProbe
{
    private static async Task CheckQueueFitDialogAsync(OverlaysPage page, StudioViewModel studio, GraphicsDesignerControl designer,
        GraphicsPlaylistRow row, string waiting, List<string> checks, string directory)
    {
        var session = studio.GraphicsWorkspace;
        var state = session.State!;
        var failure = await studio.OpenRowRehearsalAsync(row.Id);
        Require(failure is null, failure ?? "");
        await Eventually(() => session.OperatorTestActive, "Rehearse did not open the operator view.");
        var button = Descendants(designer).OfType<Button>().Single(b => AutomationProperties.GetAutomationId(b) == "DesignerOperatorCheckQueue");
        Require(VisibleInTree(button), "The operator cannot check the Q&A queue from rehearsal.");
        Invoke(button);
        await Eventually(() => OpenDialog(page.XamlRoot, "Question fit check") is not null && designer.QueueFitRequestForProbe is not null,
            "The queue fit check did not request the private native layout.");
        var dialog = OpenDialog(page.XamlRoot, "Question fit check")!;
        try {
            var request = designer.QueueFitRequestForProbe!;
            Require(request.Items.Count == 3 && request.Items[1].Text == waiting && request.Items[2].Text == "Why?", "Check queue did not submit the actual waiting text.");
            var preview = session.Preview!;
            // The Windows renderer clips both longer questions in the 971×339 factory card. Replay those results in the shell probe.
            session.Observe(state with { Authoring = new() { Key = request.Token, State = "validated", Input = new() {
                TemplateId = preview.TemplateId, TemplateVersion = preview.TemplateVersion,
                ManifestHash = session.TemplateDocument!.Hash, Fields = preview.Fields, Style = preview.StyleWire()
            }, Layout = new() { Width = 971, Height = 339, FitCheck = new(request.Token, [new("clips", "fits"), new("clips", "fits"), new("fits", "fits")]) } } });
            await Eventually(() => Descendants(dialog).OfType<TextBlock>().Any(t => t.Text.StartsWith("2 of 3 need attention", StringComparison.Ordinal)),
                "The fit result count did not reach the operator.");
            await ReviewImageWriter.SaveAsync(dialog, Path.Combine(directory, "question-queue-fit.png"));
            Invoke(Descendants(dialog).OfType<Button>().Single(b => AutomationProperties.GetName(b).StartsWith("2 · Question clips.", StringComparison.Ordinal)));
            await Eventually(() => session.PreviewSample == GraphicsWorkspaceSession.QueueItemSample && session.Preview?.Fields.GetProperty("name").GetString() == waiting,
                "Selecting a flagged question did not privately show the requested copy.");
            Require(session.OperatorTestActive && studio.GraphicsLibrary.Document.Playlist.Single().Questions?.CurrentId == row.Questions!.CurrentId,
                "Inspecting a flagged item lost the operator view or advanced the queue.");
            designer.SetOperatorTest(false);
            var canvas = Descendants(designer).OfType<GraphicsAuthoringCanvas>().Single();
            var original = session.TemplateDocument!;
            canvas.EditFrame = true;
            Require(canvas.ProbeBeginFrameEdgeDrag(true), "The operator could not reshape the card while inspecting the clipped question.");
            canvas.ProbeMoveBy(80, 0);
            canvas.ProbeRelease();
            Require(original.Hash != session.TemplateDocument!.Hash && session.Preview?.Fields.GetProperty("name").GetString() == waiting &&
                studio.GraphicsLibrary.Document.Playlist.Single().Questions?.CurrentId == row.Questions.CurrentId,
                "Reshaping the frame lost the inspected copy or advanced the queue.");
            session.Undo();
            canvas.EditFrame = false;
            checks.Add("Direct Q&A rehearsal checks current and waiting copy, lists clipped items, and previews the selected item without advancing the row.");
        } finally {
            dialog.Hide();
            session.SetPreviewSample("current");
            designer.SetOperatorTest(false);
            session.Observe(state);
        }
    }
}
