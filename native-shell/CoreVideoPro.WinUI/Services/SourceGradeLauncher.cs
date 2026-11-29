using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Opens the colour-grade workspace for a Show Input's source. Shared by the Sources table, its inspector and the Source menu.</summary>
internal static class SourceGradeLauncher
{
    public static void Open(StudioViewModel studio, ShowInputSlotViewModel input)
    {
        if (input.SourceColorGradeId is not { Length: > 0 } id) return;
        studio.OpenColorGradeEditorCommand.Execute(id);
    }
}
