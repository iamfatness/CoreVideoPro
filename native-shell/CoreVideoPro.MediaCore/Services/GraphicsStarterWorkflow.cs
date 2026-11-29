namespace CoreVideoPro.MediaCore.Services;

public sealed record GraphicsStarterWorkflowResult(bool Added, bool Saved, string Message);

/// <summary>The explicit "Save graphics" action for a show template: hidden adoption, then persistence. Never Cue,
/// Show, enable outputs or automation. Studio look assignment was retired in 1.3 (P1 Task 10): graphics reach air from
/// the playlist and the Studio rail, so this never assigns a Studio look.</summary>
public static class GraphicsStarterWorkflow
{
    /// <summary>The success message: where the saved graphics go next.</summary>
    public const string SavedMessage = "Your four graphics are saved. Add one to Show graphics, then Show it from the rail in Studio.";

    public static async Task<GraphicsStarterWorkflowResult> AddAsync(GraphicsWorkspaceSession session,
        GraphicsWorkspaceLibrary library, IReadOnlyList<GraphicsStarterGraphic> graphics)
    {
        await library.LoadAsync();
        if (library.ReadOnly) return new(false, false, "Your Graphics document is read-only. Nothing was saved.");
        if (!await session.AddStarterAsync(graphics)) return new(false, false, session.Status);
        var firstId = session.SelectedId;
        var added = (session.State?.Instances ?? []).Where(i => session.LastAddedStarterIds.Contains(i.InstanceId, StringComparer.Ordinal)).ToArray();
        var saved = added.Length == graphics.Count;
        foreach (var item in added)
        {
            session.Select(item.InstanceId);
            if (session.SelectedId != item.InstanceId || session.Selected is null || !await library.SaveCueAsync(item.Label)) { saved = false; break; }
        }
        session.Select(firstId);
        if (!saved) return new(true, false, "The graphics were added hidden, but saving did not finish. " + library.Status);
        return new(true, true, SavedMessage);
    }
}
