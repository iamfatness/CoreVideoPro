namespace CoreVideoPro.WinUI.Services;

/// <summary>The short label LAST REMOTE ACTIONS shows for a control action a remote client ran: the action's catalog title,
/// with the scene for a Take / Cut / Auto (the scene now on Program) and for a scene cue (the scene asked for). Labels only.</summary>
public static class RemoteActionLabels
{
    private const int MaxLength = 40;

    /// <param name="title">The catalog title of the action, null when it has none.</param>
    /// <param name="sceneName">Scene id to shown name, null when unknown.</param>
    /// <param name="programSceneName">The scene on Program once the action ran.</param>
    public static string For(string actionId, IReadOnlyList<object?> args, string? title, Func<string, string?> sceneName,
        string? programSceneName)
    {
        var name = string.IsNullOrWhiteSpace(title) ? actionId : title.Trim();
        string? scene = actionId switch
        {
            "transport.take" or "transport.cut" or "transport.auto" => programSceneName,
            "scene.select" or "scene.cueWithRoutes" when args.Count > 0 && args[0] is string id && id.Length is > 0 and <= 128 &&
                !id.TrimStart().StartsWith('{') => Safe(sceneName, id) ?? id,
            _ => null
        };
        var label = string.IsNullOrWhiteSpace(scene) ? name : $"{name} · {scene.Trim()}";
        return label.Length > MaxLength ? label[..(MaxLength - 1)] + "…" : label;
    }

    private static string? Safe(Func<string, string?> sceneName, string id)
    {
        try { return sceneName(id); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return null; }
    }
}
