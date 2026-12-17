using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Pack motion style (#1420 Task 10): which pack's motion style the shell names on a graphic (spec 8.1.1, "Which pack applies").</summary>
public sealed class GraphicsMotionStyleChoiceTests
{
    internal static NativeGraphicsTemplate PackLook(string id, string pack, string packName, string family = "lower-third", string tileName = "") => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = family, Runtime = "declarative", TileName = tileName, ManifestHash = HashOf(id),
        Pack = new() { Id = pack, Name = packName },
        Definition = JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = 1, family, metadata = new { pack } }),
        Animations = new() { In = new() { Type = "fade", DurationMs = 300, Easing = "ease-out" }, Out = new() { Type = "fade", DurationMs = 200, Easing = "ease-in" } } };

    internal static NativeGraphicsTemplate Design(string id, string? metadataPack, string family = "lower-third") => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = family, Runtime = "declarative", ManifestHash = HashOf(id),
        Definition = metadataPack is null ? JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = 1, family })
            : JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = 1, family, metadata = new { pack = metadataPack, generator = "x" } }),
        Animations = new() { In = new() { Type = "fade", DurationMs = 250, Easing = "ease-out" }, Out = new() { Type = "fade", DurationMs = 250, Easing = "ease-in" } } };

    private static string HashOf(string id) => Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(id))).ToLowerInvariant();

    internal static NativeGraphicsTemplate Curated(string id) => new() {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = "lower-third", Runtime = "declarative",
        Definition = JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = 1, family = "lower-third" }) };

    /// <summary>Two packs, each with a lower third and a tile name pair (the show-pack rule counts only packs with a pair).</summary>
    internal static IReadOnlyList<NativeGraphicsTemplate> Catalog() => [
        PackLook("studio-hour-lower-third", "studio-hour", "Studio Hour"),
        PackLook("studio-hour-tile-name", "studio-hour", "Studio Hour", "tile-name", "full"),
        PackLook("studio-hour-tile-name-compact", "studio-hour", "Studio Hour", "tile-name", "compact"),
        PackLook("news-signal-lower-third", "news-signal", "News: Signal"),
        PackLook("news-signal-tile-name", "news-signal", "News: Signal", "tile-name", "full"),
        PackLook("news-signal-tile-name-compact", "news-signal", "News: Signal", "tile-name", "compact"),
        Curated("corporate-lower-third"),
        Design(BlankDesign, null), Design(NewsDesign, "news-signal"), Design(GonePackDesign, "esports-neon"),
    ];

    internal const string BlankDesign = "design-blank-a1b2c3", NewsDesign = "design-news-look-d4e5f6", GonePackDesign = "design-old-look-0a0b0c";

    internal static GraphicsPlaylistRow Row(string id, string kind, string templateId, NativeGraphicsAnimations? motion = null) =>
        new() { Id = id, Kind = kind, Name = id, TemplateId = templateId, TemplateVersion = 1, Motion = motion };

    /// <summary>3 Studio Hour guest rows and 1 News lower third.</summary>
    internal static IReadOnlyList<GraphicsPlaylistRow> StudioHourShow() => [
        Row("guest-a", GraphicsPlaylistRow.Guest, "studio-hour-lower-third"), Row("guest-b", GraphicsPlaylistRow.Guest, "studio-hour-lower-third"),
        Row("guest-c", GraphicsPlaylistRow.Guest, "studio-hour-lower-third"), Row("news", GraphicsPlaylistRow.Title, "news-signal-lower-third")];

    private static NativeGraphicsTemplate Find(string id) => Catalog().Single(t => t.TemplateId == id);

    [Fact]
    public void PackTemplateUsesItsOwnPack()
    {
        Assert.Equal("news-signal", GraphicsMotionStyleChoice.For(Find("news-signal-lower-third"), StudioHourShow(), Catalog()));
        Assert.Equal("studio-hour", GraphicsMotionStyleChoice.For(Find("studio-hour-tile-name"), [], Catalog()));
    }

    [Fact]
    public void DesignFromALookUsesThatLooksPack() =>
        Assert.Equal("news-signal", GraphicsMotionStyleChoice.For(Find(NewsDesign), StudioHourShow(), Catalog()));

    [Fact]
    public void DesignFromALookWhosePackIsNotInstalledFollowsTheShow()
    {
        Assert.Equal("studio-hour", GraphicsMotionStyleChoice.For(Find(GonePackDesign), StudioHourShow(), Catalog()));
        Assert.Null(GraphicsMotionStyleChoice.For(Find(GonePackDesign), [], Catalog()));
    }

    [Fact]
    public void BlankDesignInAStudioHourShowUsesStudioHour() =>
        Assert.Equal("studio-hour", GraphicsMotionStyleChoice.For(Find(BlankDesign), [.. StudioHourShow(), Row("design", GraphicsPlaylistRow.Title, BlankDesign)], Catalog()));

    [Fact]
    public void BlankDesignWithNoShowPackHasNoStyle()
    {
        Assert.Null(GraphicsMotionStyleChoice.For(Find(BlankDesign), [], Catalog()));
        Assert.Null(GraphicsMotionStyleChoice.For(Find(BlankDesign), [Row("corp", GraphicsPlaylistRow.Guest, "corporate-lower-third")], Catalog()));
    }

    [Fact]
    public void CuratedLookHasNoStyle()
    {
        Assert.Null(GraphicsMotionStyleChoice.For(Find("corporate-lower-third"), StudioHourShow(), Catalog()));
        // A compatibility preset neither.
        Assert.Null(GraphicsMotionStyleChoice.For(new() { TemplateId = "compact-solid", TemplateVersion = 1, Runtime = "compatibility" }, StudioHourShow(), Catalog()));
    }

    [Fact]
    public void NeverAPackThatIsNotInTheCatalog()
    {
        // A pack look named by a template the catalog no longer lists (an uninstalled pack) names nothing.
        var orphan = PackLook("worship-glow-lower-third", "worship-glow", "Worship: Glow");
        Assert.Null(GraphicsMotionStyleChoice.For(orphan, StudioHourShow(), Catalog()));
        Assert.Equal("worship-glow", GraphicsMotionStyleChoice.For(orphan, [], [.. Catalog(), orphan]));
    }

    [Fact]
    public void ExplicitRowMotionStillFlattensAndSendsNoStyleEffect()
    {
        // The row picked Slide: the graphic plays whole. The style is still named (the core ignores it under whole).
        var template = Find("studio-hour-lower-third");
        var row = Row("guest-a", GraphicsPlaylistRow.Guest, template.TemplateId, GraphicsBuilder.MotionFor("slide-left", 300));
        var motion = GraphicsBuilder.EffectiveMotion(template, row.Motion, row.MotionSpeed, new());
        Assert.Equal("whole", motion.Layers);
        Assert.Equal("studio-hour", GraphicsMotionStyleChoice.For(template, StudioHourShow(), Catalog()));
        Assert.False(GraphicsMotionStyleChoice.PlaysOwn(motion));
        Assert.True(GraphicsMotionStyleChoice.PlaysOwn(GraphicsBuilder.EffectiveMotion(template, null, null, new())));
    }

    [Fact]
    public void PackNameIsThePacksName()
    {
        Assert.Equal("Studio Hour", GraphicsMotionStyleChoice.PackName("studio-hour", Catalog()));
        Assert.Equal("News: Signal", GraphicsMotionStyleChoice.PackName("news-signal", Catalog()));
        Assert.Null(GraphicsMotionStyleChoice.PackName("esports-neon", Catalog()));
        Assert.Null(GraphicsMotionStyleChoice.PackName(null, Catalog()));
    }

    // ---- T9-c1: a styled revision reports in/out none; that is not a motion change ------------------------------------

    private static readonly NativeGraphicsAnimations Sent = new() { Layers = "own",
        In = new() { Type = "fade", DurationMs = 300, Easing = "ease-out" }, Out = new() { Type = "fade", DurationMs = 200, Easing = "ease-in" } };
    private static readonly NativeGraphicsAnimations StyledReport = new() { Layers = "own" };

    [Fact]
    public void AStyledReportMatchesTheMotionThatWasSent()
    {
        Assert.True(GraphicsMotionStyleChoice.SameMotion(StyledReport, "studio-hour", Sent, "studio-hour"));
        Assert.True(GraphicsMotionStyleChoice.SameMotion(Sent, "studio-hour", Sent, "studio-hour"));   // a pack with no motion block: as sent
        Assert.True(GraphicsMotionStyleChoice.SameMotion(Sent, null, Sent, null));
    }

    [Fact]
    public void AStyleOrSpeedOrLayersChangeIsAMotionChange()
    {
        Assert.False(GraphicsMotionStyleChoice.SameMotion(StyledReport, "studio-hour", Sent, "news-signal"));
        Assert.False(GraphicsMotionStyleChoice.SameMotion(Sent, null, Sent, "studio-hour"));
        Assert.False(GraphicsMotionStyleChoice.SameMotion(StyledReport, "studio-hour", Sent with { Speed = 1.5 }, "studio-hour"));
        Assert.False(GraphicsMotionStyleChoice.SameMotion(StyledReport, "studio-hour", Sent with { Layers = "whole" }, "studio-hour"));
        // No style: in/out none is not what was sent.
        Assert.False(GraphicsMotionStyleChoice.SameMotion(StyledReport, null, Sent, null));
    }

    // ---- the wire ------------------------------------------------------------------------------------------------------

    [Fact]
    public void TheGatewayPassesAMotionStyleIdOrNullAndRefusesAnythingElse()
    {
        var observed = new NativeGraphicsState { SchemaVersion = 1, CoreEpoch = "e", Templates = [new() { TemplateId = "studio-hour-lower-third", TemplateVersion = 1, Runtime = "declarative" }],
            Instances = [new() { InstanceId = "a", TemplateId = "studio-hour-lower-third", TemplateVersion = 1, Revision = 1 }] };
        string Body(string extra, string head) => "{\"schemaVersion\":1,\"requestId\":\"r\",\"clientId\":\"operator\",\"coreEpoch\":\"e\"," + head + extra + "}";
        const string create = "\"instanceId\":\"b\",\"expectedRevision\":1,\"templateId\":\"studio-hour-lower-third\",\"templateVersion\":1,\"scope\":\"global\",";
        const string update = "\"instanceId\":\"a\",\"expectedRevision\":1,\"target\":\"cue\",";
        const string thumbnail = "\"subjectId\":\"row-a\",\"templateId\":\"studio-hour-lower-third\",\"templateVersion\":1,";
        foreach (var (action, head) in new[] { ("graphics.instance.create", create), ("graphics.instance.update", update), ("graphics.template.thumbnail", thumbnail) }) {
            Assert.True(GraphicsCommandRequest.TryBuild(action, Body("\"motionStyle\":\"studio-hour\"", head), observed, out var command, out _, out var error), action + " " + error);
            Assert.Equal("studio-hour", command!.ExtensionData!["graphics"].GetProperty("motionStyle").GetString());
            Assert.True(GraphicsCommandRequest.TryBuild(action, Body("\"motionStyle\":null", head), observed, out _, out _, out error), action + " " + error);
            Assert.False(GraphicsCommandRequest.TryBuild(action, Body("\"motionStyle\":3", head), observed, out _, out _, out error), action);
            Assert.Equal("invalid-motion-style", error);
            Assert.False(GraphicsCommandRequest.TryBuild(action, Body("\"motionStyle\":\"Not An Id\"", head), observed, out _, out _, out error), action);
            Assert.Equal("invalid-motion-style", error);
        }
        // Carry T4-c1: the whole-graphic easings the core accepts pass the gateway too.
        foreach (var easing in new[] { "expo-out", "quint-out", "back-out" })
            Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.update", Body("\"animations\":{\"in\":{\"type\":\"slide\",\"direction\":\"left\",\"durationMs\":300,\"easing\":\"" + easing + "\"}}", update),
                observed, out _, out _, out var easingError), easing + " " + easingError);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.update", Body("\"animations\":{\"in\":{\"type\":\"slide\",\"easing\":\"bounce\"}}", update), observed, out _, out _, out _));
    }

    [Fact]
    public void ARowThumbnailNamesTheStyleOnlyForARowPlayingItsOwnMotion()
    {
        var state = new NativeGraphicsState { SchemaVersion = 1, CoreEpoch = "e", Templates = Catalog() };
        var show = StudioHourShow();
        var document = new GraphicsShowDocument { Playlist = show };
        var own = GraphicsRowThumbnails.RequestFor(show[0], state, document, null)!;
        Assert.Equal("studio-hour", own["motionStyle"]);
        // A row that picked Slide plays whole: the thumbnail request has no animations, so the core would assume own. Send none.
        var whole = GraphicsRowThumbnails.RequestFor(show[0] with { Motion = GraphicsBuilder.MotionFor("slide-left", 300) }, state, document, null)!;
        Assert.False(whole.ContainsKey("motionStyle"));
        Assert.False(GraphicsRowThumbnails.RequestFor(Row("corp", GraphicsPlaylistRow.Title, "corporate-lower-third"), state, document, null)!.ContainsKey("motionStyle"));
        // A blank design in this show takes the show's pack, as its instance does.
        Assert.Equal("studio-hour", GraphicsRowThumbnails.RequestFor(Row("design", GraphicsPlaylistRow.Title, BlankDesign), state, document, null)!["motionStyle"]);
    }

    [Fact]
    public void ThePreviewDraftCarriesTheMotionStyle()
    {
        var draft = new NativeGraphicsDraft("studio-hour-lower-third", 1, JsonSerializer.SerializeToElement(new { name = "Ada" }), new(), new()) { MotionStyle = "studio-hour" };
        var preview = draft.ForPreview();
        Assert.Equal("studio-hour", preview.MotionStyle);
        Assert.Contains("\"motionStyle\":\"studio-hour\"", JsonSerializer.Serialize(preview, new JsonSerializerOptions(JsonSerializerDefaults.Web)));
        // The draft itself never stores it (a saved cue keeps its shape); a preview without a style has no key.
        Assert.DoesNotContain("otionStyle", JsonSerializer.Serialize(draft, new JsonSerializerOptions(JsonSerializerDefaults.Web)));
        Assert.DoesNotContain("otionStyle", JsonSerializer.Serialize((draft with { MotionStyle = null }).ForPreview(), new JsonSerializerOptions(JsonSerializerDefaults.Web)));
    }

    [Fact]
    public void TheSessionPreviewNamesTheDraftsStyleFromTheShow()
    {
        var state = new NativeGraphicsState { SchemaVersion = 1, CoreEpoch = "e", Templates = Catalog() };
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Accepted = true }), () => state) { ShowRows = StudioHourShow };
        session.Observe(state);
        session.Browse(Find(BlankDesign));
        Assert.Equal("studio-hour", session.Preview!.MotionStyle);
        session.ShowRows = () => [];
        Assert.Null(session.Preview!.MotionStyle);
        session.Browse(Find("news-signal-lower-third"));
        Assert.Equal("news-signal", session.Preview!.MotionStyle);
    }

    /// <summary>Carry T1-cv1: the shell's template edits keep a layer's <c>role</c> (the editor works on the JSON tree and has no key allow-list).</summary>
    [Fact]
    public void DesignerEditsKeepALayersRole()
    {
        var manifest = """
            {"schemaVersion":1,"templateId":"design-roles-a1b2c3","templateVersion":1,"name":"Roles","family":"lower-third",
             "canvas":{"width":1920,"height":1080},"bounds":{"width":800,"height":120},
             "fields":[{"id":"name","type":"string","default":"Ada","maxLength":64}],
             "layers":[{"id":"plate","type":"rect","role":"plate","x":0,"y":0,"width":800,"height":120,"fill":"#102030FF"},
                       {"id":"name","type":"text","role":"primary","x":20,"y":20,"width":700,"height":60,"text":{"field":"name"}}]}
            """;
        var scratch = NativeGraphicsScratch.From(JsonDocument.Parse(manifest).RootElement);
        var labelled = GraphicsTemplateEditor.SetLabel(scratch, "name", "Guest name");
        using var edited = JsonDocument.Parse(labelled.Manifest);
        var layers = edited.RootElement.GetProperty("layers");
        Assert.Equal("plate", layers[0].GetProperty("role").GetString());
        Assert.Equal("primary", layers[1].GetProperty("role").GetString());
    }

    [Fact]
    public void ThePreparingRefusalIsATransientThumbnailReason() =>
        Assert.Contains(GraphicsMotionStyleChoice.PreparingReason, GraphicsRowThumbnails.TransientReasons);

    /// <summary>Review ruling T10-honest: the sentence says exactly what the thumbnail retry does (1, 4, 16 s, then parked).</summary>
    [Fact]
    public void ThePreparingSentenceSaysExactlyWhenItIsAskedAgain()
    {
        Assert.Equal("The graphic's pack motion is still being prepared. The picture is asked for again after 1, 4 and 16 seconds, " +
            "then not again until the row changes, the graphics engine restarts or its library is ready again.",
            GraphicsCoreReasons.Describe(GraphicsMotionStyleChoice.PreparingReason));
        Assert.Equal([TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(4), TimeSpan.FromSeconds(16)], GraphicsRowThumbnails.TransientBackoff);
        Assert.DoesNotContain("by itself", GraphicsCoreReasons.Describe(GraphicsMotionStyleChoice.PreparingReason));
    }

    /// <summary>Review fix round 1: the Designer reads Preview several times per pointer move. The pack style is resolved once per input
    /// change, never per read, and a scratch edit (a drag) does not resolve it again.</summary>
    [Fact]
    public void ReadingThePreviewRepeatedlyResolvesTheStyleOnce()
    {
        var state = new NativeGraphicsState { SchemaVersion = 1, CoreEpoch = "e", Templates = Catalog() };
        IReadOnlyList<GraphicsPlaylistRow> show = StudioHourShow();
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Accepted = true }), () => state) { ShowRows = () => show };
        session.Observe(state);
        session.Browse(Find(BlankDesign));
        for (var i = 0; i < 20; i++) Assert.Equal("studio-hour", session.Preview!.MotionStyle);
        Assert.Equal(1, session.MotionStyleResolutions);
        // A Designer edit makes a new scratch on every pointer move: the style is still not resolved again.
        session.Edit(session.Draft! with { Scratch = NativeGraphicsScratch.From(JsonSerializer.SerializeToElement(new { templateId = BlankDesign, templateVersion = 1, moved = 1 })) });
        for (var i = 0; i < 5; i++) Assert.Equal("studio-hour", session.Preview!.MotionStyle);
        Assert.Equal(1, session.MotionStyleResolutions);
        // A new show is a new input: resolved once more.
        show = [];
        Assert.Null(session.Preview!.MotionStyle);
        Assert.Null(session.Preview!.MotionStyle);
        Assert.Equal(2, session.MotionStyleResolutions);
    }

    /// <summary>Review minor: a design whose full catalog row has not arrived names nothing (its metadata.pack is unknown), never the show's pack.</summary>
    [Fact]
    public void ASummaryOnlyDesignRowNamesNoStyleInThePreview()
    {
        var summary = Find(NewsDesign) with { SummaryOnly = true };
        var state = new NativeGraphicsState { SchemaVersion = 1, CoreEpoch = "e", Templates = [.. Catalog().Where(t => t.TemplateId != NewsDesign), summary] };
        var session = new GraphicsWorkspaceSession((_, _, _) => Task.FromResult(new NativeGraphicsOperationResult { Accepted = true }), () => state) { ShowRows = StudioHourShow };
        session.Observe(state);
        session.Browse(Find(NewsDesign));
        Assert.Null(session.Preview!.MotionStyle);
    }

    [Fact]
    public void BackOutExpoOutAndQuintOutAreValidWholeGraphicEasings()
    {
        foreach (var easing in new[] { "expo-out", "quint-out" })
            Assert.True(GraphicsPlaylistRow.ValidTransition(new() { Type = "fade", Easing = easing, DurationMs = 300 }), easing);
        Assert.True(GraphicsPlaylistRow.ValidTransition(new() { Type = "slide", Easing = "back-out", DurationMs = 300 }));
        // back-out overshoots 1: only a slide may use it (the core's rule).
        Assert.False(GraphicsPlaylistRow.ValidTransition(new() { Type = "fade", Easing = "back-out", DurationMs = 300 }));
        Assert.False(GraphicsPlaylistRow.ValidTransition(new() { Type = "fade", Easing = "bounce", DurationMs = 300 }));
    }

    [Fact]
    public void PackFadeIsTheBuildersPackFade()
    {
        Assert.Equal(new NativeGraphicsTransition { Type = "fade", DurationMs = 300, Easing = "ease-out" }, GraphicsBuilder.PackFade.In);
        Assert.Equal(new NativeGraphicsTransition { Type = "fade", DurationMs = 200, Easing = "ease-in" }, GraphicsBuilder.PackFade.Out);
    }

    [Fact]
    public void ADraftLayoutReportsEachLayersRole()
    {
        var node = JsonSerializer.Deserialize<NativeGraphicsNodeGeometry>("""{"id":"name","role":"primary","roleInferred":true}""", new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        Assert.Equal("primary", node.Role);
        Assert.True(node.RoleInferred);
        // A core that predates roles: no role.
        var old = JsonSerializer.Deserialize<NativeGraphicsNodeGeometry>("""{"id":"name"}""", new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        Assert.Equal("", old.Role);
        Assert.False(old.RoleInferred);
    }

    [Fact]
    public void AnInstanceReportsItsMotionStyles()
    {
        var instance = JsonSerializer.Deserialize<NativeGraphicsInstance>("""
            {"instanceId":"a","motionStyle":"studio-hour","cueMotionStyle":"studio-hour","programMotionStyle":null,"motionStylePending":true,"motionStyleWarning":"motion-style-slow"}
            """, new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        Assert.Equal("studio-hour", instance.MotionStyle);
        Assert.Equal("studio-hour", instance.CueMotionStyle);
        Assert.Null(instance.ProgramMotionStyle);
        Assert.True(instance.MotionStylePending);
        Assert.Equal("motion-style-slow", instance.MotionStyleWarning);
        // Unset fields stay off the wire (the state vectors are byte-identical).
        var plain = JsonSerializer.Serialize(new NativeGraphicsInstance { InstanceId = "b" }, new JsonSerializerOptions(JsonSerializerDefaults.Web));
        Assert.DoesNotContain("otionStyle", plain);
    }
}
