using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>
/// #1670: the import's choice for clips the GPU cannot decode: Convert (focused) or Keep original. Labels and values only: the
/// clip's name, codec and size; no explanatory copy (owner rule 2026-12-21).
/// </summary>
public sealed class MediaConvertDialog(Func<XamlRoot?> xamlRoot) : IMediaConvertPrompt
{
    public async Task<bool> AskConvertAsync(IReadOnlyList<MediaAsset> clips)
    {
        if (clips.Count == 0)
        {
            return false;
        }

        if (xamlRoot() is not { } root)
        {
            LaunchLog.Write("[media-gpu-copy] import prompt: the Media page has no XamlRoot; kept the originals");
            return false;
        }

        var dialog = Build(root, clips);
        return await dialog.ShowAsync() == ContentDialogResult.Primary;
    }

    /// <summary>The dialog itself, built in one place so a probe can capture it.</summary>
    public static ContentDialog Build(XamlRoot root, IReadOnlyList<MediaAsset> clips)
    {
        var lines = new StackPanel { Spacing = 4 };
        foreach (var clip in clips)
        {
            lines.Children.Add(new TextBlock
            {
                Text = Line(clip),
                TextWrapping = TextWrapping.WrapWholeWords,
                MaxWidth = 420,
            });
        }

        return new ContentDialog
        {
            XamlRoot = root,
            RequestedTheme = ElementTheme.Dark,
            Title = clips.Count == 1 ? clips[0].Name : $"{clips.Count} clips",
            Content = lines,
            PrimaryButtonText = "Convert",
            CloseButtonText = "Keep original",
            DefaultButton = ContentDialogButton.Primary,
        };
    }

    /// <summary>"Earth · ProRes 422 HQ · 3840x2160".</summary>
    public static string Line(MediaAsset clip)
    {
        var size = clip.VideoTrack is { Width: > 0, Height: > 0 } track ? $"{track.Width}x{track.Height}" : clip.ResolutionLabel;
        return string.Join(" · ", new[] { clip.Name, clip.VideoTrack?.CodecLabel, size }.Where(part => !string.IsNullOrWhiteSpace(part)));
    }
}
