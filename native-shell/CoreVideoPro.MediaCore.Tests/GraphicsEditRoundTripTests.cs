using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>The operator's plain path, for every playlist row kind: open a graphic, change it, save, and it still works (owner bug
/// 2026-11-30: editing the Tile names row in the Builder silently made it a plain lower third). Each case builds a show holding one row of
/// every kind, runs ONE edit path an operator can reach against the real library / builder / designer / playout / show-file code, reloads
/// the show from disk and asserts: same id, same kind, every property the path does not own unchanged (slot, ties, hidden people, names
/// list, Sources following, feed, data binding, caption text, web page source, image...), and the row still Shows, takes Update on air and
/// Hides against the fake core. The kind x path matrix is in .superpowers/sdd/programme-final/edit-roundtrip-report.md.</summary>
public sealed class GraphicsEditRoundTripTests : IDisposable
{
    private readonly string _dir = Path.Combine(Path.GetTempPath(), "cvp-edit-roundtrip-" + Guid.NewGuid().ToString("N"));
    public void Dispose() { try { Directory.Delete(_dir, true); } catch (DirectoryNotFoundException) { } catch (IOException) { } }
    private static readonly JsonSerializerOptions Web = new(JsonSerializerDefaults.Web);
    private static JsonElement S(string value) => JsonSerializer.SerializeToElement(value);
    private static Dictionary<string, JsonElement> F(params (string Key, string Value)[] pairs) => pairs.ToDictionary(p => p.Key, p => S(p.Value), StringComparer.Ordinal);
    private static string Hash(string text) => Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(text))).ToLowerInvariant();

    // ---- the catalog ---------------------------------------------------------------------------------------------------------
    private static NativeGraphicsTemplate T(string id, string family, string[] fields, string tileName = "", string? pack = null, int version = 1) => new() {
        SchemaVersion = 1, TemplateId = id, TemplateVersion = version, Name = id, Family = family, Runtime = "declarative", TileName = tileName, ManifestHash = Hash(id + version),
        Pack = pack is null ? null : new NativeGraphicsTemplatePack { Id = pack, Name = pack },
        Definition = JsonSerializer.SerializeToElement(new { templateId = id, templateVersion = version }),
        Fields = fields.Select(f => new NativeGraphicsTemplateField { Id = f, Type = "string", Default = S("") }).ToArray() };

    private const string LowerThird = "talk-studio-lower-third", LowerThird2 = "talk-studio-lower-third-2-line", Title = "centered-title", Title2 = "talk-studio-title",
        Logo = "corner-logo", Logo2 = "talk-studio-bug", Clock = "clock-panel", Clock2 = "news-signal-clock-bug", TileFull = "talk-studio-tile-name",
        TileCompact = "talk-studio-tile-name-compact", TileFull2 = "news-signal-tile-name", TileCompact2 = "news-signal-tile-name-compact", Image = "graphic-abc";
    // Designs a row can pin: version 1 is the row's pin, version 2 the Designer's next save.
    private const string DesignLowerThird = "design-guest-plate-a1b2c3", DesignTitle = "design-show-title-a1b2c3", DesignBug = "design-corner-a1b2c3", DesignClock = "design-clock-a1b2c3";
    private static readonly string[] LowerThirdFields = ["name", "title", "location"], TitleFields = ["heading", "subtitle"], LabelFields = ["label"], ClockFields = ["label", "time"];

    private static NativeGraphicsTemplate[] Catalog() => [
        T(LowerThird, "lower-third", LowerThirdFields, pack: "talk-studio"), T(LowerThird2, "lower-third", LowerThirdFields, pack: "talk-studio"),
        T(Title, "title", TitleFields), T(Title2, "title", TitleFields, pack: "talk-studio"),
        T(Logo, "bug", LabelFields), T(Logo2, "bug", LabelFields, pack: "talk-studio"),
        T(Clock, "clock", ClockFields), T(Clock2, "clock", ClockFields, pack: "news-signal"),
        T(TileFull, "lower-third", ["name", "title"], "full", "talk-studio"), T(TileCompact, "lower-third", ["name"], "compact", "talk-studio"),
        T(TileFull2, "lower-third", ["name", "title"], "full", "news-signal"), T(TileCompact2, "lower-third", ["name"], "compact", "news-signal"),
        T(Image, "full-screen", []),
        T(DesignLowerThird, "lower-third", LowerThirdFields), T(DesignLowerThird, "lower-third", LowerThirdFields, version: 2),
        T(DesignTitle, "title", TitleFields), T(DesignTitle, "title", TitleFields, version: 2),
        T(DesignBug, "bug", LabelFields), T(DesignBug, "bug", LabelFields, version: 2),
        T(DesignClock, "clock", ClockFields), T(DesignClock, "clock", ClockFields, version: 2)];

    private static SourceInstanceIdentity Identity(string sourceId) => new() { SourceId = sourceId, InstanceId = sourceId + "-gen-1", ProcessEpoch = "zoom-a", Generation = 1 };
    private NativeGraphicsState _state = new() {
        CoreEpoch = "core-a", SchemaVersion = 1, Templates = Catalog(),
        Sources = [new() { VideoOn = true, DisplayName = "Ada", Identity = Identity("zoom:ada") }, new() { VideoOn = true, DisplayName = "Bo", Identity = Identity("zoom:bo") }] };

    // ---- the show: one row of every kind -------------------------------------------------------------------------------------
    private static readonly GraphicsSceneTies OnlyPanel = new() { Mode = GraphicsSceneTies.Only, Scenes = [new("panel", "Panel")] };
    private static readonly GraphicsSceneTies ExceptClean = new() { Mode = GraphicsSceneTies.Except, Scenes = [new("clean", "Clean")] };
    private static readonly IReadOnlyDictionary<string, string> SceneNames = new Dictionary<string, string> { ["panel"] = "Panel", ["clean"] = "Clean", ["interview"] = "Interview" };

    public static readonly string[] KindIds = ["guest", "title", "namesList", "logo", "liveBug", "sponsor", "question", "headline", "webPage", "caption", "tileNames", "dataTable"];

    private static GraphicsPlaylistRow[] Show() => [
        new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name", Hotkey = "F1", PlayOutAfterMs = 8000, TemplateId = LowerThird, TemplateVersion = 1,
            Fields = F(("name", "Alex"), ("title", "Host"), ("location", "Oslo")), FollowSources = true, Slot = GraphicsSlots.LowerThird, SceneTies = ExceptClean },
        new() { Id = "title", Kind = GraphicsPlaylistRow.Title, Name = "Show title", Hotkey = "F2", TemplateId = Title, TemplateVersion = 1,
            Fields = F(("heading", "Welcome"), ("subtitle", "Episode 1")), Stack = true, SceneTies = OnlyPanel,
            BrandOverrides = new Dictionary<string, string> { [GraphicsPalette.Accent] = "#FF8800FF" } },
        new() { Id = "names-list", Kind = GraphicsPlaylistRow.Title, Name = "Panelists", Hotkey = "F3", TemplateId = LowerThird, TemplateVersion = 1,
            Fields = F(("name", ""), ("title", ""), ("location", "Bergen")), Slot = GraphicsSlots.LowerThird, SceneTies = ExceptClean,
            Variants = [new() { Id = "ada", Name = "Ada", Title = "CTO" }, new() { Id = "bo", Name = "Bo", Title = "CFO" }] },
        new() { Id = "logo", Kind = GraphicsPlaylistRow.Logo, Name = "Logo", Hotkey = "F4", TemplateId = Logo, TemplateVersion = 1, Fields = F(("label", "Studio")),
            Slot = GraphicsSlots.CornerTopLeft, SceneTies = OnlyPanel },
        new() { Id = "live-bug", Kind = GraphicsPlaylistRow.LiveBug, Name = "LIVE bug", Hotkey = "F5", TemplateId = Clock, TemplateVersion = 1,
            Fields = F(("label", "LIVE"), ("time", "12:00:00")), ShowClock = true, Slot = GraphicsSlots.CornerTopRight },
        new() { Id = "sponsor", Kind = GraphicsPlaylistRow.Sponsor, Name = "Sponsor card", Hotkey = "F6", PlayOutAfterMs = 15000, TemplateId = Image, TemplateVersion = 1,
            ImagePath = @"C:\show\sponsor.png", Image = new(Image, 1, "logo"), Slot = GraphicsSlots.FullScreen },
        new() { Id = "qa-question", Kind = GraphicsPlaylistRow.Title, Name = "Q&A question", Feed = GraphicsPlaylistRow.QuestionFeed, TemplateId = LowerThird, TemplateVersion = 1,
            Fields = F(("name", "What is next?"), ("title", "from Ada"), ("location", "")), Slot = GraphicsSlots.LowerThird,
            // Task 8.3: the local question queue (Q&A without OHG) travels with the row through every edit path.
            Questions = GraphicsQuestionQueue.Empty.Add([new("Ada", "What is next?"), new(null, "Who pays?"), new("Bo", "When?")]).Queue.Advance().Queue.MarkAired()! },
        new() { Id = "headline", Kind = GraphicsPlaylistRow.Title, Name = "Headline", Feed = GraphicsPlaylistRow.HeadlineFeed, TemplateId = LowerThird, TemplateVersion = 1,
            Fields = F(("name", "Big news"), ("title", "Today"), ("location", "")), PlayOutAfterMs = 15000 },
        new() { Id = "page", Kind = GraphicsPlaylistRow.WebPage, Name = "Sponsor page", Hotkey = "F7", BrowserSourceId = "browser:1" },
        new() { Id = "caption", Kind = GraphicsPlaylistRow.Caption, Name = "Caption", Hotkey = "F8", Fields = F(("text", "Welcome to the show"), ("speaker", "Ada")) },
        new() { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", Hotkey = "F9", TemplateId = TileFull, TemplateVersion = 1,
            HiddenSourceIds = ["zoom:me"], Slot = GraphicsSlots.TileNames, SceneTies = OnlyPanel },
        new() { Id = "scores", Kind = GraphicsPlaylistRow.Title, Name = "Scores", Hotkey = "F10", TemplateId = Title2, TemplateVersion = 1, Fields = F(("heading", "Scores"), ("subtitle", "")),
            DataBinding = new GraphicsDataBinding("scores", "id", ["a"], null, 5, 1) },
    ];

    private static string RowId(string kind) => kind switch {
        "namesList" => "names-list", "liveBug" => "live-bug", "question" => "qa-question", "webPage" => "page", "tileNames" => "tile-names", "dataTable" => "scores", _ => kind };

    // ---- the fake core -------------------------------------------------------------------------------------------------------
    private readonly List<(string Action, JsonElement Body)> _commands = [];
    private DateTime _now = new(2026, 11, 30, 12, 0, 0, DateTimeKind.Utc);

    private static NativeGraphicsInstance Shown(NativeGraphicsInstance i, long revision, NativeGraphicsFields? fields, JsonElement? palette) => i with {
        ProgramRevision = revision, ProgramFields = fields, ProgramPalette = palette, Visibility = "visible", ProgramTemplateVersion = i.TemplateVersion,
        ProgramAnimations = i.Animations, ProgramStyle = i.Style, ProgramPlacement = i.Placement, ProgramImage = i.Image,
        Tile = i.Tile is { } tile ? tile with { Drawn = true } : null };

    private Task<NativeGraphicsOperationResult> Invoke(string action, string body, CancellationToken _)
    {
        var input = JsonDocument.Parse(body).RootElement.Clone(); lock (_commands) _commands.Add((action, input));
        var id = input.TryGetProperty("instanceId", out var raw) ? raw.GetString()! : "";
        NativeGraphicsInstance[] Map(Func<NativeGraphicsInstance, NativeGraphicsInstance> change) => _state.Instances.Select(i => i.InstanceId == id ? change(i) : i).ToArray();
        static NativeGraphicsOperationResult Ok(string id, long revision) => new() { Accepted = true, InstanceId = id, CurrentRevision = revision, Reason = "accepted" };
        switch (action) {
            case "graphics.instance.create":
                _state = _state with { Instances = [.. _state.Instances, new() {
                    InstanceId = id, Revision = 1, TemplateId = input.GetProperty("templateId").GetString()!, TemplateVersion = input.GetProperty("templateVersion").GetInt32(), Scope = "global",
                    Palette = input.TryGetProperty("palette", out var pal) && pal.ValueKind == JsonValueKind.Object ? pal.Clone() : null,
                    Animations = JsonSerializer.Deserialize<NativeGraphicsAnimations>(input.GetProperty("animations"), Web)!,
                    Placement = input.TryGetProperty("placement", out var place) && place.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<NativeGraphicsPlacement>(place, Web) : null,
                    Image = input.TryGetProperty("image", out var image) && image.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<NativeGraphicsImageReference>(image, Web) : null,
                    Fields = JsonSerializer.Deserialize<NativeGraphicsFields>(input.GetProperty("fields"), Web)!,
                    Binding = input.TryGetProperty("binding", out var b) && b.ValueKind == JsonValueKind.Object ? JsonSerializer.Deserialize<SourceInstanceIdentity>(b, Web) : null,
                    Slot = input.TryGetProperty("slot", out var slot) ? slot.GetString()! : GraphicsSlots.Free,
                    SlotGroup = input.TryGetProperty("slotGroup", out var group) ? group.GetString()! : "",
                    Tile = input.TryGetProperty("tile", out var t) && t.ValueKind == JsonValueKind.Object
                        ? new NativeGraphicsTile(t.GetProperty("compactTemplateId").GetString()!, t.GetProperty("compactTemplateVersion").GetInt32(), "not-in-scene", "", false) : null }] };
                return Task.FromResult(Ok(id, 1));
            case "graphics.instance.update": {
                var current = _state.Instances.Single(i => i.InstanceId == id);
                if (!input.TryGetProperty("target", out var target)) return Task.FromResult(Ok(id, current.Revision)); // slot / tie metadata
                var program = target.GetString() == "program";
                var revision = current.Revision + 1;
                _state = _state with { Instances = Map(i => {
                    var next = i with { Revision = revision,
                        Fields = input.TryGetProperty("fields", out var fields) ? JsonSerializer.Deserialize<NativeGraphicsFields>(fields, Web)! : i.Fields,
                        Palette = input.TryGetProperty("palette", out var np) ? (np.ValueKind == JsonValueKind.Object ? np.Clone() : null) : i.Palette,
                        TemplateVersion = input.TryGetProperty("templateVersion", out var v) ? v.GetInt32() : i.TemplateVersion };
                    return program ? Shown(next, revision, next.Fields, next.Palette) : next; }) };
                return Task.FromResult(Ok(id, revision));
            }
            case "graphics.instance.cue":
                _state = _state with { Instances = Map(i => i with { CueRevision = input.GetProperty("expectedRevision").GetInt64(), Cued = true, CueFields = i.Fields, CuePalette = i.Palette,
                    CueOwner = input.TryGetProperty("cueOwner", out var owner) ? owner.GetString()! : "", RideTake = !input.TryGetProperty("rideTake", out var ride) || ride.GetBoolean() }) };
                return Task.FromResult(Ok(id, input.GetProperty("expectedRevision").GetInt64()));
            case "graphics.instance.trigger":
                _state = input.GetProperty("action").GetString() switch {
                    "show" => _state with { Instances = Map(i => Shown(i, i.CueRevision > 0 ? i.CueRevision : i.Revision, i.CueFields ?? i.Fields, i.CuePalette ?? i.Palette) with { CueRevision = 0, Cued = false, CueFields = null, CuePalette = null }) },
                    "uncue" => _state with { Instances = Map(i => i with { CueRevision = 0, Cued = false, CueFields = null, CueOwner = "" }) },
                    "hide" => _state with { Instances = Map(i => i with { ProgramRevision = 0, Visibility = "hidden" }) },
                    _ => _state };
                return Task.FromResult(Ok(id, 1));
            case "graphics.group.trigger": {
                var show = input.GetProperty("action").GetString() == "show"; var slotGroup = input.GetProperty("slotGroup").GetString();
                _state = _state with { Instances = [.. _state.Instances.Select(i => i.SlotGroup != slotGroup ? i : show ? Shown(i, i.Revision, i.Fields, i.Palette) : i with { ProgramRevision = 0, Visibility = "hidden" })] };
                return Task.FromResult(Ok("", 0));
            }
            case "graphics.instance.remove":
                _state = _state with { Instances = [.. _state.Instances.Where(i => i.InstanceId != id)] };
                return Task.FromResult(Ok(id, 0));
        }
        return Task.FromResult(Ok(id, 1));
    }

    private sealed class FakeBrowserAir : IBrowserOverlayAir
    {
        public readonly HashSet<string> Known = ["browser:1"], Live = [], Staged = [];
        public void SetPreview(string id, bool inPreview) { if (!Known.Contains(id)) throw new InvalidOperationException("The browser source is no longer available."); if (inPreview) Staged.Add(id); else Staged.Remove(id); }
        public bool IsPreview(string id) => Staged.Contains(id);
        public void SetOnAir(string id, bool onAir) { if (!Known.Contains(id)) throw new InvalidOperationException("The browser source is no longer available."); if (onAir) Live.Add(id); else Live.Remove(id); }
        public bool IsOnAir(string id) => Live.Contains(id);
    }
    private sealed class FakeCaptionAir : ICaptionAir
    {
        public readonly List<string> Calls = [];
        public string Core = "";
        public void Push(string text, string? speaker) { Calls.Add($"push:{text}|{speaker}"); Core = text; }
        public void Clear() { Calls.Add("clear"); Core = ""; }
        public string ProgramText => Core;
    }

    // ---- one environment per case --------------------------------------------------------------------------------------------
    private sealed record Env(GraphicsWorkspaceLibrary Library, GraphicsPlayoutService Playout, string Document, FakeBrowserAir Web, FakeCaptionAir Captions);

    private async Task<Env> Build(string folder, IReadOnlyList<GraphicsPlaylistRow>? rows = null)
    {
        var document = Path.Combine(_dir, folder, "show.json");
        Directory.CreateDirectory(Path.GetDirectoryName(document)!);
        var session = new GraphicsWorkspaceSession(Invoke, () => _state, Path.Combine(_dir, folder, "assets")); session.Observe(_state);
        var library = new GraphicsWorkspaceLibrary(new GraphicsDocumentStore(document), session);
        if (rows is not null) Assert.True(await library.SavePlaylistAsync(rows, [], tileNamesMigrated: true, sceneTieOfferDismissed: true, nameEachTileMigrated: true, tileNamesRepaired: true), library.Status);
        else await library.LoadAsync();
        var web = new FakeBrowserAir(); var captions = new FakeCaptionAir();
        var playout = new GraphicsPlayoutService(library, Invoke, () => _state, Delay, () => _now, slotsEnabled: true) {
            BrowserAir = web, CaptionAir = captions, CurrentSceneIds = () => ["panel"] };
        playout.AirEntries = () => playout.Playlist.Where(r => r.Kind == GraphicsPlaylistRow.Guest).Select(r => GuestEntry with { RowId = r.Id }).ToArray();
        playout.Observe(_state);
        return new(library, playout, document, web, captions);
    }

    /// <summary>Short waits (hide-after-show polling, cue settling) advance the clock at once; a long one (an auto Play Out after 8 or 15 s)
    /// never fires during a case, so a row with Hides after stays on air while the test drives it.</summary>
    private Task Delay(TimeSpan span, CancellationToken ct)
    {
        if (span >= TimeSpan.FromSeconds(1)) return Task.Delay(Timeout.Infinite, ct);
        _now += span; return Task.CompletedTask;
    }

    private static string ProgramText(NativeGraphicsInstance instance, string key) =>
        JsonSerializer.SerializeToElement(instance.ProgramFields, Web).GetProperty(key).GetString()!;

    private static readonly GraphicsPlaylistEntry GuestEntry = new("guest", "zoom:ada", "Ada", "CTO") { SlotNumber = 1 };

    // ---- what a path may change ----------------------------------------------------------------------------------------------
    private static readonly string[] Look = ["templateId", "templateVersion", "fields"];

    /// <summary>The row as JSON with the properties a path owns removed: everything else must survive the edit byte for byte.</summary>
    private static string Kept(GraphicsPlaylistRow row, IReadOnlyCollection<string> changed)
    {
        var node = JsonSerializer.SerializeToNode(row, Web)!.AsObject();
        foreach (var key in changed) node.Remove(key);
        return node.ToJsonString();
    }

    private async Task<GraphicsPlaylistRow?> Reloaded(Env env, string id) => (await new GraphicsDocumentStore(env.Document).LoadAsync()).Document.Playlist.FirstOrDefault(r => r.Id == id);

    private async Task AssertKept(Env env, GraphicsPlaylistRow before, string[] changed, string? id = null)
    {
        var after = await Reloaded(env, id ?? before.Id);
        Assert.NotNull(after);
        Assert.Equal(before.Kind, after!.Kind);
        Assert.True(after.IsValid);
        Assert.Equal(Kept(before, changed), Kept(after, changed));
    }

    // ---- the builder, as GraphicsBuilderControl.LoadRow + SaveAsync drive it ------------------------------------------------------
    private NativeGraphicsTemplate Installed(string id, int version = 1) => _state.Templates.Single(t => t.TemplateId == id && t.TemplateVersion == version);

    /// <summary>LoadRow puts the row's values in the form (name, Sources toggle, names list, timing, hotkey, motion, clock) and the draft
    /// (fields, style, colours, image, placement); a new look carries the typed fields over (ChooseLook); SaveAsync refuses a Tile names row
    /// on a non tile name look, then saves <see cref="GraphicsBuilder.RowFrom"/>, or the Sponsor shelf's row.</summary>
    private (GraphicsPlaylistRow? Row, string? Refusal) BuilderSave(GraphicsPlaylistRow row, IReadOnlyList<GraphicsPlaylistRow> rows, NativeGraphicsTemplate? look = null,
        (string Key, string Value)? edit = null, string? name = null)
    {
        var kind = GraphicsBuilder.KindOf(row, _state);
        if (kind.Id == GraphicsBuilder.SponsorKindId) return (GraphicsBuilder.SponsorRow(rows, row, name ?? row.Name, row.Hotkey, row.PlayOutAfterMs, row.Motion), null);
        var template = look ?? Installed(row.TemplateId, row.TemplateVersion);
        var fields = GraphicsBuilder.FieldsElement(row);
        if (look is not null) fields = GraphicsBuilder.CarryFields(fields, look, JsonSerializer.SerializeToElement(look.Fields.ToDictionary(f => f.Id, _ => "")));
        if (edit is { } e) { var map = fields.EnumerateObject().ToDictionary(p => p.Name, p => p.Value.Clone()); map[e.Key] = S(e.Value); fields = JsonSerializer.SerializeToElement(map); }
        var draft = new NativeGraphicsDraft(template.TemplateId, template.TemplateVersion, fields, row.Style, GraphicsPlayoutService.Motion, row.Placement ?? template.DefaultPlacement, Image: row.Image)
            { BrandOverrides = row.BrandOverrides };
        if (GraphicsTileNamesEdits.TemplateRefusal(row, template) is { } refusal) return (null, refusal);
        var (preset, ms) = GraphicsBuilder.MotionPresetOf(row.Motion);
        var variants = kind.Family == "lower-third" ? GraphicsBuilder.ParseNamesList(GraphicsBuilder.NamesListText(row.Variants), row.Variants) : [];
        return (GraphicsBuilder.RowFrom(kind, template, draft, name ?? row.Name, row.Hotkey, row.PlayOutAfterMs, row.FollowSources, rows, row,
            GraphicsBuilder.MotionFor(preset, ms), variants, kind.Family == "clock" ? row.Clock : null, row.MotionSpeed), null);
    }

    private static string? DesignFor(string templateId) => templateId switch {
        LowerThird => DesignLowerThird, Title or Title2 => DesignTitle, Logo => DesignBug, Clock => DesignClock, _ => null };

    private static string? NewLookFor(string templateId) => templateId switch {
        LowerThird => LowerThird2, Title => Title2, Title2 => Title, Logo => Logo2, Clock => Clock2, TileFull => TileFull2, _ => null };

    /// <summary>The field the rail's EDIT (and Update on air) types into for each kind.</summary>
    private static string? TextKey(string kind) => kind switch {
        "guest" or "namesList" => "location", "title" => "subtitle", "logo" or "liveBug" => "label", "question" or "headline" => "title",
        "caption" => GraphicsPlaylistRow.CaptionTextField, "tileNames" => "title", "dataTable" => "heading", _ => null };

    // ---- Show, Update on air, Hide through the operator's paths ------------------------------------------------------------------
    private GraphicsPlaylistEntry EntryOf(GraphicsPlaylistRow row) =>
        row.HasVariants ? GraphicsPlayoutService.VariantEntries(row)[0] : row.Kind == GraphicsPlaylistRow.Guest ? GuestEntry with { RowId = row.Id } : GraphicsPlayoutService.EntryFor(row);

    private async Task AssertPlays(Env env, string kind, string rowId, bool update = true)
    {
        var playout = env.Playout; await env.Library.LoadAsync();
        var row = playout.Row(rowId)!;
        Assert.NotNull(row);
        NativeGraphicsOperationResult shown;
        string[] ids;
        if (row.Kind == GraphicsPlaylistRow.TileNames) {
            playout.ObserveTileNames([new("zoom:ada", 1, true, false, "Ada", "CTO", null), new("zoom:bo", 2, true, false, "Bo", "CFO", null)]);
            shown = await playout.ShowTileNamesAsync(rowId);
            ids = [GraphicsPlayoutService.InstanceIdFor(rowId, "zoom:ada"), GraphicsPlayoutService.InstanceIdFor(rowId, "zoom:bo")];
        } else if (row.Feed is { } feed) {
            shown = await playout.ShowFeedAsync(feed, auto: false); // the OHG engine's path finds the row by its feed
            ids = [GraphicsPlayoutService.InstanceIdFor(rowId, "")];
        } else {
            var entry = EntryOf(row);
            shown = await playout.PlayInAsync(entry);
            ids = [GraphicsPlayoutService.InstanceIdFor(entry)];
        }
        Assert.True(shown.Accepted, $"{kind}: Show refused: {shown.Reason}");
        playout.Observe(_state);
        foreach (var id in ids) Assert.Contains(playout.Strip.OnProgram, item => item.InstanceId == id && item.RowId == rowId);

        if (update && TextKey(kind) is { } key && row.Kind != GraphicsPlaylistRow.TileNames) {
            // Update on air: an edit reaches Program only on Update, without a new entrance.
            Assert.True(await env.Library.SavePlaylistAsync(env.Library.Document.Playlist.Select(r => r.Id == rowId ? GraphicsRowFields.WithText(r, key, "Edited on air") : r).ToArray()), env.Library.Status);
            playout.Observe(_state);
            Assert.True(playout.RowDirtyOnAir(rowId), $"{kind}: the edit did not mark the row dirty on air");
            var updated = await playout.UpdateRowOnAirAsync(rowId);
            Assert.True(updated.Accepted, $"{kind}: Update on air refused: {updated.Reason}");
            playout.Observe(_state);
            if (row.IsNonInstance) Assert.Equal("Edited on air", env.Captions.Core);
            else Assert.Equal("Edited on air", ProgramText(_state.Instances.Single(i => i.InstanceId == ids[0]), key));
            Assert.False(playout.RowDirtyOnAir(rowId));
        } else if (update && row.Kind == GraphicsPlaylistRow.TileNames) {
            // A Tile names plate's text is the person's; a show palette change is what Update carries to the plates.
            Assert.True(await env.Library.SavePaletteAsync(env.Library.EffectivePalette.With(GraphicsPalette.Primary, "#203040FF")), env.Library.Status);
            playout.Observe(_state);
            Assert.True(playout.RowDirtyOnAir(rowId), "tileNames: a palette change did not mark the plates dirty on air");
            var updated = await playout.UpdateRowOnAirAsync(rowId);
            Assert.True(updated.Accepted, $"tileNames: Update on air refused: {updated.Reason}");
        }

        var hidden = row.Kind == GraphicsPlaylistRow.TileNames ? await playout.HideTileNamesAsync(rowId)
            : row.Feed is { } f ? await playout.HideFeedAsync(f) : await playout.PlayOutAsync(ids[0]);
        Assert.True(hidden.Accepted, $"{kind}: Hide refused: {hidden.Reason}");
        playout.Observe(_state);
        Assert.DoesNotContain(playout.Strip.OnProgram, item => item.RowId == rowId);
    }

    // ---- the matrix ------------------------------------------------------------------------------------------------------------
    public static readonly string[] PathIds = ["rail-field", "edit-design-builder", "builder-new-look", "designer-repin", "manage-name", "manage-hotkey",
        "manage-slot", "manage-ties", "manage-playout", "manage-follow", "manage-names-list", "manage-tile-style", "palette", "duplicate", "update-on-air", "export-import"];

    public static IEnumerable<object[]> Cases() => KindIds.SelectMany(kind => PathIds.Select(path => new object[] { kind, path }));

    [Theory]
    [MemberData(nameof(Cases))]
    public async Task EveryKindSurvivesEveryEditPath(string kind, string path)
    {
        var env = await Build("show", Show());
        var id = RowId(kind);
        var before = env.Library.Document.Playlist.Single(r => r.Id == id);
        var rows = env.Library.Document.Playlist;
        string[]? changed = null; // null: the path does not apply to this kind (asserted below where an operator could still reach it)
        switch (path) {
            case "rail-field": {
                if (TextKey(kind) is not { } key) { Assert.Contains(kind, new[] { "webPage", "sponsor" }); break; } // no text to type (a web page, an image card): EDIT is the hotkey only
                Assert.True(await env.Library.SavePlaylistAsync(rows.Select(r => r.Id == id ? GraphicsRowFields.WithText(r, key, "Typed") : r).ToArray()), env.Library.Status);
                changed = ["fields"];
                Assert.Equal("Typed", GraphicsRowFields.Text((await Reloaded(env, id))!, key));
                break;
            }
            case "edit-design-builder":
            case "builder-new-look": {
                if (before.IsNonInstance) { Assert.Contains(kind, new[] { "webPage", "caption" }); break; } // Edit design… is disabled: no design
                var look = path == "builder-new-look" && NewLookFor(before.TemplateId) is { } other ? Installed(other) : null;
                if (path == "builder-new-look" && look is null && kind != "sponsor") throw new InvalidOperationException($"{kind} has no second look in the fixture");
                var (row, refusal) = BuilderSave(before, rows, look, path == "builder-new-look" && TextKey(kind) is { } key ? (key, "Builder") : null,
                    name: path == "builder-new-look" ? before.Name + " v2" : null);
                Assert.Null(refusal);
                Assert.True(await env.Library.SavePlaylistAsync(GraphicsBuilder.Upsert(rows, row!)), $"{kind}: {env.Library.Status}");
                // Another look leaves the data table design, so its binding goes with it (the new look has no table); the same look keeps it.
                changed = path == "edit-design-builder" ? [] : [.. Look, "name", .. before.DataBinding is null ? Array.Empty<string>() : ["dataBinding"]];
                break;
            }
            case "designer-repin": {
                if (DesignFor(before.TemplateId) is not { } designId) { Assert.Contains(kind, new[] { "sponsor", "webPage", "caption", "tileNames" }); break; }
                // The row pins version 1 of its design; the Designer saves version 2 and Save to playlist re-pins the row (SaveToRowAsync).
                var pinned = before with { TemplateId = designId, TemplateVersion = 1 };
                Assert.True(await env.Library.SavePlaylistAsync(rows.Select(r => r.Id == id ? pinned : r).ToArray()), env.Library.Status);
                var v2 = Installed(designId, 2);
                // A data table design carries its binding in the definition (GraphicsDataTable.Binding), as CreateDataTableAsync writes it.
                var definition = before.DataBinding is { } data
                    ? JsonSerializer.SerializeToElement(new { templateId = designId, templateVersion = 2, metadata = new { dataBinding = data } }, Web)
                    : JsonSerializer.SerializeToElement(new { templateId = designId, templateVersion = 2 });
                var design = new GraphicsDesign("d-" + id, before.Name, v2.Family, designId, 2, definition, [], DateTimeOffset.UnixEpoch);
                var draft = new NativeGraphicsDraft(designId, 2, GraphicsBuilder.FieldsElement(pinned), pinned.Style, GraphicsPlayoutService.Motion, pinned.Placement);
                var target = env.Library.Document.Playlist.FirstOrDefault(r => r.TemplateId == design.TemplateId);
                Assert.Equal(id, target?.Id);
                Assert.Null(GraphicsTileNamesEdits.TemplateRefusal(target, v2));
                var row = GraphicsDesignWorkflow.PlaylistRow(design, v2, draft, env.Library.Document.Playlist, target);
                Assert.True(await env.Library.SavePlaylistAsync(GraphicsBuilder.Upsert(env.Library.Document.Playlist, row)), $"{kind}: {env.Library.Status}");
                before = pinned; changed = Look;
                break;
            }
            case "manage-name":
                Assert.True(await env.Library.SavePlaylistAsync(rows.Select(r => r.Id == id ? r with { Name = "Renamed" } : r).ToArray()), env.Library.Status);
                changed = ["name"];
                break;
            case "manage-hotkey": {
                // graphics.playlist.hotkey.set: the key moves to this row from any other.
                var key = before.Hotkey == "F12" ? "F11" : "F12";
                Assert.True(await env.Library.SavePlaylistAsync(rows.Select(r => r.Id == id ? r with { Hotkey = key } : r.Hotkey == key ? r with { Hotkey = "" } : r).ToArray()), env.Library.Status);
                changed = ["hotkey"];
                break;
            }
            case "manage-slot":
                if (before.IsNonInstance || before.Kind == GraphicsPlaylistRow.TileNames) {
                    // The Slot menu is disabled; the library refuses a Tile names row any other slot.
                    if (before.Kind == GraphicsPlaylistRow.TileNames) { Assert.False(await env.Library.SaveRowSlotAsync(id, GraphicsSlots.LowerThird, false)); await AssertKept(env, before, []); }
                    break;
                }
                Assert.True(await env.Library.SaveRowSlotAsync(id, GraphicsSlots.Scoreboard, !before.Stack), env.Library.Status);
                changed = ["slot", "stack"];
                break;
            case "manage-ties": {
                if (before.IsNonInstance) { Assert.False(await env.Library.SaveRowTiesAsync(id, OnlyPanel)); await AssertKept(env, before, []); break; }
                var ties = before.Kind == GraphicsPlaylistRow.Guest || before.HasVariants
                    ? new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [new("interview", "Interview")] }
                    : new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("interview", "Interview")] };
                Assert.True(await env.Library.SaveRowTiesAsync(id, ties), env.Library.Status);
                changed = ["sceneTies"];
                break;
            }
            case "manage-playout":
                if (before.IsNonInstance || before.Kind == GraphicsPlaylistRow.TileNames) break; // Hides after is not offered
                Assert.True(await env.Library.SavePlaylistAsync(rows.Select(r => r.Id == id ? r with { PlayOutAfterMs = r.PlayOutAfterMs == 8000 ? 0 : 8000 } : r).ToArray()), env.Library.Status);
                changed = ["playOutAfterMs"];
                break;
            case "manage-follow":
                if (before.Kind != GraphicsPlaylistRow.Guest) break; // From Sources is a Guest row's switch
                Assert.True(await env.Library.SavePlaylistAsync(rows.Select(r => r.Id == id ? r with { FollowSources = false } : r).ToArray()), env.Library.Status);
                changed = ["followSources"];
                break;
            case "manage-names-list": {
                if (before.Kind != GraphicsPlaylistRow.Guest && !before.HasVariants) break; // Names list… is a Guest or names-list row's
                var variants = GraphicsBuilder.ParseNamesList("Cy, COO\nDee, CMO", before.Variants);
                var listed = GraphicsBuilder.WithNamesList(before, variants);
                Assert.True(await env.Library.SavePlaylistAsync(GraphicsBuilder.Upsert(rows, listed)), env.Library.Status);
                var saved = (await Reloaded(env, id))!;
                Assert.Equal(["Cy", "Dee"], saved.Variants.Select(v => v.Name));
                Assert.Equal(GraphicsPlaylistRow.Title, saved.Kind);
                Assert.Equal(Kept(before, ["variants", "kind"]), Kept(saved, ["variants", "kind"]));
                // The list plays its own names, never the Sources text a Guest row followed.
                await AssertPlays(env, kind, id);
                Assert.Equal("Cy", ProgramText(_state.Instances.Single(i => i.InstanceId == GraphicsPlayoutService.InstanceIdFor(saved.Id, "variant:" + saved.Variants[0].Id)), "name"));
                return;
            }
            case "manage-tile-style":
                if (before.Kind != GraphicsPlaylistRow.TileNames) break; // the Tile name style picker is the Tile names row's own
                Assert.True(await env.Library.SavePlaylistAsync(rows.Select(r => r.Id == id ? r with { TemplateId = TileFull2, TemplateVersion = 1 } : r).ToArray()), env.Library.Status);
                // ...and a plain lower third is refused, never applied (the row keeps its look).
                Assert.False(await env.Library.SavePlaylistAsync(env.Library.Document.Playlist.Select(r => r.Id == id ? r with { TemplateId = LowerThird, TemplateVersion = 1 } : r).ToArray()));
                changed = ["templateId", "templateVersion"];
                break;
            case "palette":
                Assert.True(await env.Library.SavePaletteAsync(env.Library.EffectivePalette.With(GraphicsPalette.Secondary, "#334455FF")), env.Library.Status);
                changed = [];
                break;
            case "duplicate": {
                var (next, copy, refusal) = GraphicsPlaylistRules.Duplicate(rows, id);
                if (before.IsNonInstance || before.Kind == GraphicsPlaylistRow.TileNames) {
                    Assert.NotNull(refusal); Assert.Null(next);
                    break;
                }
                Assert.Null(refusal);
                Assert.True(await env.Library.SavePlaylistAsync(next!), $"{kind}: {env.Library.Status}");
                await AssertKept(env, before, []);                                     // the original is untouched
                var saved = (await Reloaded(env, copy!.Id))!;
                Assert.Equal(Kept(before, ["id", "name", "hotkey", "feed", "questions"]), Kept(saved, ["id", "name", "hotkey", "feed", "questions"]));
                Assert.Equal(("", null, null), (saved.Hotkey, saved.Feed, saved.Questions)); // a feed copy is a plain Title: no queue either
                await AssertPlays(env, kind, copy.Id, update: before.Feed is null);  // a feed copy is a plain Title: Show it as a row
                changed = [];
                break;
            }
            case "update-on-air":
                changed = [];
                break; // AssertPlays below edits the row while it is on air and presses Update
            case "export-import": {
                var target = await ExportImport(env);
                // A local image path is machine-specific and never travels (GraphicsShowPackageRows); the verified image does.
                await AssertKept(target, before, before.ImagePath is null ? [] : ["imagePath"]);
                await AssertPlays(target, kind, id);
                return;
            }
            default: throw new InvalidOperationException(path);
        }
        if (changed is null) return;
        await AssertKept(env, before, changed);
        await AssertPlays(env, kind, id);
    }

    // ---- the bugs this matrix found, one focused case each -----------------------------------------------------------------------

    /// <summary>Bug 1: Duplicate names the copy "&lt;id&gt;-copy", and the playout matched instance ids to rows by prefix, so the copy's
    /// instance "playlist-title-copy" belonged to the ORIGINAL row "title": the rail lit the original as on air, the copy's own row stayed
    /// dark, and Hide / Update on the copy's row found nothing on air.</summary>
    [Fact] public async Task ADuplicatedRowIsItsOwnGraphicOnAirNotTheOriginals()
    {
        var env = await Build("dup", Show());
        foreach (var id in new[] { "title", "names-list", "guest" }) {
            var (rows, copy, refusal) = GraphicsPlaylistRules.Duplicate(env.Library.Document.Playlist, id);
            Assert.Null(refusal);
            Assert.True(await env.Library.SavePlaylistAsync(rows!), env.Library.Status);
            var entry = copy!.HasVariants ? GraphicsPlayoutService.VariantEntries(copy)[0]
                : copy.Kind == GraphicsPlaylistRow.Guest ? new GraphicsPlaylistEntry(copy.Id, "zoom:ada", "Ada", "CTO") : GraphicsPlayoutService.EntryFor(copy);
            var instance = GraphicsPlayoutService.InstanceIdFor(entry);
            Assert.Equal(copy.Id, env.Playout.RowOf(instance)?.Id);
            Assert.True((await env.Playout.PlayInAsync(entry)).Accepted);
            env.Playout.Observe(_state);
            Assert.Equal(copy.Id, Assert.Single(env.Playout.Strip.OnProgram, i => i.InstanceId == instance).RowId);
            Assert.Empty(env.Playout.RowUp(id));                 // the original is not on air
            Assert.Single(env.Playout.RowUp(copy.Id));
            Assert.True((await env.Playout.PlayOutAsync(instance)).Accepted);
            env.Playout.Observe(_state);
        }
        // A source instance of the original still belongs to the original.
        Assert.Equal("guest", env.Playout.RowOf(GraphicsPlayoutService.InstanceIdFor("guest", "zoom:bo"))?.Id);
        Assert.Equal("guest", env.Playout.RowOf("playlist-guest")?.Id);
    }

    /// <summary>Bug 2: opening the Q&amp;A question (or Headline) row with Edit design… and saving the builder, or re-pinning its design,
    /// dropped the row's show-engine feed: it became a plain Title, so the OHG engine's questions and ohg.gfx.question.in found "no Q&amp;A
    /// question row" and the approved question never reached air.</summary>
    [Fact] public async Task TheBuilderAndADesignRePinKeepAFeedRowsFeed()
    {
        var env = await Build("feed", Show());
        var row = env.Library.Document.Playlist.Single(r => r.Id == "qa-question");
        var (saved, _) = BuilderSave(row, env.Library.Document.Playlist, edit: ("location", "Studio B"));
        Assert.Equal(GraphicsPlaylistRow.QuestionFeed, saved!.Feed);
        // The builder's Sources switch and names list cannot turn a feed row into a Guest or names-list row either: the feed is the binding.
        var followed = GraphicsBuilder.RowFrom(GraphicsBuilder.Kind("lower-third")!, Installed(LowerThird), new NativeGraphicsDraft(LowerThird, 1, GraphicsBuilder.FieldsElement(row), row.Style, GraphicsPlayoutService.Motion),
            row.Name, "", 0, true, env.Library.Document.Playlist, row, variants: [new GraphicsPlaylistVariant { Id = "ada", Name = "Ada" }]);
        Assert.Equal((GraphicsPlaylistRow.Title, GraphicsPlaylistRow.QuestionFeed, false), (followed.Kind, followed.Feed, followed.FollowSources));
        Assert.Empty(followed.Variants);
        Assert.True(followed.IsValid);
        Assert.True(await env.Library.SavePlaylistAsync(GraphicsBuilder.Upsert(env.Library.Document.Playlist, saved)), env.Library.Status);
        Assert.True((await env.Playout.ShowFeedAsync(GraphicsPlaylistRow.QuestionFeed, auto: true)).Accepted);

        var design = new GraphicsDesign("d1", "Headline plate", "lower-third", DesignLowerThird, 2, JsonSerializer.SerializeToElement(new { templateId = DesignLowerThird }), [], DateTimeOffset.UnixEpoch);
        var headline = env.Library.Document.Playlist.Single(r => r.Id == "headline") with { TemplateId = DesignLowerThird, TemplateVersion = 1 };
        var repinned = GraphicsDesignWorkflow.PlaylistRow(design, Installed(DesignLowerThird, 2), new NativeGraphicsDraft(DesignLowerThird, 2, GraphicsBuilder.FieldsElement(headline), headline.Style, GraphicsPlayoutService.Motion),
            env.Library.Document.Playlist, headline);
        Assert.Equal((GraphicsPlaylistRow.Title, GraphicsPlaylistRow.HeadlineFeed, 2), (repinned.Kind, repinned.Feed, repinned.TemplateVersion));
    }

    /// <summary>Bug 3: Edit design… then Save on a data table row (its design reopened in the builder, e.g. when the Designer could not
    /// open it) dropped the row's data binding: the table stopped following its data source and Publish data said the row has no data.</summary>
    [Fact] public void TheBuilderKeepsADataRowsBindingOnTheSameLookAndDropsItOnlyForAnotherLook()
    {
        var row = Show().Single(r => r.Id == "scores");
        var (same, _) = BuilderSave(row, Show());
        Assert.Equal(row.DataBinding, same!.DataBinding);
        var (other, _) = BuilderSave(row, Show(), Installed(Title));
        Assert.Null(other!.DataBinding);
        Assert.True(other.IsValid);
    }

    /// <summary>Bug 4: Save to playlist from the Designer re-pinned the row but replaced its per-row colours with the Designer draft's
    /// (none), so a row whose accent the operator had set in Manage went back to the show palette after a design edit.</summary>
    [Fact] public void ADesignRePinKeepsTheRowsOwnColours()
    {
        var row = Show().Single(r => r.Id == "title") with { TemplateId = DesignTitle, TemplateVersion = 1 };
        var design = new GraphicsDesign("d1", "Show title", "title", DesignTitle, 2, JsonSerializer.SerializeToElement(new { templateId = DesignTitle }), [], DateTimeOffset.UnixEpoch);
        var draft = new NativeGraphicsDraft(DesignTitle, 2, GraphicsBuilder.FieldsElement(row), row.Style, GraphicsPlayoutService.Motion);
        var repinned = GraphicsDesignWorkflow.PlaylistRow(design, Installed(DesignTitle, 2), draft, [row], row);
        Assert.Equal(row.BrandOverrides, repinned.BrandOverrides);
        // Colours chosen in the Designer's own draft win.
        var recoloured = GraphicsDesignWorkflow.PlaylistRow(design, Installed(DesignTitle, 2),
            draft with { BrandOverrides = new Dictionary<string, string> { [GraphicsPalette.Accent] = "#00FF00FF" } }, [row], row);
        Assert.Equal("#00FF00FF", recoloured.BrandOverrides![GraphicsPalette.Accent]);
    }

    /// <summary>Bug 5 (found by the compiled-builder probe): a WinUI TextBox stores each line break as a lone carriage return, so the
    /// builder's Names list box hands "Ada, CTO\rBo, CFO" back on Save. The parser split only on line feeds, so Edit design... then Save
    /// changes on a names-list row collapsed it to ONE name (Ada, with the title "CTO\rBo, CFO"); typed lists had the same fault.</summary>
    [Fact] public void TheNamesListReadsTheLineBreaksATextBoxHandsBack()
    {
        var variants = Show().Single(r => r.Id == "names-list").Variants;
        var boxText = GraphicsBuilder.NamesListText(variants).Replace("\r\n", "\r");   // what TextBox.Text returns after it is set
        Assert.Equal(["Ada", "Bo"], GraphicsBuilder.ParseNamesList(boxText, variants).Select(v => v.Name));
        Assert.Equal(["CTO", "CFO"], GraphicsBuilder.ParseNamesList(boxText, variants).Select(v => v.Title));
        Assert.Equal(["ada", "bo"], GraphicsBuilder.ParseNamesList(boxText, variants).Select(v => v.Id));     // on-air variants keep their ids
        Assert.Equal(["Ada", "Bo", "Cy"], GraphicsBuilder.ParseNamesList("Ada, CTO\rBo, CFO\r\nCy").Select(v => v.Name));
        Assert.Equal(["Ada", "Bo"], GraphicsBuilder.Speakers("Ada, CTO\rBo, CFO"));
    }

    // ---- review round 1 -------------------------------------------------------------------------------------------------------

    /// <summary>Review I1 (same class as bug 5): the Custom API "Column mappings" box is a multi-line TextBox, so Save hands its
    /// text back with lone carriage returns. The parser split on line feeds only, so saving a feed with two mappings kept ONE
    /// mapping whose pointer was "/team/name\rscore = /score" and silently dropped the rest (the data table behind it lost columns).</summary>
    [Fact] public void ACustomFeedsColumnMappingsSurviveTheBoxsLineBreaks()
    {
        var saved = new GraphicsFeedMapping("/rows", [new("team", "/team/name"), new("score", "/score"), new("time", "/clock/0")]);
        var boxText = GraphicsFeedMapping.MappingText(saved).Replace("\n", "\r");   // what TextBox.Text returns after it is set
        var parsed = GraphicsFeedMapping.Parse("/rows", boxText);
        Assert.Equal(["team", "score", "time"], parsed!.Columns.Select(c => c.Column));
        Assert.Equal(["/team/name", "/score", "/clock/0"], parsed.Columns.Select(c => c.Pointer));
        Assert.True(parsed.Valid());
        Assert.Equal(2, GraphicsFeedMapping.Parse("", "a = /a\r\nb = /b")!.Columns.Length);
        // A control character inside a pointer is refused out loud, never saved as part of a pointer.
        Assert.Throws<InvalidDataException>(() => GraphicsFeedMapping.Parse("", "a = /a\u0001b"));
        // A show saved by the old parser (one mapping with "\r" inside its pointer) still loads: the document validator rejects the whole
        // show for an invalid feed, so the refusal lives in Parse (new saves), never in Valid.
        Assert.True(new GraphicsFeedMapping("", [new("a", "/a\rb = /b")]).Valid());
    }

    /// <summary>The one line splitter every multi-line box parser uses (names lists in the builder and in Manage, feed mappings).</summary>
    [Fact] public void TheSharedLineSplitterTakesEveryBreakStyle()
    {
        Assert.Equal(["a", "b", "c", "", "d"], GraphicsTextLines.Split("a\rb\nc\r\n\rd"));
        Assert.Equal([""], GraphicsTextLines.Split(null));
    }

    /// <summary>Review I2: a Q&amp;A question or Headline row's text comes from its feed, so the builder must not offer a names list or
    /// "Names from Sources" there (RowFrom ignores both for a feed row). The rule says when to hide them and what to say instead.</summary>
    [Fact] public void AFeedRowsBuilderOffersNoNamesListOrSourcesAndSaysWhy()
    {
        var rows = Show();
        var lowerThird = GraphicsBuilder.Kind("lower-third")!;
        Assert.Equal("This graphic's text comes from the Q&A question feed, so it has no names list and does not follow Sources.",
            GraphicsBuilder.FeedNote(rows.Single(r => r.Id == "qa-question")));
        Assert.Equal("This graphic's text comes from the Headline feed, so it has no names list and does not follow Sources.",
            GraphicsBuilder.FeedNote(rows.Single(r => r.Id == "headline")));
        Assert.False(GraphicsBuilder.OffersNamesAndSources(lowerThird, rows.Single(r => r.Id == "qa-question")));
        Assert.True(GraphicsBuilder.OffersNamesAndSources(lowerThird, rows.Single(r => r.Id == "guest")));
        Assert.True(GraphicsBuilder.OffersNamesAndSources(lowerThird, null));               // a new graphic
        Assert.False(GraphicsBuilder.OffersNamesAndSources(GraphicsBuilder.Kind("title")!, null));
        Assert.Null(GraphicsBuilder.FeedNote(rows.Single(r => r.Id == "guest")));
        Assert.Null(GraphicsBuilder.FeedNote(null));
    }

    // ---- review round 2 (the minor list) ---------------------------------------------------------------------------------------

    /// <summary>Round 2 (a): a Q&amp;A question or Headline row re-pinned to a look of another family (a bug design, a clock) took that
    /// family's kind, and the feed (valid on a Title only) was dropped without a word. A feed row now stays a Title on any look, so its
    /// feed is always kept.</summary>
    [Fact] public void AFeedRowKeepsItsFeedOnALookOfAnotherFamily()
    {
        var rows = Show();
        var qa = rows.Single(r => r.Id == "qa-question");
        var bug = Installed(DesignBug, 2);
        var design = new GraphicsDesign("d1", "Corner question", "bug", DesignBug, 2, JsonSerializer.SerializeToElement(new { templateId = DesignBug }), [], DateTimeOffset.UnixEpoch);
        var repinned = GraphicsDesignWorkflow.PlaylistRow(design, bug, new NativeGraphicsDraft(DesignBug, 2, GraphicsBuilder.FieldsElement(qa), qa.Style, GraphicsPlayoutService.Motion), rows, qa);
        Assert.Equal((GraphicsPlaylistRow.Title, GraphicsPlaylistRow.QuestionFeed), (repinned.Kind, repinned.Feed));
        Assert.True(repinned.IsValid);
        var clock = GraphicsBuilder.RowFrom(GraphicsBuilder.Kind("clock")!, Installed(Clock2), new NativeGraphicsDraft(Clock2, 1, GraphicsBuilder.FieldsElement(qa), qa.Style, GraphicsPlayoutService.Motion),
            qa.Name, "", 0, false, rows, rows.Single(r => r.Id == "headline"));
        Assert.Equal((GraphicsPlaylistRow.Title, GraphicsPlaylistRow.HeadlineFeed), (clock.Kind, clock.Feed));
        Assert.True(clock.IsValid);
    }

    /// <summary>Round 2 (b): a duplicate's graphic left on the core after its row was removed (an import that replaced rows, a show
    /// from an older build) was credited by the longest-prefix rule to the ORIGINAL row, lighting it on air. Attribution is exact
    /// now: the leftover is its own chip (no row), Hide clears it, and the original row stays dark.</summary>
    [Fact] public async Task ARemovedCopysLeftoverGraphicNeverLightsTheOriginal()
    {
        var env = await Build("orphan", Show());
        var (rows, copy, _) = GraphicsPlaylistRules.Duplicate(env.Library.Document.Playlist, "title");
        Assert.True(await env.Library.SavePlaylistAsync(rows!), env.Library.Status);
        Assert.True((await env.Playout.PlayInAsync(GraphicsPlayoutService.EntryFor(copy!))).Accepted);
        var (guestRows, guestCopy, _) = GraphicsPlaylistRules.Duplicate(env.Library.Document.Playlist, "guest");
        Assert.True(await env.Library.SavePlaylistAsync(guestRows!), env.Library.Status);
        var guestEntry = new GraphicsPlaylistEntry(guestCopy!.Id, "zoom:ada", "Ada", "CTO");
        Assert.True((await env.Playout.PlayInAsync(guestEntry)).Accepted);
        // The copies' rows leave the show while their graphics are still on the core.
        Assert.True(await env.Library.SavePlaylistAsync(env.Library.Document.Playlist.Where(r => r.Id is not ("title-copy" or "guest-copy")).ToArray()), env.Library.Status);
        env.Playout.Observe(_state);
        foreach (var leftover in new[] { "playlist-title-copy", GraphicsPlayoutService.InstanceIdFor(guestEntry) }) {
            Assert.Null(env.Playout.RowOf(leftover));
            Assert.Equal("", Assert.Single(env.Playout.Strip.OnProgram, i => i.InstanceId == leftover).RowId);
        }
        Assert.Empty(env.Playout.RowUp("title"));
        Assert.Empty(env.Playout.RowUp("guest"));
        Assert.True((await env.Playout.PlayOutAsync("playlist-title-copy")).Accepted);  // the leftover chip can still be hidden
        // The originals' own graphics still belong to them.
        Assert.Equal("guest", env.Playout.RowOf(GraphicsPlayoutService.InstanceIdFor("guest", "zoom:bo"))?.Id);
        Assert.Equal("names-list", env.Playout.RowOf(GraphicsPlayoutService.InstanceIdFor("names-list", "variant:ada"))?.Id);
        Assert.Equal("title", env.Playout.RowOf("playlist-title")?.Id);
    }

    /// <summary>Round 2 (d): a tab typed or pasted around "=" in a column mapping is whitespace, like a space; any other control
    /// character, or a tab inside a column name or pointer, is still refused out loud.</summary>
    [Fact] public void ATabInAMappingLineIsWhitespace()
    {
        var parsed = GraphicsFeedMapping.Parse("", "team\t=\t/team/name\r\tscore = /score\t");
        Assert.Equal(["team", "score"], parsed!.Columns.Select(c => c.Column));
        Assert.Equal(["/team/name", "/score"], parsed.Columns.Select(c => c.Pointer));
        Assert.Throws<InvalidDataException>(() => GraphicsFeedMapping.Parse("", "team = /team\tname"));
        Assert.Throws<InvalidDataException>(() => GraphicsFeedMapping.Parse("", "te\tam = /team"));
        Assert.Throws<InvalidDataException>(() => GraphicsFeedMapping.Parse("", "team = /team\u0007"));
    }

    // ---- export -> import ------------------------------------------------------------------------------------------------------
    private async Task<Env> ExportImport(Env source)
    {
        var context = new GraphicsShowExportContext(_state.Templates, [], SceneNames, source.Library.EffectivePalette, "1.3.0", new DateTimeOffset(2026, 11, 30, 12, 0, 0, TimeSpan.Zero));
        var plan = GraphicsShowExport.Select(source.Library.Document, new GraphicsShowExportOptions("Round trip", null), context);
        Assert.Null(plan.Refusal);
        var package = Path.Combine(_dir, "round-trip.cvpgraphics");
        await GraphicsShowPackageWriter.WriteAsync(plan, package, false);
        var hash = (await GraphicsShowPackageReader.ReadAsync(package)).PackageSha256;

        var target = await Build("target");
        var designs = new GraphicsDesignService(target.Library, Invoke, () => _state, Delay, () => _now, () => "abc123");
        var hex = 0;
        var files = new GraphicsShowFileService(target.Library, designs, target.Playout, () => Path.Combine(_dir, "target", "assets"), () => _state, () => SceneNames,
            "1.3.0", () => new DateTimeOffset(2026, 11, 30, 12, 0, 0, TimeSpan.Zero), () => (++hex).ToString("x6"));
        var applied = await files.ApplyAsync(package, hash, new GraphicsShowImportChoices());
        Assert.True(applied.Ok, applied.Message);
        return target;
    }
}
