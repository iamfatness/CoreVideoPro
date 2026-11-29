using CoreVideoPro.Control;
using Xunit;

namespace CoreVideoPro.Control.Tests;

public sealed class EditLinkTests
{
    private const string BadShape = "Edit link must look like edit://<source|scene|graphic-row|design|audio>/<id>.";
    private const string NoId = "Edit link has no id.";

    [Fact]
    public void SegmentsMatchTheSpec()
    {
        Assert.Equal("source", EditLink.Segment(EditTargetKind.Source));
        Assert.Equal("scene", EditLink.Segment(EditTargetKind.Scene));
        Assert.Equal("graphic-row", EditLink.Segment(EditTargetKind.GraphicRow));
        Assert.Equal("design", EditLink.Segment(EditTargetKind.Design));
        Assert.Equal("audio", EditLink.Segment(EditTargetKind.Audio));
    }

    [Fact]
    public void RoundTripsEveryKindIncludingColonsAndSlashesInIds()
    {
        foreach (var kind in Enum.GetValues<EditTargetKind>())
        foreach (var id in new[] { "capture:screen:a/b", "zoom:16778240", "custom-3" })
        {
            var link = new EditLink(kind, id);
            Assert.True(EditLink.TryParse(link.Format(), out var parsed, out var error), error);
            Assert.Equal(link, parsed);
        }
    }

    [Fact]
    public void AcceptsUnescapedColonIds()
    {
        Assert.True(EditLink.TryParse("edit://source/zoom:123", out var link, out _));
        Assert.Equal(new EditLink(EditTargetKind.Source, "zoom:123"), link);
    }

    [Theory]
    [InlineData("http://source/x", BadShape)]
    [InlineData("edit://clip/x", BadShape)]
    [InlineData("edit://Source/x", BadShape)]
    [InlineData("edit://scene/", NoId)]
    [InlineData("edit://scene/%20", NoId)]
    public void RejectsWrongSchemeUnknownKindUpperCaseKindAndEmptyId(string text, string expected)
    {
        Assert.False(EditLink.TryParse(text, out var link, out var error));
        Assert.Null(link);
        Assert.Equal(expected, error);
    }

    [Fact]
    public void TooLongLinkIsRefused()
    {
        var text = "edit://source/" + new string('a', EditLink.MaxLinkLength);
        Assert.False(EditLink.TryParse(text, out var link, out var error));
        Assert.Null(link);
        Assert.Equal(BadShape, error);
    }

    [Fact]
    public void TooLongDecodedIdIsRefused()
    {
        Assert.True(EditLink.TryParse("edit://source/" + new string('a', EditLink.MaxIdLength), out _, out _));
        Assert.False(EditLink.TryParse("edit://source/" + new string('a', EditLink.MaxIdLength + 1), out var link, out var error));
        Assert.Null(link);
        Assert.Equal(BadShape, error);
        // Escaped form stays under the link cap but decodes past the id cap.
        Assert.False(EditLink.TryParse("edit://source/" + string.Concat(Enumerable.Repeat("%61", 257)), out _, out error));
        Assert.Equal(BadShape, error);
    }
}
