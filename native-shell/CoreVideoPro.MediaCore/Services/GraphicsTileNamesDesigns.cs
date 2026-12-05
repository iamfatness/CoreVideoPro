using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The Tile names plate as a linked pair of Designer designs (1.3.0, W3; owner ruling: the plate, full AND compact, is designed in
/// the Designer like any graphic). One full and one compact design, each linked to the other (<see cref="GraphicsDesign.TileName"/>).
/// <list type="bullet">
/// <item>Open: the row's pinned pair, else the show's linked pair, else a new pair copied from the row's current look
/// (<see cref="GraphicsTileNames.Templates"/>) in one document write. Opening never changes the row.</item>
/// <item>Switch: the partner design in the Designer; the session keeps the unsaved edits of the design left.</item>
/// <item>Save to Tile names: the open plate is saved only when it meets the contract and, with its partner, the 64 MiB budget
/// (<see cref="GraphicsTileNamesDesign"/>); a refused version is removed again and nothing is stored. Then the row pins the full design's
/// and the compact design's current versions. Nothing is sent to Program: plates on air keep their look until Hide and Show.</item>
/// </list>
/// The Designer's Save to playlist refuses a linked design (<see cref="GraphicsDesignWorkflow.TileNamesPlateRefusal"/>), so the row is
/// re-pinned only here.</summary>
public sealed class GraphicsTileNamesDesigns(GraphicsDesignService designs, GraphicsDesignWorkflow workflow, GraphicsWorkspaceSession session,
    GraphicsWorkspaceLibrary library, Func<NativeGraphicsState?> observe)
{
    public const string FullVariant = "full", CompactVariant = "compact";
    public const string SavedNotOnAir = "Saved. Tile names use the new design now.";
    public const string NotTileNames = "That playlist row is not the Tile names row.";
    public const string OpenFirst = "Open the Tile names plate in the Designer first, then save it to Tile names.";
    public const string PartnerGone = "The other plate of this pair no longer exists. Open the Tile names plate again to design a new pair.";
    private const string ChooseVariant = "Choose the full or the compact plate.";

    /// <summary>The open draft's design <c>TileName.Variant</c> ("full" or "compact"), or null when the draft is not a linked plate.</summary>
    public string? CurrentVariant => workflow.DesignFor(session.Draft)?.TileName?.Variant;

    /// <summary>Open the row's <paramref name="variant"/> plate in the Designer, creating the linked pair from the row's current look when
    /// there is none yet. The row is not changed.</summary>
    public async Task<GraphicsDesignResult> OpenAsync(string rowId, string variant = FullVariant)
    {
        if (variant is not (FullVariant or CompactVariant)) return Fail(ChooseVariant);
        await library.LoadAsync();
        if (TileRow(rowId) is not { } row) return Fail(NotTileNames);
        if (Pair(row) is not (var full, var compact)) {
            if (observe() is not { CoreEpoch.Length: > 0 } state) return Fail("Native Graphics is unavailable.");
            var look = GraphicsTileNames.Templates(row, state.TemplateSummary, library.Document.Playlist);
            var created = await designs.CreateTileNamesPairAsync((look.Full, look.FullVersion), (look.Compact, look.CompactVersion),
                PlateName(row.Name, " plate"), PlateName(row.Name, " plate (compact)"));
            if (!created.Ok) return created;
            if (Pair(row) is not (var madeFull, var madeCompact)) return Fail(PartnerGone);
            (full, compact) = (madeFull, madeCompact);
        }
        return await workflow.OpenInDesignerAsync(variant == FullVariant ? full : compact);
    }

    /// <summary>Open the partner of the open plate (<paramref name="variant"/> names the plate wanted). The design left keeps its unsaved
    /// edits in the session's browse edits.</summary>
    public async Task<GraphicsDesignResult> SwitchAsync(string variant)
    {
        if (variant is not (FullVariant or CompactVariant)) return Fail(ChooseVariant);
        await library.LoadAsync();
        if (workflow.DesignFor(session.Draft) is not { TileName: { } link } open) return Fail(OpenFirst);
        if (link.Variant == variant) return await workflow.OpenInDesignerAsync(open);
        return Partner(open) is { } partner ? await workflow.OpenInDesignerAsync(partner) : Fail(PartnerGone);
    }

    /// <summary>Save the open plate, checked against the contract and the budget, then pin the row to the pair's current versions.</summary>
    public async Task<GraphicsDesignResult> SaveToRowAsync(string rowId)
    {
        await library.LoadAsync();
        if (TileRow(rowId) is not { } row) return Fail(NotTileNames);
        if (workflow.DesignFor(session.Draft) is not { TileName: { } link } open) return Fail(OpenFirst);
        if (Partner(open) is not { TileName: { } partnerLink } partner) return Fail(PartnerGone);
        var variant = link.Variant;
        var scale = row.Placement?.Scale ?? 1;
        // The partner is pinned as it is: it must meet its own contract, and its measured bytes count toward the budget.
        if (GraphicsTileNamesDesign.ContractRefusal(partner.Definition, partnerLink.Variant, scale) is { } partnerRefusal) return Fail(partnerRefusal);
        var partnerTemplate = Summary(partner.TemplateId, partner.TemplateVersion);
        if (partnerTemplate is null) {
            var installed = await designs.OpenAsync(partner.DesignId);
            if (!installed.Ok) return Fail(installed.Message);
            partnerTemplate = Summary(partner.TemplateId, partner.TemplateVersion) ?? installed.Template;
        }
        var partnerBytes = partnerTemplate?.PlateAdmissionBytes ?? 0;
        string? Accept(NativeGraphicsTemplate template)
        {
            if (template.Definition is not { } definition) return "Tile names: the core has not listed this plate yet. Try Save again in a moment. Nothing was saved.";
            var bytes = Summary(template.TemplateId, template.TemplateVersion)?.PlateAdmissionBytes is > 0 and var listed ? listed : template.PlateAdmissionBytes;
            return GraphicsTileNamesDesign.ContractRefusal(definition, variant, scale)
                ?? GraphicsTileNamesDesign.BudgetRefusal(variant == FullVariant ? bytes : partnerBytes, variant == FullVariant ? partnerBytes : bytes, scale);
        }
        var saved = await workflow.SaveAsync(Accept);
        if (!saved.Ok || saved.Design is not { } mine) return saved;
        // No edits: nothing was installed, so the stored version is checked as it is (and left stored).
        if (mine.TemplateVersion == open.TemplateVersion) {
            var current = Summary(mine.TemplateId, mine.TemplateVersion) is { Definition: not null } listed ? listed : saved.Template;
            if (current is null) return Fail(OpenFirst);
            if (Accept(current) is { } refusal) return Fail(refusal);
        }
        if (Find(partner.DesignId) is not { } other) return Fail(PartnerGone);
        var (full, compact) = variant == FullVariant ? (mine, other) : (other, mine);
        session.Observe(observe()); // the playlist save pins the installed versions the session has seen
        var rows = library.Document.Playlist;
        if (rows.FirstOrDefault(r => r.Id == rowId) is not { Kind: GraphicsPlaylistRow.TileNames } before) return Fail(NotTileNames);
        var pinned = GraphicsTileNamesEdits.Keep(before, before with {
            TemplateId = full.TemplateId, TemplateVersion = full.TemplateVersion, TileCompact = new GraphicsTemplateRef(compact.TemplateId, compact.TemplateVersion) });
        if (!await library.SavePlaylistAsync(rows.Select(r => r.Id == rowId ? pinned : r).ToArray()))
            return saved with { Ok = false, Message = $"Saved {mine.Name}; Tile names were not changed: {library.Status}" };
        // The versions the row pinned before are unused now (a design left the row, or an older version of the pair).
        foreach (var templateId in new[] { before.TemplateId, before.TileCompact?.TemplateId ?? "", full.TemplateId, compact.TemplateId }.Distinct())
            if (GraphicsDesignIds.IsDesignTemplateId(templateId)) await designs.ReleaseAsync(templateId);
        return saved with { Ok = true, Message = OnAir(rowId) ? GraphicsOperateWords.TileNamesLookShowAgain : SavedNotOnAir };
    }

    // ---- helpers ----------------------------------------------------------------------------------
    private GraphicsPlaylistRow? TileRow(string rowId) => library.Document.Playlist.FirstOrDefault(r => r.Id == rowId && r.Kind == GraphicsPlaylistRow.TileNames);
    private GraphicsDesign? Find(string designId) => library.Document.Designs.FirstOrDefault(d => d.DesignId == designId);
    private NativeGraphicsTemplate? Summary(string templateId, int version) => observe()?.SummaryOf(templateId, version);

    /// <summary>The design's partner when the link holds both ways and the variants differ.</summary>
    private GraphicsDesign? Partner(GraphicsDesign design) =>
        design.TileName is { } link && Find(link.PartnerDesignId) is { TileName: { } back } partner && back.PartnerDesignId == design.DesignId && back.Variant != link.Variant ? partner : null;

    /// <summary>The row's pair: the designs it pins (full template + compact pin), else the show's linked pair (there is one Tile names row).</summary>
    private (GraphicsDesign Full, GraphicsDesign Compact)? Pair(GraphicsPlaylistRow row)
    {
        var all = library.Document.Designs;
        var full = all.FirstOrDefault(d => d.TemplateId == row.TemplateId && d.TileName?.Variant == FullVariant && Partner(d) is not null)
            ?? all.FirstOrDefault(d => d.TileName?.Variant == FullVariant && Partner(d) is not null);
        return full is null ? null : (full, Partner(full)!);
    }

    /// <summary>A plate of the row is up: on Program, held, or armed (the group is up): the core keeps a drawn plate's template, so a new
    /// look waits for Hide and Show.</summary>
    private bool OnAir(string rowId) => observe()?.Instances.Any(i => (i.SlotGroup == rowId || i.InstanceId == GraphicsPlayoutService.InstanceIdFor(rowId, "")) &&
        (GraphicsPlayoutService.IsPresented(i) || GraphicsPlayoutService.IsArmed(i))) == true;

    private static string PlateName(string rowName, string suffix)
    {
        var name = rowName.Trim();
        var room = GraphicsDesignIds.MaxNameLength - suffix.Length;
        return (name.Length > room ? name[..room].TrimEnd() : name) + suffix;
    }

    private static GraphicsDesignResult Fail(string message) => new(false, message, null, null);
}
