using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.MediaCore.Models;

/// <summary>One operator-facing playlist row (issue #1076). Configuration only:
/// no instance ids, revisions, cue/program state or source generations are persisted.
/// Guest rows are expanded into one <see cref="GraphicsPlaylistEntry"/> per bound
/// roster slot at runtime.</summary>
public sealed record GraphicsPlaylistRow
{
    public const string Guest = "guest", Title = "title", Logo = "logo", LiveBug = "liveBug", Sponsor = "sponsor";
    /// <summary>P1 Task 11: the two rows that are not native graphics instances. A Web page row shows a browser source as the
    /// downstream key (a scene route layer); a Caption row pushes a caption cue. Neither has a template or a Preview stage.</summary>
    public const string WebPage = "webPage", Caption = "caption";
    /// <summary>The Tile names row: one group graphic, one plate per named person (P4). P2 shipped it as a stub
    /// (<see cref="GraphicsPlayoutService.ShowTileNamesAsync"/>: one plate per person, group Show and Hide); the row carries style, slot, scene ties and
    /// <see cref="HiddenSourceIds"/>. <see cref="GraphicsTileNames"/> decides who gets a plate.</summary>
    public const string TileNames = "tileNames";
    /// <summary>P4 ruling 13: persisted per-person exclusion ("Hide tile name"), valid on a Tile names row only.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public IReadOnlyList<string>? HiddenSourceIds { get => _hiddenSourceIds; init => _hiddenSourceIds = NormalizeHidden(value); }
    private readonly IReadOnlyList<string>? _hiddenSourceIds;
    public const int MaxHiddenSourceIds = 64;
    /// <summary>Most-recent-first, unique, ids of 1-128 chars, newest 64 kept: an over-cap list on load is trimmed, never invalid.</summary>
    private static IReadOnlyList<string>? NormalizeHidden(IReadOnlyList<string>? ids)
    {
        if (ids is null) return null;
        var kept = ids.Where(id => id is { Length: > 0 and <= 128 }).Distinct(StringComparer.Ordinal).Take(MaxHiddenSourceIds).ToArray();
        return kept.Length == 0 ? null : kept;
    }
    /// <summary>Hide this person: the id goes first; when the list is full the oldest id drops. Never refuses.</summary>
    public GraphicsPlaylistRow WithHiddenSource(string sourceId) => this with { HiddenSourceIds = [sourceId, .. HiddenSourceIds ?? []] };
    /// <summary>Un-hide this person: the id leaves the list.</summary>
    public GraphicsPlaylistRow WithoutHiddenSource(string sourceId) => this with { HiddenSourceIds = HiddenSourceIds?.Where(id => id != sourceId).ToArray() };
    public static readonly IReadOnlyList<string> Kinds = [Guest, Title, Logo, LiveBug, Sponsor, WebPage, Caption, TileNames];
    public const string CaptionTextField = "text", CaptionSpeakerField = "speaker";
    /// <summary>Why a second row cannot drive a Web page's browser source or the caption track (P1 final review I1): Duplicate
    /// is disabled with this reason, and a playlist save carrying such a pair is refused.</summary>
    public const string OneRowDrivesThisGraphic = "Only one row can drive this graphic";
    /// <summary>P1 Task 12: the two feeds a Title row can carry. Persisted ids: they never change, though the OHG show engine that
    /// named them is retired (#1424). A connected Mukana source supplies questions; the Headline text is typed; the row (the operator)
    /// owns what is on air.</summary>
    public const string QuestionFeed = "ohg.question", HeadlineFeed = "ohg.headline";
    public static readonly IReadOnlyList<string> Feeds = [QuestionFeed, HeadlineFeed];
    public static readonly IReadOnlyList<int> PlayOutAfterChoices = [0, 8000, 15000];
    private static readonly Regex HotkeyPattern = new("^F([1-9]|1[0-2])$", RegexOptions.CultureInvariant);

    public string Id { get; init; } = "";
    public string Kind { get; init; } = Title;
    public string Name { get; init; } = "";
    /// <summary>"" or F1..F12.</summary>
    public string Hotkey { get; init; } = "";
    /// <summary>0 = stays on until Play Out; otherwise auto Play Out after this many ms.</summary>
    public int PlayOutAfterMs { get; init; }
    /// <summary>Exact template pin. Empty for a placeholder row (sponsor card before an image is chosen).</summary>
    public string TemplateId { get; init; } = "";
    /// <summary>WebPage rows only: the browser source (capture device id) this row keys over Program. Null on every other kind,
    /// and omitted from the document then, so a document written before Task 11 loads and saves unchanged.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? BrowserSourceId { get; init; }
    /// <summary>P1 Task 12: a Q&amp;A question or Headline Title row (<see cref="QuestionFeed"/> or <see cref="HeadlineFeed"/>).
    /// Null on every other row and omitted from the document then, so older documents load and save unchanged.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? Feed { get; init; }
    /// <summary>Task 8.3 (owner ruling 2026-12-03, Q&amp;A without OHG): the Q&amp;A question row's local question queue, saved in the show file.
    /// Valid only on the <see cref="QuestionFeed"/> row. Null on every other row, and on a Q&amp;A row with no questions yet, and omitted from the
    /// document then, so older show files load and save unchanged.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public GraphicsQuestionQueue? Questions { get; init; }
    public int TemplateVersion { get; init; }
    public IReadOnlyDictionary<string, JsonElement> Fields { get; init; } = new Dictionary<string, JsonElement>(StringComparer.Ordinal);
    public LowerThirdAppearance Style { get; init; } = new();
    /// <summary>Operator-chosen local file for an image row; the verified package is <see cref="Image"/>.</summary>
    public string? ImagePath { get; init; }
    public NativeGraphicsImageReference? Image { get; init; }
    /// <summary>Guest rows: name/title come from the Sources page text of the entry's source.</summary>
    public bool FollowSources { get; init; }
    public GraphicsDataBinding? DataBinding { get; init; }
    public IReadOnlyDictionary<string, string> SourceMappings { get; init; } = new Dictionary<string, string>(StringComparer.Ordinal);
    public bool ShowClock { get; init; }
    /// <summary>In/out motion sent with the instance (titler spec Phase 1 "in/out transitions").
    /// Null = the playout default (fade 250/200 ms). Values follow the core's whitelist.</summary>
    public NativeGraphicsAnimations? Motion { get; init; }
    /// <summary>Builder motion speed (graphics styles slice 11): the row's motion, or a style pack's own
    /// motion when <see cref="Motion"/> is null, plays this many times as fast. Null = as authored.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public double? MotionSpeed { get; init; }
    /// <summary>Names list (titler spec Phase 1 "multi-entry, spreadsheet-style variants"): fixed
    /// name/title pairs typed or imported from CSV. A row with variants expands to one entry per
    /// variant (like a Guest row expands per source); a bare hotkey steps to the next one.</summary>
    public IReadOnlyList<GraphicsPlaylistVariant> Variants { get; init; } = [];
    /// <summary>Where the graphic sits (anchor, offset, scale). Null = the template's default
    /// placement. Set from the builder's Placement controls or by dragging the preview.</summary>
    public NativeGraphicsPlacement? Placement { get; init; }
    /// <summary>Clock rows (titler spec Phase 1 "clocks"): wall clock or countdown settings
    /// applied to the native clock when the row's instance is created or its settings change.
    /// Null = the template's own default.</summary>
    public NativeGraphicsClockConfiguration? Clock { get; init; }
    /// <summary>Per-row colour overrides (graphics styles slice 1): token -> #RRGGBBAA, laid over the
    /// show palette for a declarative graphic. Null = the row follows the show palette.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public IReadOnlyDictionary<string, string>? BrandOverrides { get; init; }
    /// <summary>P2: the slot this row claims on Show. Null = automatic (the family default, <see cref="GraphicsSlotDefaults"/>).</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? Slot { get; init; }
    /// <summary>P2: "Stack instead" - the row neither replaces nor is replaced.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool Stack { get; init; }
    /// <summary>P3: the scenes this row is tied to ("Only in") or skips ("All except"). Null = all scenes. Additive in schema 3.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public GraphicsSceneTies? SceneTies { get; init; }
    /// <summary>W3: a Tile names row that pins a designed full plate (<see cref="TemplateId"/>) also pins its compact design here.
    /// Valid only on a Tile names row whose template is a design id; null everywhere else and omitted from the document then.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public GraphicsTemplateRef? TileCompact { get; init; }
    /// <summary>Every template pin the row holds, in order and distinct: the row template (when set), the image's, then the compact plate's.</summary>
    public IEnumerable<(string TemplateId, int TemplateVersion)> TemplateRefs()
    {
        var refs = new List<(string, int)>();
        if (TemplateId.Length > 0) refs.Add((TemplateId, TemplateVersion));
        if (Image is not null) refs.Add((Image.TemplateId, Image.TemplateVersion));
        if (TileCompact is not null) refs.Add((TileCompact.TemplateId, TileCompact.TemplateVersion));
        return refs.Distinct();
    }
    [JsonIgnore] public bool HasVariants => Variants.Count > 0;
    /// <summary>True for a Web page or Caption row: shown and hidden outside the native graphics instance path.</summary>
    [JsonIgnore] public bool IsNonInstance => Kind is WebPage or Caption;
    public static bool ValidBrowserSourceId(string? value) => value is { Length: > 0 and <= 128 } && value.All(c => !char.IsControl(c) && !char.IsWhiteSpace(c));
    /// <summary>The kind-specific rules: a Web page needs its browser source; a Web page or Caption row has no template, no
    /// image, no names list, no data binding, no auto Play Out; no other kind carries a browser source.</summary>
    private bool ValidKindShape() => Kind == WebPage ? ValidBrowserSourceId(BrowserSourceId) && NoGraphicParts()
        : BrowserSourceId is null && (Kind != TileNames ? HiddenSourceIds is null && TileCompact is null : ValidTileNamesShape()) && (Kind != Caption || NoGraphicParts() && (!Fields.TryGetValue(CaptionTextField, out var text) || text.ValueKind == JsonValueKind.String && text.GetString()!.Length <= 4096));
    /// <summary>Tile names: the fixed slot (or automatic), never stacked, no names list, no data binding, no image, no feed.</summary>
    private bool ValidTileNamesShape() => (Slot is null || Slot == GraphicsSlots.TileNames) && !Stack && !HasVariants && DataBinding is null && Image is null && Feed is null && ValidHiddenSourceIds() && ValidTileCompact();
    private bool ValidTileCompact() => TileCompact is null || GraphicsDesignIds.IsDesignTemplateId(TemplateId) && GraphicsDesignIds.IsDesignTemplateId(TileCompact.TemplateId) && TileCompact.TemplateVersion >= 1;
    /// <summary>P4 ruling 13: only on a Tile names row (the list itself is bounded by normalization).</summary>
    private bool ValidHiddenSourceIds() => HiddenSourceIds is null || Kind == TileNames;
    private bool NoGraphicParts() => TemplateId.Length == 0 && Image is null && TileCompact is null && !HasVariants && DataBinding is null && PlayOutAfterMs == 0 && !FollowSources && !ShowClock;
    public static bool ValidVariants(IReadOnlyList<GraphicsPlaylistVariant>? variants) => variants is not null && variants.Count <= 64 &&
        variants.All(v => v is { IsValid: true }) && variants.Select(v => v.Id).Distinct(StringComparer.Ordinal).Count() == variants.Count;

    public static bool ValidTransition(NativeGraphicsTransition t) =>
        t.Type is "none" or "fade" or "slide" && t.Direction is "left" or "right" or "up" or "down" &&
        t.Easing is "linear" or "ease-in" or "ease-out" or "ease-in-out" or "expo-out" or "quint-out" or "back-out" &&
        // #1420 Task 4: back-out overshoots 1, which a fade would show as opacity past 1: only a slide may use it (the core's rule).
        (t.Easing != "back-out" || t.Type == "slide") && double.IsFinite(t.DurationMs) && t.DurationMs is >= 0 and <= 3000;
    public static bool ValidMotion(NativeGraphicsAnimations? motion) => motion is null || (ValidTransition(motion.In) && ValidTransition(motion.Out) && ValidSpeed(motion.Speed));
    /// <summary>The core's `animations.speed` range.</summary>
    public static bool ValidSpeed(double? speed) => speed is null || (double.IsFinite(speed.Value) && speed.Value is >= 0.25 and <= 4);

    public static bool ValidId(string value) => value.Length <= 48 && ValidVariableId(value);
    public static bool ValidVariableId(string value) => value.Length is > 0 and <= 64 && value[0] is >= 'a' and <= 'z' &&
        value.All(c => c is >= 'a' and <= 'z' or >= '0' and <= '9' or '-');
    public static bool ValidHotkey(string value) => value.Length == 0 || HotkeyPattern.IsMatch(value);

    [JsonIgnore] public bool IsValid => ValidId(Id) && Kinds.Contains(Kind, StringComparer.Ordinal) && Name is { Length: > 0 and <= 128 } &&
        Hotkey is not null && ValidHotkey(Hotkey) && PlayOutAfterChoices.Contains(PlayOutAfterMs) &&
        TemplateId is not null && TemplateId.Length <= 64 && TemplateVersion >= 0 && (TemplateId.Length == 0) == (TemplateVersion == 0) &&
        (DataBinding is null || DataBinding.Valid() && Kind == Title && !HasVariants) &&
        SourceMappings is { Count: <= 30 } && SourceMappings.All(mapping => ValidVariableId(mapping.Key) && mapping.Value is not null && ValidVariableId(mapping.Value)) &&
        Fields is not null && Fields.Count <= 32 && Fields.Keys.All(k => k.Length is > 0 and <= 64) && Style is { IsValid: true } &&
        (ImagePath is null || (ImagePath.Length <= 2048 && !ImagePath.Contains('\0'))) && ValidMotion(Motion) && ValidSpeed(MotionSpeed) && ValidVariants(Variants) && (Placement is null || Placement.IsValid) && (Clock is null || Clock.IsValid) &&
        (Image is null || (Image.TemplateId.Length is > 0 and <= 64 && Image.TemplateVersion >= 1 && Image.AssetId.Length is > 0 and <= 64)) &&
        GraphicsPalette.ValidOverrides(BrandOverrides) && ValidKindShape() &&
        (Slot is null || GraphicsSlots.All.Contains(Slot, StringComparer.Ordinal) && (Slot != GraphicsSlots.TileNames || Kind == TileNames)) &&
        (SceneTies is null || SceneTies.IsValid && GraphicsSceneTieRules.Refusal(this, SceneTies.Mode) is null) &&
        (Feed is null || Kind == Title && Feeds.Contains(Feed, StringComparer.Ordinal) && !HasVariants && DataBinding is null && !FollowSources) &&
        (Questions is null || Feed == QuestionFeed && Questions.IsValid);
}

/// <summary>One line of a row's names list. <see cref="Id"/> is stable across edits so an
/// instance already on air keeps its identity when the list is re-saved.</summary>
public sealed record GraphicsPlaylistVariant
{
    public string Id { get; init; } = "";
    public string Name { get; init; } = "";
    public string Title { get; init; } = "";
    public IReadOnlyDictionary<string, string> Cells { get; init; } = new Dictionary<string, string>(StringComparer.Ordinal);
    [JsonIgnore] public bool IsValid => GraphicsPlaylistRow.ValidId(Id) && Name is { Length: > 0 and <= 128 } && Title is { Length: <= 256 } &&
        Cells is { Count: <= 30 } && Cells.All(cell => GraphicsPlaylistRow.ValidVariableId(cell.Key) && cell.Value is { Length: <= 4096 });
}

/// <summary>A playable item: a single row (SourceId ""), one guest of a guest row, or one
/// variant of a names list (SourceId "variant:&lt;id&gt;").
/// <see cref="Bindings"/> maps template variable name -> value resolved at projection
/// time (today "name" and "title" from the Sources page; later Zoom participant
/// metadata, clocks and sheets slot in under new variable names). Never persisted.</summary>
public sealed record GraphicsPlaylistEntry
{
    public const string NameVariable = "name", TitleVariable = "title", VariantPrefix = "variant:";
    [JsonIgnore] public bool IsVariant => SourceId.StartsWith(VariantPrefix, StringComparison.Ordinal);
    private static readonly IReadOnlyDictionary<string, string> None = new Dictionary<string, string>(StringComparer.Ordinal);
    public GraphicsPlaylistEntry() { }
    public GraphicsPlaylistEntry(string rowId, string sourceId, IReadOnlyDictionary<string, string> bindings) => (RowId, SourceId, Bindings) = (rowId, sourceId, bindings);
    public GraphicsPlaylistEntry(string rowId, string sourceId, string label, string title)
        : this(rowId, sourceId, new Dictionary<string, string>(StringComparer.Ordinal) { [NameVariable] = label, [TitleVariable] = title }) { }
    public string RowId { get; init; } = "";
    [JsonIgnore] public int? SlotNumber { get; init; }
    public string SourceId { get; init; } = "";
    public IReadOnlyDictionary<string, string> Bindings { get; init; } = None;
    [JsonIgnore] public string Label => Bindings.GetValueOrDefault(NameVariable, "");
    [JsonIgnore] public string Title => Bindings.GetValueOrDefault(TitleVariable, "");
    public bool Equals(GraphicsPlaylistEntry? other) => other is not null && RowId == other.RowId && SourceId == other.SourceId && SlotNumber == other.SlotNumber &&
        Bindings.Count == other.Bindings.Count && Bindings.All(p => other.Bindings.TryGetValue(p.Key, out var v) && v == p.Value);
    public override int GetHashCode() => HashCode.Combine(RowId, SourceId, Bindings.Count);
}

/// <summary>A shot layout (issue #1076 slice 2): one button that cues a scene to Preview and
/// stages playlist rows with it, so a single Take carries the picture and the graphics.
/// Configuration only; nothing about air state is persisted. <see cref="SceneId"/> "" = no
/// scene change; <see cref="RowIds"/> may be empty; <see cref="PlayOutOthers"/> plays out
/// every Program graphic the layout does not carry.</summary>
public sealed record ShotLayout
{
    public const string HotkeyPrefix = "Shift+F";
    private static readonly Regex HotkeyPattern = new(@"^Shift\+F([1-9]|1[01])$", RegexOptions.CultureInvariant);

    public string Id { get; init; } = "";
    public string Name { get; init; } = "";
    public string SceneId { get; init; } = "";
    public IReadOnlyList<string> RowIds { get; init; } = [];

    [JsonConverter(typeof(ShotLayoutUniqueMapConverter<ShotLayoutRowSettings>))]
    public IReadOnlyDictionary<string, ShotLayoutRowSettings> RowSettings { get; init; } =
        new Dictionary<string, ShotLayoutRowSettings>(StringComparer.Ordinal);
    /// <summary>"" or Shift+F1..Shift+F11 (Shift+F12 is Play Out all).</summary>
    public string Hotkey { get; init; } = "";
    public bool PlayOutOthers { get; init; }

    public static bool ValidHotkey(string value) => value.Length == 0 || HotkeyPattern.IsMatch(value);

    [JsonIgnore] public bool IsValid => GraphicsPlaylistRow.ValidId(Id) && Name is { Length: > 0 and <= 128 } &&
        SceneId is not null && SceneId.Length <= 64 && Hotkey is not null && ValidHotkey(Hotkey) &&
        RowIds is not null && RowIds.Count <= 16 && RowIds.All(GraphicsPlaylistRow.ValidId) &&
        RowIds.Distinct(StringComparer.Ordinal).Count() == RowIds.Count &&
        RowSettings is { Count: <= 16 } &&
        RowSettings.All(pair => RowIds.Contains(pair.Key, StringComparer.Ordinal) && pair.Value is { IsValid: true });
}

/// <summary>A pinned template: id and exact version.</summary>
public sealed record GraphicsTemplateRef(string TemplateId, int TemplateVersion);
