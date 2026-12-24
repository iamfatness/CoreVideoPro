using System.Text.Json;
using CoreVideoPro.MediaCore.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The answer to one zoom-feed-* command: ok with the feed's state, or the core's refusal text.</summary>
public sealed record ZoomFeedCommandResult(bool Ok, string? Error, MediaCoreZoomFeedState? State);

/// <summary>
/// The Zoom feed commands (#1538 phase 2, docs/reference/zoom-feed.md): <c>zoom-feed-join</c> and <c>zoom-feed-leave</c>,
/// answered by the core without coreMutex. A join returns at once with status <c>joining</c>; progress arrives in the
/// session snapshot's <c>zoomFeed</c> node. A refusal is <c>{ok:false, error:{code:"zoom-feed-refused", message}}</c>.
/// </summary>
public static class ZoomFeedProtocol
{
    public const string JoinVerb = "zoom-feed-join";
    public const string LeaveVerb = "zoom-feed-leave";

    public static ZoomFeedCommandResult ParseReply(JsonDocument response)
    {
        var root = response.RootElement;
        if (root.ValueKind != JsonValueKind.Object)
            return new ZoomFeedCommandResult(false, "The media core sent no answer to the Zoom feed request.", null);
        MediaCoreZoomFeedState? state = null;
        if (root.TryGetProperty("zoomFeed", out var node) && node.ValueKind == JsonValueKind.Object)
        {
            try { state = node.Deserialize<MediaCoreZoomFeedState>(MediaCoreJson.Options); }
            catch (JsonException) { state = null; }
        }
        if (root.TryGetProperty("ok", out var ok) && ok.ValueKind == JsonValueKind.True)
            return new ZoomFeedCommandResult(true, null, state);
        if (root.TryGetProperty("error", out var error))
        {
            if (error.ValueKind == JsonValueKind.Object && error.TryGetProperty("message", out var message) &&
                message.ValueKind == JsonValueKind.String && message.GetString() is { Length: > 0 } text)
                return new ZoomFeedCommandResult(false, text, state);
            if (error.ValueKind == JsonValueKind.String && error.GetString() is { Length: > 0 } plain)
                return new ZoomFeedCommandResult(false, plain, state);
        }
        return new ZoomFeedCommandResult(false, "The media core refused the Zoom feed request.", state);
    }
}
