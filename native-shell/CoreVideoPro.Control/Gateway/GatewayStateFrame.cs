using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreVideoPro.Control.Gateway;

/// <summary>What one gateway state frame carries, and how it stays under the gateway's frame limit.
///
/// <para><b>The remote projection.</b> The gateway frame is <see cref="ControlState"/> without
/// <see cref="ControlState.NativeObservation"/>. That field is the whole redacted core snapshot, a local diagnostic for
/// <c>GET /state</c> and the local <c>/ws</c>. No remote page or the gateway reads it, and it was most of every frame: in
/// the 2026-12-20 rehearsal it was ~355 KB of a ~400 KB state, the graphics template catalog alone ~313 KB, and every row
/// gains a <c>thumbnail.pngBase64</c> once the Graphics library renders thumbnails. That pushed the frames past 1.1 MB and
/// the gateway link froze (P0). Leaving it out also skips its lazy projection (a parse of the full core JSON) per frame.</para>
///
/// <para><b>The safety net.</b> A remote frame that is still over the limit is trimmed, not skipped: top-level fields are
/// dropped largest first until it fits, first the fields no page reads, then the page fields that are not
/// <see cref="Essential"/>. The frame names what it dropped in <c>trimmed</c> (top level, beside <c>state</c>), so a page
/// that reads a missing field sees it empty for that one frame and the rest of the crew keeps working. Only a frame whose
/// essential fields alone are over the limit is skipped.</para></summary>
public static class GatewayStateFrame
{
    /// <summary>Fields the remote pages read (services/remote-gateway/public/client.js <c>toView</c> and the scene list).
    /// A field outside this set is dropped first when a frame must be trimmed.</summary>
    public static readonly IReadOnlySet<string> PageFields = new HashSet<string>(StringComparer.Ordinal)
    {
        "activeSceneId", "previewSceneId", "previewTilesNamesOn", "programBlackout", "recording", "streaming",
        "lease", "leaseRules", "transition", "inputs", "multiview", "scenes", "qa", "graphicsStrip", "graphicsPlaylist",
        "audioStrips", "audioRoutes", "audioRouteRevision", "audioRouteAuthorityEpoch", "remoteMonitor",
        "masterLimiterOn", "masteringTarget", "lowerThirdOnAir", "canTake", "engineOn",
    };

    /// <summary>Fields never trimmed: without them a page cannot show who holds the switcher, what is on Program and
    /// Preview, or the sources. Small by construction (a few hundred bytes per input).</summary>
    public static readonly IReadOnlySet<string> Essential = new HashSet<string>(StringComparer.Ordinal)
    {
        "activeSceneId", "previewSceneId", "programBlackout", "recording", "streaming", "lease", "leaseRules",
        "transition", "inputs", "canTake", "engineOn", "lowerThirdOnAir",
    };

    /// <summary>The state as the gateway sends it: no <see cref="ControlState.NativeObservation"/>.</summary>
    public static ControlState Project(ControlState state) => state with { NativeObservation = null };

    /// <summary>The frame's UTF-8 bytes, trimmed to <paramref name="maxBytes"/> when needed.</summary>
    public static GatewayStateFrameResult Serialize(ControlStateFrame frame, int maxBytes)
    {
        var remote = new ControlStateFrame(frame.Seq, Project(frame.State));
        var payload = Encoding.UTF8.GetBytes(remote.ToJson());
        if (payload.Length <= maxBytes) return new(payload, payload.Length, []);

        var original = payload.Length;
        var node = JsonSerializer.SerializeToNode(remote.State, ControlJson.Options)!.AsObject();
        var sizes = node.ToDictionary(p => p.Key, p => p.Value is null ? 4 : Encoding.UTF8.GetByteCount(p.Value.ToJsonString()), StringComparer.Ordinal);
        var order = sizes.Keys
            .Where(key => !Essential.Contains(key))
            .OrderBy(key => PageFields.Contains(key) ? 1 : 0)
            .ThenByDescending(key => sizes[key])
            .ThenBy(key => key, StringComparer.Ordinal)
            .ToList();
        var trimmed = new List<GatewayTrimmedField>();
        // The frame overhead ({"type":"state","seq":N,"state":...,"trimmed":[...]}) is measured, not estimated: each
        // round re-serializes, and the loop only removes, so it ends.
        foreach (var key in order)
        {
            node.Remove(key);
            trimmed.Add(new GatewayTrimmedField(key, sizes[key]));
            payload = Build(remote.Seq, node, trimmed);
            if (payload.Length <= maxBytes) return new(payload, original, trimmed);
        }

        return new(null, original, trimmed);
    }

    private static byte[] Build(long seq, JsonObject state, IReadOnlyList<GatewayTrimmedField> trimmed)
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            writer.WriteString("type", "state");
            writer.WriteNumber("seq", seq);
            writer.WritePropertyName("state");
            state.WriteTo(writer);
            writer.WriteStartArray("trimmed");
            foreach (var field in trimmed) writer.WriteStringValue(field.Name);
            writer.WriteEndArray();
            writer.WriteEndObject();
        }

        return stream.ToArray();
    }
}

/// <summary>A top-level state field a trimmed frame left out, with its serialized size.</summary>
public sealed record GatewayTrimmedField(string Name, int Bytes);

/// <summary><paramref name="Payload"/> is null when even the essential fields are over the limit (the frame is
/// skipped). <paramref name="StateBytes"/> is the untrimmed remote frame's size.</summary>
public sealed record GatewayStateFrameResult(byte[]? Payload, int StateBytes, IReadOnlyList<GatewayTrimmedField> Trimmed);
