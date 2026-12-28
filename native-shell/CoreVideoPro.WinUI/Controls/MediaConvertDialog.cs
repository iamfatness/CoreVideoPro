using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>
/// #1670: the import's choice for clips the GPU cannot decode: Convert (focused) or Keep original. Labels and values only: the
/// clip's name, codec and size; no explanatory copy (owner rule 2026-12-21). If another dialog is open it waits for it to close
/// (<see cref="ContentDialogQueue"/>) rather than being dropped.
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
            LaunchLog.Write("[media-gpu-copy] import prompt: the Media page has no XamlRoot; kept the originals (Convert is on each clip's menu)");
            return false;
        }

        var result = await ContentDialogQueue.ShowWhenFreeAsync(
            () => VisualTreeHelper.GetOpenPopupsForXamlRoot(root).Any(popup => popup.Child is ContentDialog),
            async () => await Build(root, clips).ShowAsync(),
            // ShowAsync while another ContentDialog is open: "Only a single ContentDialog can be open at any time."
            error => error is System.Runtime.InteropServices.COMException,
            poll: TimeSpan.FromMilliseconds(500),
            giveUpAfter: TimeSpan.FromMinutes(30));
        return result == ContentDialogResult.Primary;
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
