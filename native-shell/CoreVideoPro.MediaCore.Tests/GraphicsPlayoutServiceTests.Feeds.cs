using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>P1 Task 12: Q&amp;A question and Headline rows. A feed supplies data and the ohg.gfx.* actions request visibility; the row
/// owns what is on air, a new question waits for approval, and a row shown by an ohg.gfx.* action is listed with owner "auto".</summary>
public sealed partial class GraphicsPlayoutServiceTests
{
    private async Task<GraphicsPlayoutService> BuildWithFeedRows()
    {
        var (library, service) = Build();
        Assert.True(await library.SavePlaylistAsync(WithFeedRows(GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarters.All[0], _state))), library.Status);
        return service;
    }

    /// <summary>The starter rows plus the Q&amp;A question and Headline rows on the starter's lower third.</summary>
    private IReadOnlyList<GraphicsPlaylistRow> WithFeedRows(IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var lowerThird = GraphicsShowStarters.Prepare(GraphicsShowStarters.All[0], _state)[0];
        return [.. rows, .. GraphicsWorkspaceLibrary.OhgFeedRows(lowerThird.Template, lowerThird.Draft.Style, rows)];
    }

    private static string Field(GraphicsPlaylistRow row, string key) => row.Fields.TryGetValue(key, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString()! : "";

    [Fact]
    public async Task FeedRowsAddTheQaQuestionAndHeadlineRows()
    {
        Assert.DoesNotContain(GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarters.All[0], _state), r => r.Feed is not null);
        var service = await BuildWithFeedRows();
        var question = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        var headline = service.FeedRow(GraphicsPlaylistRow.HeadlineFeed)!;
        Assert.Equal((GraphicsPlaylistRow.Title, "Q&A question", ""), (question.Kind, question.Name, question.Hotkey));
        Assert.Equal((GraphicsPlaylistRow.Title, "Headline"), (headline.Kind, headline.Name));
        Assert.Equal("lower-third", _state.Templates.Single(t => t.TemplateId == question.TemplateId).Family);
        Assert.Equal("", Field(question, "name"));
    }

    [Fact]
    public async Task EnsureFeedRowsAddsOnlyTheMissingRowsAndTwoRowsCannotShareAFeed()
    {
        var (library, service) = Build();
        Assert.True(await library.SavePlaylistAsync(GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarters.All[0], _state)), library.Status);
        Assert.Null(await service.EnsureFeedRowsAsync());
        Assert.Null(await service.EnsureFeedRowsAsync());
        Assert.Single(service.Playlist, r => r.Feed == GraphicsPlaylistRow.QuestionFeed);
        Assert.Single(service.Playlist, r => r.Feed == GraphicsPlaylistRow.HeadlineFeed);
        var duplicate = service.FeedRow(GraphicsPlaylistRow.HeadlineFeed)! with { Id = "headline-2" };
        Assert.False(await library.SavePlaylistAsync([.. service.Playlist, duplicate]));
        // A feed is only valid on a Title row.
        Assert.False((new GraphicsPlaylistRow { Id = "x", Kind = GraphicsPlaylistRow.Logo, Name = "X", Feed = GraphicsPlaylistRow.QuestionFeed }).IsValid);
    }

    [Fact]
    public async Task ANewQuestionWaitsForApprovalAndApproveFillsTheRowWithoutShowingIt()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Why now?", "Ada"));
        Assert.Equal(new GraphicsFeedQuestion("Why now?", "from Ada"), service.NextQuestion);
        Assert.Equal("", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name")); // not on the row yet
        ClearCommands();
        var approved = await service.ApproveQuestionAsync();
        Assert.True(approved.Accepted, approved.Reason);
        var row = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        Assert.Equal(("Why now?", "from Ada"), (Field(row, "name"), Field(row, "title")));
        Assert.Null(service.NextQuestion);
        Assert.Equal(1, service.ApprovedQuestions);
        Assert.Empty(Commands); // nothing created, cued or shown
        Assert.Empty(service.Strip.OnProgram);
        // The same question offered again is already on the row: nothing waits.
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Why now?", "Ada"));
        Assert.Null(service.NextQuestion);
    }

    [Fact]
    public async Task SkipDropsTheQuestionAndItStaysSkippedWhenOfferedAgain()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Off topic?", "Bo"));
        service.SkipQuestion();
        Assert.Null(service.NextQuestion);
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Off topic?", "Bo"));
        Assert.Null(service.NextQuestion);
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Next one?", "Cy"));
        Assert.Equal("Next one?", service.NextQuestion?.Text);
        Assert.Equal(0, service.ApprovedQuestions);
    }

    [Fact]
    public async Task AnEngineShowIsListedAsAutoAndAnOperatorHideEndsIt()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Why now?", "Ada"));
        Assert.True((await service.ApproveQuestionAsync()).Accepted);
        var shown = await service.FeedActionAsync("ohg.gfx.question.in");
        Assert.True(shown.Accepted, shown.Reason);
        var chip = Assert.Single(service.Strip.OnProgram);
        Assert.Equal((GraphicsPlayoutService.AutoOwner, "qa-question"), (chip.Owner, chip.RowId));
        // Asking again while it is on air replays nothing.
        ClearCommands();
        Assert.True((await service.ShowFeedAsync(GraphicsPlaylistRow.QuestionFeed, auto: true)).Accepted);
        Assert.Empty(Commands);
        Assert.True((await service.PlayOutAsync(chip.InstanceId)).Accepted);
        Assert.Empty(service.Strip.OnProgram);
        // The operator's own Show afterwards is a playlist chip again.
        Assert.True((await service.ShowFeedAsync(GraphicsPlaylistRow.QuestionFeed, auto: false)).Accepted);
        Assert.Equal("playlist", Assert.Single(service.Strip.OnProgram).Owner);
    }

    [Fact]
    public async Task HeadlineTextOnAnOnAirRowWaitsForUpdate()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.HeadlineFeed, GraphicsPlayoutService.HeadlineFields("Ann Lee · Santa Venetia"));
        Assert.True((await service.ShowFeedAsync(GraphicsPlaylistRow.HeadlineFeed, auto: true)).Accepted);
        var row = service.FeedRow(GraphicsPlaylistRow.HeadlineFeed)!;
        ClearCommands();
        await service.OfferFeedAsync(GraphicsPlaylistRow.HeadlineFeed, GraphicsPlayoutService.HeadlineFields("Bo Ek · Oslo"));
        Assert.Equal("Bo Ek · Oslo", Field(service.FeedRow(GraphicsPlaylistRow.HeadlineFeed)!, "name"));
        Assert.DoesNotContain(Bodies("graphics.instance.update"), b => b.GetProperty("target").GetString() == "program");
        service.Observe(_state);
        Assert.Contains("name", service.DirtyFieldsOnAir(row.Id)); // the amber "edits not on air" state: Update carries it
    }

    [Fact]
    public async Task AFeedRowWithNoTextRefusesShowAndALongQuestionIsClipped()
    {
        var service = await BuildWithFeedRows();
        var refused = await service.ShowFeedAsync(GraphicsPlaylistRow.HeadlineFeed, auto: true);
        Assert.False(refused.Accepted);
        Assert.Contains("no text", refused.Reason);
        var clipped = GraphicsPlayoutService.QuestionFields(new string('é', 279), "Ada")["name"];
        Assert.True(System.Text.Encoding.UTF8.GetByteCount(clipped) <= GraphicsPlayoutService.FeedTextLimitBytes);
        Assert.EndsWith("…", clipped);
    }

    // ---- fix round 1: explicit actions only, real state only ----------------------------------

    [Fact]
    public async Task AShowNeverApprovesAWaitingQuestion()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Unmoderated?", "Zed"));
        ClearCommands();
        var refused = await service.FeedActionAsync("ohg.gfx.question.in");
        Assert.False(refused.Accepted);
        Assert.Contains("no approved question", refused.Reason);
        Assert.Equal("Unmoderated?", service.NextQuestion?.Text); // still waiting, not approved
        Assert.Equal(0, service.ApprovedQuestions);
        Assert.Empty(Commands);
        Assert.Empty(service.Strip.OnProgram);
    }

    [Fact]
    public async Task ANewQuestionWhileOnAirMarksUpdateAndLeavesProgram()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("First?", "Ada"));
        await service.ApproveQuestionAsync();
        Assert.True((await service.FeedActionAsync("ohg.gfx.question.in")).Accepted);
        var row = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        var instance = GraphicsPlayoutService.InstanceIdFor(row.Id, "");
        var programBefore = _state.Instances.Single(i => i.InstanceId == instance).ProgramRevision;
        ClearCommands();
        // Arriving: data only. Approving: the row's text changes, Program does not; Update carries it.
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Second?", "Bo"));
        Assert.Equal("First?", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"));
        Assert.True((await service.ApproveQuestionAsync()).Accepted);
        Assert.Equal("Second?", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "name"));
        Assert.DoesNotContain(Commands, c => c.Action == "graphics.instance.trigger" ||
            c.Action == "graphics.instance.update" && c.Body.GetProperty("target").GetString() == "program");
        Assert.Equal(programBefore, _state.Instances.Single(i => i.InstanceId == instance).ProgramRevision);
        service.Observe(_state);
        Assert.Contains("name", service.DirtyFieldsOnAir(row.Id));
        Assert.Single(service.Strip.OnProgram);
    }

    [Fact]
    public async Task QuestionInAfterOperatorHideShowsAgain()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Why now?", "Ada"));
        await service.ApproveQuestionAsync();
        Assert.True((await service.FeedActionAsync("ohg.gfx.question.in")).Accepted);
        var chip = Assert.Single(service.Strip.OnProgram);
        Assert.True((await service.PlayOutAsync(chip.InstanceId)).Accepted); // the operator hides it from the rail
        Assert.Empty(service.Strip.OnProgram);
        var again = await service.FeedActionAsync("ohg.gfx.question.in");
        Assert.True(again.Accepted, again.Reason);
        Assert.Single(service.Strip.OnProgram);
        // in while on Program, out while off Program: no-op successes that send nothing.
        ClearCommands();
        Assert.True((await service.FeedActionAsync("ohg.gfx.question.in")).Accepted);
        Assert.Empty(Commands);
        Assert.True((await service.FeedActionAsync("ohg.gfx.question.out")).Accepted);
        Assert.Empty(service.Strip.OnProgram);
        ClearCommands();
        var idle = await service.FeedActionAsync("ohg.gfx.question.out");
        Assert.True(idle.Accepted);
        Assert.Contains("not on air", idle.Reason);
        Assert.Empty(Commands);
    }

    [Fact]
    public async Task ARefusedShowIsReportedAndTheNextPressRetries()
    {
        var service = await BuildWithFeedRows();
        var row = service.FeedRow(GraphicsPlaylistRow.HeadlineFeed)!;
        var refused = await service.FeedActionAsync("ohg.gfx.headline.in");
        Assert.False(refused.Accepted);
        Assert.Equal(refused.Reason, service.Refusal(row.Id)); // the rail row shows it inline
        await service.OfferFeedAsync(GraphicsPlaylistRow.HeadlineFeed, GraphicsPlayoutService.HeadlineFields("Ann Lee · Santa Venetia"));
        var retried = await service.FeedActionAsync("ohg.gfx.headline.in");
        Assert.True(retried.Accepted, retried.Reason);
        Assert.Null(service.Refusal(row.Id));
        Assert.True(service.FeedOnAir(GraphicsPlaylistRow.HeadlineFeed));
    }

    [Fact]
    public async Task EngineRestartDoesNotDesyncVisibility()
    {
        // The shell keeps no visibility state of its own, so an engine restart (or a shell playout rebuilt over the same
        // document and core) still finds the row on air and Out hides it.
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.HeadlineFeed, GraphicsPlayoutService.HeadlineFields("Ann Lee"));
        Assert.True((await service.FeedActionAsync("ohg.gfx.headline.in")).Accepted);
        var (rebuiltLibrary, rebuilt) = Build();
        await rebuiltLibrary.LoadAsync();
        Assert.True(rebuilt.FeedOnAir(GraphicsPlaylistRow.HeadlineFeed));
        Assert.True((await rebuilt.FeedActionAsync("ohg.gfx.headline.out")).Accepted);
        Assert.False(rebuilt.FeedOnAir(GraphicsPlaylistRow.HeadlineFeed));
        Assert.DoesNotContain(_state.Instances, i => GraphicsPlayoutService.IsOnProgram(i));
    }

    [Fact]
    public async Task OnlyTheFourGfxIdsRouteToRowsAndASkippedQuestionStaysSkippedAcrossOthers()
    {
        Assert.Equal((GraphicsPlaylistRow.QuestionFeed, true), GraphicsPlayoutService.FeedAction("ohg.gfx.question.in"));
        Assert.Equal((GraphicsPlaylistRow.HeadlineFeed, false), GraphicsPlayoutService.FeedAction("ohg.gfx.headline.out"));
        Assert.Null(GraphicsPlayoutService.FeedAction("ohg.gfx.headline.change"));
        Assert.Null(GraphicsPlayoutService.FeedAction("ohg.mukana.sync"));
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Skip me?", "A"));
        service.SkipQuestion();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Other?", "B"));
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.FeedFields("", ""));
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Skip me?", "A"));
        Assert.Null(service.NextQuestion);
    }
    // ---- OH2 Plan 2 Task 1: asker, location, flag and topic ---------------------------------------

    private static readonly string[] QuestionKeys = ["asker", "flag", "location", "name", "title", "topic"];

    [Fact]
    public void QuestionFieldsAlwaysWritesEveryKey()
    {
        var two = GraphicsPlayoutService.QuestionFields("Why now?", "Ada");
        var four = GraphicsPlayoutService.QuestionFields("Q", "Jeff Veley", "Henderson, TX", "General Questions");
        Assert.Equal(QuestionKeys, two.Keys.Order(StringComparer.Ordinal));
        Assert.Equal(QuestionKeys, four.Keys.Order(StringComparer.Ordinal));
        Assert.Equal(("Why now?", "from Ada", "Ada", "", "", ""), (two["name"], two["title"], two["asker"], two["location"], two["flag"], two["topic"]));
        Assert.Equal(("Henderson, TX", "flag-us", "General Questions"), (four["location"], four["flag"], four["topic"]));
        Assert.Equal("asker", GraphicsPlayoutService.AskerField);
        Assert.Equal("location", GraphicsPlayoutService.LocationField);
        Assert.Equal("topic", GraphicsPlayoutService.TopicField);
        Assert.Equal("flag", GraphicsQuestionFlags.FlagField);
    }

    [Fact]
    public async Task LocalQuestionClearsThePreviousLocation()
    {
        var service = await BuildWithFeedRows();
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Where?", "Ola", "Oslo, Norway", "Travel"));
        Assert.True((await service.ApproveQuestionAsync()).Accepted);
        var row = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        Assert.Equal(("Oslo, Norway", "flag-no", "Travel"), (Field(row, "location"), Field(row, "flag"), Field(row, "topic")));
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Next?", "Bo"));
        Assert.Equal("Next?", service.NextQuestion?.Text);
        Assert.True((await service.ApproveQuestionAsync()).Accepted);
        row = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        Assert.Equal(("Next?", "from Bo", "Bo"), (Field(row, "name"), Field(row, "title"), Field(row, "asker")));
        Assert.Equal(("", "", ""), (Field(row, "location"), Field(row, "flag"), Field(row, "topic")));
    }

    /// <summary>Plan 2 Task 5, end to end: a Mukana record parsed by the source, offered the way Studio offers it
    /// (<see cref="GraphicsFeedQuestion.Fields"/>) and approved, writes asker, location, flag and topic to the Q&amp;A row; the next
    /// Mukana question without a location clears them.</summary>
    [Fact]
    public async Task AnApprovedMukanaQuestionWritesLocationAndFlagToTheRow()
    {
        var service = await BuildWithFeedRows();
        var question = MukanaQuestionSource.Parse("""{"q":"Why?","n":"Jeff Veley","l":"Henderson, TX","tag":"General Questions"}""", out _)!;
        service.OfferQuestion(question.Fields());
        Assert.Equal(("Why?", "from Jeff Veley"), (service.NextQuestion?.Text, service.NextQuestion?.Title));
        Assert.True((await service.ApproveQuestionAsync()).Accepted);
        var row = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        Assert.Equal(("Why?", "from Jeff Veley", "Jeff Veley"), (Field(row, "name"), Field(row, "title"), Field(row, "asker")));
        Assert.Equal(("Henderson, TX", "flag-us", "General Questions"), (Field(row, "location"), Field(row, "flag"), Field(row, "topic")));

        using var doc = JsonDocument.Parse("""{"id":"-Nq2","name":"Ann","question":"Next?","timestamp":2}""");
        service.OfferQuestion(MukanaApi.Question(doc.RootElement)!.Fields());
        Assert.True((await service.ApproveQuestionAsync()).Accepted);
        row = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        Assert.Equal(("Next?", "from Ann", "Ann"), (Field(row, "name"), Field(row, "title"), Field(row, "asker")));
        Assert.Equal(("", "", ""), (Field(row, "location"), Field(row, "flag"), Field(row, "topic")));
    }

    /// <summary>A question built from text and title only keeps them as its fields (every key present, the rest empty).</summary>
    [Fact]
    public void ATwoPartQuestionsFieldsKeepItsTitle()
    {
        var fields = new GraphicsFeedQuestion("Why?", "Ada").Fields();
        Assert.Equal(QuestionKeys, fields.Keys.Order(StringComparer.Ordinal));
        Assert.Equal(("Why?", "Ada", "", "", "", ""), (fields["name"], fields["title"], fields["asker"], fields["location"], fields["flag"], fields["topic"]));
    }

    private const string FlagDesign = "design-question-flag";
    private const string Oh2Like = "design-oh2-like";

    /// <summary>A declarative question design. <paramref name="fields"/> are (id, type, default); <paramref name="assets"/> the declared
    /// asset ids. Its image layer draws <c>flag</c> and collapses when it is empty.</summary>
    private static NativeGraphicsTemplate QuestionDesign(string id, (string Id, string Type, string Default)[] fields, params string[] assets)
    {
        var definition = JsonSerializer.SerializeToElement(new {
            templateId = id, templateVersion = 1,
            fields = fields.Select(f => new { id = f.Id, type = f.Type, @default = f.Default }).ToArray(),
            layers = new object[] { new { id = "flag-image", type = "image", asset = new { field = "flag" }, collapseWhenEmpty = true } },
            assets = assets.Select(a => new { id = a, sha256 = new string('0', 64), file = "assets/" + a + ".png", optional = true }).ToArray() });
        return Template(id, "lower-third", "declarative") with { Definition = definition,
            Fields = fields.Select(f => new NativeGraphicsTemplateField { Id = f.Id, Type = f.Type, Default = JsonSerializer.SerializeToElement(f.Default) }).ToArray() };
    }

    /// <summary>The oh2 question's field set with oh2-like non-empty defaults, and the Norway, Nigeria and US flags declared.</summary>
    private static NativeGraphicsTemplate Oh2LikeDesign() => QuestionDesign(Oh2Like, [
        ("name", "string", "Sample question?"), ("title", "string", "from Maya, Lagos"), ("asker", "string", "Maya Okafor"),
        ("location", "string", "Lagos NG"), ("flag", "image", "flag-ng"), ("topic", "string", "Sample topic")], "flag-ng", "flag-no", "flag-us");

    /// <summary>Installs <paramref name="design"/> and puts the Q&amp;A row on it, holding exactly <paramref name="rowFields"/> when given.</summary>
    private async Task<(GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Service)> BuildWithQuestionDesign(NativeGraphicsTemplate design,
        IReadOnlyDictionary<string, string>? rowFields = null)
    {
        _state = _state with { Templates = [.. _state.Templates, design] };
        var (library, service) = Build();
        var playlist = WithFeedRows(GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarters.All[0], _state))
            .Select(r => r.Feed != GraphicsPlaylistRow.QuestionFeed ? r : r with { TemplateId = design.TemplateId, TemplateVersion = 1,
                Fields = rowFields is null ? r.Fields : rowFields.ToDictionary(p => p.Key, p => JsonSerializer.SerializeToElement(p.Value), StringComparer.Ordinal) }).ToList();
        Assert.True(await library.SavePlaylistAsync(playlist), library.Status);
        Assert.Equal(design.TemplateId, service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.TemplateId);
        return (library, service);
    }

    private async Task ApproveHendersonQuestion(GraphicsPlayoutService service)
    {
        await service.OfferFeedAsync(GraphicsPlaylistRow.QuestionFeed, GraphicsPlayoutService.QuestionFields("Q", "Jeff Veley", "Henderson, TX", "General Questions"));
        Assert.True((await service.ApproveQuestionAsync()).Accepted);
        Assert.Equal("flag-us", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "flag"));
    }

    private async Task<JsonElement> ShowQuestionFields(GraphicsPlayoutService service)
    {
        ClearCommands();
        var shown = await service.ShowFeedAsync(GraphicsPlaylistRow.QuestionFeed, auto: false);
        Assert.True(shown.Accepted, shown.Reason);
        return Bodies("graphics.instance.create").Single().GetProperty("fields");
    }

    /// <summary>Cues a one-row Shot Layout over the Q&amp;A row with these overrides; returns every sent field set that has a name.</summary>
    private async Task<JsonElement[]> CueQuestionLayout(GraphicsWorkspaceLibrary library, GraphicsPlayoutService service, params (string Id, string Value)[] overrides)
    {
        var row = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        var layout = new ShotLayout { Id = "qa-layout", Name = "Questions", RowIds = [row.Id],
            RowSettings = new Dictionary<string, ShotLayoutRowSettings>(StringComparer.Ordinal) {
                [row.Id] = new() { Overrides = overrides.ToDictionary(o => o.Id, o => JsonSerializer.SerializeToElement(o.Value), StringComparer.Ordinal) } } };
        Assert.True(await library.SavePlaylistAsync(service.Playlist, [layout]), library.Status);
        ClearCommands();
        var cued = await service.CueLayoutAsync(layout.Id, SelectScene, null);
        Assert.True(cued.Accepted, cued.Reason);
        var sent = Commands.Where(c => c.Body.TryGetProperty("fields", out var f) && f.ValueKind == JsonValueKind.Object && f.TryGetProperty("name", out _))
            .Select(c => c.Body.GetProperty("fields")).ToArray();
        Assert.NotEmpty(sent);
        return sent;
    }

    /// <summary>A design that declares an image field <c>flag</c> but ships NO assets (and no location): <c>flag-us</c> is undeclared.</summary>
    private static NativeGraphicsTemplate UndeclaredFlagDesign() =>
        QuestionDesign(FlagDesign, [("name", "string", ""), ("title", "string", ""), ("flag", "image", "")]);

    [Fact]
    public async Task UndeclaredFlagAssetIsSentEmpty()
    {
        var (_, service) = await BuildWithQuestionDesign(UndeclaredFlagDesign());
        await ApproveHendersonQuestion(service);
        var fields = await ShowQuestionFields(service);
        Assert.Equal("Q", fields.GetProperty("name").GetString());
        Assert.Equal("", fields.GetProperty("flag").GetString());
        // The row keeps flag-us but what was sent is the baseline: an undeclared flag never turns the row amber.
        service.Observe(_state);
        Assert.DoesNotContain("flag", service.DirtyFieldsOnAir(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!.Id));
    }

    /// <summary>A Shot Layout with row settings sends the resolver's fields (row values plus its overrides), which never pass RowFields:
    /// the guard is applied there too.</summary>
    [Fact]
    public async Task UndeclaredFlagAssetIsSentEmptyByAShotLayout()
    {
        var (library, service) = await BuildWithQuestionDesign(UndeclaredFlagDesign());
        await ApproveHendersonQuestion(service);
        var sent = await CueQuestionLayout(library, service, ("name", "Layout Q"));
        Assert.All(sent, fields => Assert.Equal("", fields.GetProperty("flag").GetString()));
        Assert.Contains(sent, fields => fields.GetProperty("name").GetString() == "Layout Q");
    }

    /// <summary>Final fix wave M4: a template that declares the flag asset gets it unchanged.</summary>
    [Fact]
    public async Task ADeclaredFlagAssetIsSentUnchanged()
    {
        var (_, service) = await BuildWithQuestionDesign(Oh2LikeDesign());
        await ApproveHendersonQuestion(service);
        var fields = await ShowQuestionFields(service);
        Assert.Equal(("Jeff Veley", "Henderson, TX", "flag-us"), (fields.GetProperty("asker").GetString(), fields.GetProperty("location").GetString(), fields.GetProperty("flag").GetString()));
    }

    /// <summary>Final fix wave M5: a Designer string field that happens to be called <c>flag</c> is not an image and is never touched.</summary>
    [Fact]
    public async Task AStringFieldNamedFlagIsUntouched()
    {
        var (_, service) = await BuildWithQuestionDesign(QuestionDesign("design-string-flag", [("name", "string", ""), ("title", "string", ""), ("flag", "string", "")]));
        await ApproveHendersonQuestion(service);
        Assert.Equal("flag-us", (await ShowQuestionFields(service)).GetProperty("flag").GetString());
    }

    /// <summary>Final fix wave C1: the oh2 template's sample defaults (Maya Okafor, Lagos NG, flag-ng) never reach air. A Q&amp;A row
    /// that holds only name and title (saved before the upgrade, or a look changed to oh2 over an older question) sends "" for the
    /// other question keys by Show, by a Shot Layout and in its thumbnail; a new Q&amp;A row is seeded with "" for every question key.</summary>
    [Fact]
    public async Task AQuestionRowWithOnlyNameAndTitleSendsNoSampleDefaults()
    {
        var (library, service) = await BuildWithQuestionDesign(Oh2LikeDesign(), SparseQuestion);
        var shown = await ShowQuestionFields(service);
        Assert.Equal(("Old?", "from Ann"), (shown.GetProperty("name").GetString(), shown.GetProperty("title").GetString()));
        foreach (var key in new[] { "asker", "location", "flag", "topic" }) Assert.Equal("", shown.GetProperty(key).GetString());
        var thumbnail = (JsonElement)GraphicsRowThumbnails.RequestFor(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, _state, library.Document, null)!["fields"]!;
        foreach (var key in new[] { "asker", "location", "flag", "topic" }) Assert.Equal("", thumbnail.GetProperty(key).GetString());

        var added = GraphicsWorkspaceLibrary.OhgFeedRows(Oh2LikeDesign(), null, []);
        var question = added.Single(r => r.Feed == GraphicsPlaylistRow.QuestionFeed);
        foreach (var key in QuestionKeys) Assert.Equal("", Field(question, key));
    }

    private static readonly Dictionary<string, string> SparseQuestion = new() { ["name"] = "Old?", ["title"] = "from Ann" };

    [Fact]
    public async Task AQuestionRowWithOnlyNameAndTitleSendsNoSampleDefaultsByAShotLayout()
    {
        var (library, service) = await BuildWithQuestionDesign(Oh2LikeDesign(), SparseQuestion);
        foreach (var fields in await CueQuestionLayout(library, service, ("name", "Layout Q")))
            foreach (var key in new[] { "asker", "location", "flag", "topic" }) Assert.Equal("", fields.GetProperty(key).GetString());
    }

    /// <summary>Final fix wave I3 (controller ruling): the flag follows the location actually sent. Editing the row's location (the rail's
    /// EDIT box) recomputes the flag from that location when it is sent.</summary>
    [Fact]
    public async Task AnEditedLocationRecomputesTheFlag()
    {
        var (library, service) = await BuildWithQuestionDesign(Oh2LikeDesign());
        await ApproveHendersonQuestion(service);
        var row = service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!;
        Assert.True(await library.SavePlaylistAsync([.. service.Playlist.Select(r => r.Id == row.Id ? GraphicsRowFields.WithText(r, "location", "Oslo, Norway") : r)]), library.Status);
        Assert.Equal("flag-us", Field(service.FeedRow(GraphicsPlaylistRow.QuestionFeed)!, "flag")); // stale on the row ...
        var shown = await ShowQuestionFields(service);
        Assert.Equal(("Oslo, Norway", "flag-no"), (shown.GetProperty("location").GetString(), shown.GetProperty("flag").GetString())); // ... recomputed when sent
    }

    /// <summary>Final fix wave I3: a Shot Layout override of the location carries its own flag.</summary>
    [Fact]
    public async Task ALayoutLocationOverrideRecomputesTheFlag()
    {
        var (library, service) = await BuildWithQuestionDesign(Oh2LikeDesign());
        await ApproveHendersonQuestion(service);
        var sent = await CueQuestionLayout(library, service, ("location", "Oslo, Norway"));
        Assert.All(sent, fields => Assert.Equal(("Oslo, Norway", "flag-no"), (fields.GetProperty("location").GetString(), fields.GetProperty("flag").GetString())));
    }
}
