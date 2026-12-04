using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.ShowEngine;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Task 8.3 (owner ruling 2026-12-03): the Q&amp;A row's DATA card without the OHG show engine, in the real rail. With OHG off the card
/// shows the local queue: what is on the row, Next (off while nothing waits), the waiting count, the waiting list with move and delete, and the
/// add form. Typing a question and pressing Add question saves it; Next loads the first one onto the row. The card is captured at 300, 380 and
/// 560 px and must stay inside the rail's viewport at each width.</summary>
internal static partial class StudioWorkspaceLayoutProbe
{
    /// <summary>An OHG view model over a stub invoker, so the approval-queue check sees "OHG configured" without starting any engine.</summary>
    private static OhgShowViewModel ProbeOhgShow() => new(new ProbeOhgInvoker(), action => action(), () => null,
        () => new ShowEngineHealth(ShowEngineState.Stopped, 0, 0, null, null), [], driveHost: false);

    private sealed class ProbeOhgInvoker : IOhgActionInvoker
    {
        public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, CancellationToken ct = default) => Task.FromResult(ControlInvokeResult.Success);
        public Task<ControlInvokeResult> RestartEngineAsync(CancellationToken ct = default) => Task.FromResult(ControlInvokeResult.Success);
    }

    private static async Task CheckLocalQuestionsCardAsync(StudioWorkspace page, StudioViewModel studio, Controls.GraphicsRailControl rail, string evidence, List<string> checks, List<string> failures)
    {
        const string check = "qa-local-data-card";
        async Task Settle(int ms = 250) { await Task.Delay(ms); page.UpdateLayout(); }
        var playout = studio.GraphicsPlayout;
        FrameworkElement? Card() => Descendants(rail).OfType<FrameworkElement>().FirstOrDefault(e => AutomationProperties.GetAutomationId(e) == "rail-data-rail-qa");
        IReadOnlyList<string> Words(FrameworkElement root) => [.. Descendants(root).OfType<Microsoft.UI.Xaml.Controls.TextBlock>().Where(Visible).Select(t => t.Text)];
        Microsoft.UI.Xaml.Controls.Button? Named(FrameworkElement root, string name) =>
            Descendants(root).OfType<Microsoft.UI.Xaml.Controls.Button>().Where(Visible).FirstOrDefault(b => AutomationProperties.GetName(b) == name);
        static void Press(Microsoft.UI.Xaml.Controls.Button button) => new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(button).Invoke();
        async Task<bool> Until(Func<bool> ready) { var w = System.Diagnostics.Stopwatch.StartNew(); while (!ready()) { if (w.Elapsed > TimeSpan.FromSeconds(5)) return false; await Settle(50); } await Settle(150); return true; }

        // The approval check put an approved question on the row; start this one from a row with no text and no queue, as Manage adds it.
        var bare = playout.Playlist.Select(r => r.Id == "rail-qa" ? GraphicsRowFields.WithText(GraphicsRowFields.WithText(r with { Questions = null }, "name", ""), "title", "") : r).ToArray();
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(bare, playout.Layouts)) { failures.Add($"{check}: could not reset the Q&A row: {studio.GraphicsLibrary.Status}"); return; }
        await Settle(300);
        var card = Card();
        if (card is null) { failures.Add($"{check}: the Q&A row has no DATA card"); return; }
        if (Descendants(card).OfType<Microsoft.UI.Xaml.Controls.Expander>().Any(e => e.Tag as string == "question-queue"))
            failures.Add($"{check}: with OHG off the card still shows the OHG approval queue");
        if (Descendants(card).OfType<FrameworkElement>().FirstOrDefault(e => e.Tag as string == "question-local") is not { } local || !Visible(local))
        { failures.Add($"{check}: with OHG off the card shows no local question queue"); return; }
        var empty = Words(card);
        if (!empty.Contains("Questions · none waiting")) failures.Add($"{check}: the empty card does not say 'Questions · none waiting' [{string.Join(" | ", empty)}]");
        if (!empty.Contains("No questions yet. Type one below, or paste several.")) failures.Add($"{check}: the empty card does not invite a first question");
        if (Named(card, "Next question: Q&A question") is not { IsEnabled: false }) failures.Add($"{check}: Next is missing or enabled with nothing waiting");
        foreach (var name in new[] { "Add question", "Paste questions" })
            if (Named(card, name) is null) failures.Add($"{check}: no '{name}' button");
        var questionZero = $"0/{GraphicsPlayoutService.FeedTextLimitBytes} bytes";
        var counters = empty.Where(t => t == "0/60" || t == questionZero).ToArray();
        if (counters.Length != 2) failures.Add($"{check}: the asker and question counters (0/60, {questionZero}) are not both shown [{string.Join(", ", counters)}]");

        // Type a question with an asker and press Add question (the operator path); then two more as a paste would add them.
        var boxes = Descendants(card).OfType<Microsoft.UI.Xaml.Controls.TextBox>().Where(Visible).ToArray();
        var asker = boxes.FirstOrDefault(b => AutomationProperties.GetName(b) == "Asker (optional)");
        var question = boxes.FirstOrDefault(b => AutomationProperties.GetName(b) == "Question");
        if (asker is null || question is null) { failures.Add($"{check}: the add form has no Asker / Question boxes"); return; }
        asker.Text = "Ivy, Lagos"; question.Text = "Probe: how did the panel start?";
        await Settle(100);
        var typedBytes = $"31/{GraphicsPlayoutService.FeedTextLimitBytes} bytes";
        if (!Words(card).Contains("10/60") || !Words(card).Contains(typedBytes)) failures.Add($"{check}: the counters do not follow the typed text (expected 10/60 and {typedBytes})");
        // Fix round 0: a question one byte past the on-air clip is flagged on the counter (two-byte letters count two).
        question.Text = new string('é', GraphicsPlayoutService.FeedTextLimitBytes / 2) + "?";
        await Settle(100);
        if (!Words(card).Contains($"{GraphicsPlayoutService.FeedTextLimitBytes + 1}/{GraphicsPlayoutService.FeedTextLimitBytes} bytes · too long to go on air"))
            failures.Add($"{check}: a question one byte over the on-air clip is not flagged on the counter");
        await ReviewImageWriter.SaveAsync(card, Path.Combine(evidence, "rail-qa-local-over-limit.png"));
        question.Text = "Probe: how did the panel start?";
        await Settle(100);
        if (Named(card, "Add question") is { } addButton) Press(addButton);
        if (!await Until(() => playout.Row("rail-qa")?.Questions?.Waiting.Count == 1)) failures.Add($"{check}: Add question did not save the typed question");
        var parsed = GraphicsQuestionQueue.Parse("Bo: Probe: a second question long enough to wrap across the narrowest rail width twice over?\nWho pays for the panel?");
        var pasted = await playout.AddQuestionsAsync(parsed.Drafts);
        if (!pasted.Accepted) failures.Add($"{check}: the pasted questions were refused: {pasted.Reason}");
        await Until(() => Card() is { } c && Words(c).Contains("Questions · 3 waiting"));
        card = Card()!;
        var three = Words(card);
        if (!three.Contains("Questions · 3 waiting")) failures.Add($"{check}: the header does not count 3 waiting [{string.Join(" | ", three)}]");
        if (!three.Contains("Probe: how did the panel start?") || !three.Contains("from Ivy, Lagos") || !three.Contains("from Bo")) failures.Add($"{check}: the waiting list does not show the questions with their askers");
        if (asker.Text.Length != 0 || question.Text.Length != 0) failures.Add($"{check}: the add form was not cleared after Add question");
        foreach (var name in new[] { "Move down: Probe: how did the panel start?", "Delete question: Who pays for the panel?" })
            if (Named(card, name) is null) failures.Add($"{check}: no '{name}' button in the waiting list");
        if (Named(card, "Move up: Probe: how did the panel start?") is not { IsEnabled: false }) failures.Add($"{check}: the first question's Move up is not disabled");
        var waitingCapture = new List<string>();
        foreach (var width in new[] { 300, 380, 560 })
        {
            studio.GraphicsRailWidth = width;
            await Settle(400);
            card = Card()!;
            var scroller = Descendants(rail).OfType<Microsoft.UI.Xaml.Controls.ScrollViewer>().FirstOrDefault(v => v.Tag as string == "rail-scroll");
            if (scroller is not null)
            {
                foreach (var part in Descendants(card).OfType<FrameworkElement>().Where(e => e is Microsoft.UI.Xaml.Controls.Button or Microsoft.UI.Xaml.Controls.TextBox).Append(card).Where(Visible).Where(e => e.ActualWidth > 0))
                {
                    var at = part.TransformToVisual(scroller).TransformPoint(new(0, 0));
                    if (at.X < -1 || at.X + part.ActualWidth > scroller.ViewportWidth + 1)
                        failures.Add($"{check}: '{AutomationProperties.GetName(part)}{part.Tag}' leaves the rail viewport at {width} px (x {at.X:F0}..{at.X + part.ActualWidth:F0} of {scroller.ViewportWidth:F0})");
                }
                if (scroller.ExtentWidth > scroller.ViewportWidth + 1) failures.Add($"{check}: the rail content is {scroller.ExtentWidth:F0} px wide in a {scroller.ViewportWidth:F0} px viewport at {width} px");
            }
            var file = Path.Combine(evidence, $"rail-qa-local-{width}.png");
            await ReviewImageWriter.SaveAsync(card, file);
            waitingCapture.Add($"{width} px {card.ActualWidth:F0}x{card.ActualHeight:F0} ({Path.GetFileName(file)})");
        }
        studio.GraphicsRailWidth = 380;
        await Settle(300);

        // Next loads the first waiting question onto the row; nothing is shown (the row is off air).
        var programBefore = studio.GraphicsStrip.OnProgram.Select(i => i.InstanceId).ToArray();
        if (Named(Card()!, "Next question: Q&A question") is not { IsEnabled: true } next) failures.Add($"{check}: Next is not enabled with 3 waiting");
        else
        {
            Press(next);
            await Until(() => playout.Row("rail-qa") is { } r && GraphicsRowFields.Text(r, "name") == "Probe: how did the panel start?");
            var row = playout.Row("rail-qa");
            if (row is null || GraphicsRowFields.Text(row, "name") != "Probe: how did the panel start?" || GraphicsRowFields.Text(row, "title") != "from Ivy, Lagos")
                failures.Add($"{check}: Next did not put the first question on the row (name '{(row is null ? "" : GraphicsRowFields.Text(row, "name"))}')");
            await Until(() => Card() is { } c && Words(c).Contains("Questions · 2 waiting"));
            var after = Words(Card()!);
            if (!after.Contains("Questions · 2 waiting")) failures.Add($"{check}: after Next the header does not count 2 waiting");
            if (!after.Contains("On the row: Probe: how did the panel start? · from Ivy, Lagos")) failures.Add($"{check}: after Next the card does not name the question on the row");
            if (!studio.GraphicsStrip.OnProgram.Select(i => i.InstanceId).SequenceEqual(programBefore)) failures.Add($"{check}: Next off air changed Program");
            await ReviewImageWriter.SaveAsync(Card()!, Path.Combine(evidence, "rail-qa-local-after-next.png"));
        }
        checks.Add($"{check}: with OHG off the Q&A row's DATA card is the local queue (no approval expander): 'Questions · none waiting', Next off, the 0/60 and 0/256 bytes counters (a question one byte over the on-air clip is flagged, rail-qa-local-over-limit.png); typing and Add question saves the question and clears the form, the waiting list names each asker with move and delete, and the header counts 3 waiting; Next puts the first question on the row (header 2 waiting, 'On the row: …') and leaves Program alone; every button and box stays inside the rail viewport; captures {string.Join(", ", waitingCapture)}, rail-qa-local-after-next.png");
    }
}
