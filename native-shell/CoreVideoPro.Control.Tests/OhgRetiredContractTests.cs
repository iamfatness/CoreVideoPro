using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.Control.Osc;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>#1424 Task 4: the OHG show engine is gone from the control contract. No restart action, no `ohg/` state
/// fields, no OSC `/ohg/` feedback and no `ohg*` members on the state JSON.</summary>
public sealed class OhgRetiredContractTests
{
    [Fact]
    public void Registry_HasNoShowEngineRestart()
        => Assert.DoesNotContain(ControlActionRegistry.Actions, a => a.Id == "showEngine.restart");

    [Fact]
    public void StateFields_HaveNoOhgFields()
        => Assert.DoesNotContain(ControlManifest.StateFields, f => f.StartsWith("ohg/", StringComparison.Ordinal));

    [Fact]
    public void OscFeedback_EmitsNoOhgAddresses()
    {
        var messages = OscFeedback.Encode(new ControlState(), new OscAddressMap());
        Assert.NotEmpty(messages);
        Assert.DoesNotContain(messages, m => m.Address.Contains("/ohg/", StringComparison.Ordinal));
    }

    [Fact]
    public void ControlState_JsonHasNoOhgMembers()
    {
        // Both the default (PascalCase) and the web (camelCase) shapes, so the check does not depend on the transport's naming.
        Assert.DoesNotContain("\"ohg", JsonSerializer.Serialize(new ControlState()), StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("\"ohg", JsonSerializer.Serialize(new ControlState(), new JsonSerializerOptions(JsonSerializerDefaults.Web)), StringComparison.OrdinalIgnoreCase);
    }
}
