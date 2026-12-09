using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Spec §4 "where values come from stays on the playlist row … or typed": the Operate row
/// inspector offers a box for every extra text variable of the row's template.</summary>
public sealed class GraphicsRowFieldsTests
{
    [Fact]
    public void RepinningPreservesOmissionsExplicitClearsAndNewOverrides()
    {
        var sample = JsonSerializer.SerializeToElement("Default");
        var clear = JsonSerializer.SerializeToElement("");
        var changed = JsonSerializer.SerializeToElement("New text");
        var ids = new[] { "implicit", "cleared", "explicitDefault", "typed" };
        var template = new NativeGraphicsTemplate { Fields = ids.Select(id => new NativeGraphicsTemplateField { Id = id, Type = "string", Default = sample }).ToArray() };
        var existing = new GraphicsPlaylistRow { Fields = new Dictionary<string, JsonElement> { ["cleared"] = clear, ["explicitDefault"] = sample } };
        var edited = existing with { Fields = new Dictionary<string, JsonElement> { ["implicit"] = sample, ["cleared"] = clear, ["explicitDefault"] = sample, ["typed"] = changed } };
        var saved = GraphicsRowFields.RowOverrides(existing, edited, template);
        Assert.False(saved.ContainsKey("implicit"));
        Assert.Equal("", saved["cleared"].GetString());
        Assert.Equal("Default", saved["explicitDefault"].GetString());
        Assert.Equal("New text", saved["typed"].GetString());
    }

    /// <summary>Final fix wave I2: the Designer still holds the previous question when a new one is approved onto the Q&amp;A row. Saving
    /// the design keeps the row's new question in every question key (name, title, asker, location, flag, topic), and a key the row
    /// never had is dropped rather than written back from the Designer.</summary>
    [Fact]
    public void ADesignerSaveKeepsTheQuestionRowsCurrentQuestionInEveryKey()
    {
        static Dictionary<string, JsonElement> Values(IReadOnlyDictionary<string, string> fields) =>
            fields.ToDictionary(p => p.Key, p => JsonSerializer.SerializeToElement(p.Value), StringComparer.Ordinal);
        var template = new NativeGraphicsTemplate { Fields = new[] { "name", "title", "asker", "location", "flag", "topic", "label" }
            .Select(id => new NativeGraphicsTemplateField { Id = id, Type = id == "flag" ? "image" : "string", Default = JsonSerializer.SerializeToElement("") }).ToArray() };
        var approved = Values(GraphicsPlayoutService.QuestionFields("Next?", "Bo"));
        var existing = new GraphicsPlaylistRow { Id = "qa-question", Kind = GraphicsPlaylistRow.Title, Name = "Q&A question", Feed = GraphicsPlaylistRow.QuestionFeed, Fields = approved };
        var held = Values(GraphicsPlayoutService.QuestionFields("Where?", "Ola", "Oslo, Norway", "Travel"));
        held["label"] = JsonSerializer.SerializeToElement("Ask us");
        var saved = GraphicsRowFields.RowOverrides(existing, existing with { Fields = held }, template);
        foreach (var (key, value) in GraphicsPlayoutService.QuestionFields("Next?", "Bo")) Assert.Equal(value, saved[key].GetString());
        Assert.Equal("Ask us", saved["label"].GetString()); // the design's own edits still land
        var sparse = existing with { Fields = Values(GraphicsPlayoutService.FeedFields("Next?", "from Bo")) };
        var fromSparse = GraphicsRowFields.RowOverrides(sparse, sparse with { Fields = held }, template);
        Assert.False(fromSparse.ContainsKey("location"));
        Assert.False(fromSparse.ContainsKey("flag"));
    }

    private const string DesignId = "design-lower-third-a1b2c3";
    private static NativeGraphicsTemplateField Text(string id, int? max = null) => new() { Id = id, Type = "string", Default = JsonSerializer.SerializeToElement(""), MaxLength = max };
    private static NativeGraphicsState Installed(params NativeGraphicsTemplateField[] fields) => new() {
        Templates = [new() { TemplateId = DesignId, TemplateVersion = 2, Runtime = "declarative", Fields = fields }] };
    private static GraphicsPlaylistRow GuestRow => new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest", FollowSources = true, TemplateId = DesignId, TemplateVersion = 2 };

    [Fact]
    public void ADesignRowWithAnExtraTextVariableOffersItForTyping()
    {
        var colour = new NativeGraphicsTemplateField { Id = "tint", Type = "color", Default = JsonSerializer.SerializeToElement("#FFFFFF") };
        var choice = Text("side") with { Choices = [JsonSerializer.SerializeToElement("left"), JsonSerializer.SerializeToElement("right")] };
        var state = Installed(Text("name", 128), Text("title", 256), Text("location", 40), Text("time"), Text("label"), colour, choice, Text("venue-hall"));
        var typeable = GraphicsRowFields.Typeable(GuestRow, state, []);
        Assert.Equal(["location", "venue-hall"], typeable.Select(f => f.Id));
        Assert.Equal("Location", typeable[0].Label); Assert.Equal(40, typeable[0].MaxLength);
        Assert.Equal("Venue hall", typeable[1].Label); Assert.Null(typeable[1].MaxLength);
    }

    [Fact]
    public void TheVariablesFriendlyLabelWinsAndTheRowsTitleLineIsNotRepeated()
    {
        var labelled = Text("location", 40) with { ExtensionData = new() { ["metadata"] = JsonSerializer.SerializeToElement(new { label = "Where" }) } };
        var state = Installed(Text("heading"), Text("subtitle"), labelled);
        var row = GuestRow with { Kind = GraphicsPlaylistRow.Title, FollowSources = false };
        var typeable = GraphicsRowFields.Typeable(row, state, [], titleKey: "subtitle");
        Assert.Equal(["heading", "location"], typeable.Select(f => f.Id));
        Assert.Equal("Where", typeable[1].Label);
    }

    [Fact]
    public void WithoutAnInstalledTemplateTheSavedPinDeclaresTheVariables()
    {
        var manifest = GraphicsDesignSeeds.Manifest("lower-third", DesignId, 2, "Vars");
        var scratch = GraphicsTemplateEditor.AddField(NativeGraphicsScratch.From(JsonSerializer.SerializeToElement(manifest)), "location", "text", 40);
        var pin = new GraphicsSavedTemplate(DesignId, 2, scratch.Hash, JsonDocument.Parse(scratch.Manifest).RootElement.Clone());
        Assert.Equal(["location"], GraphicsRowFields.Typeable(GuestRow, new NativeGraphicsState(), [pin]).Select(f => f.Id));
        // A compatibility template has only name/title; a row with no template has nothing to type.
        var compat = new NativeGraphicsState { Templates = [new() { TemplateId = "compact-solid", TemplateVersion = 1, Runtime = "compatibility", Fields = [Text("name"), Text("title"), Text("extra")] }] };
        Assert.Empty(GraphicsRowFields.Typeable(GuestRow with { TemplateId = "compact-solid", TemplateVersion = 1 }, compat, []));
        Assert.Empty(GraphicsRowFields.Typeable(GuestRow with { TemplateId = "", TemplateVersion = 0 }, compat, []));
    }

    [Fact]
    public void TypedTextIsStoredOnTheRowAndReadBack()
    {
        var row = GraphicsRowFields.WithText(GuestRow, "location", "Oslo");
        Assert.Equal("Oslo", GraphicsRowFields.Text(row, "location"));
        Assert.Equal("", GraphicsRowFields.Text(GuestRow, "location"));
        Assert.Equal("Bergen", GraphicsRowFields.Text(GraphicsRowFields.WithText(row, "location", "Bergen"), "location"));
    }
}
