namespace CoreVideoPro.MediaCore.Models;
public sealed record LowerThirdPreview(
    [property: System.Text.Json.Serialization.JsonIgnore(Condition = System.Text.Json.Serialization.JsonIgnoreCondition.Never)]
    LowerThirdAppearance? Appearance,string Name="Example guest",string Title="Producer",
    string BrandColor="#44C1A1",string BackgroundColor="#0C1118",string ImageUri="",string Position="lower-left",string FontFamily="Inter",
    NativeGraphicsPreview? Graphics=null)
{
    // Null shows the standard sample background. An empty list rehearses a new graphic.
    [System.Text.Json.Serialization.JsonIgnore(Condition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull)]
    public string[]? RehearsalReplace { get; init; }

    public static bool SameRehearsal(string[]? a, string[]? b) =>
        ReferenceEquals(a, b) || a is not null && b is not null && a.SequenceEqual(b, StringComparer.Ordinal);
}

public sealed record NativeGraphicsDraft(string TemplateId, int TemplateVersion,
    System.Text.Json.JsonElement Fields, LowerThirdAppearance Style, NativeGraphicsAnimations Animations, NativeGraphicsPlacement? Placement = null, NativeGraphicsScratch? Scratch = null, NativeGraphicsImageReference? Image = null)
{
    // Live generations are process-local and must be explicitly rebound on restore.
    [System.Text.Json.Serialization.JsonIgnore]
    public CoreVideoPro.MediaCore.Contracts.SourceInstanceIdentity? Binding { get; init; }
    [System.Text.Json.Serialization.JsonIgnore]
    public bool Declarative => TemplateId is not ("compact-solid" or "minimal-accent" or "broadcast");
    public System.Text.Json.JsonElement StyleWire()
    {
        var options = new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web);
        var style = System.Text.Json.JsonSerializer.SerializeToElement(Style, options);
        if (!Declarative) return System.Text.Json.JsonSerializer.SerializeToElement(style.EnumerateObject().Where(p=>p.Name!="isValid").ToDictionary(p=>p.Name,p=>p.Value.Clone(),StringComparer.Ordinal),options);
        var consumed = new HashSet<string>(StringComparer.Ordinal) { "version", "anchor", "fontFamily", "nameColor", "titleColor", "backgroundColor", "accentColor", "backgroundOpacity", "safeOffsetX", "safeOffsetY" };
        return System.Text.Json.JsonSerializer.SerializeToElement(style.EnumerateObject().Where(p => consumed.Contains(p.Name))
            .ToDictionary(p => p.Name, p => p.Value.Clone(), StringComparer.Ordinal), options);
    }
    /// <summary>Per-graphic colour overrides laid over the show palette (graphics styles slice 1). Null = follow the palette.</summary>
    [System.Text.Json.Serialization.JsonIgnore(Condition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull)]
    public IReadOnlyDictionary<string, string>? BrandOverrides { get; init; }
    /// <summary>The resolved palette this draft sends (row override -> show palette), or null for a
    /// compatibility look, which keeps drawing from its appearance.</summary>
    public IReadOnlyDictionary<string, string>? PaletteWire(GraphicsPalette? palette) =>
        Declarative && palette is not null ? palette.Resolve(BrandOverrides) : null;
    /// <summary>Pack motion style (#1420 Task 10) the private preview plays: the pack <see cref="Services.GraphicsMotionStyleChoice.For"/> names for
    /// this draft's template in the show, stamped by <see cref="Services.GraphicsWorkspaceSession.Preview"/>. Never stored with the draft (a saved
    /// cue keeps its shape); it rides only the preview wire.</summary>
    [System.Text.Json.Serialization.JsonIgnore]
    public string? MotionStyle { get; init; }
    public NativeGraphicsPreview ForPreview(NativeGraphicsPreviewPlay? play = null, GraphicsPalette? palette = null) =>
        new(TemplateId, TemplateVersion, Fields, StyleWire(), Animations, Placement, Scratch, Image, play) { Palette = PaletteWire(palette), MotionStyle = MotionStyle };
}
public sealed record NativeGraphicsPreviewPlay(string Mode, int Token);
public sealed record GraphicsFitCopy(string Text, string Title);
public sealed record GraphicsFitRequest(string Token, IReadOnlyList<GraphicsFitCopy> Items);
public sealed record GraphicsFitResult(string Text, string Title);
public sealed record GraphicsFitReceipt(string Token, IReadOnlyList<GraphicsFitResult> Items);

public sealed record NativeGraphicsPreview(string TemplateId, int TemplateVersion,
    System.Text.Json.JsonElement Fields, System.Text.Json.JsonElement Style, NativeGraphicsAnimations Animations, NativeGraphicsPlacement? Placement = null, NativeGraphicsScratch? Scratch = null, NativeGraphicsImageReference? Image = null, NativeGraphicsPreviewPlay? Play = null)
{
    [System.Text.Json.Serialization.JsonIgnore(Condition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull)]
    public IReadOnlyDictionary<string, string>? Palette { get; init; }
    [System.Text.Json.Serialization.JsonIgnore(Condition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull)]
    public GraphicsFitRequest? FitCheck { get; init; }
    /// <summary>Pack motion style (#1420): a pack id, or absent for none (the core's authoring draft key <c>motionStyle</c>).</summary>
    [System.Text.Json.Serialization.JsonIgnore(Condition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull)]
    public string? MotionStyle { get; init; }
}

public sealed record NativeGraphicsPlacement
{
    public static readonly string[] Anchors = ["upper-left","upper-center","upper-right","center-left","center","center-right","lower-left","lower-center","lower-right"];
    public string Anchor { get; init; } = "lower-left";
    public double X { get; init; } = 96;
    public double Y { get; init; } = -54;
    public double Scale { get; init; } = 1;
    [System.Text.Json.Serialization.JsonIgnore]
    public bool IsValid => Anchors.Contains(Anchor,StringComparer.Ordinal) && double.IsFinite(X) && Math.Abs(X)<=3840 && double.IsFinite(Y) && Math.Abs(Y)<=2160 && double.IsFinite(Scale) && Scale is >=.1 and <=4;
}

public sealed record NativeGraphicsScratch(string Manifest,string Hash)
{
    [System.Text.Json.Serialization.JsonIgnore(Condition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull)]
    public string? PackageRoot { get; init; }
    public static NativeGraphicsScratch From(System.Text.Json.JsonElement definition)
    {
        var manifest=definition.GetRawText(); var bytes=System.Text.Encoding.UTF8.GetBytes(manifest);
        if(bytes.Length>256*1024) throw new System.IO.InvalidDataException("Template exceeds the 256 KiB limit.");
        return new(manifest,Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(bytes)).ToLowerInvariant());
    }
}

public sealed record NativeGraphicsImageReference(string TemplateId,int TemplateVersion,string AssetId);
