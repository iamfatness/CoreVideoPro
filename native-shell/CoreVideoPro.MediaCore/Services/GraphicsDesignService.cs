using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Outcome of a design lifecycle operation. <see cref="Template"/> is the installed
/// native template when the operation installed or found one.</summary>
public sealed record GraphicsDesignResult(bool Ok, string Message, GraphicsDesign? Design, NativeGraphicsTemplate? Template);

/// <summary>Design lifecycle (Graphics Designer slice 1): create blank or from a look, open, save as
/// a new version, duplicate, delete, and install on demand. Designs live in the show document; the
/// native registry holds only the versions something needs. Installs go through the same
/// install-then-poll path as playout's pin reinstall (<see cref="GraphicsTemplateInstall"/>).
/// "Referenced" = pinned by a playlist row, saved cue or the Studio lower-third assignment, or used by
/// a live instance. Only a playlist-row pin blocks Delete; any reference keeps that version installed.
/// The native library holds 16 definitions (6 curated templates among them), so a design version is
/// installed only while something needs it: when an install meets a full library, every installed
/// design version that nothing references, that is not the operator's open draft and that holds no
/// unsaved template edits is removed and the install is retried once (<see cref="GraphicsDesignEviction"/>,
/// shared with playout's pin reinstall).</summary>
public sealed class GraphicsDesignService
{
    public const string ClientId = "graphics-designs";
    public const string LibraryFull = GraphicsTemplateInstall.LibraryFull;
    private const string NameRule = "Use a design name of 1–80 characters.";
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private readonly GraphicsWorkspaceLibrary _library;
    private readonly Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> _invoke;
    private readonly Func<NativeGraphicsState?> _observe;
    private readonly Func<TimeSpan, CancellationToken, Task> _delay;
    private readonly Func<DateTime> _utcNow;
    private readonly Func<string> _hex6;
    private readonly SemaphoreSlim _gate = new(1, 1);
    private string _epoch = "";

    public GraphicsDesignService(GraphicsWorkspaceLibrary library,
        Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> invoke,
        Func<NativeGraphicsState?> observe,
        Func<TimeSpan, CancellationToken, Task>? delay = null, Func<DateTime>? utcNow = null, Func<string>? hex6 = null)
    {
        (_library, _invoke, _observe) = (library, invoke, observe);
        _delay = delay ?? Task.Delay; _utcNow = utcNow ?? (() => DateTime.UtcNow);
        _hex6 = hex6 ?? (() => RandomNumberGenerator.GetHexString(6, lowercase: true));
    }

    /// <summary>The last operation's message (also set by <see cref="EnsureInstalledForPlaylistAsync"/>).</summary>
    public string Status { get; private set; } = "";
    public IReadOnlyList<GraphicsDesign> Designs => _library.Document.Designs;

    public Task<GraphicsDesignResult> CreateBlankAsync(string kind, string name, CancellationToken ct = default, int? durationSeconds = null) => Run(async () => {
        if (durationSeconds is < 1 or > 86400) return Fail("Choose a duration from one second to 24 hours.");
        if (!GraphicsDesignSeeds.Supports(kind)) return Fail("Choose a graphic type to start from.");
        if (CleanName(name) is not { } clean) return Fail(NameRule);
        if (Full()) return Fail(TooMany);
        var templateId = NewTemplateId(clean);
        return await Create(GraphicsOperatorFields.PrepareNewDesign(GraphicsDesignSeeds.Manifest(kind, templateId, 1, clean, durationSeconds)), "", clean, ct);
    });

    public Task<GraphicsDesignResult> CreateDataTableAsync(string name, GraphicsDataSource source, GraphicsDataBinding binding, CancellationToken ct = default) => Run(async () =>
    {
        if (CleanName(name) is not { } clean) return Fail(NameRule);
        if (Full()) return Fail(TooMany);
        var id = NewTemplateId(clean);

        var stored = _library.Document.DataSources.FirstOrDefault(item => item.Id == source.Id);
        var feed = _library.Document.Feeds.FirstOrDefault(item => item.Id == source.Id);
        if (!source.Valid() || binding.SourceId != source.Id || binding.Revision != source.Revision ||
            (binding.Remote ? stored is null || feed?.KeyColumn != binding.KeyColumn : stored is not null || feed is not null))
            return Fail("The data source changed or is unavailable. Choose the source again.");
        // A new revision may arrive while the author chooses columns. The feed
        // staging path preserves the accepted column schema across refreshes.
        if (binding.Remote)
        {
            source = stored!;
            binding = binding with { Revision = source.Revision };
        }
        try { return await Create(GraphicsDataTable.Manifest(id, clean, binding, source.Data), "", clean, ct, binding.Remote ? null : source); }
        catch (InvalidDataException ex) { return Fail(ex.Message); }
    });

    /// <summary>Start from a look: a design or any installed declarative template. Always a copy under
    /// a new design id; the source (built-ins above all) is never edited in place. <paramref name="tileName"/> (W3) links the new
    /// design as a Tile names plate: its manifest is stamped with the variant (<see cref="GraphicsTileNamesDesign.Stamp"/>) and the
    /// design carries the link.</summary>
    public Task<GraphicsDesignResult> CreateFromAsync(string templateId, int templateVersion, string name, CancellationToken ct = default, GraphicsDesignTileName? tileName = null) => Run(async () => {
        if (CleanName(name) is not { } clean) return Fail(NameRule);
        if (Full()) return Fail(TooMany);
        var (definition, packageRoot, refusal) = Look(templateId, templateVersion);
        if (refusal is not null) return Fail(refusal);
        var copy = Stamp(definition, NewTemplateId(clean), 1, clean, tileName?.Variant);
        return await Create(copy, packageRoot, clean, ct, tileName: tileName);
    });

    /// <summary>W3: the linked Tile names pair, copied from the looks <paramref name="full"/> and <paramref name="compact"/>, each stamped with
    /// its variant and linked to the other. Both are installed, then stored in ONE document write; a failed install or write removes what
    /// was installed. The result's design and template are the full plate's.</summary>
    public Task<GraphicsDesignResult> CreateTileNamesPairAsync((string Id, int Version) full, (string Id, int Version) compact, string fullName, string compactName, CancellationToken ct = default) => Run(async () => {
        if (CleanName(fullName) is not { } cleanFull || CleanName(compactName) is not { } cleanCompact) return Fail(NameRule);
        if (_library.Document.Designs.Count + 2 > GraphicsDesignIds.MaxDesigns) return Fail(TooMany);
        var (fullDefinition, fullRoot, fullRefusal) = Look(full.Id, full.Version);
        if (fullRefusal is not null) return Fail(fullRefusal);
        var (compactDefinition, compactRoot, compactRefusal) = Look(compact.Id, compact.Version);
        if (compactRefusal is not null) return Fail(compactRefusal);
        var (fullDesign, fullTemplate, refusal) = await InstallNew(Stamp(fullDefinition, NewTemplateId(cleanFull), 1, cleanFull, "full"), fullRoot, cleanFull, ct);
        if (fullDesign is null) return Fail(refusal);
        var (compactDesign, _, compactInstall) = await InstallNew(Stamp(compactDefinition, NewTemplateId(cleanCompact), 1, cleanCompact, "compact"), compactRoot, cleanCompact, ct);
        if (compactDesign is null) { await Remove(fullDesign.TemplateId, 1, ct); return Fail(compactInstall); }
        fullDesign = fullDesign with { TileName = new("full", compactDesign.DesignId) };
        compactDesign = compactDesign with { TileName = new("compact", fullDesign.DesignId) };
        if (!await Store([.. _library.Document.Designs, fullDesign, compactDesign], $"Created {cleanFull} and {cleanCompact}.")) {
            await Remove(fullDesign.TemplateId, 1, ct); await Remove(compactDesign.TemplateId, 1, ct);
            return Fail(_library.Status);
        }
        return new(true, Status = _library.Status, fullDesign, fullTemplate);
    });

    /// <summary>Install the design's current version when the core does not have it.</summary>
    public Task<GraphicsDesignResult> OpenAsync(string designId, CancellationToken ct = default) => Run(async () => {
        if (Find(designId) is not { } design) return Fail(Missing);
        var packageRoot = design.PackageRoot ?? _library.Document.Templates.FirstOrDefault(t => t.TemplateId == design.TemplateId && t.TemplateVersion == design.TemplateVersion)?.PackageRoot ?? "";
        var (template, refusal) = await Install(design.Definition, packageRoot, design.TemplateId, design.TemplateVersion, ct);
        return template is null ? Fail(refusal) : new(true, Status = "Design ready.", design, template);
    });

    /// <summary>Install the edited manifest as the next version of the design's own template id,
    /// store it as the design's definition, then remove superseded versions nothing references. A non-null result of
    /// <paramref name="accept"/>(installed template) refuses the save after the install (W3: the Tile names contract and budget need
    /// the core's measured plate bytes): that installed version is removed, the document is unchanged, and the result fails with it.</summary>
    public const string RolesPendingMessage = "The preview is still working out the layer roles. Save again in a moment.";

    public Task<GraphicsDesignResult> SaveAsync(string designId, NativeGraphicsScratch scratch, CancellationToken ct = default, Func<NativeGraphicsTemplate, string?>? accept = null) => Run(async () => {
        if (Find(designId) is not { } design) return Fail(Missing);
        if (ParseManifest(scratch) is not { } manifest) return Fail("The design is not a valid template.");
        // T14-I1: a first motion edit made before the preview reported layer roles; saved now, the design would
        // load as a legacy one and lose the show's pack motion. The Designer stamps the roles when the layout arrives.
        if (GraphicsTemplateEditor.RolesPending(scratch)) return Fail(RolesPendingMessage);
        var state = Available();
        var version = checked(state.Templates.Where(t => t.TemplateId == design.TemplateId).Select(t => t.TemplateVersion)
            .Concat(_library.Document.Templates.Where(t => t.TemplateId == design.TemplateId).Select(t => t.TemplateVersion))
            .Append(design.TemplateVersion).Max() + 1);
        manifest["templateId"] = design.TemplateId; manifest["templateVersion"] = version;
        var packageRoot = scratch.PackageRoot ?? design.PackageRoot ?? state.Templates.FirstOrDefault(t => t.TemplateId == design.TemplateId && t.TemplateVersion == design.TemplateVersion)?.PackageRoot ?? "";
        var (template, refusal) = await Install(JsonSerializer.SerializeToElement(manifest), packageRoot, design.TemplateId, version, ct);
        if (template is null) return Fail(refusal);
        if (accept?.Invoke(template) is { } refused) {
            await Remove(design.TemplateId, version, ct);
            return Fail(refused);
        }
        var saved = design with { TemplateVersion = version, Definition = (template.Definition ?? JsonSerializer.SerializeToElement(manifest)).Clone(),
            Family = template.Family.Length > 0 ? template.Family : design.Family, UpdatedAt = _utcNow(),
            PackageRoot = packageRoot.Length == 0 ? null : packageRoot,
            Assets = manifest["assets"] is JsonArray assets ? assets.OfType<JsonObject>().Select(asset => new GraphicsDesignAsset(
                asset["id"]!.GetValue<string>(), asset["sha256"]!.GetValue<string>(), asset["file"]!.GetValue<string>())).ToArray() : [] };
        if (!await Store(_library.Document.Designs.Select(d => d.DesignId == design.DesignId ? saved : d).ToArray(), $"Saved {saved.Name} as version {version}.")) {
            await Remove(design.TemplateId, version, ct);
            return Fail(_library.Status);
        }
        // The new version is stored: a core restart or cancel during cleanup must not report the save as failed.
        var note = await Tidy(design.TemplateId, keep: version, ct);
        return new(true, Status = _library.Status + note, saved, template);
    });

    /// <summary>A new design (new id) with the same definition. Not installed until opened, so it
    /// works while the core is down.</summary>
    public Task<GraphicsDesignResult> DuplicateAsync(string designId, string name, CancellationToken ct = default) => Run(async () => {
        if (Find(designId) is not { } design) return Fail(Missing);
        if (CleanName(name) is not { } clean) return Fail(NameRule);
        if (Full()) return Fail(TooMany);
        var templateId = NewTemplateId(clean);
        // A duplicate is a free design (W3): no tile-name link and no tile-name stamp, so nothing takes it for a Tile names plate.
        var manifest = Stamp(design.Definition, templateId, 1, clean);
        if (manifest["metadata"] is JsonObject metadata && metadata.Remove("tileName") && metadata.Count == 0) manifest.Remove("metadata");
        var copy = design with { DesignId = templateId, Name = clean, TemplateId = templateId, TemplateVersion = 1, TileName = null,
            Definition = JsonSerializer.SerializeToElement(manifest), UpdatedAt = _utcNow() };
        return await Store([.. _library.Document.Designs, copy], $"Duplicated {design.Name} as {clean}.") ? new(true, Status = _library.Status, copy, null) : Fail(_library.Status);
    }, needsCore: false);

    /// <summary>Refused while a playlist row pins the design (the message names the rows; a Tile names row's compact pin counts); otherwise
    /// removes the design and every installed version no saved cue or live instance still uses. A linked Tile names design's partner
    /// loses its link in the same write and becomes a free design. Works
    /// while the core is down (the native tidy is skipped: a restarted core starts without the design,
    /// and a full library evicts unreferenced design versions). The caller refuses the open draft's design.</summary>
    public Task<GraphicsDesignResult> DeleteAsync(string designId, CancellationToken ct = default) => Run(async () => {
        if (Find(designId) is not { } design) return Fail(Missing);
        var rows = _library.Document.Playlist.Where(r => r.TemplateRefs().Any(p => p.TemplateId == design.TemplateId)).Select(r => r.Name).Distinct().ToArray();
        if (rows.Length > 0) return Fail($"This design is in the playlist. Used by: {string.Join(", ", rows)}.");
        var left = _library.Document.Designs.Where(d => d.DesignId != design.DesignId)
            .Select(d => d.TileName?.PartnerDesignId == design.DesignId ? d with { TileName = null } : d).ToArray();
        if (!await Store(left, $"Deleted {design.Name}.")) return Fail(_library.Status);
        var note = await Tidy(design.TemplateId, keep: null, ct);
        return new(true, Status = _library.Status + note, design, null);
    }, needsCore: false);

    /// <summary>Remove the design template's installed versions nothing references (the open draft's
    /// version is kept). Best effort and silent: the editor calls it after moving off a design and after
    /// re-pinning a playlist row, so versions do not pile up in the 16-slot native library.</summary>
    public async Task<bool> ReleaseAsync(string templateId, CancellationToken ct = default)
    {
        await _gate.WaitAsync(ct);
        try {
            await _library.LoadAsync();
            if (!GraphicsDesignIds.IsDesignTemplateId(templateId) || _observe() is not { CoreEpoch.Length: > 0 } state) return false;
            _epoch = state.CoreEpoch;
            var draft = _library.EditorDraft;
            await RemoveUnreferenced(templateId, keep: draft?.TemplateId == templateId ? draft.TemplateVersion : null, ct);
            return true;
        }
        catch (Exception ex) when (ex is InvalidOperationException or OperationCanceledException) { return false; }
        finally { _gate.Release(); }
    }

    /// <summary>After a core restart: install the design versions playlist rows (the Tile names compact pin included) and saved cues pin.
    /// Designs nothing pins stay uninstalled until opened. Failures land in <see cref="Status"/>. A design installs with its own package root
    /// (an imported design's images live in the graphics image folder), so a core whose asset pool lacks the images still finds them.</summary>
    public Task<GraphicsDesignResult> EnsureInstalledForPlaylistAsync(CancellationToken ct = default) => Run(async () => {
        var document = _library.Document; var problems = new List<string>();
        foreach (var (id, version) in Pins(document, rowsAndCuesOnly: true).Where(p => GraphicsDesignIds.IsDesignTemplateId(p.Id))) {
            JsonElement definition; var packageRoot = "";
            if (document.Templates.FirstOrDefault(t => t.TemplateId == id && t.TemplateVersion == version) is { } pin) (definition, packageRoot) = (pin.Definition, pin.PackageRoot);
            else if (document.Designs.FirstOrDefault(d => d.TemplateId == id && d.TemplateVersion == version) is { } design) (definition, packageRoot) = (design.Definition, design.PackageRoot ?? "");
            else continue;
            var (template, refusal) = await Install(definition, packageRoot, id, version, ct);
            if (template is null) problems.Add(refusal);
        }
        return problems.Count == 0 ? new(true, Status = "Designs in use are installed.", null, null) : Fail(string.Join(" ", problems.Distinct()));
    });

    // ---- helpers ----------------------------------------------------------------------------
    private const string Missing = "That design no longer exists.";
    private static readonly string TooMany = $"A show holds at most {GraphicsDesignIds.MaxDesigns} designs. Delete one you no longer use.";
    private bool Full() => _library.Document.Designs.Count >= GraphicsDesignIds.MaxDesigns;
    private GraphicsDesign? Find(string designId) => _library.Document.Designs.FirstOrDefault(d => d.DesignId == designId);
    private static string? CleanName(string? name) => name?.Trim() is { Length: > 0 and <= GraphicsDesignIds.MaxNameLength } clean ? clean : null;
    private string NewTemplateId(string name) => GraphicsDesignIds.NewTemplateId(name,
        _library.Document.Designs.Select(d => d.TemplateId).Concat(_library.Document.Templates.Select(t => t.TemplateId)).Concat((_observe()?.Templates ?? []).Select(t => t.TemplateId)), _hex6);
    private static JsonObject? ParseManifest(NativeGraphicsScratch? scratch)
    {
        if (scratch is null) return null;
        try { return JsonNode.Parse(scratch.Manifest) as JsonObject; }
        catch (JsonException) { return null; }
    }
    private static JsonObject Stamp(JsonElement definition, string templateId, int version, string name, string? tileNameVariant = null)
    {
        JsonNode parsed = JsonNode.Parse(definition.GetRawText())!.AsObject();
        var manifest = (tileNameVariant is null ? parsed : GraphicsTileNamesDesign.Stamp(parsed, tileNameVariant)).AsObject();
        GraphicsOperatorFields.PrepareNewDesign(manifest, GraphicsOperatorFields.IsQuestionLook(manifest["templateId"]?.ToString() ?? ""));
        manifest["templateId"] = templateId; manifest["templateVersion"] = version; manifest["name"] = name;
        return manifest;
    }

    /// <summary>The definition and package root of a look to copy: a design version, an installed declarative template or a document pin.</summary>
    private (JsonElement Definition, string PackageRoot, string? Refusal) Look(string templateId, int templateVersion)
    {
        if (_library.Document.Designs.FirstOrDefault(d => d.TemplateId == templateId && d.TemplateVersion == templateVersion) is { } design) return (design.Definition, design.PackageRoot ?? "", null);
        if (Available().Templates.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == templateVersion) is { Definition: { } installed } look)
            return look.Runtime != "declarative" ? (default, "", "This look cannot be copied into a design.") : (installed, look.PackageRoot, null);
        if (_library.Document.Templates.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == templateVersion) is { } pin) return (pin.Definition, pin.PackageRoot, null);
        return (default, "", "That look is not available. Open it once in Design, then try again.");
    }

    private async Task<GraphicsDesignResult> Create(JsonObject manifest, string packageRoot, string name, CancellationToken ct, GraphicsDataSource? source = null, GraphicsDesignTileName? tileName = null)
    {
        var (design, template, refusal) = await InstallNew(manifest, packageRoot, name, ct);
        if (design is null) return Fail(refusal);
        design = design with { TileName = tileName };
        if (!await _library.SaveDesignsAsync([.. _library.Document.Designs, design], $"Created {name}.", source)) {
            await Remove(design.TemplateId, 1, ct);
            return Fail(_library.Status);
        }
        return new(true, Status = _library.Status, design, template);
    }

    /// <summary>Install version 1 of a new design's manifest; the design comes back unstored.</summary>
    private async Task<(GraphicsDesign? Design, NativeGraphicsTemplate? Template, string Refusal)> InstallNew(JsonObject manifest, string packageRoot, string name, CancellationToken ct)
    {
        var templateId = manifest["templateId"]!.GetValue<string>();
        var (template, refusal) = await Install(JsonSerializer.SerializeToElement(manifest), packageRoot, templateId, 1, ct);
        if (template is null) return (null, null, refusal);
        var family = template.Family.Length > 0 ? template.Family : manifest["family"]?.GetValue<string>() ?? "";
        var design = new GraphicsDesign(templateId, name, family, templateId, 1, (template.Definition ?? JsonSerializer.SerializeToElement(manifest)).Clone(), [], _utcNow()) { PackageRoot = packageRoot.Length == 0 ? null : packageRoot };
        return (design, template, "");
    }

    private Task<bool> Store(IReadOnlyList<GraphicsDesign> designs, string success) => _library.SaveDesignsAsync(designs, success);

    /// <summary>Installed template for id+version, installing <paramref name="definition"/> when missing.</summary>
    private async Task<(NativeGraphicsTemplate? Template, string Refusal)> Install(JsonElement definition, string packageRoot, string templateId, int version, CancellationToken ct)
    {
        var epoch = _epoch;
        if (Current(epoch).Templates.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == version) is { } present) return (present, "");
        var (installed, refusal) = await GraphicsTemplateInstall.RunAsync(Send, () => Current(epoch), _delay, _utcNow, definition.GetRawText(), packageRoot, templateId, version, ct,
            evictWhenFull: c => GraphicsDesignEviction.EvictUnusedAsync(_library, Current(epoch), Send, _delay, c));
        if (refusal is not null) return (null, refusal.Reason);
        return installed is null ? (null, "The design did not finish installing. Check the graphics library and try again.") : (installed, "");
    }

    /// <summary>Cleanup after a stored save or delete: never turns the stored change into a failure.
    /// Returns a note for the status line ("" when the tidy finished or there was no core).</summary>
    private async Task<string> Tidy(string templateId, int? keep, CancellationToken ct)
    {
        if (_epoch.Length == 0) return "";
        try { await RemoveUnreferenced(templateId, keep, ct); return ""; }
        catch (InvalidOperationException ex) {
            return _observe()?.CoreEpoch != _epoch ? " The core restarted before old versions were tidied; they are gone with the old core."
                : " Some old versions are still installed: " + ex.Message;
        }
        catch (OperationCanceledException) { return " Some old versions are still installed; they are removed when the library needs the room."; }
    }

    /// <summary>Remove every installed version of <paramref name="templateId"/> (except <paramref name="keep"/>)
    /// that no playlist row, saved cue or live instance references. A refusal keeps that version.</summary>
    private async Task RemoveUnreferenced(string templateId, int? keep, CancellationToken ct)
    {
        var referenced = Pins(_library.Document, rowsAndCuesOnly: false);
        foreach (var version in Current(_epoch).Templates.Where(t => t.TemplateId == templateId && t.TemplateVersion != keep).Select(t => t.TemplateVersion).ToArray())
            if (!referenced.Contains((templateId, version))) await Remove(templateId, version, ct);
    }

    private Task<NativeGraphicsOperationResult> Remove(string templateId, int version, CancellationToken ct) =>
        GraphicsDesignEviction.RemoveAsync(Send, _delay, templateId, version, ct);

    private HashSet<(string Id, int Version)> Pins(GraphicsShowDocument document, bool rowsAndCuesOnly) =>
        rowsAndCuesOnly ? GraphicsWorkspaceLibrary.ReferencedTemplates(document) : GraphicsDesignEviction.InUse(document, Current(_epoch));

    /// <summary>One operation at a time. <paramref name="needsCore"/> false (Duplicate, Delete) runs
    /// without a core; <see cref="_epoch"/> is then "" and native steps are skipped.</summary>
    private async Task<GraphicsDesignResult> Run(Func<Task<GraphicsDesignResult>> action, bool needsCore = true)
    {
        await _gate.WaitAsync();
        try {
            await _library.LoadAsync();
            _epoch = needsCore ? Available().CoreEpoch : _observe()?.CoreEpoch ?? "";
            return await action();
        }
        catch (InvalidOperationException ex) { return Fail(ex.Message); }
        catch (OperationCanceledException) { return Fail("Design operation cancelled. Nothing was replayed."); }
        finally { _gate.Release(); }
    }
    private GraphicsDesignResult Fail(string message) => new(false, Status = message, null, null);
    private NativeGraphicsState Available() => _observe() is { } state && state.CoreEpoch.Length > 0 ? state : throw new InvalidOperationException("Native Graphics is unavailable.");
    private NativeGraphicsState Current(string epoch) => _observe() is { } state && state.CoreEpoch == epoch
        ? state : throw new InvalidOperationException("Native core changed. The design operation was cancelled; nothing was replayed.");
    private Task<NativeGraphicsOperationResult> Send(string action, Dictionary<string, object?> body, CancellationToken ct)
    {
        Current(_epoch);
        body["schemaVersion"] = 1; body["clientId"] = ClientId; body.TryAdd("requestId", "design-" + Guid.NewGuid().ToString("N")); body["coreEpoch"] = _epoch;
        return _invoke(action, JsonSerializer.Serialize(body, Json), ct);
    }
}
