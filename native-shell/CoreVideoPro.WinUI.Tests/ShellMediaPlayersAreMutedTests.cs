using System.Text.RegularExpressions;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// Fader law: no audio reaches the operator without a strip. Every clip, tile, scene and Media-page preview in the
/// shell is picture-only; the engine owns all sound. A shell-side WinRT MediaPlayer that is not muted plays the file
/// straight to the Windows default device (owner heard a Media-page clip on PC sound, 2026-12-06). The controls are not
/// constructible in tests, so this pins the rule on the source: every file that creates a MediaPlayer mutes it.
/// </summary>
public sealed class ShellMediaPlayersAreMutedTests
{
    private static readonly Regex CreatesPlayer = new(@"new\s+(?:Windows\.Media\.Playback\.)?MediaPlayer\s*\(", RegexOptions.Compiled);
    private static readonly Regex MutesPlayer = new(@"\.IsMuted\s*=\s*true\b", RegexOptions.Compiled);

    [Fact]
    public void EveryShellMediaPlayerIsMuted()
    {
        var creators = ShellSources().Where(f => CreatesPlayer.IsMatch(File.ReadAllText(f))).ToList();
        Assert.NotEmpty(creators); // MediaAssetPreviewHost creates one today; an empty scan means the scan broke.
        var unmuted = creators.Where(f => !MutesPlayer.IsMatch(File.ReadAllText(f))).Select(Path.GetFileName).ToList();
        Assert.True(unmuted.Count == 0, "Shell MediaPlayer without IsMuted = true (audio bypasses the engine): " + string.Join(", ", unmuted));
    }

    private static IEnumerable<string> ShellSources()
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.WinUI");
            if (Directory.Exists(candidate))
            {
                return Directory.EnumerateFiles(candidate, "*.cs", SearchOption.AllDirectories)
                    .Where(f => !f.Contains($"{Path.DirectorySeparatorChar}obj{Path.DirectorySeparatorChar}") &&
                                !f.Contains($"{Path.DirectorySeparatorChar}bin{Path.DirectorySeparatorChar}"))
                    .ToList();
            }
        }
        throw new DirectoryNotFoundException("native-shell/CoreVideoPro.WinUI");
    }
}
