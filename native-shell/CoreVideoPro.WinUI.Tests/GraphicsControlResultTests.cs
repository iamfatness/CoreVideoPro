using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Graphics operate P2 Task 6: graphics.playIn, graphics.row.toggle and graphics.layout.take answer with the
/// instance ids a Show replaced or suspended, so a surface can say what left Program.</summary>
public sealed class GraphicsControlResultTests
{
    [Fact]
    public void ReplacedIdsAreReturnedAsData()
    {
        var result = StudioControlSurface.GraphicsResult(new NativeGraphicsOperationResult { Accepted = true, ReplacedInstanceIds = ["playlist-a"] });
        Assert.True(result.Ok);
        Assert.Equal("{\"replaced\":[\"playlist-a\"],\"suspended\":[]}", result.Data);
    }

    [Fact]
    public void SuspendedIdsAreReturnedAsData()
    {
        var result = StudioControlSurface.GraphicsResult(new NativeGraphicsOperationResult { Accepted = true, SuspendedInstanceIds = ["playlist-guest-1"] });
        Assert.Equal("{\"replaced\":[],\"suspended\":[\"playlist-guest-1\"]}", result.Data);
    }

    [Fact]
    public void AnAcceptedShowThatDisplacedNothingIsPlainSuccess()
    {
        Assert.Same(ControlInvokeResult.Success, StudioControlSurface.GraphicsResult(new NativeGraphicsOperationResult { Accepted = true, Reason = "Shown from Preview." }));
    }

    [Fact]
    public void ARefusalCarriesItsReason()
    {
        var result = StudioControlSurface.GraphicsResult(new NativeGraphicsOperationResult { Reason = "graphics-slot-held-by-operator-graphic", ReplacedInstanceIds = ["x"] });
        Assert.False(result.Ok);
        Assert.Equal("graphics-slot-held-by-operator-graphic", result.Error);
        Assert.Null(result.Data);
    }

    [Theory]
    [InlineData("")]
    [InlineData("lower-third")]
    [InlineData("full-screen")]
    [InlineData("free")]
    public void ASlotSetAcceptsBlankOrAnyOperatorSlot(string slot) => Assert.Null(StudioControlSurface.SlotSetRefusal(slot));

    [Theory]
    [InlineData("tile-names")]
    [InlineData("middle")]
    public void ASlotSetRefusesUnknownSlotsAndTileNames(string slot)
    {
        var refusal = StudioControlSurface.SlotSetRefusal(slot);
        Assert.NotNull(refusal);
        Assert.StartsWith("slot must be blank or one of: lower-third, corner-tl", refusal!.Error);
        Assert.DoesNotContain("tile-names", refusal.Error);
    }

    [Fact]
    public void TheSlotIdsAreSupported()
    {
        Assert.Contains("graphics.playlist.slot.set", StudioControlSurface.SupportedActionIds);
        Assert.Contains("graphics.slots.settings.set", StudioControlSurface.SupportedActionIds);
    }
}
