using System.Text;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// One browser engine on Windows (docs/superpowers/specs/2026-12-24-ograf-cef-design.md §4, §8.8; OGraf lane 1 Task 7, #1571):
/// browser sources and Web page rows render in the CEF host, and nothing in the Windows source roots names the old WebView2 host,
/// its SDK, its runtime or its profile variable. Allowed: docs (history, specs, plans) and the Mac shell (<c>mac-shell/</c>),
/// which are not scanned, and the Mac host (<c>native/browser-host/main-macos.mm</c>, WKWebView). The packaged side is
/// scripts/alpha/Test-AlphaPackage.ps1, which refuses any WebView2 file in the archive.
/// </summary>
public sealed class NoWebView2OnWindowsTests
{
    private const string Needle = "WebView2";

    private static readonly string[] SourceRoots =
    [
        "native-shell",
        Path.Combine("native", "src"),
        Path.Combine("native", "browser-host"),
        Path.Combine("native", "cmake"),
        Path.Combine("native", "CMakeLists.txt"),
        Path.Combine("native", "tests"),
        "scripts",
        Path.Combine(".github", "workflows"),
    ];

    // Build output, never source: a .NET project's own bin/ and obj/ (they hold the Windows App SDK's WebView2 DLLs, a vendor
    // dependency covered by scripts/alpha/Test-AlphaPackage.ps1), and tool folders. A bin/ or obj/ anywhere else is scanned.
    private static readonly string[] DotNetOutputDirectories = ["bin", "obj"];
    private static readonly string[] ToolDirectories = ["node_modules", ".vs", "TestResults"];

    // The guards themselves name what they refuse.
    private static readonly string[] AllowedFiles =
    [
        Path.Combine("native", "browser-host", "main-macos.mm"),
        Path.Combine("native-shell", "CoreVideoPro.WinUI.Tests", "NoWebView2OnWindowsTests.cs"),
        Path.Combine("native", "tests", "BrowserHostExitMessageTest.cpp"),
        Path.Combine("scripts", "alpha", "Test-AlphaPackage.ps1"),
        Path.Combine("scripts", "alpha", "Test-AlphaNodePackaging.ps1"),
    ];

    [Fact]
    public void NoWebView2OnWindows()
    {
        var root = FindRepoRoot();
        Assert.False(Directory.Exists(Path.Combine(root, "third_party", "webview2")), "third_party/webview2 is back.");
        var hits = new List<string>();
        foreach (var sourceRoot in SourceRoots)
        {
            var path = Path.Combine(root, sourceRoot);
            Assert.True(File.Exists(path) || Directory.Exists(path), $"Source root {sourceRoot} is missing; update this test.");
            foreach (var file in File.Exists(path) ? [path] : EnumerateSourceFiles(path))
            {
                var relative = Path.GetRelativePath(root, file);
                if (AllowedFiles.Contains(relative, StringComparer.OrdinalIgnoreCase)) continue;
                var bytes = File.ReadAllBytes(file);
                if (Array.IndexOf(bytes, (byte)0) >= 0) continue; // binary
                var lines = Encoding.UTF8.GetString(bytes).Split('\n');
                for (var i = 0; i < lines.Length; i++)
                    if (lines[i].Contains(Needle, StringComparison.OrdinalIgnoreCase))
                        hits.Add($"{relative.Replace('\\', '/')}:{i + 1}: {lines[i].Trim()}");
            }
        }
        Assert.True(hits.Count == 0, $"{Needle} on the Windows side:\n{string.Join('\n', hits)}");
    }

    private static IEnumerable<string> EnumerateSourceFiles(string directory)
    {
        foreach (var file in Directory.EnumerateFiles(directory)) yield return file;
        var isDotNetProject = Directory.EnumerateFiles(directory, "*.csproj").Any();
        foreach (var child in Directory.EnumerateDirectories(directory))
        {
            var name = Path.GetFileName(child);
            if (ToolDirectories.Contains(name, StringComparer.OrdinalIgnoreCase)) continue;
            if (isDotNetProject && DotNetOutputDirectories.Contains(name, StringComparer.OrdinalIgnoreCase)) continue;
            foreach (var file in EnumerateSourceFiles(child)) yield return file;
        }
    }

    private static string FindRepoRoot()
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            if (Directory.Exists(Path.Combine(dir.FullName, "native-shell")) && Directory.Exists(Path.Combine(dir.FullName, "native", "browser-host")))
                return dir.FullName;
        }
        throw new DirectoryNotFoundException($"Could not locate the repository root above {AppContext.BaseDirectory}.");
    }
}
