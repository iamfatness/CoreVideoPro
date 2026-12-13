using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Task 8.3 (owner ruling 2026-12-03): Manage's "＋ Q&amp;A question" adds the one Q&amp;A row (its questions are typed or pasted in its
/// DATA card on the Studio rail when no Mukana source is connected; with one connected Mukana feeds it), and "＋ Data crawl…" opens Design's crawl import.</summary>
public sealed partial class GraphicsPlayoutControl
{
    private async Task AddQuestionRowAsync()
    {
        if (_attached is not { } studio) return;
        var added = await studio.GraphicsPlayout.AddQuestionRowAsync();
        _status.Text = added.Reason;
        if (added.Accepted && studio.GraphicsPlayout.FeedRow(CoreVideoPro.MediaCore.Models.GraphicsPlaylistRow.QuestionFeed) is { } row) { _selectedKey = row.Id; _listSignature = ""; }
        Refresh();
    }

    /// <summary>Design's Data crawl… (a local CSV or JSON file, then Save to playlist), asked for from Manage.</summary>
    private void OpenCrawlImport()
    {
        if (_attached is not { } studio) return;
        GraphicsBuilderControl.RequestCrawlImport(studio);
        studio.GraphicsMode = StudioViewModel.GraphicsModeDesign;
    }
}
