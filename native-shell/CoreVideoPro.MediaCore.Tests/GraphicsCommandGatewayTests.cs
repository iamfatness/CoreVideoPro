using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsCommandGatewayTests
{
    /// <summary>P3 final review M1: a raw NUL byte in a source file (written for '\0') makes grep and diff tools treat the file as binary
    /// and hides the line in reviews. No graphics source in the shells or the core carries one.</summary>
    [Fact]
    public void GraphicsSourcesCarryNoRawNulByte()
    {
        var roots = new[] { "native-shell", "native/src/graphics", "native/tests", "mac-shell/Sources" }.Select(r => Path.Combine(ControlRepoPaths.Root, r)).Where(Directory.Exists);
        var offenders = roots.SelectMany(root => Directory.EnumerateFiles(root, "*.*", SearchOption.AllDirectories))
            .Where(path => Path.GetExtension(path) is ".cs" or ".cpp" or ".h" or ".swift" && !path.Contains($"{Path.DirectorySeparatorChar}obj{Path.DirectorySeparatorChar}") &&
                !path.Contains($"{Path.DirectorySeparatorChar}bin{Path.DirectorySeparatorChar}"))
            .Where(path => Array.IndexOf(File.ReadAllBytes(path), (byte)0) >= 0)
            .Select(path => Path.GetRelativePath(ControlRepoPaths.Root, path)).ToArray();
        Assert.True(offenders.Length == 0, "Raw NUL byte in: " + string.Join(", ", offenders));
    }

    [Fact]
    public async Task PublicGraphicsCommandCannotClaimTheSocialReviewClient()
    {
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed },
            (commands, _) => throw new InvalidOperationException("A social command reached the native transport."));
        var forged = JsonSerializer.Serialize(new { schemaVersion = 1, requestId = "forged",
            clientId = "graphics-social-review", coreEpoch = Observed.CoreEpoch, instanceId = "social-review-card",
            expectedRevision = 1, action = "show", target = "cue" });
        var refused = await gateway.InvokeAsync("graphics.instance.trigger", forged);
        Assert.False(refused.Accepted);
        Assert.Equal("social-graphics-require-operator-review", refused.Reason);
    }

    // P1 Task 10 (#1166): graphics.authority.set keeps its id but only selects instances. "legacy" is refused with
    // the retired reason before anything reaches the core, whether or not a core is running.
    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public async Task AuthoritySetLegacyIsRefusedWithTheRetiredReason(bool running)
    {
        var sent = new List<NativeMediaCoreCommand>();
        var gateway = new GraphicsCommandGateway(() => running, () => new() { Graphics = Observed }, (commands, _) => {
            sent.Add(commands[0]); return Task.FromResult(Ack(commands[0]));
        });
        foreach (var family in new[] { "lower-third", "bug" }) {
            var refused = await gateway.InvokeAsync("graphics.authority.set", Request($"\"family\":\"{family}\",\"authority\":\"legacy\"", "retire-" + family));
            Assert.False(refused.Accepted);
            Assert.Equal(GraphicsCommandGateway.LegacyAuthorityRetired, refused.Reason);
            Assert.Equal("The legacy lower third was retired in 1.3.", refused.Reason);
        }
        Assert.Empty(sent);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.authority.set", Request("\"family\":\"lower-third\",\"authority\":\"legacy\""), Observed, out _, out _, out var error));
        Assert.Equal(GraphicsCommandGateway.LegacyAuthorityRetired, error);
        if (!running) return;
        Assert.True((await gateway.InvokeAsync("graphics.authority.set", Request("\"family\":\"lower-third\",\"authority\":\"instances\"", "adopt"))).Accepted);
        Assert.Equal("graphics-authority-set", Assert.Single(sent).Type);
    }

    /// <summary>Programme final review I3: the core's capacity code never reaches a reply (UI, Companion, the control API): it is the
    /// operator words with what to do.</summary>
    [Fact]
    public async Task TheCoresCapacityRefusalIsReturnedInOperatorWords()
    {
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed },
            (commands, _) => Task.FromResult(Ack(commands[0], accepted: false, reason: "instance-capacity")));
        var refused = await gateway.InvokeAsync("graphics.program.clear", Request("\"channel\":\"all\"", "full"));
        Assert.False(refused.Accepted);
        Assert.Equal(GraphicsOperateWords.CapacityFull, refused.Reason);
    }

    private sealed class HeldPackageReader : IGraphicsPackageReader
    {
        public TaskCompletionSource<GraphicsPackageInput> Completion { get; } = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public Task<GraphicsPackageInput> ReadAsync(string archivePath, CancellationToken cancellation = default) => Completion.Task.WaitAsync(cancellation);
    }
    [Fact]
    public async Task PackageExpansionCannotBlockManualClearAndOnlyVerifiedManifestReachesNative()
    {
        var packages = new HeldPackageReader(); var sent = new List<NativeMediaCoreCommand>();
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed }, (commands, _) => {
            sent.Add(commands[0]); return Task.FromResult(Ack(commands[0]));
        }, packages);
        var imported = gateway.InvokeAsync("graphics.template.install", Request("\"packagePath\":\"C:/package.zip\"", "import-package"));
        Assert.False(imported.IsCompleted);
        Assert.True((await gateway.InvokeAsync("graphics.program.clear", Request("\"channel\":\"all\"", "clear-now"))).Accepted);
        Assert.Single(sent); Assert.Equal("graphics-program-clear", sent[0].Type);
        packages.Completion.SetResult(new("{\"schemaVersion\":1}", "C:/verified-cache"));
        Assert.True((await imported).Accepted);
        var input = sent[1].ExtensionData!["graphics"];
        Assert.False(input.TryGetProperty("packagePath", out _));
        Assert.Equal("C:/verified-cache", input.GetProperty("packageRoot").GetString());
        Assert.Equal("{\"schemaVersion\":1}", input.GetProperty("manifest").GetString());
    }
    /// <summary>F.0 fix I1: a template the core lists (summary) whose full row is still being fetched is installed: create is accepted and
    /// its fields go to the core, which validates them.</summary>
    [Fact]
    public void CreateForAnInstalledTemplateWhoseRowIsStillBeingFetchedIsAccepted()
    {
        var request = Request("\"templateId\":\"corporate-lower-third\",\"templateVersion\":1,\"scope\":\"global\",\"fields\":{\"name\":\"Guest\",\"role\":\"Host\"}");
        var filling = Observed with { Templates = [], TemplatesComplete = false,
            TemplateSummary = [new() { TemplateId = "corporate-lower-third", TemplateVersion = 1, Runtime = "declarative", BuiltIn = true, SummaryOnly = true }] };
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.create", request, filling, out var command, out _, out var error), error);
        Assert.Equal("Host", command!.ExtensionData!["graphics"].GetProperty("fields").GetProperty("role").GetString());
        var gone = filling with { TemplateSummary = [] };
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.create", request, gone, out _, out _, out _));
    }

    [Fact]
    public void DeclarativeTemplateMustBeAdvertisedAndCannotAcceptIgnoredCompatibilitySliders()
    {
        var request = Request("\"templateId\":\"corporate-lower-third\",\"templateVersion\":1,\"scope\":\"global\",\"fields\":{\"name\":\"Guest\",\"title\":\"\"}");
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.create", request, Observed, out _, out _, out _));
        var advertised = Observed with { Templates = [new() { TemplateId = "corporate-lower-third", TemplateVersion = 1, Runtime = "declarative",
            Fields = [new() { Id = "name", Type = "string", MaxLength = 256 }, new() { Id = "title", Type = "string" }] }] };
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.create", request, advertised, out var command, out _, out _));
        Assert.Equal("", command!.ExtensionData!["graphics"].GetProperty("fields").GetProperty("title").GetString());
        var patch = advertised with { Instances = [new() { InstanceId = "featured", TemplateId = "corporate-lower-third", Revision = 1 }] };
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.update", Request("\"target\":\"cue\",\"style\":{\"width\":0.7}"), patch, out _, out _, out _));
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.update", Request("\"target\":\"cue\",\"style\":{\"fontFamily\":\"Segoe UI\",\"safeOffsetX\":0.1}"), patch, out _, out _, out _));
    }

    // P2 Task 10: a row thumbnail has no instance. Its fields are judged against the template the request names, exactly as
    // graphics.instance.create judges them, and the request needs no instanceId or revision.
    [Fact]
    public void TemplateThumbnailValidatesDeclarativeFieldsWithoutAnInstance()
    {
        string Thumbnail(string extra) => "{\"schemaVersion\":1,\"requestId\":\"thumb-one\",\"clientId\":\"operator\",\"coreEpoch\":\"test-core\"," +
            "\"subjectId\":\"row-title\",\"templateId\":\"corporate-lower-third\",\"templateVersion\":1," + extra + "}";
        var advertised = Observed with { Templates = [new() { TemplateId = "corporate-lower-third", TemplateVersion = 1, Runtime = "declarative",
            Fields = [new() { Id = "name", Type = "string", MaxLength = 8 }] }] };
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.template.thumbnail", Thumbnail("\"fields\":{\"name\":\"Guest\"},\"palette\":{\"brand.primary\":\"#112233FF\"}"),
            advertised, out var command, out _, out _));
        Assert.Equal("graphics-template-thumbnail", command!.Type);
        Assert.Equal("row-title", command.ExtensionData!["graphics"].GetProperty("subjectId").GetString());
        // A field the template does not declare, or a value past its bound, is refused before the core sees it.
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.template.thumbnail", Thumbnail("\"fields\":{\"ghost\":\"x\"}"), advertised, out _, out _, out _));
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.template.thumbnail", Thumbnail("\"fields\":{\"name\":\"far too long\"}"), advertised, out _, out _, out _));
        // Declarative styles carry only the consumed keys, the same rule a create has.
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.template.thumbnail", Thumbnail("\"style\":{\"width\":0.7}"), advertised, out _, out _, out _));
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.template.thumbnail", Thumbnail("\"style\":{\"fontFamily\":\"Segoe UI\"}"), advertised, out _, out _, out _));
    }

    // W5 Task 5.3 (5.2 review): the retain list is bounded at the gateway to the core's 32 subjects.
    [Fact]
    public void ThumbnailRetainAcceptsThirtyTwoSubjectsAndRefusesThirtyThree()
    {
        string Retain(int count) => "{\"schemaVersion\":1,\"requestId\":\"thumb-retain\",\"clientId\":\"operator\",\"coreEpoch\":\"test-core\",\"retainSubjects\":[" +
            string.Join(",", Enumerable.Range(0, count).Select(i => "\"row-" + i + "\"")) + "]}";
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.template.thumbnail", Retain(32), Observed, out _, out _, out _));
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.template.thumbnail", Retain(33), Observed, out _, out _, out var error));
        Assert.Equal("invalid-thumbnail-retain", error);
    }

    // Row thumbnails are cosmetic: an operator command is never refused or delayed by one, and a thumbnail yields to an operator.
    [Fact]
    public async Task OperatorCommandIsNotRefusedWhileAThumbnailIsInFlightAndThumbnailsYield()
    {
        var advertised = Observed with { Templates = [new() { TemplateId = "corporate-lower-third", TemplateVersion = 1, Runtime = "declarative", Fields = [new() { Id = "name", Type = "string" }] }] };
        var thumbnailHeld = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously); var operatorHeld = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var thumbnailStarted = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously); var operatorStarted = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = advertised }, async (commands, _) => {
            if (commands[0].Type == "graphics-template-thumbnail") { thumbnailStarted.TrySetResult(); await thumbnailHeld.Task; }
            else { operatorStarted.TrySetResult(); await operatorHeld.Task; }
            return Ack(commands[0], reason: "ok") with { Graphics = advertised with { LastResult = new() { RequestId = commands[0].ExtensionData!["graphics"].GetProperty("requestId").GetString()!, Accepted = true, Reason = "ok" } } };
        });
        string Thumb(string id) => "{\"schemaVersion\":1,\"requestId\":\"" + id + "\",\"clientId\":\"graphics-thumbnails\",\"coreEpoch\":\"test-core\",\"subjectId\":\"row-a\",\"templateId\":\"corporate-lower-third\",\"templateVersion\":1}";
        var thumbnail = gateway.InvokeAsync("graphics.template.thumbnail", Thumb("thumb-one"));
        await thumbnailStarted.Task;
        // A second thumbnail while one is in flight yields (transient), it never queues behind it.
        Assert.Equal(GraphicsCommandGateway.ThumbnailYielded, (await gateway.InvokeAsync("graphics.template.thumbnail", Thumb("thumb-two"))).Reason);
        // The operator's Show is admitted at once, not "overloaded".
        var operatorShow = gateway.InvokeAsync("graphics.instance.trigger", Request("\"action\":\"show\"", "operator-show"));
        await operatorStarted.Task;
        Assert.False(operatorShow.IsCompleted);
        // And while the operator command is in flight a thumbnail is not sent at all.
        Assert.Equal(GraphicsCommandGateway.ThumbnailYielded, (await gateway.InvokeAsync("graphics.template.thumbnail", Thumb("thumb-three"))).Reason);
        thumbnailHeld.SetResult(); operatorHeld.SetResult();
        Assert.True((await operatorShow).Accepted);
        Assert.True((await thumbnail).Accepted);
    }

    // Task 12: row thumbnail pixels are fetched on the same cosmetic lane. A fetch yields to an operator command (and to another
    // thumbnail send), and an operator command is never refused or delayed because a fetch is in flight.
    [Fact]
    public async Task ThumbnailFetchSharesTheThumbnailLaneAndYieldsToOperators()
    {
        var fetchHeld = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously); var operatorHeld = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var fetchStarted = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously); var operatorStarted = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var fetched = new List<string[]>();
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed }, async (commands, _) => {
            operatorStarted.TrySetResult(); await operatorHeld.Task;
            return Ack(commands[0], reason: "ok") with { Graphics = Observed with { LastResult = new() { RequestId = commands[0].ExtensionData!["graphics"].GetProperty("requestId").GetString()!, Accepted = true, Reason = "ok" } } };
        }, fetch: async (keys, _) => {
            lock (fetched) fetched.Add([.. keys]);
            fetchStarted.TrySetResult(); await fetchHeld.Task;
            return new NativeGraphicsThumbnailFetchResult { Accepted = true, Thumbnails = [new() { Key = keys[0], Revision = 3, Width = 160, Height = 90, PngBase64 = "AA==" }] };
        });
        var fetch = gateway.FetchThumbnailsAsync(["abc"]);
        await fetchStarted.Task;
        // A second fetch while one is in flight yields (transient); it never queues behind it.
        Assert.Equal(GraphicsCommandGateway.ThumbnailYielded, (await gateway.FetchThumbnailsAsync(["def"])).Reason);
        // The operator's Show is admitted at once, not "overloaded".
        var operatorShow = gateway.InvokeAsync("graphics.instance.trigger", Request("\"action\":\"show\"", "operator-show"));
        await operatorStarted.Task;
        fetchHeld.SetResult();
        var first = await fetch;
        Assert.True(first.Accepted);
        Assert.Equal(("abc", 3L), (first.Thumbnails[0].Key, first.Thumbnails[0].Revision));
        // While the operator command is in flight a fetch is not sent at all.
        Assert.Equal(GraphicsCommandGateway.ThumbnailYielded, (await gateway.FetchThumbnailsAsync(["abc"])).Reason);
        operatorHeld.SetResult();
        Assert.True((await operatorShow).Accepted);
        Assert.Single(fetched);
        // Bounded before the transport: 1..16 keys.
        Assert.Equal("invalid-thumbnail-fetch", (await gateway.FetchThumbnailsAsync([])).Reason);
        Assert.Equal("invalid-thumbnail-fetch", (await gateway.FetchThumbnailsAsync(Enumerable.Range(0, 17).Select(i => "k" + i).ToArray())).Reason);
        Assert.Single(fetched);
        // A gateway with no fetch transport says so (the row keeps its placeholder), it never throws.
        var bare = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed }, (commands, _) => throw new InvalidOperationException());
        Assert.Equal("thumbnail-fetch-unavailable", (await bare.FetchThumbnailsAsync(["abc"])).Reason);
    }

    [Fact]
    public void ImportsAreBoundedOpaqueNativeWorkAndInstalledVersionsUseTypedFields()
    {
        var request = JsonSerializer.Serialize(new { schemaVersion = 1, requestId = "import-one", clientId = "operator",
            coreEpoch = "test-core", manifest = "{\"schemaVersion\":1}" });
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.template.install", request, Observed, out var install, out _, out _));
        Assert.Equal("graphics-template-install", install!.Type);
        Assert.Equal("{\"schemaVersion\":1}", install.ExtensionData!["graphics"].GetProperty("manifest").GetString());
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.template.install", Request(), Observed, out _, out _, out _));
        request = JsonSerializer.Serialize(new { schemaVersion = 1, requestId = "large", clientId = "operator",
            coreEpoch = "test-core", manifest = new string('x', 256 * 1024 + 1) });
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.template.install", request, Observed, out _, out _, out _));
        var advertised = Observed with { Templates = [new() { TemplateId = "interview", TemplateVersion = 2, Runtime = "declarative",
            Fields = [new() { Id = "value", Type = "number", Minimum = 0, Maximum = 100 }, new() { Id = "enabled", Type = "boolean" }] }] };
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.create",
            Request("\"templateId\":\"interview\",\"templateVersion\":2,\"scope\":\"global\",\"fields\":{\"value\":42,\"enabled\":true}"), advertised, out _, out _, out _));
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.create",
            Request("\"templateId\":\"interview\",\"templateVersion\":2,\"scope\":\"global\",\"fields\":{\"value\":101}"), advertised, out _, out _, out _));
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.create",
            Request("\"templateId\":\"interview\",\"templateVersion\":3,\"scope\":\"global\""), advertised, out _, out _, out _));
    }
    [Fact]
    public async Task InterveningClientResultDoesNotLoseCorrelatedResultHistory()
    {
        var gateway=new GraphicsCommandGateway(()=>true,()=>new() {Graphics=Observed},(commands,_)=>Task.FromResult(new NativeMediaCoreStateSnapshot {Graphics=Observed with {
            LastResult=new() {RequestId="other-client",Accepted=true},Operations=[new() {ClientId="operator",RequestId="request-one",Accepted=true,Reason="queued"}]}}));
        var result=await gateway.InvokeAsync("graphics.program.clear",Request("\"channel\":\"all\""));
        Assert.True(result.Accepted);Assert.Equal("queued",result.Reason);
    }
    [Fact]
    public void AutomationRejectsUnqualifiedOverridesAndPreservesExplicitBlankSecondary()
    {
        var identity=new CoreVideoPro.MediaCore.Contracts.SourceInstanceIdentity {SourceId="zoom:7",InstanceId="guest",ProcessEpoch="meeting",Generation=2};
        string Input(object configuration)=>JsonSerializer.Serialize(new {schemaVersion=1,requestId="rules",clientId="operator",coreEpoch="test-core",expectedAutomationRevision=1,configuration},new JsonSerializerOptions(JsonSerializerDefaults.Web));
        var rules=new[] {new GraphicsAutomationRule {Id="intro",InstanceId="featured"}};
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.automation.configure",Input(new {rules,sourceTexts=new Dictionary<string,object>{{"zoom:7",new {name="Old"}}}}),Observed,out _,out _,out _));
        var good=Input(new GraphicsAutomationConfiguration {Rules=rules,SourceTexts=new Dictionary<string,GraphicsAutomationSourceText>{{"zoom:7",new() {Binding=identity,Secondary=""}}}});
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.automation.configure",good,Observed,out var command,out _,out _));
        Assert.Equal("",command!.ExtensionData!["graphics"].GetProperty("configuration").GetProperty("sourceTexts").GetProperty("zoom:7").GetProperty("secondary").GetString());
    }
    [Fact]
    public void AtomicAutomaticEnableRequiresCurrentConfigurationAndActivationFences()
    {
        const string intent="\"action\":\"enable-automatic\",\"mode\":\"automatic\",\"expectedAutomationRevision\":2";
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.automation.control",Request(intent),Observed,out _,out _,out _));
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.automation.control",Request(intent+",\"expectedActivationRevision\":5"),Observed,out _,out _,out _));
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.automation.control",Request(intent.Replace("\"mode\":\"automatic\"", "\"mode\":\"rehearsal\"")+",\"expectedActivationRevision\":5"),Observed,out _,out _,out _));
    }
    [Fact]
    public void SlotFieldsAreAcceptedOnCreateAndUpdateAndUnknownSlotIsRefused()
    {
        var advertised = Observed with { Templates = [new() { TemplateId = "corporate-lower-third", TemplateVersion = 1, Runtime = "declarative",
            Fields = [new() { Id = "name", Type = "string", MaxLength = 256 }] }] };
        var create = "\"templateId\":\"corporate-lower-third\",\"templateVersion\":1,\"scope\":\"global\",\"fields\":{\"name\":\"G\"}";
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.create", Request(create + ",\"slot\":\"lower-third\",\"stack\":false,\"slotGroup\":\"g1\""), advertised, out var command, out _, out _));
        Assert.Equal("lower-third", command!.ExtensionData!["graphics"].GetProperty("slot").GetString());
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.update", Request("\"target\":\"cue\",\"slot\":\"full-screen\",\"stack\":true"), advertised, out _, out _, out _));
        foreach (var action in new[] { "graphics.instance.update", "graphics.instance.create" })
        {
            var body = action.EndsWith("create", StringComparison.Ordinal) ? create + "," : "\"target\":\"cue\",";
            Assert.False(GraphicsCommandRequest.TryBuild(action, Request(body + "\"slot\":\"nowhere\""), advertised, out _, out _, out var error));
            Assert.Equal("invalid-slot", error);
            Assert.False(GraphicsCommandRequest.TryBuild(action, Request(body + "\"slot\":7"), advertised, out _, out _, out error));
            Assert.Equal("invalid-slot", error);
            Assert.False(GraphicsCommandRequest.TryBuild(action, Request(body + "\"stack\":\"yes\""), advertised, out _, out _, out _));
        }
    }

    [Fact]
    public async Task SlotsConfigureNeedsNoInstanceAndValidatesBothKeys()
    {
        var sent = new List<NativeMediaCoreCommand>();
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed }, (commands, _) => { sent.Add(commands[0]); return Task.FromResult(Ack(commands[0], reason: "graphics-slots-configured")); });
        string Bare(string extra, string id) => "{\"schemaVersion\":1,\"requestId\":\"" + id + "\",\"clientId\":\"operator\",\"coreEpoch\":\"test-core\"," + extra + "}";
        var ok = await gateway.InvokeAsync("graphics.slots.configure", Bare("\"replaceTiming\":\"wait\",\"lowerThirdSuspendsTileNames\":false", "slots-ok"));
        Assert.True(ok.Accepted); Assert.Equal("graphics-slots-configure", Assert.Single(sent).Type);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.slots.configure", Bare("\"replaceTiming\":\"later\",\"lowerThirdSuspendsTileNames\":true", "a"), Observed, out _, out _, out var error));
        Assert.Equal("invalid-slot-settings", error);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.slots.configure", Bare("\"replaceTiming\":\"wait\",\"lowerThirdSuspendsTileNames\":\"no\"", "b"), Observed, out _, out _, out error));
        Assert.Equal("invalid-slot-settings", error);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.slots.configure", Bare("\"replaceTiming\":\"wait\"", "c"), Observed, out _, out _, out _));
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.slots.configure", Bare("\"lowerThirdSuspendsTileNames\":true", "d"), Observed, out _, out _, out _));
        Assert.Single(sent);
    }

    [Fact]
    public async Task TieFieldsAreAcceptedAndArraysValidated()
    {
        var sent = new List<NativeMediaCoreCommand>();
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed }, (commands, _) => { sent.Add(commands[0]); return Task.FromResult(Ack(commands[0])); });
        const string create = "\"templateId\":\"compact-solid\",\"templateVersion\":1,\"fields\":{\"name\":\"A\",\"title\":\"\"},";
        Assert.True((await gateway.InvokeAsync("graphics.instance.create", Request(create + "\"scope\":\"scene\",\"sceneIds\":[\"a\",\"b\"],\"followScene\":true", "ties-ok"))).Accepted);
        Assert.True((await gateway.InvokeAsync("graphics.instance.create", Request(create + "\"scope\":\"global\",\"exceptSceneIds\":[\"a\"]", "except-ok"))).Accepted);
        Assert.True((await gateway.InvokeAsync("graphics.instance.update", Request("\"target\":\"cue\",\"scope\":\"scene\",\"sceneIds\":[\"a\"],\"exceptSceneIds\":[],\"followScene\":true", "upd-ok"))).Accepted);
        Assert.Equal(3, sent.Count);
        var seventeen = string.Join(",", Enumerable.Range(0, 17).Select(n => $"\"s{n}\""));
        foreach (var bad in new[] { $"\"scope\":\"scene\",\"sceneIds\":[{seventeen}]", "\"scope\":\"scene\",\"sceneIds\":[\"a\",\"a\"]", "\"scope\":\"scene\",\"sceneIds\":[\"\"]",
            "\"scope\":\"scene\",\"sceneIds\":[1]", "\"scope\":\"scene\",\"sceneIds\":\"a\"", "\"scope\":\"global\",\"exceptSceneIds\":[\"a\\u0000\"]",
            $"\"scope\":\"global\",\"exceptSceneIds\":[\"{new string('x', 257)}\"]", "\"scope\":\"scene\",\"sceneIds\":[\"a\"],\"followScene\":\"yes\"" })
        {
            Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.create", Request(create + bad), Observed, out _, out _, out var error), bad);
            Assert.Equal("invalid-scope", error);
        }
        // The core's scope rules, mirrored: both id forms, none, and global with scenes are refused. A global row may follow scenes
        // (solo names S12: Tile names follows every scene but its excepted ones).
        foreach (var bad in new[] { "\"scope\":\"scene\",\"sceneId\":\"a\",\"sceneIds\":[\"b\"]", "\"scope\":\"scene\"", "\"scope\":\"global\",\"sceneIds\":[\"a\"]",
            "\"scope\":\"global\",\"sceneId\":\"a\"" })
            Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.create", Request(create + bad), Observed, out _, out _, out _), bad);
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.create", Request(create + "\"scope\":\"global\",\"exceptSceneIds\":[\"s\"],\"followScene\":true"), Observed, out _, out _, out var followError), followError);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.update", Request("\"target\":\"cue\",\"scope\":\"scene\",\"sceneIds\":[" + seventeen + "]"), Observed, out _, out _, out _));
        Assert.Equal(3, sent.Count);
    }

    [Fact]
    public async Task CutTiesNeedsNoInstance()
    {
        var sent = new List<NativeMediaCoreCommand>();
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed }, (commands, _) => { sent.Add(commands[0]); return Task.FromResult(Ack(commands[0], reason: "graphics-cut-ties-set")); });
        string Bare(string extra, string id) => "{\"schemaVersion\":1,\"requestId\":\"" + id + "\",\"clientId\":\"operator\",\"coreEpoch\":\"test-core\"," + extra + "}";
        var ok = await gateway.InvokeAsync("graphics.cut.ties", Bare("\"sceneId\":\"interview\",\"suppressEntries\":true", "cut-ok"));
        Assert.True(ok.Accepted); Assert.Equal("graphics-cut-ties", Assert.Single(sent).Type);
        Assert.True((await gateway.InvokeAsync("graphics.cut.ties", Bare("\"sceneId\":\"\",\"suppressEntries\":false", "cut-clear"))).Accepted);
        Assert.Contains("graphics.cut.ties", GraphicsCommandRequest.Actions);
        foreach (var bad in new[] { "\"sceneId\":\"a\"", "\"suppressEntries\":true", "\"sceneId\":\"\",\"suppressEntries\":true", "\"sceneId\":\"a\",\"suppressEntries\":\"yes\"", "\"sceneId\":7,\"suppressEntries\":true" })
            Assert.False(GraphicsCommandRequest.TryBuild("graphics.cut.ties", Bare(bad, "cut-bad"), Observed, out _, out _, out _), bad);
        Assert.Equal(2, sent.Count);
    }

    [Fact]
    public async Task GroupTriggerNeedsNoInstanceAndValidatesAction()
    {
        var sent = new List<NativeMediaCoreCommand>();
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed }, (commands, _) => { sent.Add(commands[0]); return Task.FromResult(Ack(commands[0], reason: "graphics-group-triggered")); });
        string Bare(string extra, string id) => "{\"schemaVersion\":1,\"requestId\":\"" + id + "\",\"clientId\":\"operator\",\"coreEpoch\":\"test-core\"," + extra + "}";
        foreach (var action in new[] { "show", "hide" })
            Assert.True((await gateway.InvokeAsync("graphics.group.trigger", Bare("\"slotGroup\":\"tile-names\",\"action\":\"" + action + "\"", "grp-" + action))).Accepted);
        Assert.All(sent, c => Assert.Equal("graphics-group-trigger", c.Type));
        Assert.Contains("graphics.group.trigger", GraphicsCommandRequest.Actions);
        foreach (var bad in new[] { "\"slotGroup\":\"g\"", "\"action\":\"show\"", "\"slotGroup\":\"g\",\"action\":\"clear\"", "\"slotGroup\":\"\",\"action\":\"show\"", "\"slotGroup\":7,\"action\":\"show\"",
            "\"slotGroup\":\"g\",\"action\":\"show\",\"instanceId\":\"x\"", "\"slotGroup\":\"g\",\"action\":\"show\",\"expectedRevision\":1" })
            Assert.False(GraphicsCommandRequest.TryBuild("graphics.group.trigger", Bare(bad, "grp-bad"), Observed, out _, out _, out _), bad);
        Assert.Equal(2, sent.Count);
        // excludeIds (P4 N3): up to 32 distinct valid instance ids, group trigger only.
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.group.trigger", Bare("\"slotGroup\":\"g\",\"action\":\"show\",\"excludeIds\":[\"plate-a\",\"plate-b\"]", "grp-ex"), Observed, out _, out _, out _));
        var thirtyThree = string.Join(",", Enumerable.Range(0, 33).Select(i => "\"p" + i + "\""));
        foreach (var bad in new[] { "\"excludeIds\":\"plate-a\"", "\"excludeIds\":[\"a\",\"a\"]", "\"excludeIds\":[\"Bad Id\"]", "\"excludeIds\":[1]", "\"excludeIds\":[" + thirtyThree + "]" })
            Assert.False(GraphicsCommandRequest.TryBuild("graphics.group.trigger", Bare("\"slotGroup\":\"g\",\"action\":\"show\"," + bad, "grp-bad"), Observed, out _, out _, out _), bad);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.update", Bare("\"excludeIds\":[\"a\"],\"instanceId\":\"a\",\"expectedRevision\":1,\"target\":\"cue\"", "grp-bad2"), Observed, out _, out _, out _));
    }

    [Fact]
    public void TileAndWhileUndrawnTravelOnCreateAndUpdate()
    {
        var observed = Observed with { Templates = [new() { TemplateId = "tn", TemplateVersion = 1, Runtime = "declarative", Fields = [new() { Id = "name", Type = "string" }] }] };
        string Body(string extra) => "{\"schemaVersion\":1,\"requestId\"" + ":\"t1\",\"clientId\":\"operator\",\"coreEpoch\":\"test-core\"," + extra + "}";
        var tile = "\"tile\":{\"compactTemplateId\":\"tn-c\",\"compactTemplateVersion\":1}";
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.create", Body("\"instanceId\":\"p1\",\"templateId\":\"tn\",\"templateVersion\":1,\"scope\":\"global\",\"slotGroup\":\"g\"," + tile), observed, out _, out _, out var e1), e1);
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.update", Body("\"instanceId\":\"featured\",\"expectedRevision\":1,\"target\":\"program\",\"whileUndrawn\":true,\"fields\":{}"), observed, out _, out _, out var e2), e2);
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.update", Body("\"instanceId\":\"featured\",\"expectedRevision\":1,\"target\":\"cue\"," + tile), observed, out _, out _, out var e3), e3);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.update", Body("\"instanceId\":\"featured\",\"expectedRevision\":1,\"target\":\"program\",\"whileUndrawn\":\"yes\""), observed, out _, out _, out _));
    }

    private static NativeGraphicsState Observed => new()
    {
        SchemaVersion = 1, CoreEpoch = "test-core",
        Instances = [new() { InstanceId = "featured", Revision = 1, Fields = new() { Name = "Guest" } }]
    };

    [Fact]
    public void GroupTriggerAcceptsHoldWithoutExcludeIds()
    {
        static string Group(string action, string extra = "") =>
            "{\"schemaVersion\":1,\"requestId\":\"group-1\",\"clientId\":\"graphics-playout\",\"coreEpoch\":\"test-core\",\"slotGroup\":\"tile-names\",\"action\":\"" + action + "\"" + extra + "}";
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.group.trigger", Group("hold"), Observed, out _, out _, out var error), error);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.group.trigger", Group("hold", ",\"excludeIds\":[\"a\"]"), Observed, out _, out _, out error));
        Assert.Equal("invalid-group-trigger", error);
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.group.trigger", Group("toggle"), Observed, out _, out _, out error));
        Assert.Equal("invalid-group-trigger", error);
    }

    private static string Request(string extra = "", string id = "request-one") =>
        "{\"schemaVersion\":1,\"requestId\":\"" + id + "\",\"clientId\":\"operator\",\"coreEpoch\":\"test-core\"," +
        "\"instanceId\":\"featured\",\"expectedRevision\":1" + (extra.Length == 0 ? "" : "," + extra) + "}";

    private static NativeMediaCoreStateSnapshot Ack(NativeMediaCoreCommand command, bool accepted = true,
        string reason = "cue-accepted", string? id = null) => new()
    {
        Graphics = Observed with
        {
            LastResult = new()
            {
                RequestId = id ?? command.ExtensionData!["graphics"].GetProperty("requestId").GetString()!,
                Accepted = accepted, Reason = reason
            }
        }
    };

    [Fact]
    public async Task RealCommandShapePreservesExplicitBlankAndNativeAdmission()
    {
        NativeMediaCoreCommand? sent = null;
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed }, (commands, _) =>
        {
            sent = Assert.Single(commands);
            return Task.FromResult(Ack(sent));
        });
        var result = await gateway.InvokeAsync("graphics.instance.update", Request("\"target\":\"cue\",\"fields\":{\"title\":\"\"}"));
        Assert.True(result.Accepted);
        Assert.Equal("graphics-instance-update", sent!.Type);
        Assert.Equal("", sent.ExtensionData!["graphics"].GetProperty("fields").GetProperty("title").GetString());
        Assert.Equal(1, sent.ExtensionData["graphics"].GetProperty("expectedRevision").GetInt32());
        Assert.Equal("cue", sent.ExtensionData["graphics"].GetProperty("target").GetString());
    }

    [Theory]
    [InlineData("graphics.instance.cue", "\"rideTake\":true", true)]
    [InlineData("graphics.instance.cue", "\"rideTake\":false", true)]
    [InlineData("graphics.instance.cue", "\"rideTake\":\"yes\"", false)]
    [InlineData("graphics.instance.trigger", "\"action\":\"uncue\"", true)]
    [InlineData("graphics.instance.trigger", "\"action\":\"uncue\",\"target\":\"cue\"", false)]
    [InlineData("graphics.instance.trigger", "\"action\":\"hide\",\"rideTake\":true", false)]
    [InlineData("graphics.instance.trigger", "\"action\":\"pause\"", true)]
    [InlineData("graphics.instance.trigger", "\"action\":\"resume\"", true)]
    [InlineData("graphics.instance.trigger", "\"action\":\"restart\"", true)]
    [InlineData("graphics.instance.trigger", "\"action\":\"restart\",\"target\":\"cue\"", false)]
    public void PlayoutCueAndTriggerOptionsReachTheCoreUnchanged(string action, string extra, bool accepted)
    {
        Assert.Equal(accepted, GraphicsCommandRequest.TryBuild(action, Request(extra), Observed, out var command, out _, out _));
        if (!accepted) return;
        var sent = command!.ExtensionData!["graphics"];
        if (action == "graphics.instance.cue") Assert.Equal(extra.EndsWith("true"), sent.GetProperty("rideTake").GetBoolean());
        else Assert.Equal(extra, $"\"action\":\"{sent.GetProperty("action").GetString()}\"");
    }

    [Theory]
    [InlineData("graphics.instance.trigger", "\"action\":\"show\",\"target\":\"preview\"")]
    [InlineData("graphics.instance.trigger", "\"action\":\"hide\",\"target\":\"cue\"")]
    [InlineData("graphics.instance.trigger", "\"action\":\"clear\",\"target\":\"cue\"")]
    [InlineData("graphics.instance.trigger", "\"action\":\"show\",\"target\":\"\"")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"target\":\"program\"")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"fields\":{\"name\":\"One\",\"name\":\"Two\"}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"style\":{\"nameSize\":\"huge\"}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"style\":{\"unknownSlider\":50}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"bindings\":{}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"sourceId\":\"zoom:44\"")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"binding\":{\"sourceId\":\"zoom:44\",\"instanceId\":\"source-one\",\"processEpoch\":2,\"generation\":1}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"binding\":{\"sourceId\":\"zoom:44\",\"instanceId\":\"source-one\",\"processEpoch\":\"epoch\",\"generation\":9007199254740992}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"binding\":{\"sourceId\":\"zoom:44\",\"instanceId\":\"source-one\",\"processEpoch\":\"epoch\",\"generation\":1,\"generation\":2}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"sourceId\":\"zoom:99\",\"binding\":{\"sourceId\":\"zoom:44\",\"instanceId\":\"source-one\",\"processEpoch\":\"epoch\",\"generation\":1}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"animations\":{\"in\":{\"type\":\"script\"}}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"animations\":{\"in\":{\"durationMs\":3001}}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"animations\":{\"in\":{\"direction\":\"diagonal\"}}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"animations\":{\"in\":{\"type\":\"fade\",\"type\":\"slide\"}}")]
    [InlineData("graphics.instance.update", "\"target\":\"cue\",\"animations\":{\"in\":{},\"in\":{}}")]
    [InlineData("graphics.program.clear", "\"channel\":\"unknown\"")]
    public async Task InvalidOrIgnoredLookingControlsNeverReachTheCore(string action, string extra)
    {
        var sends = 0;
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed }, (commands, _) =>
        {
            sends++;
            return Task.FromResult(Ack(commands[0]));
        });
        Assert.False((await gateway.InvokeAsync(action, Request(extra))).Accepted);
        Assert.Equal(0, sends);
    }

    [Fact]
    public void IntegerDecimalNotationAndPartialStyleAreAcceptedWithoutRewritingThePayload()
    {
        var request = Request("\"target\":\"cue\",\"style\":{\"version\":1.0,\"nameSize\":65}")
            .Replace("\"expectedRevision\":1", "\"expectedRevision\":1.0");
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.update", request, Observed, out var command, out _, out _));
        Assert.Equal("1.0", command!.ExtensionData!["graphics"].GetProperty("expectedRevision").GetRawText());
        Assert.Equal(65, command.ExtensionData["graphics"].GetProperty("style").GetProperty("nameSize").GetInt32());
    }

    [Fact]
    public void ShowFromCueKeepsItsExplicitTargetAndRevisionForNativeValidation()
    {
        var request = Request("\"target\":\"cue\",\"action\":\"show\"");
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.trigger", request, Observed, out var command, out _, out _));
        Assert.Equal("cue", command!.ExtensionData!["graphics"].GetProperty("target").GetString());
        Assert.Equal(1, command.ExtensionData["graphics"].GetProperty("expectedRevision").GetInt32());
    }

    [Fact]
    public void ValidNativeTransitionsRoundTripWithoutShellTiming()
    {
        var request = Request("\"target\":\"cue\",\"animations\":{\"in\":{\"type\":\"slide\",\"direction\":\"up\",\"durationMs\":250,\"easing\":\"ease-out\"},\"out\":{\"type\":\"fade\",\"durationMs\":300}}");
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.update", request, Observed, out var command, out _, out _));
        Assert.Equal(250, command!.ExtensionData!["graphics"].GetProperty("animations").GetProperty("in").GetProperty("durationMs").GetInt32());
        Assert.Equal("fade", command.ExtensionData["graphics"].GetProperty("animations").GetProperty("out").GetProperty("type").GetString());
    }

    [Fact]
    public void QualifiedBindingRoundTripsLosslesslyAndResetIsExplicit()
    {
        var request = Request("\"target\":\"cue\",\"binding\":{\"sourceId\":\"zoom:44\",\"instanceId\":\"source-one\",\"processEpoch\":\"native:18446744073709551615\",\"generation\":1.0}");
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.update", request, Observed, out var command, out _, out _));
        var binding = command!.ExtensionData!["graphics"].GetProperty("binding");
        Assert.Equal("native:18446744073709551615", binding.GetProperty("processEpoch").GetString());
        Assert.Equal("1.0", binding.GetProperty("generation").GetRawText());
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.update", Request("\"target\":\"cue\",\"binding\":null"), Observed, out command, out _, out _));
        Assert.Equal(JsonValueKind.Null, command!.ExtensionData!["graphics"].GetProperty("binding").ValueKind);
    }

    [Fact]
    public void OversizedFieldsAndStaleEpochAreRefused()
    {
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.update",
            Request("\"target\":\"cue\",\"fields\":{\"name\":\"" + new string('x', 257) + "\"}"),
            Observed, out _, out _, out _));
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.instance.cue", Request().Replace("test-core", "old-core"),
            Observed, out _, out _, out var error));
        Assert.Equal("core-epoch-conflict", error);
    }

    [Fact]
    public async Task NativeRefusalAndUncorrelatedResponsesCannotBecomeSuccess()
    {
        var nativeRefusal = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed },
            (commands, _) => Task.FromResult(Ack(commands[0], false, "revision-conflict")));
        var result = await nativeRefusal.InvokeAsync("graphics.instance.cue", Request());
        Assert.False(result.Accepted);
        Assert.Equal("revision-conflict", result.Reason);
        var mismatched = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed },
            (commands, _) => Task.FromResult(Ack(commands[0], id: "another-request")));
        Assert.Equal("graphics-result-not-correlated", (await mismatched.InvokeAsync("graphics.instance.cue", Request())).Reason);
    }

    [Fact]
    public async Task BusyGatewayRefusesNewIntentAndRecoversAfterTheFirstAdmission()
    {
        var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var sends = 0;
        var gateway = new GraphicsCommandGateway(() => true, () => new() { Graphics = Observed }, async (commands, _) =>
        {
            Interlocked.Increment(ref sends);
            await release.Task;
            return Ack(commands[0]);
        });
        var first = gateway.InvokeAsync("graphics.instance.cue", Request());
        var second = await gateway.InvokeAsync("graphics.instance.cue", Request(id: "request-two"));
        Assert.False(second.Accepted);
        Assert.Equal("graphics-command-overloaded", second.Reason);
        Assert.Equal(1, sends);
        release.SetResult();
        Assert.True((await first).Accepted);
        Assert.True((await gateway.InvokeAsync("graphics.instance.cue", Request(id: "request-three"))).Accepted);
        Assert.Equal(2, sends);
    }

    [Fact]
    public async Task StoppedOrOldCoreIsNotLaunchedByAnInvocation()
    {
        var sends = 0;
        var gateway = new GraphicsCommandGateway(() => false, () => new() { Graphics = Observed }, (commands, _) =>
        {
            sends++;
            return Task.FromResult(Ack(commands[0]));
        });
        Assert.False((await gateway.InvokeAsync("graphics.instance.cue", Request())).Accepted);
        var old = new GraphicsCommandGateway(() => true, () => new(), (commands, _) =>
        {
            sends++;
            return Task.FromResult(Ack(commands[0]));
        });
        Assert.False((await old.InvokeAsync("graphics.instance.cue", Request())).Accepted);
        Assert.Equal(0, sends);
    }
    [Fact]
    public void ClockConfigurationRequiresAllTypedFieldsAndRejectsUnknownOrUnsafeValues()
    {
        var config=new NativeGraphicsClockConfiguration { Mode="countdown",DurationSeconds=90,RestoreRemainingSeconds=12.5 };
        var options=new JsonSerializerOptions(JsonSerializerDefaults.Web);
        string Input(NativeGraphicsClockConfiguration value)=>Request("\"action\":\"configure\",\"expectedClockRevision\":1,\"configuration\":"+JsonSerializer.Serialize(value,options));
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.clock.control",Input(config),Observed,out var command,out _,out _));
        Assert.Equal("graphics-clock-control",command!.Type);
        foreach(var invalid in new[] { config with { DurationSeconds=0 },config with { OffsetMinutes=841 },config with { RestoreRemainingSeconds=100 },config with { Mode="script" } })
            Assert.False(GraphicsCommandRequest.TryBuild("graphics.clock.control",Input(invalid),Observed,out _,out _,out _));
        var missing=JsonSerializer.SerializeToNode(config,options)!.AsObject(); missing.Remove("mode");
        Assert.False(GraphicsCommandRequest.TryBuild("graphics.clock.control",Request("\"action\":\"configure\",\"expectedClockRevision\":1,\"configuration\":"+missing.ToJsonString()),Observed,out _,out _,out _));
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.clock.control",Request("\"action\":\"pause\""),Observed,out _,out _,out _));
    }

    [Theory]
    [InlineData("compact-solid")] [InlineData("minimal-accent")] [InlineData("broadcast")]
    public void ExistingLooksSendOnlyNativeStylePropertiesAndPreserveAnExplicitBlank(string preset)
    {
        var fields=JsonSerializer.SerializeToElement(new {name="Ada",title=""});var draft=new NativeGraphicsDraft(preset,1,fields,LowerThirdAppearance.FromPreset(preset),new());
        var wire=draft.StyleWire();Assert.False(wire.TryGetProperty("isValid",out _));
        var request=Request("\"templateId\":\""+preset+"\",\"templateVersion\":1,\"scope\":\"global\",\"fields\":"+fields.GetRawText()+",\"style\":"+wire.GetRawText());
        Assert.True(GraphicsCommandRequest.TryBuild("graphics.instance.create",request,Observed,out var command,out _,out _));
        Assert.Equal("",command!.ExtensionData!["graphics"].GetProperty("fields").GetProperty("title").GetString());
        Assert.Equal(preset,draft.ForPreview().Style.GetProperty("preset").GetString());
    }


    [Theory]
    [InlineData("\"own\"", true)]
    [InlineData("\"whole\"", true)]
    [InlineData("\"sideways\"", false)]
    [InlineData("1", false)]
    public void AnimationsAcceptLayersOwnOrWholeOnly(string mode, bool valid)
    {
        var request = Request($"\"target\":\"cue\",\"animations\":{{\"layers\":{mode}}}");
        Assert.Equal(valid, GraphicsCommandRequest.TryBuild("graphics.instance.update", request, Observed, out _, out _, out _));
    }
}
