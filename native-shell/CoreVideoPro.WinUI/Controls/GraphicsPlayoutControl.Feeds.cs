using CoreVideoPro.MediaCore.Models;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>P1 Task 12: the Q&amp;A question row's approval queue in the Studio rail. The OHG show engine offers the Mukana
/// question that is up; the operator approves it onto the row (or skips it). Approve never shows anything: Show stays the
/// row's own button. The counts are this session's, counted by the shell; Mukana reports no queue length.</summary>
public sealed partial class GraphicsPlayoutControl
{
    internal const string QuestionQueueHeader = "Question approval";
    private bool _questionQueueExpanded = true;

    private FrameworkElement QuestionQueue(GraphicsPlaylistRow row)
    {
        var playout = _attached!.GraphicsPlayout;
        var next = playout.NextQuestion;
        var expander = new Expander {
            Header = new TextBlock { Text = QuestionQueueHeader + (next is null ? " · none waiting" : " · 1 waiting"), FontSize = GraphicsRailLook.ControlSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text },
            IsExpanded = _questionQueueExpanded, MinHeight = 0, Padding = new Thickness(12, 8, 12, 10),
            HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch, Margin = new Thickness(GraphicsRailLook.GroupInset, 0, 0, 0), Tag = "question-queue"
        };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(expander, QuestionQueueHeader + " for " + row.Name);
        expander.Expanding += (_, _) => _questionQueueExpanded = true;
        expander.Collapsed += (_, _) => _questionQueueExpanded = false;
        var body = new StackPanel { Spacing = 6 };
        body.Children.Add(new TextBlock { Text = $"Approved this session: {playout.ApprovedQuestions}", FontSize = 11, Foreground = StudioBrushes.Muted });
        if (next is null)
            body.Children.Add(new TextBlock { Text = "No question waiting. The next question the show engine has up appears here.", FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
        else
        {
            body.Children.Add(new TextBlock { Text = next.Text, Tag = "next-question", FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextWrapping = TextWrapping.Wrap });
            if (next.Title.Length > 0) body.Children.Add(new TextBlock { Text = next.Title, FontSize = 11, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis });
        }
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
        Button Make(string label, string name, bool enabled, Func<Task> click)
        {
            var button = GraphicsRailLook.Button(label); button.IsEnabled = enabled;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, name);
            button.Click += async (_, _) => {
                try { await click(); }
                catch (Exception ex) when (ex is not OutOfMemoryException) { _status.Text = ex.Message; }
                Refresh();
            };
            buttons.Children.Add(button); return button;
        }
        var approve = Make("Approve", "Approve question", next is not null, async () => {
            var result = await playout.ApproveQuestionAsync();
            _status.Text = result.Reason;
        });
        ToolTipService.SetToolTip(approve, "Puts the question on this row. It does not show it: press Show when ready. On air, Update puts it on Program.");
        Make("Skip", "Skip question", next is not null, () => { playout.SkipQuestion(); return Task.CompletedTask; });
        // The existing OHG action: ask the engine to poll Mukana now (only when the show engine is running).
        if (_attached.OhgShow is { } ohg)
            Make("Sync", "Sync Mukana now", true, () => ohg.MukanaSyncCommand.ExecuteAsync(null));
        body.Children.Add(buttons);
        expander.Content = body;
        return expander;
    }
}
