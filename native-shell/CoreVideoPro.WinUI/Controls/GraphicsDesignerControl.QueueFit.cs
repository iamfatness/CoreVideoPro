using CoreVideoPro.MediaCore.Models;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

public sealed partial class GraphicsDesignerControl
{
    private Button? _inspectorQueueCheck;
    private GraphicsFitRequest? _fitRequest;
    internal GraphicsFitRequest? QueueFitRequestForProbe => _fitRequest;

    private Button BuildQueueCheckButton()
    {
        var button = StudioBrushes.GhostButton("Check queue…");
        button.HorizontalAlignment = HorizontalAlignment.Stretch;
        AutomationProperties.SetAutomationId(button, "DesignerCheckQueue");
        ToolTipService.SetToolTip(button, "Check the question and attribution in every queued item against this graphic.");
        button.Click += async (_, _) => await CheckQueueAsync();
        return button;
    }

    private async Task CheckQueueAsync()
    {
        if (_session is not { Draft: { Declarative: true } } session || _fitRequest is not null || XamlRoot is null) return;
        CommitPendingText();
        var draft = session.Draft;
        var rowId = session.BrowseRowId;
        var copies = session.QuestionFitCopies();
        var status = new TextBlock { TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true };
        AutomationProperties.SetAutomationId(status, "DesignerQueueFitStatus");
        AutomationProperties.SetLiveSetting(status, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite);
        var items = new StackPanel { Spacing = 4 };
        var body = new StackPanel { Spacing = 10 };
        body.Children.Add(status);
        body.Children.Add(new ScrollViewer { Content = items, MaxHeight = Math.Max(120, Math.Min(400, XamlRoot.Size.Height * .48)),
            HorizontalScrollMode = ScrollMode.Disabled, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled });
        var dialog = new ContentDialog { XamlRoot = XamlRoot, Title = "Question fit check", CloseButtonText = "Close", Content = body };
        GraphicsFitCopy? selected = null;
        using var closed = new CancellationTokenSource();
        dialog.Closed += (_, _) => closed.Cancel();
        var request = new GraphicsFitRequest(Guid.NewGuid().ToString("N"), copies);
        bool Current() => _session == session && Visible && rowId == session.BrowseRowId &&
            ReferenceEquals(session.Draft, draft) && copies.SequenceEqual(session.QuestionFitCopies());
        status.Text = copies.Count == 0 ? "There are no questions to check." : $"Checking {copies.Count} against this graphic…";
        async Task ReadResultsAsync()
        {
            if (copies.Count == 0) return;
            _fitRequest = request;
            UpdatePreviewLease();
            var timer = System.Diagnostics.Stopwatch.StartNew();
            while (!closed.IsCancellationRequested && Current() && timer.Elapsed < TimeSpan.FromSeconds(20)) {
                if (session.AuthoringLayout?.FitCheck is { } receipt && receipt.Token == request.Token && receipt.Items?.Count == copies.Count) {
                    var rows = copies.Select((copy, i) => {
                        var fit = receipt.Items[i];
                        var messages = new List<string>();
                        void Check(string field, string outcome)
                        {
                            if (outcome != "fits") messages.Add(outcome switch {
                                "clips" => field + " clips", "absent" => field + " is hidden", _ => field + " could not be measured"
                            });
                        }
                        Check("Question", fit.Text);
                        if (copy.Title.Length > 0) Check("Attribution", fit.Title);
                        return (Index: i + 1, Copy: copy, Problems: messages);
                    }).ToArray();
                    var flagged = rows.Count(r => r.Problems.Count > 0);
                    var summary = flagged == 0 ? (rows.Length == 1 ? "The question fits" : $"All {rows.Length} fit") :
                        $"{flagged} of {rows.Length} {(flagged == 1 ? "needs" : "need")} attention";
                    status.Text = summary + ". Select a question to preview it.";
                    foreach (var row in rows.OrderByDescending(r => r.Problems.Count > 0)) {
                        var caption = new StackPanel { Spacing = 2 };
                        var label = $"{row.Index} · {(row.Problems.Count == 0 ? "Fits" : string.Join(" · ", row.Problems))}";
                        caption.Children.Add(new TextBlock { Text = label, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, TextWrapping = TextWrapping.Wrap });
                        caption.Children.Add(new TextBlock { Text = row.Copy.Text, TextWrapping = TextWrapping.Wrap });
                        if (row.Copy.Title.Length > 0) caption.Children.Add(new TextBlock { Text = row.Copy.Title, TextWrapping = TextWrapping.Wrap });
                        var button = new Button { Content = caption, HorizontalContentAlignment = HorizontalAlignment.Stretch, HorizontalAlignment = HorizontalAlignment.Stretch };
                        AutomationProperties.SetName(button, label + ". Preview " + row.Copy.Text);
                        button.Click += (_, _) => { selected = row.Copy; dialog.Hide(); };
                        items.Children.Add(button);
                    }
                    return;
                }
                try { await Task.Delay(100, closed.Token); } catch (OperationCanceledException) { return; }
            }
            if (!closed.IsCancellationRequested)
                status.Text = Current() ? "The renderer did not return a fit check. Check the engine and try again." :
                    "The row or design changed. Reopen the fit check to measure it again.";
        }
        try {
            // Showing the dialog must not wait for the native worker. Closing it cancels the pending check.
            var showing = dialog.ShowAsync();
            var reading = ReadResultsAsync();
            await showing;
            closed.Cancel();
            await reading;
        } finally {
            _fitRequest = null;
            UpdatePreviewLease();
        }
        if (selected is not null && Current()) {
            if (session.PreviewQueueCopy(selected)) Say("Showing the selected queue question in the private monitor.");
        }
    }
}
