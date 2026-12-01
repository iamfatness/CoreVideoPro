using System.Reflection;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>P1 Studio graphics rail, task 2: one graphics vocabulary. Every operator-facing
/// graphics verb and header lives in <see cref="GraphicsOperateWords"/>; the retired words
/// never reappear there.</summary>
public sealed class GraphicsOperateWordsTests
{
    [Fact]
    public void WordsMatchTheSpecVocabulary()
    {
        Assert.Equal("Cue", GraphicsOperateWords.Cue);
        Assert.Equal("Remove cue", GraphicsOperateWords.RemoveCue);
        Assert.Equal("Show", GraphicsOperateWords.Show);
        Assert.Equal("Hide", GraphicsOperateWords.Hide);
        Assert.Equal("Update", GraphicsOperateWords.Update);
        Assert.Equal("Update on air", GraphicsOperateWords.UpdateOnAir);
        Assert.Equal("Hide all…", GraphicsOperateWords.ClearAll);
        Assert.Equal("Hide all graphics?", GraphicsOperateWords.ClearAllTitle);
        Assert.Equal("Hide all", GraphicsOperateWords.ClearAllConfirm);

        Assert.Equal("ON AIR", GraphicsOperateWords.OnAirHeader);
        Assert.Equal("SHOW GRAPHICS", GraphicsOperateWords.ShowGraphicsHeader);
        Assert.Equal("SHOT LAYOUTS", GraphicsOperateWords.ShotLayoutsHeader);
        Assert.Equal("EDIT", GraphicsOperateWords.EditHeader);

        Assert.Equal("Cue and Take", GraphicsOperateWords.CueAndTake);
        Assert.Equal("Take", GraphicsOperateWords.Take);

        Assert.Equal("edits not on air", GraphicsOperateWords.EditsNotOnAir);
        Assert.Equal("will replace Show", GraphicsOperateWords.WillReplace("Show"));
        Assert.Equal("will replace Cue", GraphicsOperateWords.WillReplace("Cue"));
    }

    [Fact]
    public void RetiredWordsAppearInNoVocabularyField()
    {
        string[] retired = ["Check Take", "Play In", "To Preview", "Play Out", "Clear cue"];
        var values = typeof(GraphicsOperateWords)
            .GetFields(BindingFlags.Public | BindingFlags.Static)
            .Where(f => f.FieldType == typeof(string))
            .Select(f => (string)f.GetRawConstantValue()!)
            .ToArray();

        Assert.NotEmpty(values);
        foreach (var word in retired)
            Assert.DoesNotContain(values, value => value.Contains(word, StringComparison.Ordinal));
    }
}
