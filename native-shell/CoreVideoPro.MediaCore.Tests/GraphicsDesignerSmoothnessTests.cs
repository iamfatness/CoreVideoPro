using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>perf/designer-handles: the canvas outline policy (OBS pattern 5), one undo step per gesture and per typed
/// word or pause (pattern 7), and live typed previews that leave the draft alone.</summary>
public sealed class GraphicsDesignerSmoothnessTests
{
    private static JsonElement Document => JsonDocument.Parse("""
    {"schemaVersion":1,"templateId":"card","templateVersion":1,"name":"Card","family":"title","canvas":{"width":1920,"height":1080},"bounds":{"width":640,"height":200},"fields":[{"id":"name","type":"string","default":"Ada","required":true}],"layers":[{"id":"plate","type":"rect","x":0,"y":0,"width":640,"height":200,"fill":"#102030"},{"id":"caption","type":"text","text":"Live","fontSize":30,"color":"#FFFFFF","x":20,"y":120,"width":400,"height":40},{"id":"heading","type":"text","text":{"field":"name"},"fontSize":42,"color":"#FFFFFF","x":20,"y":20,"width":600,"height":100}],"animations":{"in":{"type":"none"},"out":{"type":"none"}}}
    """).RootElement.Clone();
    private static NativeGraphicsState State()
    {
        var doc = Document;
        return new() { SchemaVersion = 1, CoreEpoch = "test-core", Templates = [new() { TemplateId = "card", TemplateVersion = 1, Runtime = "declarative", Family = "title", Definition = doc,
            ManifestHash = NativeGraphicsScratch.From(doc).Hash, Fields = [new() { Id = "name", Type = "string", Default = JsonSerializer.SerializeToElement("Ada"), Required = true }] }],
            Instances = [new() { InstanceId = "featured", TemplateId = "card", TemplateVersion = 1, ProgramTemplateVersion = 1, Revision = 3, Fields = new() { Name = "Ada" } }] };
    }
    private static GraphicsWorkspaceSession Session()
    {
        var state = State();
        var session = new GraphicsWorkspaceSession((_, _, _) => throw new InvalidOperationException("no commands"), () => state);
        session.Observe(state); session.Select("featured");
        return session;
    }
    private static double Local(GraphicsWorkspaceSession session, string id, string property) => GraphicsTemplateEditor.Layer(session.TemplateDocument!, id).GetProperty(property).GetDouble();

    // ---- handle policy ----------------------------------------------------------------------
    [Fact]
    public void ANewLayoutIsAdoptedOnlyOnceThePixelsShowTheNewestRevisionAndNoGestureRuns()
    {
        Assert.True(GraphicsHandleHold.ShouldAdopt(hasReference: false, inGesture: true, requestedRevision: 9, displayedRevision: 1)); // nothing to predict from yet
        Assert.False(GraphicsHandleHold.ShouldAdopt(true, inGesture: true, 5, 5));   // mid-drag: the outline is the pointer's
        Assert.False(GraphicsHandleHold.ShouldAdopt(true, false, 7, 6));             // released, final frame not on screen yet: hold
        Assert.True(GraphicsHandleHold.ShouldAdopt(true, false, 7, 7));              // final frame displayed: switch to native layout
        Assert.True(GraphicsHandleHold.ShouldAdopt(true, false, -1, -1));            // a surface that reports no preview never holds
        Assert.True(GraphicsHandleHold.PixelsBehind(7, 6));
        Assert.False(GraphicsHandleHold.PixelsBehind(7, 8));
    }

    [Fact]
    public void ThePredictedOutlineIsTheReferenceMovedByTheDraftsOwnChange()
    {
        var reference = new GraphicsRect(100, 50, 200, 40);
        var box = new GraphicsLayerBox(20, 10, 200, 40);
        Assert.Equal(reference, GraphicsHandleHold.Predict(reference, box, box, 1));
        Assert.Equal(new GraphicsRect(130, 45, 200, 40), GraphicsHandleHold.Predict(reference, box, box with { X = 50, Y = 5 }, 1));
        Assert.Equal(new GraphicsRect(160, 40, 220, 60), GraphicsHandleHold.Predict(reference, box, new(50, 5, 210, 50), 2));
        Assert.Equal(0, GraphicsHandleHold.Predict(reference, box, box with { Width = -500 }, 1).Width); // never negative
    }

    [Fact]
    public void ReleasingADragHoldsTheFinalPositionAndALateOlderFrameNeverMovesItBack()
    {
        // The canvas's sequence: reference adopted at press; a drag edits x 20 -> 80 over revisions 2..5; the pixels
        // trail; a late frame for revision 3 arrives after release; then the final frame. The outline (Predict from
        // the unchanged reference) stays at the final x until the final frame, and is never at an older x.
        var session = Session();
        var referenceDocument = session.TemplateDocument!; var referenceBox = new GraphicsLayerBox(20, 120, 400, 40);
        var referenceRect = new GraphicsRect(20, 120, 400, 40);
        long requested = 1, displayed = 1;
        session.BeginGesture();
        foreach (var x in new[] { 40d, 60d, 70d, 80d }) { session.SetLayerNumbers("caption", new Dictionary<string, double> { ["x"] = x }); ++requested; }
        session.EndGesture();
        var final = new GraphicsLayerBox(Local(session, "caption", "x"), 120, 400, 40);
        foreach (var lateFrame in new long[] { 3, 2 }) {
            displayed = Math.Max(displayed, lateFrame); // the editor accepts forward progress only
            Assert.False(GraphicsHandleHold.ShouldAdopt(true, false, requested, displayed));
            Assert.Equal(80, GraphicsHandleHold.Predict(referenceRect, referenceBox, final, 1).X);
        }
        displayed = requested;
        Assert.True(GraphicsHandleHold.ShouldAdopt(true, false, requested, displayed));
        Assert.NotSame(referenceDocument, session.TemplateDocument);
    }

    // ---- undo per gesture -----------------------------------------------------------------
    [Fact]
    public void A240MoveCanvasDragIsOneUndoStepThatRestoresThePreDragPosition()
    {
        var session = Session();
        session.SetLayerNumbers("plate", new Dictionary<string, double> { ["x"] = 5 }); // an earlier, separate edit
        session.BeginGesture();
        for (var i = 1; i <= 240; ++i) session.SetLayerNumbers("caption", new Dictionary<string, double> { ["x"] = 20 + i % 90, ["y"] = 120 + i % 7 });
        session.EndGesture();
        Assert.NotEqual(20, Local(session, "caption", "x"));
        session.Undo();
        Assert.Equal(20, Local(session, "caption", "x")); Assert.Equal(120, Local(session, "caption", "y"));
        Assert.Equal(5, Local(session, "plate", "x")); // the earlier edit is a step of its own
        session.Undo();
        Assert.Equal(0, Local(session, "plate", "x"));
        Assert.False(session.CanUndo);
    }

    [Fact]
    public void AHeldArrowKeyNudgeBurstAndAWholeGraphicDragAreOneUndoStepEach()
    {
        var session = Session();
        session.BeginGesture();
        for (var i = 1; i <= 30; ++i) session.SetLayerNumbers("caption", new Dictionary<string, double> { ["x"] = 20 + i });
        session.EndGesture();
        var placement = session.Draft!.Placement ?? new NativeGraphicsPlacement();
        session.BeginGesture();
        for (var i = 1; i <= 50; ++i) session.SetPlacement(placement with { X = placement.X + i, Y = placement.Y - i });
        session.EndGesture();
        Assert.Equal(50, Local(session, "caption", "x"));
        session.Undo();
        Assert.Equal(placement.X, (session.Draft.Placement ?? new NativeGraphicsPlacement()).X);
        Assert.Equal(50, Local(session, "caption", "x"));
        session.Undo();
        Assert.Equal(20, Local(session, "caption", "x"));
        Assert.False(session.CanUndo);
    }

    [Fact]
    public void EscapeDuringABurstRestoresTheStateBeforeItWithoutAnUndoStep()
    {
        var session = Session();
        session.BeginGesture();
        for (var i = 1; i <= 10; ++i) session.SetLayerNumbers("caption", new Dictionary<string, double> { ["x"] = 20 + i });
        session.CancelGesture();
        Assert.Equal(20, Local(session, "caption", "x"));
        Assert.False(session.CanUndo);
    }

    [Fact]
    public void TwoRowsSharingALookCompareAgainstTheirOwnSavedGraphicAndKeepSeparateEdits()
    {
        var session = Session();
        var template = Assert.Single(session.State!.Templates);
        GraphicsPlaylistRow Row(string id, double y) => new() {
            Id = id, TemplateId = template.TemplateId, TemplateVersion = template.TemplateVersion, Placement = new() { Y = y },
            Fields = new Dictionary<string, JsonElement> { ["name"] = JsonSerializer.SerializeToElement(id) }
        };
        var first = Row("first", -42);
        var second = Row("second", -90);
        session.BrowseRow(template, first);
        Assert.False(session.CanUndo);
        session.SelectLayer("caption");
        session.SetLayerNumbers("caption", new Dictionary<string, double> { ["width"] = 700 });
        var firstEdit = session.Draft;
        Assert.NotNull(firstEdit!.Scratch);
        session.SetCompare(true);
        Assert.Null(session.Preview!.Scratch);
        Assert.Equal("first", session.Preview.Fields.GetProperty("name").GetString());
        Assert.Equal(first.Placement, session.Preview.Placement);
        Assert.Same(firstEdit, session.Draft);

        session.BrowseRow(template, second);
        Assert.False(session.CompareOriginal);
        Assert.False(session.CanUndo);
        Assert.Null(session.Draft!.Scratch);
        Assert.Equal("second", session.Preview!.Fields.GetProperty("name").GetString());
        Assert.Equal(second.Placement, session.Preview.Placement);
        session.Browse(template);
        Assert.Null(session.Draft!.Scratch);
        Assert.Equal("Ada", session.Preview!.Fields.GetProperty("name").GetString());

        session.BrowseRow(template, first);
        Assert.Same(firstEdit, session.Draft);
        Assert.Equal("caption", session.SelectedLayerId);
        Assert.True(session.CanUndo);
        session.Undo();
        Assert.Null(session.Draft!.Scratch);
        Assert.False(session.CanUndo);
        session.BrowseRow(template, Row("first", -120));
        Assert.Equal(-120, session.Preview!.Placement!.Y);
        Assert.False(session.CanUndo);
    }

    [Fact]
    public void QuestionSamplesUseWaitingCopyAndKeepTheCurrentQuestionAndOriginalSeparate()
    {
        var session = Session(); // Any request to the production command path fails this test.
        var template = Assert.Single(session.State!.Templates);
        var queue = new GraphicsQuestionQueue {
            CurrentId = "on-row",
            Items = [
                new() { Id = "on-row", Text = new string('x', 100), Asker = "Current" },
                new() { Id = "past", Text = new string('x', 99), Answered = true },
                new() { Id = "short", Text = "When?" },
                new() { Id = "waiting", Text = "How will this work in practice?", Asker = "Jordan" }
            ]
        };
        var row = new GraphicsPlaylistRow { Id = "qa", TemplateId = template.TemplateId, TemplateVersion = template.TemplateVersion,
            Feed = GraphicsPlaylistRow.QuestionFeed, Questions = queue, Fields = new Dictionary<string, JsonElement> {
                ["name"] = JsonSerializer.SerializeToElement("Original question?"), ["title"] = JsonSerializer.SerializeToElement("from Ada"),
                ["accent"] = JsonSerializer.SerializeToElement("#778899") } };
        session.BrowseRow(template, row);
        session.SetField("name", JsonSerializer.SerializeToElement("Edited question?"));
        var edited = session.Draft;
        string Field(string name) => session.Preview!.Fields.GetProperty(name).GetString()!;
        var copies = session.QuestionFitCopies();
        Assert.Equal(["Original question?", "When?", "How will this work in practice?"], copies.Select(c => c.Text));
        Assert.True(session.PreviewQueueCopy(copies[1]));
        Assert.Equal("When?", Field("name"));
        Assert.Empty(Field("title"));
        Assert.Same(edited, session.Draft);
        Assert.Equal("on-row", queue.CurrentId);
        Assert.False(session.PreviewQueueCopy(new("Not on the row or in its queue", "")));
        session.SetPreviewSample(GraphicsPreviewSamples.WaitingQuestion);
        Assert.True(session.HasWaitingSample);
        Assert.Equal("How will this work in practice?", Field("name"));
        Assert.Equal("from Jordan", Field("title"));
        Assert.Equal("#778899", Field("accent"));

        session.SetPreviewSample(GraphicsPreviewSamples.NoAttribution);
        Assert.Equal("Edited question?", Field("name"));
        Assert.Empty(Field("title"));
        session.SetCompare(true);
        Assert.Equal("Original question?", Field("name"));
        Assert.Empty(Field("title"));
        session.SetPreviewSample("current");
        Assert.Equal("from Ada", Field("title"));
        session.SetCompare(false);
        Assert.Same(edited, session.Draft);
        Assert.Equal("Edited question?", Field("name"));
        Assert.Equal("on-row", row.Questions!.CurrentId);
        Assert.Equal(2, row.Questions.Waiting.Count);

        session.RefreshQuestionSamples(row, showFeed: true, offered: new("An OHG question?", "from Morgan"));
        session.SetPreviewSample(GraphicsPreviewSamples.WaitingQuestion);
        Assert.Equal("An OHG question?", Field("name"));
        Assert.Equal("from Morgan", Field("title"));
        session.RefreshQuestionSamples(row, showFeed: true); // a linked show has no offer, even though a local queue is saved
        Assert.False(session.HasWaitingSample);
        Assert.Equal("current", session.PreviewSample);
        session.RefreshQuestionSamples(row);

        session.SetPreviewSample(GraphicsPreviewSamples.WaitingQuestion);
        session.RefreshQuestionSamples(row with { Questions = queue with { Items = [queue.Current!] } });
        Assert.False(session.HasWaitingSample);
        Assert.Equal("current", session.PreviewSample);
        session.SetPreviewSample(GraphicsPreviewSamples.WaitingQuestion);
        Assert.Equal("current", session.PreviewSample);
        session.Undo();
        Assert.False(session.CanUndo);
        Assert.Equal("Original question?", Field("name"));
        session.Browse(template);
        Assert.False(session.HasQuestionSamples);
        session.SetPreviewSample(GraphicsPreviewSamples.NoAttribution);
        Assert.Equal("current", session.PreviewSample);
    }

    // ---- typing -----------------------------------------------------------------------------
    [Theory]
    [InlineData("Hell", "Hello", false)]
    [InlineData("Hello", "Hello ", true)]
    [InlineData("Hello ", "Hello  ", false)]  // a second space does not end another word
    [InlineData("Hello w", "Hello ", false)]  // deleting back to a space is not typing a word
    [InlineData("", " ", true)]
    [InlineData("Line", "Line\n", true)]
    [InlineData(null, "A", false)]
    public void AWordEndsWhenASpaceOrLineBreakIsTypedAfterText(string? before, string after, bool ends) =>
        Assert.Equal(ends, GraphicsTypingUndo.EndsWord(before, after));

    [Fact]
    public void ATypedPreviewShowsTheTextWithoutEditingTheDraftOrTheUndoHistory()
    {
        var session = Session(); var draft = session.Draft; var events = 0;
        session.Changed += (_, _) => ++events; session.PreviewChanged += (_, _) => ++events;
        var preview = session.PreviewWithTemplateEdit(s => GraphicsDesignerModel.SetShows(s, "caption", null, "Typed live"));
        Assert.NotNull(preview?.Scratch);
        Assert.Equal("Typed live", GraphicsTemplateEditor.Layer(preview!.Scratch!, "caption").GetProperty("text").GetString());
        Assert.Same(draft, session.Draft); Assert.False(session.CanUndo); Assert.Equal(0, events);
        // The commit is the ordinary template edit: one undo step for the whole typed text.
        session.EditTemplateSynced(s => GraphicsDesignerModel.SetShows(s, "caption", null, "Typed live"));
        Assert.Equal(preview.Scratch!.Hash, session.Draft!.Scratch!.Hash);
        session.Undo();
        Assert.Equal("Live", GraphicsTemplateEditor.Layer(session.TemplateDocument!, "caption").GetProperty("text").GetString());
    }

    [Fact]
    public void ATypedPreviewTheCommitWouldRefuseIsNotShown()
    {
        var session = Session();
        // Fixed text on the only layer that shows the required "name" variable is refused at commit; it is not previewed either.
        Assert.Null(session.PreviewWithTemplateEdit(s => GraphicsDesignerModel.SetShows(s, "heading", null, "Typed")));
        session.SetCompare(true);
        Assert.Null(session.PreviewWithTemplateEdit(s => GraphicsDesignerModel.SetShows(s, "caption", null, "Typed"))); // Compare shows the original
    }

    [Fact]
    public void APendingEditKnowsWhichCommitItHolds()
    {
        var pending = new GraphicsPendingEdit(); Func<bool> mine = () => true, other = () => true;
        pending.Track("caption", mine);
        Assert.True(pending.IsTracking(mine)); Assert.False(pending.IsTracking(other));
        Assert.True(pending.Flush()); Assert.False(pending.IsTracking(mine));
    }
}
