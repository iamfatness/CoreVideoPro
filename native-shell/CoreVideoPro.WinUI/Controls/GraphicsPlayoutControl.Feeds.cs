using CoreVideoPro.MediaCore.Models;
using Microsoft.UI.Xaml;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>P1 Task 12: the Q&amp;A question row's approval queue in the Studio rail. The queue UI and the data UI now live in
/// <see cref="GraphicsRailData"/> (W4 Task 4.8, moved, not copied) and this rail calls the same builders. Approve never shows anything:
/// Show stays the row's own button. The counts are this session's, counted by the shell; Mukana reports no queue length.</summary>
public sealed partial class GraphicsPlayoutControl
{
    internal const string QuestionQueueHeader = GraphicsRailDataBehavior.QuestionQueueHeader;
    private bool _questionQueueExpanded = true;

    private GraphicsRailDataHost DataHost => new(() => _attached, text => _status.Text = text, async () => { await _rowText.Flush(); return null; }, Refresh);

    private FrameworkElement QuestionQueue(GraphicsPlaylistRow row) =>
        GraphicsRailData.QuestionQueue(DataHost, row, () => _questionQueueExpanded, open => _questionQueueExpanded = open);
}
