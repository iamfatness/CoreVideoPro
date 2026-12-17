using CoreVideoPro.MediaCore.Models;
using System.Text.Json;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Saved workspace consumer. Loading has no native side effects. Only
/// explicit restore imports a pinned definition and creates a hidden instance.</summary>
public sealed partial class GraphicsWorkspaceLibrary
{
    private readonly GraphicsDocumentStore _store;
    private readonly GraphicsWorkspaceSession _session;
    private Task? _load;
    private readonly Dictionary<string,string> _restoredCueIds=new(StringComparer.Ordinal);
    private string _restoredEpoch="";
    public GraphicsShowDocument Document { get; private set; } = new();
    public bool ReadOnly { get; private set; }
    public bool Busy { get; private set; }
    public string Status { get; private set; } = "Graphics library has not been loaded.";
    public event EventHandler? Changed;
    /// <summary>Where every playlist row removal, kind change and newly dangling shot layout reference is written (the shell sets launch.log).
    /// Loud failures: a row never leaves the playlist without a line.</summary>
    public Action<string>? Log { get; set; }
    public GraphicsWorkspaceLibrary(GraphicsDocumentStore store, GraphicsWorkspaceSession session)
    {
        (_store, _session) = (store, session);
        // The preview's pack motion style follows the show the rail plays (#1420 Task 10).
        _session.ShowRows ??= () => Document.Playlist;
    }
    /// <summary>A one-time copy of the saved document beside it (see <see cref="GraphicsDocumentStore.BackupOnceAsync"/>).</summary>
    public Task<(string? Path, bool Created)> BackupOnceAsync(string tag, DateTime localNow) => _store.BackupOnceAsync(tag, localNow);
    /// <summary>The full path of the show document (its one-time backups sit beside it).</summary>
    public string DocumentPath => _store.DocumentPath;
    public Task LoadAsync() => _load ??= LoadCore();
    /// <summary>True once the saved document has been read (its settings are the show's, not defaults).</summary>
    public bool Loaded => _load is { IsCompletedSuccessfully: true };
    private async Task LoadCore()
    {
        var result = await _store.LoadAsync(); ReadOnly = result.ReadOnly; Status = result.Status;
        Document = await AdoptPaletteAsync(result.Document); _session.SetPalette(EffectivePalette);
        Changed?.Invoke(this, EventArgs.Empty);
    }
    public async Task<bool> SaveCueAsync(string name,JsonElement? sourceOverrides=null,JsonElement? brand=null)
    {
        await LoadAsync();
        if (_session.Draft is not { } draft || _session.Selected is not { } selected) return Fail("Select a cue before saving.");
        if (string.IsNullOrWhiteSpace(name) || name.Length > 128) return Fail("Use a cue name of 1–128 characters.");
        var cues = Document.Cues.ToList(); var index = cues.FindIndex(c => c.Id == selected.InstanceId);
        var saved = new GraphicsSavedCue { Id = selected.InstanceId, Name = name.Trim(), Scope = selected.Scope, SceneId = selected.TiedSceneIds.Count == 1 ? selected.TiedSceneIds[0] : "", SceneIds = selected.TiedSceneIds.Count > 1 ? selected.TiedSceneIds : null, SourceId = draft.Binding?.SourceId ?? "", Draft = draft, ClockConfiguration=selected.Clock is { } clock ? clock.Configuration with { RestoreRemainingSeconds=clock.Configuration.Mode=="countdown" ? clock.RemainingSeconds : null } : null };
        if (index < 0) cues.Add(saved); else cues[index] = saved;
        var templates = Document.Templates.ToList();
        var pins=new HashSet<(string Id,int Version)>();
        if(draft.Declarative) pins.Add((draft.TemplateId,draft.TemplateVersion));
        if(draft.Image is { } image) pins.Add((image.TemplateId,image.TemplateVersion));
        foreach(var key in pins) {
            var definition=_session.State?.Templates.FirstOrDefault(t=>t.TemplateId==key.Id && t.TemplateVersion==key.Version);
            if(definition?.Definition is not { } document) return Fail("The exact native template or image package is unavailable. Previous saved cue retained.");
            var previous=templates.FindIndex(t=>t.TemplateId==key.Id && t.TemplateVersion==key.Version);
            var pin=new GraphicsSavedTemplate(key.Id,key.Version,definition.ManifestHash,document.Clone(),definition.PackageRoot);
            if(previous<0) templates.Add(pin);
            else if(templates[previous].ManifestHash!=definition.ManifestHash) return Fail("The saved template pin conflicts with the native version. Import a new version explicitly.");
            else templates[previous]=pin;
        }
        return await Save(Document with { Cues = cues.ToArray(), Templates = templates.ToArray(),Authority=_session.State?.FamilyAuthorities.GetValueOrDefault("lower-third")=="instances"?"volt":Document.Authority,SourceOverrides=Merge(Document.SourceOverrides,sourceOverrides),Brand=Merge(Document.Brand,brand) }, "Cue and template pin saved. Program is unchanged.");
    }
    private static JsonElement? Merge(JsonElement? previous,JsonElement? current)
    {
        if(current is not {ValueKind:JsonValueKind.Object} fresh) return previous;
        var values=previous is {ValueKind:JsonValueKind.Object} old?old.EnumerateObject().ToDictionary(p=>p.Name,p=>p.Value.Clone(),StringComparer.Ordinal):new Dictionary<string,JsonElement>(StringComparer.Ordinal);
        foreach(var value in fresh.EnumerateObject()) values[value.Name]=value.Value.Clone();return JsonSerializer.SerializeToElement(values);
    }
    public async Task<bool> ImportLegacyAsync(NativeGraphicsDraft draft,string sourceId,JsonElement sourceOverrides,JsonElement brand,
        IReadOnlyDictionary<string,LowerThirdAppearance> styles,string logoReference="")
    {
        await LoadAsync();
        if(draft.Declarative || !draft.Style.IsValid || sourceOverrides.ValueKind!=JsonValueKind.Object || brand.ValueKind!=JsonValueKind.Object)
            return Fail("The legacy graphics snapshot is invalid. Original preferences retained.");
        if(Document.Cues.Any(c=>c.Id=="legacy-lower-third")) return Fail("The existing legacy import is retained. Duplicate or edit its saved copy instead of overwriting it.");
        var metadata=new Dictionary<string,JsonElement>(StringComparer.Ordinal) { ["legacyImageReference"]=JsonSerializer.SerializeToElement(logoReference),["migration"]=JsonSerializer.SerializeToElement("copied-hidden-v1") };
        var cue=new GraphicsSavedCue {Id="legacy-lower-third",Name="Existing lower third",SourceId=sourceId,Draft=draft,Metadata=metadata};
        var presets=Document.StylePresets.ToDictionary(p=>p.Key,p=>p.Value,StringComparer.Ordinal);
        foreach(var pair in styles) {if(!presets.ContainsKey(pair.Key)) presets[pair.Key]=pair.Value;}
        var pins=Document.Templates.ToList();
        if(draft.Image is { } logo) {
            var installed=_session.State?.Templates.FirstOrDefault(t=>t.TemplateId==logo.TemplateId && t.TemplateVersion==logo.TemplateVersion);
            if(installed?.Definition is not { } definition) return Fail("The verified logo package is not installed. Original legacy look retained.");
            if(!pins.Any(p=>p.TemplateId==logo.TemplateId && p.TemplateVersion==logo.TemplateVersion)) pins.Add(new(logo.TemplateId,logo.TemplateVersion,installed.ManifestHash,definition.Clone(),installed.PackageRoot));
        }
        return await Save(Document with {Cues=[..Document.Cues,cue],Templates=pins,StylePresets=presets,SourceOverrides=Document.SourceOverrides ?? sourceOverrides.Clone(),Brand=Document.Brand ?? brand.Clone()},
            "Existing text, appearance, timings, styles and source overrides copied to a hidden saved cue. Original preferences and Program are unchanged. Restore, inspect, Cue and Show explicitly.");
    }
    public async Task<bool> SaveAutomationRulesAsync()
    {
        await LoadAsync();
        if(_session.State?.Automation is not { } automation) return Fail("Native automation is unavailable.");
        var rules=automation.Configuration.Rules;
        if(rules.Any(r=>!Document.Cues.Any(c=>c.Id==r.InstanceId))) return Fail("Save each rule's target cue before saving its rules. Previous saved rules retained.");
        return await Save(Document with {AutomationRules=rules.ToArray()},"Rule configuration saved. Activation, source generations and holds are never restored.");
    }
    public async Task<bool> RestoreAutomationRulesAsync(Func<IReadOnlyList<GraphicsAutomationRule>,GraphicsAutomationConfiguration> qualify)
    {
        await LoadAsync();var state=_session.State;
        if(state is null) return Fail("Native graphics is unavailable.");
        var rules=new List<GraphicsAutomationRule>();
        foreach(var rule in Document.AutomationRules) {
            var id=state.Instances.Any(i=>i.InstanceId==rule.InstanceId)?rule.InstanceId:
                _restoredEpoch==state.CoreEpoch?_restoredCueIds.GetValueOrDefault(rule.InstanceId):null;
            if(id is null || !state.Instances.Any(i=>i.InstanceId==id)) return Fail("Restore every saved rule target as a hidden cue in this core session before restoring rules. Nothing was armed.");
            rules.Add(rule with {InstanceId=id});
        }
        var restored=await _session.ConfigureAutomationAsync(qualify(rules));
        Status=restored?"Rules restored with current source identities. Mode and Arm remain explicit.":_session.Status;Changed?.Invoke(this,EventArgs.Empty);return restored;
    }
    public async Task<bool> SaveStyleAsync(string name)
    {
        await LoadAsync();
        if (_session.Draft is not { } draft || string.IsNullOrWhiteSpace(name) || name.Length > 80) return Fail("Select a cue and use a style name of 1–80 characters.");
        if(draft.Declarative) {
            if(_session.Template is not { } template) return Fail("The installed template is unavailable.");
            var presets=Document.TemplateStyles.ToDictionary(p=>p.Key,p=>p.Value,StringComparer.Ordinal);
            presets[name.Trim()]=GraphicsTemplateStyle.Capture(draft,template);
            return await Save(Document with {TemplateStyles=presets},"Template style saved without name, title, clock or image copy. Program is unchanged.");
        }
        var styles = Document.StylePresets.ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal); styles[name.Trim()] = draft.Style;
        return await Save(Document with { StylePresets = styles }, "Style preset saved. Draft, Cue and Program are unchanged.");
    }
    public void ApplyStyle(string name)
    {
        if(_session.Draft is {Declarative:true} draft && Document.TemplateStyles.TryGetValue(name,out var saved)) {
            if(_session.Template is not { } template || !GraphicsTemplateStyle.TryApply(draft,template,saved,out var edited)) {Fail("This style is incompatible with the selected template version. Your draft is retained.");return;}
            _session.Edit(edited);Status="Template style loaded privately. Copy and intentional blanks are retained.";Changed?.Invoke(this,EventArgs.Empty);return;
        }
        if (Document.StylePresets.TryGetValue(name, out var style)) { _session.SetStyle(style); Status = "Style loaded into the private draft. Cue or Update remains explicit."; Changed?.Invoke(this, EventArgs.Empty); }
    }
    /// <summary>Replace the show's designs (GraphicsDesignService owns their lifecycle). Every
    /// other save rewrites the document with <c>with</c>, so designs survive those untouched.</summary>
    public async Task<bool> SaveDesignsAsync(IReadOnlyList<GraphicsDesign> designs, string success, GraphicsDataSource? source = null)
    {
        await LoadAsync();
        return await Save(Document with { Designs = designs.ToArray(), DataSources = source is null ? Document.DataSources : [.. Document.DataSources, source] }, success);
    }
    public async Task<bool> AddSourceColumnAsync(string id)
    {
        await LoadAsync();
        if (Document.SourceColumns.Any(column => column.Id == id)) return true;
        var column = new GraphicsSourceColumn(id, GraphicsTemplateEditor.HumanizeId(id), new Dictionary<int, string>());
        if (!column.IsValid() || Document.SourceColumns.Count >= GraphicsSourceColumn.MaxColumns)
            return Fail("The Sources column name is unavailable or the column limit was reached.");
        return await Save(Document with { SourceColumns = [.. Document.SourceColumns, column] }, $"Added {column.Label} to Sources.");
    }

    public async Task<bool> SaveSourceValuesAsync(int slot, IReadOnlyDictionary<string, string> cells)
    {
        await LoadAsync();
        var columns = Document.SourceColumns.Select(column =>
        {
            if (!cells.TryGetValue(column.Id, out var value)) return column;
            var values = column.SlotValues.ToDictionary();
            if (value.Length == 0) values.Remove(slot);
            else values[slot] = value;
            return column with { SlotValues = values };
        }).ToArray();
        return await Save(Document with { SourceColumns = columns }, "Sources values saved for the next Show.");
    }

    public async Task<bool> RemoveSavedAsync(string id) {
        await LoadAsync();
        return await Save(Document with { Cues = Document.Cues.Where(c => c.Id != id).ToArray() }, "Removed the saved cue only. Native output is unchanged.");
    }
    public async Task<bool> MoveSavedAsync(string id, int direction)
    {
        await LoadAsync();
        var cues = Document.Cues.ToList(); var index = cues.FindIndex(c => c.Id == id); var target = index + Math.Sign(direction);
        if (index < 0 || target < 0 || target >= cues.Count) return false;
        (cues[index], cues[target]) = (cues[target], cues[index]);
        return await Save(Document with { Cues = cues.ToArray() }, "Saved cue order updated. Native output is unchanged.");
    }
    public async Task<bool> RestoreAsync(GraphicsSavedCue cue, CoreVideoPro.MediaCore.Contracts.SourceInstanceIdentity? binding = null, CancellationToken cancellation = default)
    {
        await LoadAsync();
        if (cue.Draft is not { } draft) return Fail("The saved cue needs repair.");
        if(cue.Metadata?.TryGetValue("legacyImageReference",out var image)==true && image.ValueKind==JsonValueKind.String && !string.IsNullOrEmpty(image.GetString()) && draft.Image is null)
            return Fail("This legacy cue retains a logo reference that needs verified package import before managed restore. The existing legacy look is retained; no logo was silently dropped.");
        var epoch=_session.State?.CoreEpoch;
        var required=new HashSet<(string Id,int Version)>();
        if(draft.Declarative) required.Add((draft.TemplateId,draft.TemplateVersion));
        if(draft.Image is { } imageReference) required.Add((imageReference.TemplateId,imageReference.TemplateVersion));
        foreach(var key in required) {
            var pin=Document.Templates.FirstOrDefault(t=>t.TemplateId==key.Id && t.TemplateVersion==key.Version);
            if(pin is null) return Fail("The pinned template or logo package is missing. Import its exact version before restoring.");
            var installed=_session.State?.Templates.FirstOrDefault(t=>t.TemplateId==key.Id && t.TemplateVersion==key.Version);
            if(installed is null) {
                if(!await _session.ImportAsync(pin.Definition.GetRawText(),cancellation,pin.PackageRoot)) return Fail(_session.Status);
                var limit=DateTime.UtcNow.AddSeconds(5);
                do {
                    await Task.Delay(100,cancellation);await _session.RefreshCatalogAsync(cancellation);
                    installed=_session.State?.Templates.FirstOrDefault(t=>t.TemplateId==key.Id && t.TemplateVersion==key.Version);
                    if(_session.State?.CoreEpoch!=epoch) return Fail("Native core restarted. Restore cancelled; nothing was shown.");
                } while(installed is null && DateTime.UtcNow<limit);
            }
            if(installed is null) return Fail("The native template or logo is not ready. Check import diagnostics and retry Restore.");
            if(pin.ManifestHash!=installed.ManifestHash) return Fail("Installed template differs from the saved version pin. Program is unchanged.");
        }
        if(!draft.Declarative && !_session.State!.Templates.Any(t=>t.TemplateId==draft.TemplateId && t.TemplateVersion==draft.TemplateVersion)) return Fail("The compatibility look is unavailable.");
        var restored = await _session.RestoreAsync(cue, binding, cancellation);
        if(restored && _session.Selected is { } selected) {
            if(_restoredEpoch!=_session.State?.CoreEpoch) {_restoredCueIds.Clear();_restoredEpoch=_session.State?.CoreEpoch ?? "";}
            _restoredCueIds[cue.Id]=selected.InstanceId;
        }
        Status = _session.Status; Changed?.Invoke(this, EventArgs.Empty); return restored;
    }
    /// <summary>Every template version the document still needs pinned: playlist rows (<see cref="GraphicsPlaylistRow.TemplateRefs"/>:
    /// template, image and the Tile names compact pin), saved cues (draft and image) and the Studio lower-third assignment.</summary>
    public static HashSet<(string Id, int Version)> ReferencedTemplates(GraphicsShowDocument document)
    {
        var referenced = new HashSet<(string, int)>();
        foreach (var row in document.Playlist) referenced.UnionWith(row.TemplateRefs()); // template, image and the Tile names compact pin (W3)
        foreach (var draft in document.Cues.Select(c => c.Draft).Append(document.StudioLowerThird?.Cue.Draft)) {
            if (draft is null) continue;
            referenced.Add((draft.TemplateId, draft.TemplateVersion));
            if (draft.Image is { } image) referenced.Add((image.TemplateId, image.TemplateVersion));
        }
        return referenced;
    }
    /// <summary>Drop template pins nothing references any more. Every save goes through here, so pins
    /// never outgrow the document limit as rows are re-pinned to new design versions.</summary>
    private static GraphicsShowDocument PruneTemplates(GraphicsShowDocument document)
    {
        var referenced = ReferencedTemplates(document);
        return document.Templates.All(t => referenced.Contains((t.TemplateId, t.TemplateVersion))) ? document
            : document with { Templates = document.Templates.Where(t => referenced.Contains((t.TemplateId, t.TemplateVersion))).ToArray() };
    }
    /// <summary>The operator's private draft (the design service never evicts its version).</summary>
    internal NativeGraphicsDraft? EditorDraft => _session.Draft;
    /// <summary>Versions holding unsaved template edits the operator moved off (never evicted).</summary>
    internal IEnumerable<(string TemplateId, int TemplateVersion)> UnsavedTemplateEdits => _session.UnsavedTemplateEdits;
    private async Task<bool> Save(GraphicsShowDocument document, string success, CancellationToken cancellation = default)
    {
        await LoadAsync(); if (ReadOnly) return Fail("This graphics library is read-only. Original retained.");
        if (Busy) return Fail("A graphics save is in progress. Wait for completion before another edit.");
        document = PruneTemplates(document);
        Busy = true; Changed?.Invoke(this, EventArgs.Empty);
        try {
            await _store.SaveAsync(document, cancellation);
            var before = Document; Document = document; _session.SetPalette(EffectivePalette); Status = success;
            LogPlaylistChanges(before, document);
            Changed?.Invoke(this, EventArgs.Empty); return true;
        }
        catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException or InvalidOperationException) { return Fail(ex.Message); }
        finally { Busy = false; Changed?.Invoke(this, EventArgs.Empty); }
    }
    private void LogPlaylistChanges(GraphicsShowDocument before, GraphicsShowDocument after)
    {
        if (Log is not { } log) return;
        try { foreach (var line in GraphicsLayoutReferences.ChangeLog(before, after)) log(line); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { /* logging never fails a save that is already on disk */ }
    }
    private bool Fail(string reason) { Status = reason; Changed?.Invoke(this, EventArgs.Empty); return false; }
}
