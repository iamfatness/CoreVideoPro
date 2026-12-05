using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Task 8.3 (owner ruling 2026-12-03): the Q&amp;A row's DATA card without the OHG show engine. The card's header keeps Show / Hide and
/// the amber Update; the body is the local queue: what is on the row, Next, and an expander with the waiting count that lists the waiting
/// questions (move up, move down, delete), a form to add one (asker optional, question, both with counters) and a paste box for several.
/// The view is built once per card and written in place: only the waiting list is rebuilt, and only when the queue changes, so text typed in
/// the form survives every refresh (winui-crash-class-0xc000027b.md: UI thread only, no bound collections).</summary>
internal sealed partial class GraphicsRailData
{
    private static Button RehearseButton(GraphicsRailDataHost host, GraphicsPlaylistRow row)
    {
        var button = GraphicsRailLook.Button("Rehearse…");
        AutomationProperties.SetName(button, "Rehearse " + row.Name);
        ToolTipService.SetToolTip(button, "Test this row on the Preview scene and check waiting questions for fit.");
        button.Click += async (_, _) => {
            if (host.Studio() is not { } studio) return;
            button.IsEnabled = false;
            try {
                if (await GraphicsRailDataBehavior.FlushRefusalAsync(host.FlushRowText) is { } reason) host.Status(reason);
                else if (await studio.OpenRowRehearsalAsync(row.Id) is { } refusal) host.Status(refusal);
            } catch (Exception ex) when (ex is not OutOfMemoryException) { host.Status(ex.Message); }
            finally { button.IsEnabled = true; }
        };
        return button;
    }
    private static bool _localQueueExpanded = true;

    internal sealed class LocalQuestionsView
    {
        private readonly GraphicsRailDataHost _host;
        private readonly string _rowId;
        private readonly TextBlock _current = new() { FontSize = GraphicsRailLook.ControlSize, Foreground = StudioBrushes.Text, TextWrapping = TextWrapping.Wrap, Tag = "question-current" };
        private readonly TextBlock _nextHint = new() { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap };
        private readonly TextBlock _header = new() { FontSize = GraphicsRailLook.ControlSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text };
        private readonly StackPanel _waiting = new() { Spacing = 4, Tag = "question-waiting" };
        private readonly TextBox _asker = new() { Header = "Asker (optional)", MaxLength = GraphicsQuestionQueue.MaxAskerLength };
        private readonly TextBox _question = new() { Header = "Question", MaxLength = GraphicsQuestionQueue.MaxQuestionBytes, AcceptsReturn = false, TextWrapping = TextWrapping.Wrap };
        private readonly TextBlock _askerCount = Count(), _questionCount = Count();
        private readonly TextBox _paste = new() { AcceptsReturn = true, TextWrapping = TextWrapping.Wrap, Height = 120, PlaceholderText = "One question per line.\nAda, Lagos: How did you start?" };
        private readonly TextBlock _pasteNote = new() { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap };
        public Button Next { get; }
        public Expander Queue { get; }
        public StackPanel Root { get; } = new() { Spacing = 6, Tag = "question-local" };

        private static TextBlock Count() => new() { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Muted, HorizontalAlignment = HorizontalAlignment.Right };

        public LocalQuestionsView(GraphicsRailDataHost host, GraphicsPlaylistRow row)
        {
            _host = host; _rowId = row.Id;
            Next = GraphicsRailLook.Button("Next"); Next.Tag = "question-next";
            AutomationProperties.SetName(Next, GraphicsRailQuestions.NextName(row));
            ToolTipService.SetToolTip(Next, "Puts the next waiting question on this row. Off air that is all; on air, Update puts it on Program.");
            Next.Click += async (_, _) => await RunAsync(studio => studio.GraphicsPlayout.NextQuestionAsync());
            var nowLine = new Grid { ColumnSpacing = 8 };
            nowLine.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); nowLine.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            nowLine.Children.Add(_current); Grid.SetColumn(Next, 1); Next.VerticalAlignment = VerticalAlignment.Top; nowLine.Children.Add(Next);
            Root.Children.Add(nowLine); Root.Children.Add(_nextHint);
            var rehearse = RehearseButton(host, row);
            rehearse.HorizontalAlignment = HorizontalAlignment.Left;
            Root.Children.Add(rehearse);

            var body = new StackPanel { Spacing = 8 };
            body.Children.Add(_waiting);
            var form = new StackPanel { Spacing = 4, Tag = "question-add" };
            AutomationProperties.SetName(_asker, "Asker (optional)"); AutomationProperties.SetName(_question, "Question");
            form.Children.Add(_asker); form.Children.Add(_askerCount); form.Children.Add(_question); form.Children.Add(_questionCount);
            GraphicsRailLook.StyleForm(form);
            _asker.TextChanged += (_, _) => _askerCount.Text = GraphicsRailQuestions.Counter(_asker.Text, GraphicsQuestionQueue.MaxAskerLength);
            // Fix round 0: bytes against the on-air clip; past it the counter turns amber and says so, and Add is refused (the box's MaxLength
            // in characters is only a backstop: a two-byte letter counts two here).
            _question.TextChanged += (_, _) => WriteQuestionCount();
            _askerCount.Text = GraphicsRailQuestions.Counter("", GraphicsQuestionQueue.MaxAskerLength);
            WriteQuestionCount();
            var add = GraphicsRailLook.Button("Add question"); AutomationProperties.SetName(add, "Add question"); add.Tag = "question-add-button";
            add.Click += async (_, _) =>
            {
                if (_question.Text.Trim().Length == 0) { _host.Status("Type the question first."); return; }
                if (GraphicsRailQuestions.QuestionOver(_question.Text)) { _host.Status(GraphicsRailQuestions.QuestionCounter(_question.Text)); return; }
                if (await RunAsync(studio => studio.GraphicsPlayout.AddQuestionsAsync([new GraphicsQuestionDraft(_asker.Text, _question.Text)])))
                { _question.Text = ""; _asker.Text = ""; }
            };
            var paste = GraphicsRailLook.Button("Paste several…"); AutomationProperties.SetName(paste, "Paste questions"); paste.Tag = "question-paste";
            var addAll = GraphicsRailLook.Button("Add all"); AutomationProperties.SetName(addAll, "Add pasted questions");
            AutomationProperties.SetName(_paste, "Pasted questions, one per line");
            var pastePanel = new StackPanel { Spacing = 6, Width = 280 };
            pastePanel.Children.Add(new TextBlock { Text = "One per line. \"Name: question\" names the asker.", FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
            pastePanel.Children.Add(_paste); pastePanel.Children.Add(_pasteNote); pastePanel.Children.Add(addAll);
            GraphicsRailLook.StyleForm(pastePanel);
            var flyout = new Flyout { Content = pastePanel };
            paste.Flyout = flyout;
            addAll.Click += async (_, _) =>
            {
                var parsed = GraphicsQuestionQueue.Parse(_paste.Text);
                var note = GraphicsRailQuestions.PasteNote(parsed);
                _pasteNote.Text = note;
                if (parsed.Drafts.Count == 0) return;
                if (await RunAsync(studio => studio.GraphicsPlayout.AddQuestionsAsync(parsed.Drafts)))
                {
                    _paste.Text = "";
                    if (note.Length == 0) flyout.Hide(); else _host.Status(note);   // left-out lines stay named on the card
                }
            };
            var actions = new RailWrapPanel { HorizontalSpacing = 6, VerticalSpacing = 6 };
            actions.Children.Add(add); actions.Children.Add(paste);
            form.Children.Add(actions);
            body.Children.Add(form);
            Queue = new Expander {
                Header = _header, IsExpanded = _localQueueExpanded, MinHeight = 0, Padding = new Thickness(12, 8, 12, 10),
                HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch, Margin = new Thickness(GraphicsRailLook.GroupInset, 0, 0, 0),
                Tag = "question-queue-local", Content = body };
            AutomationProperties.SetName(Queue, GraphicsRailQuestions.QueueName(row));
            Queue.Expanding += (_, _) => _localQueueExpanded = true;
            Queue.Collapsed += (_, _) => _localQueueExpanded = false;
            Root.Children.Add(Queue);
        }

        private void WriteQuestionCount()
        {
            _questionCount.Text = GraphicsRailQuestions.QuestionCounter(_question.Text);
            _questionCount.Foreground = GraphicsRailQuestions.QuestionOver(_question.Text) ? StudioBrushes.Pending : StudioBrushes.Muted;
        }

        /// <summary>Writes the queue: the line for the row, Next and its hint, the header count, and the waiting list.</summary>
        public void Update(GraphicsPlaylistRow row)
        {
            var queue = row.Questions;
            _current.Text = GraphicsRailQuestions.CurrentLine(queue);
            Next.IsEnabled = GraphicsRailQuestions.NextEnabled(queue);
            _nextHint.Text = GraphicsRailQuestions.NextHint(queue);
            _nextHint.Visibility = _nextHint.Text.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
            _header.Text = GraphicsRailQuestions.Header(queue);
            _waiting.Children.Clear();
            var waiting = queue?.Waiting ?? [];
            for (var i = 0; i < waiting.Count; i++) _waiting.Children.Add(Line(waiting[i], i, waiting.Count));
        }

        private FrameworkElement Line(GraphicsQuestionItem item, int index, int count)
        {
            var text = new StackPanel();
            var words = new TextBlock { Text = item.Text, FontSize = GraphicsRailLook.ControlSize, Foreground = StudioBrushes.Text, TextWrapping = TextWrapping.Wrap, MaxLines = 3, TextTrimming = TextTrimming.CharacterEllipsis };
            ToolTipService.SetToolTip(words, item.Text);   // a long question is cut at three lines here; the whole text is one hover away
            text.Children.Add(words);
            if (item.Asker is { } asker) text.Children.Add(GraphicsRailLook.Secondary("from " + asker));
            Button Icon(string glyph, string name, bool enabled, Func<StudioViewModel, Task<NativeGraphicsOperationResult>> action)
            {
                var button = GraphicsRailLook.IconButton(glyph); button.IsEnabled = enabled; button.VerticalAlignment = VerticalAlignment.Top;
                AutomationProperties.SetName(button, name); ToolTipService.SetToolTip(button, name);
                button.Click += async (_, _) => { button.IsEnabled = false; await RunAsync(action); };
                return button;
            }
            var grid = new Grid { ColumnSpacing = 2, Tag = "question-line" };
            grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            for (var c = 0; c < 3; c++) grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            grid.Children.Add(text);
            var up = Icon("↑", GraphicsRailQuestions.MoveName(item, -1), index > 0, studio => studio.GraphicsPlayout.MoveQuestionAsync(item.Id, -1));
            var down = Icon("↓", GraphicsRailQuestions.MoveName(item, +1), index < count - 1, studio => studio.GraphicsPlayout.MoveQuestionAsync(item.Id, +1));
            var delete = Icon("✕", GraphicsRailQuestions.DeleteName(item), true, studio => studio.GraphicsPlayout.RemoveQuestionAsync(item.Id));
            Grid.SetColumn(up, 1); Grid.SetColumn(down, 2); Grid.SetColumn(delete, 3);
            grid.Children.Add(up); grid.Children.Add(down); grid.Children.Add(delete);
            return grid;
        }

        /// <summary>Runs one queue call; a refusal names its reason on the card's line, a success clears it. True when accepted.</summary>
        private async Task<bool> RunAsync(Func<StudioViewModel, Task<NativeGraphicsOperationResult>> action)
        {
            if (_host.Studio() is not { } studio) return false;
            try
            {
                var result = await action(studio);
                _host.Status(result.Reason);
                return result.Accepted;
            }
            catch (Exception ex) when (ex is not OutOfMemoryException) { _host.Status(ex.Message); return false; }
            finally { _host.Refresh(); }
        }

        internal string RowIdForProbe => _rowId;
    }
}
