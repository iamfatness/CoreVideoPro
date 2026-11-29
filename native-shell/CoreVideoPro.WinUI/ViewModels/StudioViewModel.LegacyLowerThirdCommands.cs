using CommunityToolkit.Mvvm.Input;
namespace CoreVideoPro.WinUI.ViewModels;
public sealed partial class StudioViewModel
{
    /// <summary>The Studio footer "Lower third" button: toggles the Graphics playlist's Guest row (graphics.lowerThird.toggle).
    /// The legacy keyer, its Rebuild and its position/timing flyout were retired in 1.3 (P1 Task 10, #1166).</summary>
    [RelayCommand]
    private async Task ToggleProgramLowerThirdAsync()
    {
        await ApplyStudioLowerThirdIntentAsync(!LowerThirdIntentVisible);
    }
}
