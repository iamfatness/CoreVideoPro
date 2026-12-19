using CoreVideoPro.Control;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class StudioControlSurfaceCoverageTests
{
    [Fact]
    public void NativeGraphicsActionsUseTheSharedBoundedRequestGateway()
    {
        foreach (var action in CoreVideoPro.MediaCore.Services.GraphicsCommandRequest.Actions)
        {
            Assert.True(ControlActionRegistry.TryGet(action, out var descriptor));
            Assert.Contains(action, StudioControlSurface.SupportedActionIds);
            var parameter = Assert.Single(descriptor.Params);
            Assert.Equal("request", parameter.Name);
            Assert.Equal(ControlParamType.String, parameter.Type);
            Assert.True(parameter.Required);
        }
    }
    // The WinUI adapter must handle every action declared in the transport-agnostic registry,
    // otherwise a remote client could invoke a documented action that returns "not implemented".
    [Fact]
    public void Adapter_HandlesEveryRegisteredAction()
    {
        // control.lease.* are answered by the ControlSession (every transport goes through it), never the surface.
        var registered = ControlActionRegistry.Actions.Select(a => a.Id)
            .Where(id => !ControlSession.SessionActionIds.Contains(id)).ToHashSet(StringComparer.Ordinal);
        var supported = StudioControlSurface.SupportedActionIds;

        var missing = registered.Except(supported).OrderBy(x => x).ToList();
        Assert.True(missing.Count == 0, $"registry actions not handled by StudioControlSurface: {string.Join(", ", missing)}");

        // And no phantom ids in the adapter that the registry doesn't declare.
        var extra = supported.Except(registered).OrderBy(x => x).ToList();
        Assert.True(extra.Count == 0, $"StudioControlSurface handles unknown action ids: {string.Join(", ", extra)}");
    }
    [Theory]
    [InlineData("media:asset-1")]
    [InlineData("zoom:")]
    [InlineData("capture:")]
    [InlineData("")]
    [InlineData(null)]
    public void SourceDropoutSetRefusesUnsupportedIds(string? sourceId)
    {
        var result = StudioControlSurface.ValidateDropoutSourceId(sourceId);
        Assert.NotNull(result);
        Assert.False(result!.Ok);
        Assert.Contains("zoom:<pid> and capture:<id>", result.Error);
    }

    [Theory]
    [InlineData("zoom:16778240")]
    [InlineData("capture:decklink-1")]
    public void SourceDropoutSetAcceptsSupportedIds(string sourceId)
    {
        Assert.Null(StudioControlSurface.ValidateDropoutSourceId(sourceId));
    }

    [Fact]
    public void LowerThirdSetReportsRejectedSourceInsteadOfFalseSuccess()
    {
        var calls = 0;
        var result = StudioControlSurface.ApplyLowerThirdIntent(true, false,
            () => false, () => calls++, () => "Lower third needs a program source");
        Assert.False(result.Ok);
        Assert.Equal("Lower third needs a program source", result.Error);
        Assert.Equal(1, calls);
    }

    [Fact]
    public void LowerThirdSetAcceptsIntentWithoutRequiringCompletedAnimationAndIsIdempotent()
    {
        var enabled = false;
        var calls = 0;
        void Toggle() { calls++; enabled = !enabled; }
        Assert.True(StudioControlSurface.ApplyLowerThirdIntent(true, false,
            () => enabled, Toggle, () => "Lower third keyed in").Ok);
        Assert.True(StudioControlSurface.ApplyLowerThirdIntent(true, false,
            () => enabled, Toggle, () => "Lower third keyed in").Ok);
        Assert.Equal(1, calls);
        Assert.True(StudioControlSurface.ApplyLowerThirdIntent(false, false,
            () => enabled, Toggle, () => "Lower third keyed out").Ok);
        Assert.False(enabled);
        Assert.Equal(2, calls);
    }

}
