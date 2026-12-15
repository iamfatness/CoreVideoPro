using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsTemplateEditorMotionTests
{
    private static NativeGraphicsScratch Seed(string id = "design-test-a1b2c3") =>
        NativeGraphicsScratch.From(JsonSerializer.SerializeToElement(GraphicsDesignSeeds.Manifest("lower-third", id, 1, "Motion fixture")));

    [Fact]
    public void SettingInRecomputesEveryMirroredOut()
    {
        var scratch = GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", new("wipe", 0, 350, Direction: "left"));
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "name-label", "in", new("rise", 200, 300, Distance: 24));
        Assert.Equal(new GraphicsLayerMotion("wipe", 150, 350, "ease-in", "left"), GraphicsTemplateEditor.LayerMotion(scratch, "plate", "out"));
        Assert.Equal(new GraphicsLayerMotion("rise", 0, 300, "ease-in", Distance: 24), GraphicsTemplateEditor.LayerMotion(scratch, "name-label", "out"));
        Assert.Equal(500, GraphicsMotionModel.Total(scratch, "in"));
        Assert.Equal(500, GraphicsMotionModel.Total(scratch, "out"));
        Assert.Throws<InvalidOperationException>(() => GraphicsTemplateEditor.SetLayerMotion(scratch, "plate", "out", null));
        scratch = GraphicsTemplateEditor.SetOutMirrorsIn(scratch, false);
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "plate", "out", null);
        Assert.Null(GraphicsTemplateEditor.LayerMotion(scratch, "plate", "out"));
    }

    [Fact]
    public void PresetsAndFollowersUsePaintOrderAndTheSpecifiedTiming()
    {
        var scratch = GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", new("wipe", 0, 350, Direction: "left"));
        var bars = GraphicsMotionModel.Bars(scratch, "in");
        Assert.Equal(new[] { "plate", "accent", "name-label", "title-label" }, bars.Select(bar => bar.LayerId));
        Assert.Equal("Wipe from left", bars[0].Caption);
        Assert.Equal("With the graphic · Fade", bars[1].Caption);
        Assert.True(bars[1].Follows);
        var preset = GraphicsTemplateEditor.ApplyMotionPreset(scratch, "bar-first");
        Assert.Equal(new[] { 0d, 0d, 200d, 300d }, GraphicsMotionModel.Bars(preset, "in").Select(bar => bar.StartMs));
        Assert.Equal(250, GraphicsTemplateEditor.GraphicMotion(preset).Out.DurationMs);
        var build = GraphicsTemplateEditor.ApplyMotionPreset(scratch, "build-left-to-right");
        Assert.Equal(new[] { 0d, 120d, 240d, 360d }, GraphicsMotionModel.Bars(build, "in").Select(bar => bar.StartMs));
        var fade = GraphicsTemplateEditor.ApplyMotionPreset(scratch, "everything-fades");
        Assert.All(GraphicsMotionModel.Bars(fade, "in"), bar => Assert.Equal(("fade", 0d, 250d), (bar.Type, bar.StartMs, bar.DurationMs)));
    }

    [Fact]
    public void MotionLimitsAndDragGrid()
    {
        Assert.Equal("Motion must finish within 3.0 s (starts at + takes).", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", new("fade", 2800, 300))).Message);
        Assert.Equal("Takes must be at least 0.05 s.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", new("fade", 0, 40))).Message);
        Assert.Equal((200d, 300d), GraphicsMotionModel.Drag(180, 300, "body", 22, false));
        Assert.Equal((210d, 290d), GraphicsMotionModel.Drag(200, 300, "start", 12, true));
        Assert.Equal((2700d, 300d), GraphicsMotionModel.Drag(2600, 300, "body", 400, false));
        Assert.Equal((0d, 50d), GraphicsMotionModel.Drag(0, 300, "end", -400, false));
        Assert.Equal(.2, GraphicsMotionModel.ParseSeconds("0.20 s"));
        Assert.Throws<InvalidDataException>(() => GraphicsMotionModel.ParseSeconds("soon"));
    }

    [Fact]
    public void EditorMotionOutputMatchesTheNativeFixture()
    {
        var scratch = GraphicsTemplateEditor.ApplyMotionPreset(Seed("design-fixture-motion"), "bar-first");
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "accent", "in", new("grow", 0, 300, Direction: "down"));
        scratch = GraphicsTemplateEditor.AddLayer(scratch, "shape").Scratch;
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "shape-1", "in", new("pop", 400, 200, "linear"));
        scratch = GraphicsTemplateEditor.AddLayer(scratch, "shape").Scratch;
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "shape-2", "in", new("cut", 450, 0));
        scratch = GraphicsTemplateEditor.AddLayer(scratch, "text").Scratch;
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "text-1", "in", new("fade", 100, 250));
        scratch = GraphicsTemplateEditor.Group(scratch, "title-label").Scratch;
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "group-1", "in", new("slide", 0, 400, "ease-in-out", "left", FromEdge: true));
        // Task 14: a push, a focus pull, an overshoot and an explicit role, in the shape the Designer writes.
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "plate", "in", GraphicsMotionModel.DefaultFor("push"));
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "name-label", "in", GraphicsMotionModel.DefaultFor("focus") with { StartMs = 200 });
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "accent", "in", new("grow", 0, 300, "back-out", "down", Overshoot: 0.25));
        scratch = GraphicsTemplateEditor.SetLayerRole(scratch, "accent", "accent");

        var root = new DirectoryInfo(AppContext.BaseDirectory);
        while (root is not null && !File.Exists(Path.Combine(root.FullName, "native", "CMakeLists.txt"))) root = root.Parent;
        Assert.NotNull(root);
        var fixture = Path.Combine(root.FullName, "native", "tests", "fixtures", "graphics-editor", "designer-motion.json");
        if (Environment.GetEnvironmentVariable("UPDATE_GRAPHICS_FIXTURES") == "1")
            File.WriteAllText(fixture, JsonNode.Parse(scratch.Manifest)!.ToJsonString(new() { WriteIndented = true }) + Environment.NewLine);
        Assert.True(JsonNode.DeepEquals(JsonNode.Parse(File.ReadAllText(fixture)), JsonNode.Parse(scratch.Manifest)));
    }

    private static JsonNode LayerJson(NativeGraphicsScratch scratch, string id) =>
        JsonNode.Parse(GraphicsTemplateEditor.Layer(scratch, id).GetRawText())!;

    private static NativeGraphicsLayout SeedLayout() => new()
    {
        Width = 1060, Height = 168,
        Nodes =
        [
            new() { Id = "plate", Type = "rect", Role = "plate", RoleInferred = true, Visible = true },
            new() { Id = "accent", Type = "rect", Role = "accent", RoleInferred = true, Visible = true },
            new() { Id = "name-label", Type = "text", Role = "primary", RoleInferred = true, Visible = true },
            new() { Id = "title-label", Type = "text", Role = "secondary", RoleInferred = true, Visible = true },
        ]
    };

    [Fact]
    public void PushFocusAndOvershootWriteTheNativeShapeAndRoundTrip()
    {
        var push = GraphicsMotionModel.DefaultFor("push");
        Assert.Equal(new GraphicsLayerMotion("push", 0, 380, "expo-out", From: 1.06), push);
        Assert.Equal(new GraphicsLayerMotion("focus", 0, 340, "expo-out", Radius: 12), GraphicsMotionModel.DefaultFor("focus"));
        var scratch = GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", push);
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "name-label", "in", GraphicsMotionModel.DefaultFor("focus"));
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "accent", "in", new("wipe", 0, 300, "back-out", "left", Overshoot: 0.5));
        Assert.True(JsonNode.DeepEquals(JsonNode.Parse("""{"type":"push","startMs":0,"durationMs":380,"easing":"expo-out","from":1.06}"""),
            LayerJson(scratch, "plate")["animations"]!["in"]));
        Assert.True(JsonNode.DeepEquals(JsonNode.Parse("""{"type":"focus","startMs":0,"durationMs":340,"easing":"expo-out","radius":12}"""),
            LayerJson(scratch, "name-label")["animations"]!["in"]));
        Assert.True(JsonNode.DeepEquals(JsonNode.Parse("""{"type":"wipe","startMs":0,"durationMs":300,"easing":"back-out","direction":"left","overshoot":0.5}"""),
            LayerJson(scratch, "accent")["animations"]!["in"]));
        Assert.Equal(push, GraphicsTemplateEditor.LayerMotion(scratch, "plate", "in"));
        Assert.Equal(new GraphicsLayerMotion("focus", 0, 340, "expo-out", Radius: 12), GraphicsTemplateEditor.LayerMotion(scratch, "name-label", "in"));
        Assert.Equal(new GraphicsLayerMotion("wipe", 0, 300, "back-out", "left", Overshoot: 0.5), GraphicsTemplateEditor.LayerMotion(scratch, "accent", "in"));
        // The mirrored Out reverses Overshoot to Ease in and drops its amount.
        Assert.True(JsonNode.DeepEquals(JsonNode.Parse("""{"type":"wipe","startMs":80,"durationMs":300,"easing":"ease-in","direction":"left"}"""),
            LayerJson(scratch, "accent")["animations"]!["out"]));
        var bars = GraphicsMotionModel.Bars(scratch, "in");
        Assert.Equal("Push in", bars.Single(bar => bar.LayerId == "plate").Caption);
        Assert.Equal("Focus pull", bars.Single(bar => bar.LayerId == "name-label").Caption);
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "plate", "in", push with { From = 0.92, Easing = "back-out", Overshoot = 1 });
        Assert.Equal("Pull in", GraphicsMotionModel.Bars(scratch, "in").Single(bar => bar.LayerId == "plate").Caption);
        Assert.Equal(push with { From = 0.92, Easing = "back-out", Overshoot = 1 }, GraphicsTemplateEditor.LayerMotion(scratch, "plate", "in"));
        // An anchored push (a pack layer's held edge) keeps its direction.
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "plate", "in", push with { Direction = "left" });
        Assert.Equal("left", LayerJson(scratch, "plate")["animations"]!["in"]!["direction"]!.GetValue<string>());
        Assert.Equal(push with { Direction = "left" }, GraphicsTemplateEditor.LayerMotion(scratch, "plate", "in"));

        Assert.Equal(["1.04", "1.06", "1.12", "0.92"], GraphicsMotionModel.Scales("push").Select(choice => choice.Id));
        Assert.Equal("Pull in 0.92×", GraphicsMotionModel.Scales("push")[3].Label);
        Assert.Empty(GraphicsMotionModel.Scales("fade"));
        Assert.Equal(["4 px", "8 px", "12 px", "16 px", "24 px"], GraphicsMotionModel.Blurs("focus").Select(choice => choice.Label));
        Assert.Equal(["4", "8", "12", "16", "24"], GraphicsMotionModel.Blurs("focus").Select(choice => choice.Id));
        Assert.Empty(GraphicsMotionModel.Blurs("push"));
        Assert.Equal([("0.25", "Light"), ("0.5", "Medium"), ("1", "Strong")], GraphicsMotionModel.Amounts("back-out"));
        Assert.Empty(GraphicsMotionModel.Amounts("ease-out"));
        Assert.Contains(("push", "Push"), GraphicsMotionModel.Moves);
        Assert.Contains(("focus", "Focus pull"), GraphicsMotionModel.Moves);
        Assert.Contains(("back-out", "Overshoot"), GraphicsMotionModel.Feels);

        Assert.Equal("Choose a scale from the list.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", push with { From = 1.5 })).Message);
        Assert.Equal("Choose a scale from the list.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", new("fade", 0, 250, From: 1.06))).Message);
        Assert.Equal("Choose a blur from the list.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", new("focus", 0, 340, Radius: 30))).Message);
        Assert.Equal("Choose an amount from the list.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", new("wipe", 0, 300, "back-out", "left", Overshoot: 2))).Message);
        Assert.Equal("Choose an amount from the list.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", new("wipe", 0, 300, "ease-out", "left", Overshoot: 0.5))).Message);
    }

    [Fact]
    public void OvershootIsOfferedOnlyForSpatialMoves()
    {
        foreach (var (type, _) in GraphicsMotionModel.Moves)
        {
            var spatial = type is "slide" or "rise" or "wipe" or "grow" or "push" or "pop";
            Assert.Equal(spatial, GraphicsMotionModel.FeelsFor(type).Any(choice => choice.Id == "back-out"));
            Assert.Equal(GraphicsMotionModel.Feels.Count - (spatial ? 0 : 1), GraphicsMotionModel.FeelsFor(type).Count);
        }
        Assert.Equal("Overshoot needs a move that travels or scales.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", new("fade", 0, 250, "back-out"))).Message);
        Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", GraphicsMotionModel.DefaultFor("focus") with { Easing = "back-out" }));
        // Pop with Overshoot is accepted and defaults to Medium.
        var scratch = GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", new("pop", 0, 350, "back-out"));
        Assert.Equal(0.5, GraphicsTemplateEditor.LayerMotion(scratch, "plate", "in")!.Overshoot);
    }

    [Fact]
    public void RoleShowsAutoAndOverrideRoundTrips()
    {
        var layout = SeedLayout();
        var scratch = Seed();
        Assert.Equal(("primary", true), GraphicsTemplateEditor.LayerRole(scratch, "name-label", layout));
        Assert.Equal(("", true), GraphicsTemplateEditor.LayerRole(scratch, "name-label", null));
        scratch = GraphicsTemplateEditor.SetLayerRole(scratch, "name-label", "label");
        Assert.Equal(("label", false), GraphicsTemplateEditor.LayerRole(scratch, "name-label", layout));
        Assert.Equal("label", LayerJson(scratch, "name-label")["role"]!.GetValue<string>());
        // A layout that still reports the old explicit role is not taken as the inferred one.
        var stale = layout with { Nodes = [.. layout.Nodes.Select(node => node.Id == "name-label" ? node with { Role = "label", RoleInferred = false } : node)] };
        // Designer edits and the saved manifest keep the role (T1-cv1).
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "name-label", "in", GraphicsMotionModel.DefaultFor("focus"), layout);
        scratch = GraphicsTemplateEditor.SetLabel(scratch, "name-label", "Guest name");
        scratch = GraphicsTemplateEditor.Group(scratch, "name-label").Scratch;
        scratch = GraphicsTemplateEditor.Duplicate(scratch, "name-label", out var copy);
        Assert.Equal(("label", false), GraphicsTemplateEditor.LayerRole(scratch, "name-label", layout));
        Assert.Equal(("label", false), GraphicsTemplateEditor.LayerRole(scratch, copy, layout));
        // The manifest a save writes is the scratch manifest.
        Assert.Equal("label", JsonNode.Parse(scratch.Manifest)!
            ["layers"]!.AsArray().SelectMany(Flatten).First(node => node["id"]!.GetValue<string>() == "name-label")["role"]!.GetValue<string>());
        scratch = GraphicsTemplateEditor.SetLayerRole(scratch, "name-label", null);
        Assert.Null(LayerJson(scratch, "name-label")["role"]);
        Assert.Equal(("", true), GraphicsTemplateEditor.LayerRole(scratch, "name-label", stale));
        Assert.Equal(("primary", true), GraphicsTemplateEditor.LayerRole(scratch, "name-label", layout));
        Assert.Same(scratch, GraphicsTemplateEditor.SetLayerRole(scratch, "name-label", null));
        Assert.Equal("Choose a role from the list.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerRole(scratch, "name-label", "hero")).Message);
        Assert.Equal(["plate", "accent", "primary", "secondary", "label", "media", "decoration", "crawl"],
            GraphicsMotionModel.Roles.Select(choice => choice.Id));
    }

    private static IEnumerable<JsonNode> Flatten(JsonNode? node) =>
        node is null ? [] : [node, .. (node["children"] as JsonArray ?? new JsonArray()).SelectMany(Flatten)];

    [Fact]
    public void FirstMotionEditMaterializesInferredRoles()
    {
        var layout = SeedLayout();
        var scratch = GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", GraphicsMotionModel.DefaultFor("push"), layout);
        foreach (var node in layout.Nodes)
            Assert.Equal(node.Role, LayerJson(scratch, node.Id)["role"]!.GetValue<string>());
        // Only the first edit stamps: later edits never rewrite roles.
        var changed = layout with { Nodes = [.. layout.Nodes.Select(node => node with { Role = "decoration" })] };
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "accent", "in", GraphicsMotionModel.DefaultFor("wipe"), changed);
        Assert.Equal("accent", LayerJson(scratch, "accent")["role"]!.GetValue<string>());

        // Ruling 10: a design that already has layer motion and no roles (an old design) is never stamped,
        // so an unrelated edit cannot re-animate it; it becomes styled only when the operator sets a Role.
        var legacy = Legacy();
        legacy = GraphicsTemplateEditor.SetLayerMotion(legacy, "accent", "in", GraphicsMotionModel.DefaultFor("grow"), layout);
        Assert.All(layout.Nodes, node => Assert.Null(LayerJson(legacy, node.Id)["role"]));
        // ... nor marked for a later stamp when no layout is known (T14-I1 keeps ruling 10).
        legacy = GraphicsTemplateEditor.SetLayerMotion(legacy, "plate", "in", GraphicsMotionModel.DefaultFor("push"));
        Assert.False(GraphicsTemplateEditor.RolesPending(legacy));
        Assert.Same(legacy, GraphicsTemplateEditor.CompletePendingRoles(legacy, layout));
        Assert.All(layout.Nodes, node => Assert.Null(LayerJson(legacy, node.Id)["role"]));

        // A design with an explicit role already is not stamped either.
        var authored = GraphicsTemplateEditor.SetLayerRole(Seed(), "accent", "decoration");
        authored = GraphicsTemplateEditor.SetLayerMotion(authored, "plate", "in", GraphicsMotionModel.DefaultFor("fade"), layout);
        Assert.Null(LayerJson(authored, "plate")["role"]);
        Assert.Equal("decoration", LayerJson(authored, "accent")["role"]!.GetValue<string>());

        // Removing motion that is not there is no edit and stamps nothing; a node the layout does not know stays auto.
        var seed = Seed();
        Assert.Same(seed, GraphicsTemplateEditor.SetLayerMotion(seed, "plate", "in", null, layout));
        var partial = layout with { Nodes = [layout.Nodes[0]] };
        var some = GraphicsTemplateEditor.SetLayerMotion(Seed(), "accent", "in", GraphicsMotionModel.DefaultFor("fade"), partial);
        Assert.Equal("plate", LayerJson(some, "plate")["role"]!.GetValue<string>());
        Assert.Null(LayerJson(some, "accent")["role"]);
    }

    /// <summary>An old design: baked layer motion (a preset writes it without stamping) and no roles.</summary>
    private static NativeGraphicsScratch Legacy() => GraphicsTemplateEditor.ApplyMotionPreset(Seed(), "everything-fades");

    [Fact]
    public void NullLayoutFirstEditDefersTheRoleStampUntilTheLayoutArrives()
    {
        // T14-I1: the first move given before the core reported the draft layout marks the stamp pending,
        // never a silently legacy design.
        var layout = SeedLayout();
        var scratch = GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", GraphicsMotionModel.DefaultFor("push"));
        Assert.True(GraphicsTemplateEditor.RolesPending(scratch));
        Assert.All(layout.Nodes, node => Assert.Null(LayerJson(scratch, node.Id)["role"]));
        Assert.True(JsonNode.Parse(scratch.Manifest)!["metadata"]!["motionRolesPending"]!.GetValue<bool>());
        // More edits before the layout keep it pending; an explicit Role set meanwhile is kept.
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "accent", "in", GraphicsMotionModel.DefaultFor("wipe"));
        scratch = GraphicsTemplateEditor.SetLayerRole(scratch, "name-label", "label");
        Assert.True(GraphicsTemplateEditor.RolesPending(scratch));
        var done = GraphicsTemplateEditor.CompletePendingRoles(scratch, layout);
        Assert.False(GraphicsTemplateEditor.RolesPending(done));
        Assert.Null(JsonNode.Parse(done.Manifest)!["metadata"]);
        Assert.Equal(["plate", "accent", "label", "secondary"], layout.Nodes.Select(node => LayerJson(done, node.Id)["role"]!.GetValue<string>()));
        Assert.Same(done, GraphicsTemplateEditor.CompletePendingRoles(done, layout));
        // A motion edit that arrives with the layout completes the pending stamp itself.
        var viaEdit = GraphicsTemplateEditor.SetLayerMotion(scratch, "plate", "in", GraphicsMotionModel.DefaultFor("fade"), layout);
        Assert.False(GraphicsTemplateEditor.RolesPending(viaEdit));
        Assert.Equal("plate", LayerJson(viaEdit, "plate")["role"]!.GetValue<string>());
        // Existing metadata survives the mark and its removal.
        var mirrored = GraphicsTemplateEditor.SetOutMirrorsIn(Seed(), false);
        var marked = GraphicsTemplateEditor.SetLayerMotion(mirrored, "plate", "in", GraphicsMotionModel.DefaultFor("fade"));
        var completed = GraphicsTemplateEditor.CompletePendingRoles(marked, layout);
        Assert.False(JsonNode.Parse(completed.Manifest)!["metadata"]!["motionOutMirrorsIn"]!.GetValue<bool>());
        Assert.Null(JsonNode.Parse(completed.Manifest)!["metadata"]!["motionRolesPending"]);
    }

    [Fact]
    public void MotionPresetsWriteNoRolesAndNoPendingStamp()
    {
        // A preset is an explicit whole-graphic choice: it opts the design out of the pack style (legacy) until a Role is set.
        foreach (var (preset, _) in GraphicsMotionModel.Presets)
        {
            var scratch = GraphicsTemplateEditor.ApplyMotionPreset(Seed(), preset);
            Assert.False(GraphicsTemplateEditor.RolesPending(scratch));
            Assert.All(new[] { "plate", "accent", "name-label", "title-label" }, id => Assert.Null(LayerJson(scratch, id)["role"]));
        }
    }

    [Fact]
    public void PresetsClearNestedMotionAndUngroupDropsGroupMotion()
    {
        var scratch = GraphicsTemplateEditor.Group(Seed(), "title-label").Scratch;
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "title-label", "in", new("fade", 100, 250));
        scratch = GraphicsTemplateEditor.ApplyMotionPreset(scratch, "bar-first");
        Assert.Null(GraphicsTemplateEditor.LayerMotion(scratch, "title-label", "in"));
        Assert.NotNull(GraphicsTemplateEditor.LayerMotion(scratch, "group-1", "in"));
        scratch = GraphicsTemplateEditor.Ungroup(scratch, "group-1");
        Assert.Null(GraphicsTemplateEditor.LayerMotion(scratch, "title-label", "in"));
        Assert.Null(GraphicsTemplateEditor.LayerMotion(scratch, "group-1", "in"));
    }

    [Fact]
    public void RevealWritesItsFeatherAndRoundTrips()
    {
        var scratch = GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", GraphicsMotionModel.DefaultFor("reveal"));
        Assert.Equal(new GraphicsLayerMotion("reveal", 0, 400, "expo-out", "left", Feather: 32), GraphicsTemplateEditor.LayerMotion(scratch, "plate", "in"));
        var plate = JsonNode.Parse(scratch.Manifest)!["layers"]!.AsArray().First(node => node!["id"]!.GetValue<string>() == "plate")!;
        Assert.Equal(32, plate["animations"]!["in"]!["feather"]!.GetValue<double>());
        Assert.Equal("Reveal from left", GraphicsMotionModel.Bars(scratch, "in")[0].Caption);
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "plate", "in", new("reveal", 0, 400, "quint-out", "up", Feather: 0));
        Assert.Equal(0d, GraphicsTemplateEditor.LayerMotion(scratch, "plate", "in")!.Feather);
        Assert.Equal("Choose an edge from the list.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(scratch, "plate", "in", new("wipe", 0, 300, Direction: "left", Feather: 10))).Message);
        Assert.Equal("Choose a feel from the list.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerMotion(scratch, "plate", "in", new("reveal", 0, 300, "bounce", "left"))).Message);
    }

    [Fact]
    public void StaggerTimesTextMovesAndStaysWithinThreeSeconds()
    {
        var scratch = GraphicsTemplateEditor.SetLayerMotion(Seed(), "name-label", "in", new("rise", 200, 300, Distance: 24));
        Assert.Equal("Only text layers can build line by line or word by word.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerStagger(scratch, "plate", new("word", 60))).Message);
        Assert.Equal("Give this layer its own motion first.", Assert.Throws<InvalidOperationException>(() =>
            GraphicsTemplateEditor.SetLayerStagger(scratch, "title-label", new("line", 60))).Message);
        scratch = GraphicsTemplateEditor.SetLayerStagger(scratch, "name-label", new("word", 60));
        Assert.Equal(new GraphicsLayerStagger("word", 60), GraphicsTemplateEditor.LayerStagger(scratch, "name-label"));
        // The last of up to 12 words starts 11 * 60 ms after the first.
        Assert.Equal(200 + 300 + 11 * 60, GraphicsMotionModel.Total(scratch, "in"));
        Assert.EndsWith(" · word by word", GraphicsMotionModel.Bars(scratch, "in").Single(bar => bar.LayerId == "name-label").Caption);
        Assert.Throws<InvalidDataException>(() => GraphicsTemplateEditor.SetLayerStagger(scratch, "name-label", new("word", 230)));
        Assert.Throws<InvalidDataException>(() => GraphicsTemplateEditor.SetLayerMotion(scratch, "name-label", "in", new("rise", 2100, 300, Distance: 24)));
        // Removing the layer's own move removes its stagger with it (the native core requires both).
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "name-label", "in", null);
        Assert.Null(GraphicsTemplateEditor.LayerStagger(scratch, "name-label"));
    }

    [Fact]
    public void LoopsAreValidatedAndCountTowardTheMotionLayerLimit()
    {
        var scratch = GraphicsTemplateEditor.SetLayerLoop(Seed(), "accent", GraphicsMotionModel.DefaultLoop("pulse"));
        Assert.Equal(new GraphicsLayerLoop("pulse", 1200), GraphicsTemplateEditor.LayerLoop(scratch, "accent"));
        scratch = GraphicsTemplateEditor.SetLayerLoop(scratch, "plate", GraphicsMotionModel.DefaultLoop("sweep"));
        Assert.Equal(new GraphicsLayerLoop("sweep", 8000, 1000, "left"), GraphicsTemplateEditor.LayerLoop(scratch, "plate"));
        Assert.EndsWith(" · loops: pulse", GraphicsMotionModel.Bars(scratch, "in").Single(bar => bar.LayerId == "accent").Caption);
        Assert.Equal("A loop repeats every 0.25 to 60 s.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerLoop(scratch, "accent", new("pulse", 100))).Message);
        Assert.Equal("A sweep crosses within its period.", Assert.Throws<InvalidDataException>(() =>
            GraphicsTemplateEditor.SetLayerLoop(scratch, "accent", new("sweep", 1000, 1500))).Message);
        Assert.Throws<InvalidDataException>(() => GraphicsTemplateEditor.SetLayerLoop(scratch, "accent", new("spin", 1000)));
        scratch = GraphicsTemplateEditor.SetLayerLoop(scratch, "accent", null);
        Assert.Null(GraphicsTemplateEditor.LayerLoop(scratch, "accent"));
        var full = Seed();
        for (var i = 0; i < 12; ++i) full = GraphicsTemplateEditor.AddLayer(full, "shape").Scratch;
        full = GraphicsTemplateEditor.ApplyMotionPreset(full, "everything-fades");
        full = GraphicsTemplateEditor.AddLayer(full, "shape").Scratch;
        Assert.Throws<InvalidOperationException>(() => GraphicsTemplateEditor.SetLayerLoop(full, "shape-13", GraphicsMotionModel.DefaultLoop("drift")));
    }

    [Fact]
    public void EditorPolishOutputLoadsInTheNativeShapeItWrites()
    {
        var scratch = GraphicsTemplateEditor.SetLayerMotion(Seed(), "plate", "in", GraphicsMotionModel.DefaultFor("reveal"));
        scratch = GraphicsTemplateEditor.SetLayerMotion(scratch, "name-label", "in", new("rise", 200, 300, "quint-out", Distance: 24));
        scratch = GraphicsTemplateEditor.SetLayerStagger(scratch, "name-label", new("word", 60));
        scratch = GraphicsTemplateEditor.SetLayerLoop(scratch, "accent", GraphicsMotionModel.DefaultLoop("drift"));
        var layers = JsonNode.Parse(scratch.Manifest)!["layers"]!.AsArray();
        var name = layers.First(node => node!["id"]!.GetValue<string>() == "name-label")!;
        Assert.Equal("word", name["stagger"]!["by"]!.GetValue<string>());
        Assert.Equal(60, name["stagger"]!["ms"]!.GetValue<double>());
        // Out mirrors In keeps the stagger: both phases share it.
        Assert.NotNull(name["animations"]!["out"]);
        var accent = layers.First(node => node!["id"]!.GetValue<string>() == "accent")!;
        Assert.True(JsonNode.DeepEquals(JsonNode.Parse("""{"type":"drift","periodMs":4000,"direction":"up","distance":6}"""), accent["loop"]));
    }

    [Fact]
    public void EditingAndDuplicatingRespectTheSixteenLayerLimit()
    {
        var scratch = Seed();
        for (var i = 0; i < 12; ++i) scratch = GraphicsTemplateEditor.AddLayer(scratch, "shape").Scratch;
        scratch = GraphicsTemplateEditor.ApplyMotionPreset(scratch, "everything-fades");
        Assert.Throws<InvalidOperationException>(() => GraphicsTemplateEditor.Duplicate(scratch, "plate", out _));
        scratch = GraphicsTemplateEditor.AddLayer(scratch, "shape").Scratch;
        Assert.Throws<InvalidOperationException>(() => GraphicsTemplateEditor.SetLayerMotion(scratch, "shape-13", "in", new("fade", 0, 100)));
    }
}
