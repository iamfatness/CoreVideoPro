using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>W3 Task 3.7 fix round 2: an install the core refuses (a design opened, saved or pinned; a playlist pin; the social card) reaches
/// the operator as a plain sentence, never a raw core code such as <c>template-library-capacity</c>. An unmapped code keeps the code in
/// brackets for support.</summary>
public sealed class GraphicsInstallReasonsTests
{
    [Theory]
    [InlineData("template-library-capacity", "The graphics library is full. Remove an unused design or graphic, then try again.")]
    [InlineData("template-library-busy", "The graphics engine is busy. Try again in a moment.")]
    [InlineData("template-import-busy", "The graphics engine is busy. Try again in a moment.")]
    [InlineData("graphics-command-overloaded", "The graphics engine is busy. Try again in a moment.")]
    [InlineData("template-manifest-size", "This design is too large to install (the graphics engine takes up to 256 KB per design). Remove layers or images, then try again.")]
    [InlineData("graphics-encoded-asset-capacity", "The graphics image store is full (128 MB). Remove designs with images you no longer use, then try again.")]
    [InlineData("graphics-assets-limit", "This design has more images than the graphics engine takes. Remove an image, then try again.")]
    [InlineData("template-version-immutable", "A different copy of this design version is already installed. Save the design again to make a new version.")]
    [InlineData("template-id-reserved", "That name is reserved for a built-in look. Duplicate the design and save the copy instead.")]
    [InlineData("request-id-reused", "The graphics engine saw this request twice. Try again.")]
    [InlineData("graphics-package-root-required", "An image in this design could not be loaded (code: graphics-package-root-required). Add the image again, then try again.")]
    [InlineData("graphics-asset-hash-mismatch", "An image in this design could not be loaded (code: graphics-asset-hash-mismatch). Add the image again, then try again.")]
    [InlineData("graphics-png-header", "An image in this design is not a PNG or JPEG the graphics engine can read (code: graphics-png-header). Add it again as PNG or JPEG.")]
    [InlineData("graphics-image-dimensions", "An image in this design is not a PNG or JPEG the graphics engine can read (code: graphics-image-dimensions). Add it again as PNG or JPEG.")]
    [InlineData("graphics-pack-invalid", "The style pack could not be installed (code: graphics-pack-invalid).")]
    [InlineData("template-json-syntax", "The design file is damaged and could not be read (code: template-json-syntax).")]
    [InlineData("template-layer-limit", "The design has a setting the graphics engine cannot draw (code: template-layer-limit). Undo the last change, then save again.")]
    [InlineData("graphics-result-not-correlated", "The graphics engine could not install this design (code: graphics-result-not-correlated).")]
    [InlineData("something-new", "The graphics engine could not install this design (code: something-new).")]
    [InlineData("", "The graphics engine could not install this design.")]
    public void EveryCoreCodeReadsAsAPlainSentence(string code, string expected) => Assert.Equal(expected, GraphicsInstallReasons.Describe(code));

    [Fact]
    public void ASentenceIsPassedThroughUnchanged()
    {
        Assert.Equal("Native Graphics restarted.", GraphicsInstallReasons.Describe("Native Graphics restarted."));
        Assert.Equal(GraphicsInstallReasons.LibraryFull, GraphicsTemplateInstall.LibraryFull);
        Assert.Equal(GraphicsTemplateInstall.LibraryFull, GraphicsInstallReasons.Describe(GraphicsTemplateInstall.LibraryFull));
    }

    /// <summary>Every code the native template install path can give (the registry, template validation, assets and packs) is a sentence
    /// that starts with words, never with the code itself. Read from the native sources, so a new code cannot slip through raw.</summary>
    [Fact]
    public void EveryCodeTheNativeInstallPathCanGiveIsASentence()
    {
        var codes = new[] { "GraphicsTemplateRegistry.cpp", "GraphicsTemplate.cpp", "GraphicsAssets.cpp", "GraphicsPack.cpp" }
            .SelectMany(file => Regex.Matches(File.ReadAllText(FindRepoFile(Path.Combine("native", "src", "graphics", file))), "\"((?:template|graphics)-[a-z0-9-]+)\"").Select(m => m.Groups[1].Value))
            .Concat(["request-id-reused", "graphics-command-overloaded"])
            .Where(code => code is not ("template-install-queued" or "template-removed" or "template-catalog-observed"))
            .Distinct().ToArray();
        Assert.True(codes.Length > 100, $"only {codes.Length} codes found");
        foreach (var code in codes)
        {
            var sentence = GraphicsInstallReasons.Describe(code);
            Assert.False(sentence.StartsWith(code, StringComparison.Ordinal), code);
            Assert.Matches("^[A-Z][a-z ]", sentence);
            Assert.EndsWith(".", sentence);
            if (code.StartsWith("template-json-", StringComparison.Ordinal)) Assert.StartsWith("The design file is damaged", sentence);
        }
    }

    private static string FindRepoFile(string relativePath)
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
        {
            var candidate = Path.Combine(dir.FullName, relativePath);
            if (File.Exists(candidate)) return candidate;
        }
        throw new FileNotFoundException($"Could not locate {relativePath} above {AppContext.BaseDirectory}.");
    }
}
