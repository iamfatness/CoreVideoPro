using System.Text.Json;
using CoreVideoPro.Control;

namespace CoreVideoPro.WinUI.Services;

/// <summary>One input in <c>mukana.names.state</c>. Origin is "typed", "mukana" or "zoom"; How is "linked", "pin-in-name" or null.</summary>
public sealed record MukanaNamesInputView(string SourceId, int? Slot, string ZoomName, string Name, string Title, string Origin, int? Pin, string? How);

public sealed record MukanaNamesStateView(bool Enabled, bool Connected, int RegistryCount, IReadOnlyList<MukanaNamesInputView> Inputs);

/// <summary>What the mukana.names.* commands need from the view model (StudioViewModel implements it; tests fake it).</summary>
public interface IMukanaNamesControlHost
{
    bool Enabled { get; }
    void SetEnabled(bool on);
    /// <summary>The current state, computed from the live inputs and registry (never a stale book).</summary>
    MukanaNamesStateView State();
}

/// <summary>The mukana.names.set and mukana.names.state control commands (#1425). Neither changes Program by itself: a drawn
/// graphic picks a new name up only through the existing Update path.</summary>
public static class MukanaNamesControl
{
    public static readonly IReadOnlyList<string> ActionIds = ["mukana.names.set", "mukana.names.state"];

    private static readonly JsonSerializerOptions Json = new() { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };

    public static ControlInvokeResult Invoke(IMukanaNamesControlHost host, string actionId, IReadOnlyList<object?> args)
    {
        switch (actionId)
        {
            case "mukana.names.set":
                if (args.Count < 1 || args[0] is not bool on) return ControlInvokeResult.Fail("enabled must be true or false.");
                host.SetEnabled(on);
                return ControlInvokeResult.WithData(JsonSerializer.Serialize(new { message = on ? "Mukana names on" : "Mukana names off" }));
            case "mukana.names.state":
                return ControlInvokeResult.WithData(JsonSerializer.Serialize(host.State(), Json));
            default:
                return ControlInvokeResult.Fail("Unknown Mukana names command.");
        }
    }
}
