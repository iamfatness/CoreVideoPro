using System.Text.Json;
using CoreVideoPro.Control;

namespace CoreVideoPro.WinUI.Services;

/// <summary>What the tiles.hands.* commands need from the view model (StudioViewModel implements it; tests fake it).</summary>
public interface IMukanaHandsControlHost
{
    bool SceneExists(string sceneId);
    bool IsHandsScene(string sceneId);
    bool PinHandsPerson(string sceneId, string label, string displayName);
    bool UnpinHandsPerson(string sceneId, string displayName);
    bool AddHandsPerson(string displayName);
    bool RemoveHandsPerson(string key);
    bool MoveHandsPin(string sceneId, string displayName, int newIndex);
    IReadOnlyList<MukanaWallPerson> HandsWallPeople(string sceneId);
    /// <summary>Program-held members the current build no longer considers (listed as "Held until the cut"); Key is the
    /// person key from when they were last considered, "" when unknown.</summary>
    IReadOnlyList<(string SourceId, string Name, string Key)> HandsWallHeld(string sceneId);
    /// <summary>The one-line outcome of the last edit (the panel's message, including the built-in scene note).</summary>
    string HandsMessage { get; }
}

/// <summary>The tiles.hands.* control commands: pin, unpin, add, remove, move and state for the Mukana hands Tiles wall. Pure
/// argument and scene checks over <see cref="IMukanaHandsControlHost"/>. A successful edit replies <c>{"message": ...}</c>; a refused
/// one replies the editor's own sentence.</summary>
public static class MukanaHandsControl
{
    public static readonly IReadOnlyList<string> ActionIds =
        ["tiles.hands.pin", "tiles.hands.unpin", "tiles.hands.add", "tiles.hands.remove", "tiles.hands.state", "tiles.hands.move"];

    public static ControlInvokeResult Invoke(IMukanaHandsControlHost host, string actionId, IReadOnlyList<object?> args)
    {
        switch (actionId)
        {
            case "tiles.hands.pin":
            {
                if (SceneRefusal(host, Str(args, 0)) is { } refusal) return refusal;
                if (Str(args, 2).Trim().Length == 0) return ControlInvokeResult.Fail("displayName is required.");
                return Edit(host, host.PinHandsPerson(Str(args, 0), Str(args, 1), Str(args, 2)));
            }
            case "tiles.hands.unpin":
            {
                if (SceneRefusal(host, Str(args, 0)) is { } refusal) return refusal;
                if (Str(args, 1).Trim().Length == 0) return ControlInvokeResult.Fail("displayName is required.");
                return Edit(host, host.UnpinHandsPerson(Str(args, 0), Str(args, 1)));
            }
            case "tiles.hands.move":
            {
                if (SceneRefusal(host, Str(args, 0)) is { } refusal) return refusal;
                if (Str(args, 1).Trim().Length == 0) return ControlInvokeResult.Fail("displayName is required.");
                if (args.Count < 3 || args[2] is not double d || d != Math.Floor(d) || Math.Abs(d) > 1000)
                    return ControlInvokeResult.Fail("index must be a whole number.");
                return Edit(host, host.MoveHandsPin(Str(args, 0), Str(args, 1), (int)d));
            }
            case "tiles.hands.add":
                if (Str(args, 0).Trim().Length == 0) return ControlInvokeResult.Fail("displayName is required.");
                return Edit(host, host.AddHandsPerson(Str(args, 0)));
            case "tiles.hands.remove":
                if (Str(args, 0).Trim().Length == 0) return ControlInvokeResult.Fail("key is required.");
                return Edit(host, host.RemoveHandsPerson(Str(args, 0)));
            case "tiles.hands.state":
            {
                if (SceneRefusal(host, Str(args, 0)) is { } refusal) return refusal;
                // Same words as the panel: the reason carries the label ("Pinned (Host)"), and Program-held members with no row
                // are listed as "Held until the cut" (their last person key, seated true).
                var rows = host.HandsWallPeople(Str(args, 0)).Select(p => new StateRow(
                    p.Key, p.Name, p.Label, MukanaWallReasonText.For(p.Reason, p.Label), p.SourceId, p.Seated)).ToList();
                rows.AddRange(host.HandsWallHeld(Str(args, 0)).Select(h => new StateRow(
                    h.Key, h.Name, null, MukanaWallReasonText.HeldUntilCut, h.SourceId, true)));
                return ControlInvokeResult.WithData(JsonSerializer.Serialize(rows, StateJson));
            }
            default:
                return ControlInvokeResult.Fail("Unknown hands command.");
        }
    }

    private sealed record StateRow(string Key, string Name, string? Label, string Reason, string? SourceId, bool Seated);
    private static readonly JsonSerializerOptions StateJson = new() { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };

    private static ControlInvokeResult? SceneRefusal(IMukanaHandsControlHost host, string sceneId)
    {
        if (sceneId.Trim().Length == 0) return ControlInvokeResult.Fail("sceneId is required.");
        if (!host.SceneExists(sceneId)) return ControlInvokeResult.Fail($"Unknown scene '{sceneId}'.");
        if (!host.IsHandsScene(sceneId)) return ControlInvokeResult.Fail($"Scene '{sceneId}' is not a raised-hands wall.");
        return null;
    }

    private static ControlInvokeResult Edit(IMukanaHandsControlHost host, bool ok) =>
        ok ? ControlInvokeResult.WithData(JsonSerializer.Serialize(new { message = host.HandsMessage }))
           : ControlInvokeResult.Fail(host.HandsMessage.Length > 0 ? host.HandsMessage : "The change was refused.");

    private static string Str(IReadOnlyList<object?> args, int index) => args.Count > index && args[index] is string s ? s : string.Empty;
}
