using System.Text.RegularExpressions;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// P1 residual: an empty CaptionText makes the production sync send an explicit push-caption-cue clear, so only an operator
/// Hide / Clear all may empty it. Leaving the meeting or turning the engine off (UnsubscribeZoomCapture ->
/// ClearLiveProductionState) must not take an on-air Caption row off Program. StudioViewModel is not constructible in
/// tests, so this pins the rule on the source: no teardown / snapshot path may assign the caption fields.
/// </summary>
public sealed class EngineOffKeepsCaptionOnAirContentTests
{
    private static readonly Regex MethodHeader = new(
        @"^    (?:private|public|internal|protected)[^=;\n]*\(", RegexOptions.Multiline);
    private static readonly Regex CaptionAssign = new(@"\bCaption(?:Text|Speaker)\s*=[^=>]", RegexOptions.Compiled);

    [Fact]
    public void EngineOffWithACaptionOnAirSendsNoClear()
    {
        var method = Method("ClearLiveProductionState");
        Assert.DoesNotMatch(CaptionAssign, method);
    }

    [Fact]
    public void OnlyOperatorPathsAssignTheCaptionFields()
    {
        var offenders = new List<string>();
        foreach (var file in ViewModelSources())
        {
            var code = File.ReadAllText(file);
            var headers = MethodHeader.Matches(code);
            for (var i = 0; i < headers.Count; i++)
            {
                var end = i + 1 < headers.Count ? headers[i + 1].Index : code.Length;
                var body = code[headers[i].Index..end];
                if (!CaptionAssign.IsMatch(body)) continue;
                var header = body[..body.IndexOf('\n')].Trim();
                if (header.Contains("Snapshot", StringComparison.Ordinal) || header.Contains("ClearLive", StringComparison.Ordinal)
                    || header.Contains("Unsubscribe", StringComparison.Ordinal) || header.Contains("Engine", StringComparison.Ordinal))
                {
                    offenders.Add($"{Path.GetFileName(file)}: {header}");
                }
            }
        }
        Assert.Empty(offenders);
    }

    private static string Method(string name)
    {
        foreach (var file in ViewModelSources())
        {
            var code = File.ReadAllText(file);
            var headers = MethodHeader.Matches(code);
            for (var i = 0; i < headers.Count; i++)
            {
                var end = i + 1 < headers.Count ? headers[i + 1].Index : code.Length;
                var body = code[headers[i].Index..end];
                if (body[..body.IndexOf('\n')].Contains(name + "(", StringComparison.Ordinal)) return body;
            }
        }
        throw new InvalidOperationException($"{name} not found; the scan is looking in the wrong place");
    }

    private static IEnumerable<string> ViewModelSources()
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.WinUI", "ViewModels");
            if (Directory.Exists(candidate))
            {
                return Directory.EnumerateFiles(candidate, "StudioViewModel*.cs", SearchOption.TopDirectoryOnly).ToList();
            }
        }
        throw new DirectoryNotFoundException("native-shell/CoreVideoPro.WinUI/ViewModels");
    }
}
