using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class StudioViewModel
{
    // P1 final review: the Studio-look assignment controller (StudioLowerThirdController, AssignGraphicsLookToStudioAsync)
    // was deleted. It was unreachable after Task 10 and could still issue graphics commands beside the Guest-row path.

    // ---- Lower third = the Guest row (P1 Task 10, #1166) ----------------------------------
    /// <summary>True when the Graphics playlist has a Guest row available for Show.</summary>
    public bool HasPlaylistGuestRow => GraphicsPlayout.HasGuestRow;
    /// <summary>Canonical source id of the current Program lower-third subject, or null.</summary>
    public string? ProgramLowerThirdSubjectSourceId => ResolveProgramLowerThirdSource(ProgramSceneRoutes)?.SourceId;
    /// <summary>The Guest-row entry for the current Program subject; null when it is not bound to a Show Input.</summary>
    public GraphicsPlaylistEntry? ProgramSubjectGuestEntry => GuestEntryFor(ProgramLowerThirdSubjectSourceId);
    /// <summary>Strip evidence (Stage C2): a lower-third chip is on Program. Never local intent.</summary>
    public bool GraphicsLowerThirdOnAir => GraphicsPlayout.LowerThirdOnAir;
    /// <summary>The toggle's current state: a Guest-row instance is on Program (strip truth). Instances are the only
    /// lower-third authority; the legacy key no longer exists to be visible.</summary>
    public bool LowerThirdIntentVisible => GraphicsPlayout.GuestLowerThirdOnProgram;

    /// <summary>Footer button, graphics.lowerThird.toggle and graphics.lowerThird.set: Show or Hide the Guest row for
    /// the current Program subject. No legacy, managed-cue or assigned-look fallback remains (#1166: a Hide that
    /// targeted the wrong owner left a lower third on Program).</summary>
    public async Task<NativeGraphicsOperationResult> ApplyStudioLowerThirdIntentAsync(bool visible)
    {
        await GraphicsLibrary.LoadAsync();
        var routed = await GraphicsPlayout.ApplyLowerThirdIntentAsync(visible, ProgramSubjectGuestEntry);
        CommandStatus = routed.Reason;
        return routed;
    }
}
