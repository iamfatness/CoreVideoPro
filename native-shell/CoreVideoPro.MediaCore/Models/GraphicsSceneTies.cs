using System.Text.Json.Serialization;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.MediaCore.Models;

/// <summary>One scene a playlist row is tied to (graphics operate P3). The id is what the core reacts to; the name is what the operator
/// reads and is refreshed from the live scene on save and on rename. A scene that is gone keeps its id and name.</summary>
public sealed record GraphicsSceneTie(string SceneId, string SceneName);

/// <summary>A row's scene ties (P3). <c>only</c>: the row Shows when Program cuts into one of these scenes and Hides when Program
/// cuts to a scene outside them. <c>except</c>: a global row that is held down in these scenes and returns when Program leaves them.
/// Configuration only; null on a row (see <see cref="GraphicsPlaylistRow.SceneTies"/>) means "All scenes".</summary>
public sealed record GraphicsSceneTies
{
    public const string Only = "only", Except = "except";
    public const int MaxScenes = 16;

    public string Mode { get; init; } = Only;
    public IReadOnlyList<GraphicsSceneTie> Scenes { get; init; } = [];

    /// <summary>Only (1 to 16 scenes) or except (0 to 16: a Tile names row "All except" nothing follows every scene, solo names S12); unique
    /// ids of 1 to 64 characters (the ShotLayout.SceneId bound) and names of 0 to 128.</summary>
    [JsonIgnore]
    public bool IsValid => Mode is Only or Except && Scenes is not null && Scenes.Count <= MaxScenes && (Mode == Except || Scenes.Count >= 1) &&
        Scenes.All(scene => scene is { SceneId.Length: >= 1 and <= 64, SceneName.Length: <= 128 }) &&
        Scenes.Select(scene => scene.SceneId).Distinct(StringComparer.Ordinal).Count() == Scenes.Count;
}
