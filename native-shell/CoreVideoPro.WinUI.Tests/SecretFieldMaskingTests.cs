using System.Text.RegularExpressions;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

// Stream keys and passphrases are masked (PasswordBox, hold-to-peek) so a screen share, a demo or a
// capture of the Settings window never shows them. A plain TextBox bound to a secret fails here.
public sealed class SecretFieldMaskingTests
{
    private static readonly Regex TextBoxElement = new(@"<TextBox\b[^>]*>", RegexOptions.Singleline);
    private static readonly Regex TextBinding = new(@"\bText=""\{x:Bind\s+([^,}\s]+)", RegexOptions.Singleline);
    private static readonly Regex SecretName = new(
        @"(StreamKey|Passphrase|Password|Secret|Token)$", RegexOptions.IgnoreCase);

    [Fact]
    public void NoPlainTextBoxBindsASecret()
    {
        var offenders = new List<string>();
        foreach (var file in Directory.GetFiles(ViewsDirectory(), "*.xaml", SearchOption.AllDirectories))
        {
            var xaml = File.ReadAllText(file);
            foreach (Match element in TextBoxElement.Matches(xaml))
            {
                var binding = TextBinding.Match(element.Value);
                if (binding.Success && SecretName.IsMatch(binding.Groups[1].Value))
                {
                    offenders.Add($"{Path.GetFileName(file)}: {binding.Groups[1].Value}");
                }
            }
        }

        Assert.True(offenders.Count == 0, "Secret bound to a plain TextBox: " + string.Join(", ", offenders));
    }

    [Theory]
    [InlineData("ProductionSettingsWindow.xaml", "ViewModel.StreamRtmpStreamKey")]
    [InlineData("ProductionSettingsWindow.xaml", "ViewModel.StreamSrtPassphrase")]
    [InlineData("SourcesInputsPage.xaml", "Passphrase")]
    public void StreamSecretsUseMaskedPasswordBoxes(string file, string path)
    {
        var xaml = File.ReadAllText(Path.Combine(ViewsDirectory(), file));
        var binding = $"Password=\"{{x:Bind {path}, Mode=TwoWay, UpdateSourceTrigger=PropertyChanged}}\"";
        var at = xaml.IndexOf(binding, StringComparison.Ordinal);
        Assert.True(at >= 0, $"{file}: {path} is not bound to a PasswordBox");

        var start = xaml.LastIndexOf("<PasswordBox", at, StringComparison.Ordinal);
        var previousElement = xaml.LastIndexOf('<', at);
        Assert.Equal(start, previousElement);
        Assert.Contains("PasswordRevealMode=\"Peek\"", xaml[start..at], StringComparison.Ordinal);
    }

    private static string ViewsDirectory()
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.WinUI", "Views");
            if (Directory.Exists(candidate)) return candidate;
        }

        throw new DirectoryNotFoundException("Could not locate native-shell/CoreVideoPro.WinUI/Views from the test output directory.");
    }
}
