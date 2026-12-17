using System.Text.Json;
using System.Text;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Operator-owned private edit session. Commands share the HTTP/OSC
/// boundary; native snapshots alone establish accepted Cue and Program state.
/// Call on one operator dispatcher. No timer, renderer or preference-file writes.</summary>
public sealed partial class GraphicsWorkspaceSession
{
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private readonly Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> _invoke;
    private readonly Func<NativeGraphicsState?> _observe;
    private readonly string? _assetRoot;
    private readonly List<NativeGraphicsDraft> _undo = [];
    private NativeGraphicsDraft? _gesture, _original;
    private string _statusSignature = "";
    private long _draftBaseRevision;
    private sealed record EditState(NativeGraphicsDraft Draft, NativeGraphicsDraft Original, long BaseRevision, NativeGraphicsDraft[] Undo,string SelectedLayer="");
    private readonly Dictionary<string,EditState> _privateEdits = new(StringComparer.Ordinal);
    public string? BrowseRowId { get; private set; }
    private readonly Dictionary<(string TemplateId, int TemplateVersion, string? RowId), EditState> _browseEdits = [];
    private void RememberDraft()
    {
        if (SelectedId.Length != 0 && Draft is not null && _original is not null)
            _privateEdits[SelectedId] = new(Draft,_original,_draftBaseRevision,_undo.ToArray(),SelectedLayerId);
        else if(Draft is not null && _original is not null) _browseEdits[(Draft.TemplateId,Draft.TemplateVersion,BrowseRowId)]=new(Draft,_original,0,_undo.ToArray(),SelectedLayerId);
    }

    public GraphicsWorkspaceSession(Func<string, string, CancellationToken, Task<NativeGraphicsOperationResult>> invoke,
        Func<NativeGraphicsState?> observe, string? assetRoot = null) => (_invoke, _observe, _assetRoot) = (invoke, observe, assetRoot);

    public event EventHandler? Changed;
    public event EventHandler? PreviewChanged;
    /// <summary>A draft edit was refused (the message is also the <see cref="Status"/>): raised for template and layer-number
    /// edits whichever surface started them, so the Designer can show a canvas drag's refusal in its status line.</summary>
    public event EventHandler<string>? EditRefused;
    private void RefuseEdit(string message) { Status=message; Changed?.Invoke(this,EventArgs.Empty); EditRefused?.Invoke(this,message); }
    public NativeGraphicsState? State { get; private set; }
    /// <summary>P2: Design creates and restores send the template's family slot (production). Off for the preview probe and vectors.</summary>
    public bool SlotsEnabled { get; init; }
    private void AddSlot(Dictionary<string, object?> body, NativeGraphicsTemplate? template) { if (SlotsEnabled) body["slot"] = GraphicsSlotDefaults.ForTemplate(template); }
    /// <summary>The show palette every declarative draft resolves against (graphics styles slice 1).
    /// Set by <see cref="GraphicsWorkspaceLibrary"/>; changing it refreshes the private preview only.</summary>
    public GraphicsPalette? Palette { get; private set; }
    public void SetPalette(GraphicsPalette? palette)
    {
        if (palette == Palette || (palette is not null && Palette is not null && GraphicsPalette.SameResolved(palette.Resolve(), Palette.Resolve()) &&
            palette.Colors.Count == Palette.Colors.Count && palette.Colors.All(p => Palette.Colors.TryGetValue(p.Key, out var v) && v == p.Value))) return;
        Palette = palette; PreviewChanged?.Invoke(this, EventArgs.Empty);
    }
    /// <summary>The private preview for the current draft, resolved against the show palette.</summary>
    public NativeGraphicsPreview? PreviewFor(NativeGraphicsDraft? draft, NativeGraphicsPreviewPlay? play = null) => draft?.ForPreview(play, Palette);
    /// <summary>Set (value) or clear (null) one colour override on the draft. Empty map = follow the palette.</summary>
    public void SetBrandOverride(string token, string? value)
    {
        if (Draft is null || !GraphicsPalette.Tokens.Contains(token, StringComparer.Ordinal) || (value is not null && !GraphicsPalette.IsColor(value))) return;
        var map = (Draft.BrandOverrides ?? new Dictionary<string, string>()).ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal);
        if (value is null) map.Remove(token); else map[token] = value.ToUpperInvariant();
        Edit(Draft with { BrandOverrides = map.Count == 0 ? null : map });
    }
    public void ClearBrandOverrides() { if (Draft?.BrandOverrides is not null) Edit(Draft with { BrandOverrides = null }); }
    public string SelectedId { get; private set; } = "";
    public string SelectedLayerId { get; private set; } = "";
    public void SelectLayer(string id) { if(Busy || id==SelectedLayerId) return;EndGesture();SelectedLayerId=id;Changed?.Invoke(this,EventArgs.Empty); }
    public NativeGraphicsInstance? Selected => State?.Instances.FirstOrDefault(i => i.InstanceId == SelectedId);
    public NativeGraphicsTemplate? Template => State?.Templates.FirstOrDefault(t => t.TemplateId == Draft?.TemplateId && t.TemplateVersion == Draft.TemplateVersion);
    public NativeGraphicsDraft? Draft { get; private set; }
    /// <summary>Template versions whose remembered browse draft (a look or design the operator moved
    /// off) holds unsaved template edits. Observe drops those edits if the version is uninstalled;
    /// value-only design drafts survive that uninstall (they hold no slot) and never appear here.</summary>
    public IEnumerable<(string TemplateId, int TemplateVersion)> UnsavedTemplateEdits =>
        _browseEdits.Where(p => p.Value.Draft.Scratch is not null).Select(p => (p.Key.TemplateId, p.Key.TemplateVersion)).Distinct().ToArray();
    public NativeGraphicsDraft? Preview {
        get {
            var preview=CompareOriginal?_original:Draft;
            if(preview is not null && Selected?.Clock is { } clock) {
                var fields=preview.Fields.EnumerateObject().ToDictionary(p=>p.Name,p=>p.Value.Clone());fields["time"]=JsonSerializer.SerializeToElement(clock.Text);
                preview=preview with {Fields=JsonSerializer.SerializeToElement(fields,Json)};
            }
            if(preview is not null && PreviewSample!="current") {
                var template=State?.Templates.FirstOrDefault(t=>t.TemplateId==preview.TemplateId && t.TemplateVersion==preview.TemplateVersion);
                var fields = PreviewSample == QueueItemSample
                    ? GraphicsPreviewSamples.ApplyQuestion(preview, GraphicsPreviewSamples.WaitingQuestion, _selectedQueueCopy)
                    : PreviewSample is GraphicsPreviewSamples.WaitingQuestion or GraphicsPreviewSamples.NoAttribution
                    ? GraphicsPreviewSamples.ApplyQuestion(preview, PreviewSample, _longestWaiting)
                    : GraphicsPreviewSamples.Apply(preview, template, PreviewSample);
                preview = preview with { Fields = fields };
            }
            preview = ApplyOperatorTestCopy(preview);
            return preview is null ? null : preview with { MotionStyle = MotionStyleFor(preview.TemplateId, preview.TemplateVersion) };
        }
    }
    /// <summary>The show's rows, for the pack motion style a preview plays (<see cref="GraphicsMotionStyleChoice.For"/>: a blank design takes the
    /// show's pack). Set by <see cref="GraphicsWorkspaceLibrary"/>; null = no show rows.</summary>
    public Func<IReadOnlyList<GraphicsPlaylistRow>>? ShowRows { get; set; }
    /// <summary>#1420 Task 10: the pack motion style the private preview plays, named exactly as the rail's instance names it, so the preview
    /// plays what Program will. Review fix round 1: <see cref="Preview"/> is read several times per Designer pointer move, so the answer is
    /// cached on its inputs (template id and version, the catalog lists and the show rows, all by reference) and never parses a manifest: a
    /// Designer scratch keeps its installed design's <c>metadata.pack</c> (the Designer never edits it). A design is judged on its full catalog
    /// row only (a summary row has no document, so its <c>metadata.pack</c> is unknown): none until it arrives, as the rail refuses to air it.
    /// A pack look's summary row already names its pack, which is all <see cref="GraphicsMotionStyleChoice.For"/> reads for it (Task 13).
    /// #1420 Task 13 (carry T10-c1): this is the session's ONE resolution path, shared by the private preview, the Builder's Motion list
    /// (<see cref="DraftMotionStyle"/>) and every Cues &amp; automation command that sends <c>animations</c> (create, Cue / Update on air,
    /// restore / duplicate, starters), so they name the same style as the rail's instance (<see cref="GraphicsPlayoutService"/>).</summary>
    private string? MotionStyleFor(string templateId, int templateVersion)
    {
        if (State is not { } state) return null;
        var rows = ShowRows?.Invoke() ?? [];
        var key = (templateId, templateVersion, state.Templates, state.TemplateSummary, rows);
        if (_previewMotionStyle is { } cached && cached.Key.Equals(key)) return cached.Style;
        MotionStyleResolutions++;
        var matches = state.Templates.Where(t => t.TemplateId == templateId && t.TemplateVersion == templateVersion);
        var template = matches.FirstOrDefault(t => !t.SummaryOnly) ?? matches.FirstOrDefault(t => t.Pack is { Id.Length: > 0 });
        var style = template is null ? null : GraphicsMotionStyleChoice.For(template, rows, state.TemplateSummary);
        _previewMotionStyle = (key, style);
        return style;
    }
    /// <summary>The pack whose motion style the current draft plays (null = none): what the Builder's Motion list is named for.</summary>
    public string? DraftMotionStyle => Draft is { } draft ? MotionStyleFor(draft.TemplateId, draft.TemplateVersion) : null;
    /// <summary>That pack's name as the catalog lists it ("Studio Hour"), or null.</summary>
    public string? DraftMotionStyleName => DraftMotionStyle is { } style && State is { } state ? GraphicsMotionStyleChoice.PackName(style, state.TemplateSummary) : null;
    private ((string, int, IReadOnlyList<NativeGraphicsTemplate>, IReadOnlyList<NativeGraphicsTemplate>, IReadOnlyList<GraphicsPlaylistRow>) Key, string? Style)? _previewMotionStyle;
    /// <summary>Test seam: how many times the preview's pack style was resolved (a cache miss).</summary>
    internal int MotionStyleResolutions { get; private set; }
    public NativeGraphicsLayout? AuthoringLayout {
        get {
            if(Preview is not { } preview || State?.Authoring is not {State:"validated",Input:{ } input,Layout:{ } layout}) return null;
            var template=State.Templates.FirstOrDefault(t=>t.TemplateId==preview.TemplateId && t.TemplateVersion==preview.TemplateVersion);
            if(input.TemplateId!=preview.TemplateId || input.TemplateVersion!=preview.TemplateVersion || input.ManifestHash!=(preview.Scratch?.Hash ?? template?.ManifestHash) ||
                input.Fields.ValueKind!=JsonValueKind.Object || !JsonElement.DeepEquals(input.Fields,preview.Fields) ||
                layout.Nodes.Count>64 || layout.Width is <1 or >8192 || layout.Height is <1 or >8192 || !double.IsFinite(layout.Width) || !double.IsFinite(layout.Height)) return null;
            if(input.Style.ValueKind==JsonValueKind.Object && input.Style.TryGetProperty("fontFamily",out var font) && font.GetString()!=preview.Style.FontFamily) return null;
            if(layout.Nodes.Any(n=>new[] {n.X,n.Y,n.Width,n.Height,n.ClipX,n.ClipY,n.ClipWidth,n.ClipHeight}.Any(v=>!double.IsFinite(v)) || n.Width<0 || n.Height<0 || n.ClipWidth<0 || n.ClipHeight<0)) return null;
            return layout;
        }
    }
    /// <summary>The draft layout's roles for the Designer's Role "(auto)" and the first motion edit's role stamping
    /// (#1420 Task 14): the core's last layout for the template being previewed, even one edit behind (roles come from
    /// the default-field layout, so a pending edit rarely changes them; a layer the layout does not know stays auto).</summary>
    public NativeGraphicsLayout? RoleLayout =>
        Preview is { } preview && State?.Authoring is { Input: { } input, Layout: { } layout } &&
        input.TemplateId == preview.TemplateId && input.TemplateVersion == preview.TemplateVersion ? layout : null;
    private int _previewPlayToken;
    public NativeGraphicsPreviewPlay? PreviewPlay { get; private set; }

    public void PlayPreview(string mode)
    {
        if (mode is not ("in" or "out" or "cycle" or "loop")) throw new ArgumentException("Choose a preview play mode.", nameof(mode));
        if (Busy || Draft is null) return;
        _previewPlayToken = _previewPlayToken == int.MaxValue ? 0 : _previewPlayToken + 1;
        PreviewPlay = new(mode, _previewPlayToken);
        PreviewChanged?.Invoke(this, EventArgs.Empty);
    }

    public void StopPreviewPlay()
    {
        if (PreviewPlay is null) return;
        PreviewPlay = null;
        PreviewChanged?.Invoke(this, EventArgs.Empty);
    }

    private void StopOneShotPreview()
    {
        if (PreviewPlay is { Mode: not "loop" }) PreviewPlay = null;
    }

    public string PreviewSample { get; private set; }="current";
    private (GraphicsQuestionQueue? Queue, GraphicsFeedQuestion? Offered) _questionSampleSource;
    private GraphicsFeedQuestion? _longestWaiting;
    public bool HasQuestionSamples => _questionSampleSource.Queue is not null;
    public bool HasWaitingSample => _longestWaiting is not null;
    public const string QueueItemSample = "queue-item";
    private GraphicsFeedQuestion? _selectedQueueCopy;
    private GraphicsFitCopy? _loadedQueueCopy;

    private static GraphicsFitCopy? LoadedQueueCopy(GraphicsPlaylistRow? row)
    {
        if (row?.Feed != GraphicsPlaylistRow.QuestionFeed) return null;
        if (row.Fields.TryGetValue("name", out var field) && field.ValueKind == JsonValueKind.String &&
            field.GetString() is { Length: > 0 } text) {
            var title = row.Fields.TryGetValue("title", out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() : "";
            return new(text, title ?? "");
        }
        if (row.Questions?.Current is not { } current) return null;
        return QueueCopy(current);
    }

    private static GraphicsFitCopy QueueCopy(GraphicsQuestionItem item)
    {
        var values = GraphicsPlayoutService.QuestionFields(item.Text, item.Asker ?? "");
        return new(values["name"], values["title"]);
    }

    public IReadOnlyList<GraphicsFitCopy> QuestionFitCopies()
    {
        if (_questionSampleSource.Queue is not { } queue) return [];
        var copies = new List<GraphicsFitCopy>();
        if (_loadedQueueCopy is { } current) copies.Add(current);
        copies.AddRange(queue.Waiting.Select(QueueCopy));
        if (_questionSampleSource.Offered is { } offered) copies.Add(new(offered.Text, offered.Title));
        return copies;
    }

    public bool PreviewQueueCopy(GraphicsFitCopy copy)
    {
        if (!QuestionFitCopies().Contains(copy)) return false;
        PreviewSample = QueueItemSample;
        _selectedQueueCopy = new(copy.Text, copy.Title);
        _operatorValues.Clear();
        StopOneShotPreview();
        NotifyPreview();
        return true;
    }

    public void SetPreviewSample(string sample)
    {
        var available = sample switch {
            GraphicsPreviewSamples.WaitingQuestion => HasWaitingSample,
            GraphicsPreviewSamples.NoAttribution => HasQuestionSamples,
            _ => GraphicsPreviewSamples.All.Any(s => s.Id == sample)
        };
        if (!available || sample == PreviewSample) return;
        PreviewSample = sample;
        _operatorValues.Clear();
        StopOneShotPreview();
        NotifyPreview();
    }

    private static GraphicsQuestionQueue? SampleQueue(GraphicsPlaylistRow row) =>
        row.Feed == GraphicsPlaylistRow.QuestionFeed ? row.Questions ?? GraphicsQuestionQueue.Empty : null;

    private bool SetQuestionSamples(GraphicsQuestionQueue? queue, GraphicsFeedQuestion? offered = null)
    {
        // An OHG row supplies its one offered question and an empty local queue. Only one source drives the row.
        if (_questionSampleSource == (queue, offered)) return false;
        _questionSampleSource = (queue, offered);
        if (PreviewSample == QueueItemSample) { PreviewSample = "current"; _selectedQueueCopy = null; }
        _longestWaiting = offered;
        if (queue?.Waiting.MaxBy(q => new System.Globalization.StringInfo(q.Text).LengthInTextElements) is { } longest) {
            _longestWaiting = GraphicsFeedQuestion.From(longest.Text, longest.Asker ?? "", "", ""); // carries the asker (M8)
        }
        if ((PreviewSample == GraphicsPreviewSamples.WaitingQuestion && !HasWaitingSample) ||
            (PreviewSample == GraphicsPreviewSamples.NoAttribution && !HasQuestionSamples)) PreviewSample = "current";
        return true;
    }

    public void RefreshQuestionSamples(GraphicsPlaylistRow? row, bool showFeed = false, GraphicsFeedQuestion? offered = null)
    {
        if (row is not null && row.Id != BrowseRowId) return;
        _loadedQueueCopy = LoadedQueueCopy(row);
        var queue = row is null ? null : SampleQueue(row);
        var useOffer = showFeed && queue is not null;
        if (SetQuestionSamples(useOffer ? GraphicsQuestionQueue.Empty : queue, useOffer ? offered : null)) NotifyPreview();
    }
    public bool CompareOriginal { get; private set; }
    public bool Busy { get; private set; }
    public bool ImportBusy { get; private set; }
    public string ImportStatus { get; private set; } = "";
    public bool CanUndo => _undo.Count != 0 || _gesture is not null;
    internal NativeGraphicsPlacement? OriginalPlacement => _original?.Placement;
    internal JsonElement? OriginalFields => _original?.Fields;

    internal void KeepFieldsPending(JsonElement? original)
    {
        if (_original is not null && original is { } fields) _original = _original with { Fields = fields };
    }

    // A saved design version can reopen before its playlist row is written. Keep the row's
    // placement edit pending through that rebase, including if the playlist write is retried.
    internal void KeepPlacementPending(NativeGraphicsPlacement? original)
    {
        if (_original is not null && !Equals(_original.Placement, original))
            _original = _original with { Placement = original };
    }
    public bool Dirty => Draft is not null && _original is not null && !Same(Draft, _original);
    public string Status { get; private set; } = "Waiting for native Graphics state.";
    public string PreviewValidation
    {
        get {
            if (Preview is not { } draft) return "Choose a look or cue to preview.";
            if (draft.Fields.ValueKind != JsonValueKind.Object) return "The draft fields are not a valid template object.";
            var template = State?.Templates.FirstOrDefault(t => t.TemplateId == draft.TemplateId && t.TemplateVersion == draft.TemplateVersion);
            if (draft.Declarative && template is null) return "This template version is unavailable. Re-import its exact version before previewing.";
            if (template?.Runtime == "declarative") {
                foreach (var field in draft.Scratch is { } scratch ? ScratchFields(scratch) : template.Fields) {
                    if (!draft.Fields.TryGetProperty(field.Id, out var value) || !GraphicsCommandRequest.ValidField(value,field))
                        return $"{field.Id}: enter a value within this template's type and range.";
                    if (field.Required && value.ValueKind == JsonValueKind.String && value.GetString() == "") return $"{field.Id} is required before previewing or cueing.";
                }
            } else if (!draft.Fields.TryGetProperty("name",out var name) || name.ValueKind != JsonValueKind.String || string.IsNullOrEmpty(name.GetString()) || System.Text.Encoding.UTF8.GetByteCount(name.GetString()!) > 256)
                return "Enter a name of up to 256 UTF-8 bytes to preview this lower third.";
            return "";
        }
    }

    private (string Hash,IReadOnlyList<NativeGraphicsTemplateField> Fields) _scratchFields=("",[]);
    // Private template edits may add, rename or remove variables; validate against the edited manifest.
    private IReadOnlyList<NativeGraphicsTemplateField> ScratchFields(NativeGraphicsScratch scratch)
    {
        if(_scratchFields.Hash!=scratch.Hash) {
            try { _scratchFields=(scratch.Hash,GraphicsTemplateEditor.TemplateFields(scratch)); }
            catch(JsonException) { _scratchFields=(scratch.Hash,[]); }
        }
        return _scratchFields.Fields;
    }
    public void Observe(NativeGraphicsState? state)
    {
        if (state is null) return;
        if (state.Instances.Any(i => i.InstanceId.StartsWith(GraphicsSocialPlayout.InstancePrefix, StringComparison.Ordinal)) ||
            state.Templates.Any(t => t.TemplateId == GraphicsSocialPlayout.TemplateId))
            state = state with {
                Instances = state.Instances.Where(i => !i.InstanceId.StartsWith(GraphicsSocialPlayout.InstancePrefix, StringComparison.Ordinal)).ToArray(),
                Templates = state.Templates.Where(t => t.TemplateId != GraphicsSocialPlayout.TemplateId).ToArray()
            };
        var epochChanged = State is not null && State.CoreEpoch != state.CoreEpoch;
        var clockTextChanged = Selected?.Clock?.Text != state.Instances.FirstOrDefault(i=>i.InstanceId==SelectedId)?.Clock?.Text;
        State = state;
        // A design version uninstalled because the editor moved off it keeps its value-only memory (typed
        // values, style, placement, motion): it pins no slot and returns when the design is opened again.
        // Remembered template edits (Scratch) still go with their version. A core restart clears all below.
        foreach(var key in _browseEdits.Where(p=>!(GraphicsDesignIds.IsDesignTemplateId(p.Key.Item1) && p.Value.Draft.Scratch is null) &&
            !state.Templates.Any(t=>t.TemplateId==p.Key.Item1 && t.TemplateVersion==p.Key.Item2)).Select(p=>p.Key).ToArray()) _browseEdits.Remove(key);
        foreach (var id in _privateEdits.Keys.Where(id=>!state.Instances.Any(i=>i.InstanceId==id)).ToArray()) _privateEdits.Remove(id);
        if (epochChanged) {
            SetQuestionSamples(null); BrowseRowId = null; SelectedId = ""; SelectedLayerId=""; Draft = _original = null; _undo.Clear(); _gesture = null; _privateEdits.Clear(); _browseEdits.Clear();
            Status = "Native core restarted. Graphics remain hidden; choose a saved cue explicitly.";
            PreviewChanged?.Invoke(this, EventArgs.Empty);
        }
        // Preserve collection selection, focus and local drafts as frame facts advance.
        var signature = state.CoreEpoch + "|" + (state.Automation is { } automation ? $"{automation.Revision}:{automation.Mode}:{automation.Armed}:{automation.Inhibited}:{automation.ManualHold}:{string.Join(',',automation.HeldInstances)}:{automation.Trace.LastOrDefault()?.Sequence}" : "") + "|" + string.Join('|',state.FamilyAuthorities.Select(p=>p.Key+":"+p.Value)) + "|" + string.Join('|',state.Sources.Select(s=>$"{s.Identity}:{s.DisplayName}:{s.VideoOn}")) + "|" + state.Authoring?.Key + "|" + string.Join('|', state.Instances.Select(i =>
            $"{i.InstanceId}:{i.Label}:{i.RackOrder}:{i.Revision}:{i.CueRevision}:{i.CuePending}:{i.ProgramRevision}:{i.Preparation}:{i.Visibility}:{i.CurrentlyComposed}:{i.Warning}:{i.CueWarning}:{i.BindingState}:{i.Clock?.State}:{i.Clock?.Text}:{i.ClockConfigurationRevision}")) +
            "|" + string.Join('|', state.Templates.Select(t => $"{t.TemplateId}:{t.TemplateVersion}:{t.ManifestHash}:{t.Thumbnail?.State}")) +
            "|" + string.Join('|', state.TemplateInstalls.Select(i => $"{i.ClientId}:{i.RequestId}:{i.State}:{i.Reason}"));
        CompletePendingRoles();
        if (signature == _statusSignature && !epochChanged) return;
        _statusSignature = signature;
        if(clockTextChanged) PreviewChanged?.Invoke(this,EventArgs.Empty);
        Changed?.Invoke(this, EventArgs.Empty);
    }
    public void Select(string id)
    {
        var item = State?.Instances.FirstOrDefault(i => i.InstanceId == id);
        if (item is null || Busy) return;
        EndGesture();RememberDraft();
        SetQuestionSamples(null); BrowseRowId = null; SelectedId = id; SelectedLayerId=""; PreviewSample="current"; _undo.Clear(); _gesture = null; CompareOriginal = false;
        _draftBaseRevision = item.Revision;
        Draft = From(item, false); _original = From(item, item.ProgramRevision > 0);
        if (_privateEdits.TryGetValue(id,out var saved)) { Draft=saved.Draft; _original=saved.Original; _draftBaseRevision=saved.BaseRevision; _undo.AddRange(saved.Undo); SelectedLayerId=saved.SelectedLayer; }
        Status = item.ProgramRevision > 0 ? "Editing on-air instance — changes not yet applied." : "Private draft — Cue and Program are unchanged.";
        Changed?.Invoke(this, EventArgs.Empty); PreviewChanged?.Invoke(this, EventArgs.Empty);
    }
    // An edited scratch document keeps the package folder its images resolve against.
    private NativeGraphicsDraft CarryPackageRoot(NativeGraphicsDraft value) =>
        value.Scratch is { PackageRoot: null } scratch && Draft?.Scratch?.PackageRoot is { } packageRoot ? value with { Scratch = scratch with { PackageRoot = packageRoot } } : value;
    public void Edit(NativeGraphicsDraft value)
    {
        value = CarryPackageRoot(value);
        if (Busy || Draft is null || value.TemplateId != Draft.TemplateId || value.TemplateVersion != Draft.TemplateVersion || Same(value, Draft)) return;
        if (_gesture is null) PushUndo(Draft);
        Draft = value; CompareOriginal = false; StopOneShotPreview();
        Status = "Private draft — use Cue to Preview or Update on air to apply.";
        Changed?.Invoke(this, EventArgs.Empty); PreviewChanged?.Invoke(this, EventArgs.Empty);
    }
    private NativeGraphicsScratch? _parentDocument;
    private string _parentDocumentHash="";
    public NativeGraphicsScratch? TemplateDocument {
        get {
            if(Draft?.Scratch is { } edited) return edited;
            if(Template is not { Definition: { } definition } template) return null;
            if(_parentDocument is null || _parentDocumentHash!=template.ManifestHash) { _parentDocument=NativeGraphicsScratch.From(definition) with { PackageRoot = template.PackageRoot.Length == 0 ? null : template.PackageRoot }; _parentDocumentHash=template.ManifestHash; }
            return _parentDocument;
        }
    }
    public void EditTemplate(Func<NativeGraphicsScratch,NativeGraphicsScratch> change)
    {
        if(Busy || Draft is not { Declarative:true } draft || TemplateDocument is not { } document) return;
        try {
            var edited=change(document);
            Edit(draft with { Scratch=edited.Hash==Template?.ManifestHash ? null : edited });
        } catch(Exception ex) when(ex is InvalidDataException or InvalidOperationException or JsonException or ArgumentException) {
            RefuseEdit(ex.Message);
        }
    }
    /// <summary>The private preview as it would look after <see cref="EditTemplate"/>(<paramref name="change"/>), without
    /// changing the draft, the undo history or raising any event: the Designer shows text being typed per keystroke this way
    /// and commits it (one undo step) at a word, a pause, Enter or focus loss. Null when there is nothing to preview or the
    /// change is refused (the commit reports the refusal).</summary>
    public NativeGraphicsDraft? PreviewWithTemplateEdit(Func<NativeGraphicsScratch,NativeGraphicsScratch> change)
    {
        if(Busy || CompareOriginal || Draft is not { Declarative:true } || TemplateDocument is not { } document || Preview is not { } preview) return null;
        try {
            var edited=change(document);
            return CarryPackageRoot(preview with { Scratch=edited.Hash==Template?.ManifestHash ? null : edited });
        } catch(Exception ex) when(ex is InvalidDataException or InvalidOperationException or JsonException or ArgumentException) { return null; }
    }
    /// <summary>Like <see cref="EditTemplate"/>, and the draft's values follow the edited variables (an added variable gets
    /// its default, a removed one is dropped) in the same undo step. Returns "" when applied (or unchanged), else the
    /// refusal, which is also the <see cref="Status"/>.</summary>
    public string EditTemplateSynced(Func<NativeGraphicsScratch,NativeGraphicsScratch> change)
    {
        string Refuse(string message) { RefuseEdit(message); return message; }
        if(Busy) return Refuse("Graphics is busy. Try again in a moment.");
        if(Draft is not { Declarative:true } draft || TemplateDocument is not { } document) return Refuse("Open a design to edit it.");
        try {
            var edited=change(document);
            Edit(draft with { Scratch=edited.Hash==Template?.ManifestHash ? null : edited, Fields=GraphicsTemplateEditor.SyncFields(draft.Fields,edited), Animations=GraphicsTemplateEditor.GraphicMotion(edited) });
            return "";
        } catch(Exception ex) when(ex is InvalidDataException or InvalidOperationException or JsonException or ArgumentException) { return Refuse(ex.Message); }
    }
    public void SetLayerNumber(string id,string property,double value)=>SetLayerNumbers(id,new Dictionary<string,double> {[property]=value});
    public void SetLayerNumbers(string id,IReadOnlyDictionary<string,double> values)
    {
        if(Busy || Draft is not { } draft || TemplateDocument is not { } document) return;
        if(GraphicsTemplateEditor.Layers(document).FirstOrDefault(l=>l.Id==id)?.Locked==true) {RefuseEdit("Unlock the layer or its parent before editing.");return;}
        try {
            var layer=GraphicsTemplateEditor.Layer(document,id);
            var fields=draft.Fields.EnumerateObject().ToDictionary(p=>p.Name,p=>p.Value.Clone());
            foreach(var pair in values) {
                if(!double.IsFinite(pair.Value)) throw new InvalidDataException("Layer values must be finite.");
                if(layer.TryGetProperty(pair.Key,out var current) && current.ValueKind==JsonValueKind.Object && current.TryGetProperty("field",out var field)) {
                    var fieldId=field.GetString()!;var descriptor=Template?.Fields.FirstOrDefault(f=>f.Id==fieldId);
                    var value=Math.Clamp(pair.Value,descriptor?.Minimum ?? -1e9,descriptor?.Maximum ?? 1e9);
                    fields[fieldId]=JsonSerializer.SerializeToElement(value);
                } else document=GraphicsTemplateEditor.Set(document,id,pair.Key,JsonSerializer.SerializeToElement(pair.Value));
            }
            Edit(draft with {Fields=JsonSerializer.SerializeToElement(fields,Json),Scratch=document.Hash==Template?.ManifestHash?null:document});
        } catch(Exception ex) when(ex is InvalidDataException or InvalidOperationException or JsonException or ArgumentException) {RefuseEdit(ex.Message);}
    }
    public void SetField(string field, JsonElement value)
    {
        if (Draft is null) return;
        PreviewSample="current";
        var fields = Draft.Fields.EnumerateObject().ToDictionary(p => p.Name, p => p.Value.Clone(), StringComparer.Ordinal);
        fields[field] = value.Clone(); Edit(Draft with { Fields = JsonSerializer.SerializeToElement(fields, Json) });
    }
    public void SetPlacement(NativeGraphicsPlacement? placement) { if (Draft is not null && (placement is null || placement.IsValid)) Edit(Draft with { Placement = placement }); }
    public void SetStyle(LowerThirdAppearance style) { if (Draft is not null && style.IsValid) Edit(Draft with { Style = style }); }
    /// <summary>The draft's motion as the private preview plays it (Builder Play in / Play out, slice 11).</summary>
    public void SetAnimations(NativeGraphicsAnimations animations) { if (Draft is not null && GraphicsPlaylistRow.ValidMotion(animations) && Draft.Animations != animations) Edit(Draft with { Animations = animations }); }
    public void BeginGesture() { if (!Busy) _gesture ??= Draft; }
    public void EndGesture() { if (_gesture is { } before && Draft is { } after && !Same(before, after)) PushUndo(before); _gesture = null; }
    public void CancelGesture() { if (_gesture is { } before) { Draft = before; _gesture = null; StopOneShotPreview(); NotifyPreview(); } }
    public void Undo()
    {
        if (Busy) return;
        if (_gesture is not null) { CancelGesture(); return; }
        if (_undo.Count == 0) return;
        Draft = _undo[^1]; _undo.RemoveAt(_undo.Count - 1); CompareOriginal = false; StopOneShotPreview(); NotifyPreview();
        CompletePendingRoles();
    }
    private (string Hash, bool Pending) _rolesPending = ("", false);
    /// <summary>T14-I1: a first motion edit made before the core reported the draft's layout left its role stamp
    /// pending in the document; once <see cref="RoleLayout"/> is known the inferred roles are written in place. No undo
    /// step: the stamp completes the motion edit already on the stack (an undone-to draft still pending completes too).</summary>
    private void CompletePendingRoles()
    {
        if (Busy || Draft is not { Scratch: { } scratch } draft) return;
        if (_rolesPending.Hash != scratch.Hash) {
            bool pending;
            try { pending = GraphicsTemplateEditor.RolesPending(scratch); }
            catch (Exception ex) when (ex is InvalidDataException or JsonException) { pending = false; }
            _rolesPending = (scratch.Hash, pending);
        }
        if (!_rolesPending.Pending || RoleLayout is not { } layout) return;
        try { Draft = draft with { Scratch = GraphicsTemplateEditor.CompletePendingRoles(scratch, layout) }; }
        catch (Exception ex) when (ex is InvalidDataException or JsonException) { return; }
        NotifyPreview();
    }
    public void CancelDraft() {
        if (Busy || Selected is not { } selected) return;
        Draft = From(selected,false); _original=From(selected,selected.ProgramRevision>0); _draftBaseRevision=selected.Revision;
        _privateEdits.Remove(selected.InstanceId); _undo.Clear(); _gesture=null; CompareOriginal=false; NotifyPreview();
    }
    public void SetBinding(CoreVideoPro.MediaCore.Contracts.SourceInstanceIdentity? binding)
    {
        if(Draft is not { } draft) return;
        if(binding is not null && State?.Sources.Any(s=>s.Identity==binding && s.VideoOn)!=true) {Status="This source generation is unavailable. Choose a current source.";Changed?.Invoke(this,EventArgs.Empty);return;}
        Edit(draft with {Binding=binding});
    }
    public void CopySourceText(string name,string title)
    {
        if(Draft is not { } draft) return;
        var fields=draft.Fields.EnumerateObject().ToDictionary(p=>p.Name,p=>p.Value.Clone());
        var available=Template?.Fields;
        if(!draft.Declarative || available?.Any(f=>f.Id=="name" && f.Type=="string")==true) fields["name"]=JsonSerializer.SerializeToElement(name);
        if(!draft.Declarative || available?.Any(f=>f.Id=="title" && f.Type=="string")==true) fields["title"]=JsonSerializer.SerializeToElement(title);
        Edit(draft with {Fields=JsonSerializer.SerializeToElement(fields,Json)});
    }
    public void SetCompare(bool value) { CompareOriginal = value; NotifyPreview(); }
    private void NotifyPreview() { Changed?.Invoke(this, EventArgs.Empty); PreviewChanged?.Invoke(this, EventArgs.Empty); }
    private void PushUndo(NativeGraphicsDraft value) { if (_undo.Count == 64) _undo.RemoveAt(0); _undo.Add(value); }

    private static NativeGraphicsDraft NewDraft(NativeGraphicsTemplate template)
    {
        var fields = template.Runtime == "declarative" ? template.Fields.ToDictionary(f => f.Id,
            f => f.Default?.Clone() ?? JsonSerializer.SerializeToElement(""), StringComparer.Ordinal) :
            new Dictionary<string,JsonElement> { ["name"] = JsonSerializer.SerializeToElement("Example guest"), ["title"] = JsonSerializer.SerializeToElement("Producer") };
        foreach (var field in template.Fields.Where(f => f.Required && f.Type == "string"))
            if (fields[field.Id].ValueKind == JsonValueKind.String && fields[field.Id].GetString() == "")
                fields[field.Id] = JsonSerializer.SerializeToElement(field.Id == "name" ? "Example guest" : "Title");
        return new(template.TemplateId,template.TemplateVersion,JsonSerializer.SerializeToElement(fields,Json),
            LowerThirdAppearance.FromPreset(template.TemplateId),template.Animations,template.DefaultPlacement);
    }
    public void Browse(NativeGraphicsTemplate template) => OpenBrowseDraft(template, null, null);

    /// <summary>Compare against this row's saved values. Rows using the same look keep independent edits and undo histories.</summary>
    public void BrowseRow(NativeGraphicsTemplate template, GraphicsPlaylistRow row, JsonElement? fields = null, NativeGraphicsPlacement? placement = null)
    {
        if (Busy) return;
        _loadedQueueCopy = LoadedQueueCopy(row);
        OpenBrowseDraft(template, row.Id, RowBaseline(template, row, fields, placement), SampleQueue(row));
    }

    private static NativeGraphicsDraft RowBaseline(NativeGraphicsTemplate template, GraphicsPlaylistRow row, JsonElement? fields = null, NativeGraphicsPlacement? placement = null)
        => new(template.TemplateId, template.TemplateVersion, RowPreviewFields(template, fields ?? GraphicsBuilder.FieldsElement(row)),
            row.Style, GraphicsBuilder.EffectiveMotion(template, row.Motion, row.MotionSpeed, GraphicsPlayoutService.Motion),
            placement ?? row.Placement ?? template.DefaultPlacement, Image: row.Image) { BrandOverrides = row.BrandOverrides };

    private static JsonElement RowPreviewFields(NativeGraphicsTemplate template, JsonElement fields)
    {
        if (template.Runtime != "declarative" || fields.ValueKind != JsonValueKind.Object) return fields;
        Dictionary<string, JsonElement>? merged = null;
        foreach (var field in template.Fields) {
            if (field.Default is not { } value || fields.TryGetProperty(field.Id, out _)) continue;
            merged ??= fields.EnumerateObject().ToDictionary(p => p.Name, p => p.Value, StringComparer.Ordinal);
            merged[field.Id] = value;
        }
        return merged is null ? fields : JsonSerializer.SerializeToElement(merged, Json);
    }

    internal void AcceptSavedRow(NativeGraphicsTemplate template, GraphicsPlaylistRow row)
    {
        _loadedQueueCopy = LoadedQueueCopy(row);
        foreach (var key in _browseEdits.Keys.Where(k => k.RowId == row.Id).ToArray()) _browseEdits.Remove(key);
        BrowseRowId = row.Id;
        SetQuestionSamples(SampleQueue(row));
        Rebase(RowBaseline(template, row), SelectedLayerId);
    }

    private void OpenBrowseDraft(NativeGraphicsTemplate template, string? rowId, NativeGraphicsDraft? rowBaseline, GraphicsQuestionQueue? questions = null)
    {
        if (Busy) return;
        var samplesChanged = SetQuestionSamples(questions);
        if (SelectedId.Length == 0 && BrowseRowId == rowId && Draft?.TemplateId == template.TemplateId && Draft.TemplateVersion == template.TemplateVersion &&
            (rowBaseline is null || (_original is not null && Same(rowBaseline, _original)))) {
            if (samplesChanged) NotifyPreview();
            return;
        }
        EndGesture();
        RememberDraft();
        BrowseRowId = rowId;
        SelectedId = SelectedLayerId = "";
        PreviewSample = "current";
        _undo.Clear();
        _gesture = null;
        CompareOriginal = false;
        _draftBaseRevision = 0;
        Draft = _original = rowBaseline ?? NewDraft(template);
        StopOneShotPreview();
        var key = (template.TemplateId, template.TemplateVersion, rowId);
        if (_browseEdits.TryGetValue(key, out var saved)) {
            if (rowBaseline is null || Same(rowBaseline, saved.Original)) {
                Draft = saved.Draft;
                _original = saved.Original;
                _undo.AddRange(saved.Undo);
                SelectedLayerId = saved.SelectedLayer;
            } else _browseEdits.Remove(key);
        }
        Status = rowId is null ? "Private library preview — edit this look, then Create hidden cue. Program is unchanged." : "Editing a private copy of this playlist row.";
        NotifyPreview();
    }
    /// <summary>Make <paramref name="value"/> the browse draft's new baseline (after a design save): the
    /// draft and its original both become it, with no undo entry. Same template id and version only.
    /// <paramref name="selectedLayerId"/> (the layer selected before the save) is reselected when the
    /// rebased template still has it.</summary>
    public void Rebase(NativeGraphicsDraft value, string? selectedLayerId = null)
    {
        if (Busy || Draft is null || value.TemplateId != Draft.TemplateId || value.TemplateVersion != Draft.TemplateVersion) return;
        Draft = _original = value; _undo.Clear(); _gesture = null; CompareOriginal = false; StopOneShotPreview();
        if (selectedLayerId is { Length: > 0 } layer && TemplateDocument is { } document) {
            try { if (GraphicsTemplateEditor.Layers(document).Any(l => l.Id == layer)) SelectedLayerId = layer; }
            catch (Exception ex) when (ex is InvalidDataException or InvalidOperationException or JsonException) { }
        }
        NotifyPreview();
    }
    /// <summary>Drop remembered browse drafts of every version of <paramref name="templateId"/> except
    /// <paramref name="keepVersion"/>: a saved design supersedes them, so they must not pin old versions.</summary>
    public void ForgetBrowseEdits(string templateId, int keepVersion, string? savedRowId = null)
    {
        foreach (var key in _browseEdits.Keys.Where(k => k.TemplateId == templateId && k.TemplateVersion != keepVersion && (k.RowId is null || k.RowId == savedRowId)).ToArray()) _browseEdits.Remove(key);
    }
    public Task<bool> CreateAsync(NativeGraphicsTemplate template, string scope = "global", string sceneId = "", CancellationToken cancellation = default) =>
        Run(async () => {
            var draft = Selected is null && Draft?.TemplateId == template.TemplateId && Draft.TemplateVersion == template.TemplateVersion ? Draft : NewDraft(template);
            var id = "graphic-" + Guid.NewGuid().ToString("N");
            var body = new Dictionary<string, object?> { ["instanceId"] = id, ["templateId"] = template.TemplateId,
                ["templateVersion"] = template.TemplateVersion, ["scope"] = scope, ["sceneId"] = sceneId, ["fields"] = draft.Fields, ["style"] = draft.StyleWire(), ["palette"] = draft.PaletteWire(Palette), ["animations"] = draft.Animations, ["placement"] = draft.Placement, ["image"] = draft.Image, ["binding"] = draft.Binding };
            AddSlot(body, template);
            AddMotionStyle(body, template.TemplateId, template.TemplateVersion, create: true);
            if (!await Send("graphics.instance.create", body, cancellation)) return false;
            // Selection here is deliberate operator intent, not metadata refresh.
            Busy = false; Select(id); Busy = true; if(draft.Scratch is not null) {Draft=draft;NotifyPreview();} return true;
        });

    public Task<bool> CueAsync(CancellationToken cancellation = default) => Run(async () => {
        if(OperatorTestActive || PreviewSample!="current") {Status="Return to your draft values before cueing; samples never change accepted copy.";return false;}
        if (!await CommitDraft("cue", cancellation)) return false;
        // The commit result identifies the accepted revision. A newer snapshot
        // may already contain another client's edit; never cue that edit.
        return await Send("graphics.instance.cue", new() { ["instanceId"] = SelectedId,
            ["expectedRevision"] = _draftBaseRevision }, cancellation);
    });
    public Task<bool> UpdateProgramAsync(CancellationToken cancellation = default) => Run(() => {
        if(OperatorTestActive || PreviewSample!="current") {Status="Return to your draft values before updating on air.";return Task.FromResult(false);}
        if (Selected is not { ProgramRevision: > 0 }) { Status = "Show a prepared Cue before updating it on air."; return Task.FromResult(false); }
        return CommitDraft("program", cancellation);
    });
    public Task<bool> ShowAsync(CancellationToken cancellation = default) => Run(async () => {
        if (Selected is not { CueRevision: > 0 } selected) { Status = "Cue a prepared revision before Show."; return false; }
        return await Send("graphics.instance.trigger", new() { ["instanceId"] = selected.InstanceId, ["expectedRevision"] = selected.CueRevision,
            ["target"] = "cue", ["action"] = "show" }, cancellation);
    });
    public Task<bool> HideAsync(CancellationToken cancellation = default) => Run(() => SelectedCommand("graphics.instance.trigger", new() { ["action"] = "hide" }, cancellation));
    public Task<bool> ClockAsync(string action,NativeGraphicsClockConfiguration? config=null,CancellationToken cancellation=default,long? expectedClockRevision=null) => Run(() => {
        var extra=new Dictionary<string,object?> { ["action"]=action };
        if(config is not null) { extra["configuration"]=config; extra["expectedClockRevision"]=expectedClockRevision ?? Selected?.ClockConfigurationRevision; }
        return SelectedCommand("graphics.clock.control",extra,cancellation);
    });
    public Task<bool> CueSuggestionAsync(string instanceId,CancellationToken cancellation=default)=>Run(async()=> {
        var suggestion=State?.Automation?.Suggestions.FirstOrDefault(s=>s.InstanceId==instanceId);
        var target=State?.Instances.FirstOrDefault(i=>i.InstanceId==instanceId);
        if(State?.Automation is not {Mode:"suggest",Inhibited:false,ManualHold:false} automation || suggestion?.Binding is not { } binding || target is null ||
            automation.HeldInstances.Contains(instanceId) || State.Sources.All(s=>s.Identity!=binding || !s.VideoOn)) {Status="The suggestion is no longer qualified. Wait for a current rendered subject.";return false;}
        var fields=new Dictionary<string,string> { ["name"]=suggestion.Name,["title"]=suggestion.Secondary };
        var template=State.Templates.FirstOrDefault(t=>t.TemplateId==target.TemplateId && t.TemplateVersion==target.TemplateVersion);
        if(template?.Runtime=="declarative") {
            foreach(var key in fields.Keys.ToArray()) if(!template.Fields.Any(f=>f.Id==key && f.Type=="string" && f.Bindable)) fields.Remove(key);
            if(!fields.ContainsKey("name")) {Status="The target has no bindable name field.";return false;}
        }
        var result=await SendOperation("graphics.instance.update",new() {["instanceId"]=instanceId,["expectedRevision"]=target.Revision,["target"]="cue",["fields"]=fields,["binding"]=binding},cancellation);
        if(!result.Accepted) return false;
        return await Send("graphics.instance.cue",new() {["instanceId"]=instanceId,["expectedRevision"]=result.CurrentRevision>0?result.CurrentRevision:target.Revision},cancellation);
    });
    public Task<bool> RenameCueAsync(string label,CancellationToken cancellation=default)=>Run(()=>SelectedCommand("graphics.instance.update",new() {["target"]="cue",["label"]=label},cancellation));
    public Task<bool> MoveCueAsync(int direction,CancellationToken cancellation=default)=>Run(()=>Selected is { } selected && State is { } state && selected.RackOrder+Math.Sign(direction)>=0 && selected.RackOrder+Math.Sign(direction)<state.Instances.Count
        ?SelectedCommand("graphics.instance.update",new() {["target"]="cue",["rackOrder"]=selected.RackOrder+Math.Sign(direction)},cancellation):Task.FromResult(false));
    public Task<bool> ConfigureAutomationAsync(GraphicsAutomationConfiguration configuration,CancellationToken cancellation=default)=>Run(()=>Send("graphics.automation.configure",new() {["configuration"]=configuration,["expectedAutomationRevision"]=State?.Automation?.Revision ?? 1},cancellation));
    public Task<bool> AutomationControlAsync(string action,string mode="",string instanceId="",CancellationToken cancellation=default)=>Run(()=> {
        var request=new Dictionary<string,object?> {["action"]=action,["mode"]=mode,["instanceId"]=instanceId};
        if(action is "arm" or "enable-automatic") {request["expectedActivationRevision"]=State?.Automation?.ActivationRevision ?? 0;request["expectedAutomationRevision"]=State?.Automation?.Revision ?? 0;request["mode"]=action=="enable-automatic"?"automatic":State?.Automation?.Mode ?? "manual";}
        return Send("graphics.automation.control",request,cancellation);
    });
    public Task<bool> SetAuthorityAsync(string family,string authority,CancellationToken cancellation=default)=>Run(()=>Send("graphics.authority.set",new() {["family"]=family,["authority"]=authority},cancellation));
    public Task<bool> ClearAsync(CancellationToken cancellation = default) => Run(() => Send("graphics.program.clear", new() { ["channel"] = "all" }, cancellation));
    public Task<bool> RemoveAsync(CancellationToken cancellation = default) => Run(async () => {
        if (Selected is not { ProgramRevision: 0 }) { Status = "Hide the on-air cue before deleting it."; return false; }
        var result = await SelectedCommand("graphics.instance.remove", [], cancellation);
        if (result) { SelectedId = ""; Draft = _original = null; _undo.Clear(); PreviewChanged?.Invoke(this, EventArgs.Empty); }
        return result;
    });
    public bool TemplateSaveBusy { get; private set; }
    public async Task<bool> SaveTemplateVersionAsync(CancellationToken cancellation=default)
    {
        if(TemplateSaveBusy || Draft is not { Scratch: { } scratch } before || Template is not { } parent) return false;
        var epoch=State?.CoreEpoch; var selectedId=SelectedId; TemplateSaveBusy=true; Changed?.Invoke(this,EventArgs.Empty);
        try {
            var document=System.Text.Json.Nodes.JsonNode.Parse(scratch.Manifest)!.AsObject();
            var version=checked((State?.Templates.Where(t=>t.TemplateId==parent.TemplateId).Select(t=>t.TemplateVersion).DefaultIfEmpty(parent.TemplateVersion).Max() ?? parent.TemplateVersion)+1);
            document["templateVersion"]=version;
            if(!await Send("graphics.template.install",new() { ["manifest"]=document.ToJsonString(),["packageRoot"]=parent.PackageRoot },cancellation)) return false;
            var until=DateTime.UtcNow.AddSeconds(5); NativeGraphicsTemplate? installed=null;
            do {
                await Task.Delay(100,cancellation); await Send("graphics.template.list",[],cancellation);
                if(State?.CoreEpoch!=epoch) {Status="Native core restarted. Template save did not change Program.";return false;}
                installed=State?.Templates.FirstOrDefault(t=>t.TemplateId==parent.TemplateId && t.TemplateVersion==version);
            } while(installed is null && DateTime.UtcNow<until);
            if(installed is null) {Status="The template version is not installed. Check import diagnostics; the previous version and Program are retained.";return false;}
            if(installed.Definition is not { } actual || !JsonElement.DeepEquals(JsonSerializer.SerializeToElement(document),actual)) {
                Status="Another import owns that template version. Your private edits and Program were retained. Save again as a new version.";return false;
            }
            if(SelectedId==selectedId && Draft?.Scratch?.Hash==scratch.Hash && Draft.TemplateId==before.TemplateId && Draft.TemplateVersion==before.TemplateVersion) {
                Draft=Draft with { TemplateVersion=version,Scratch=null }; _gesture=null; CompareOriginal=false;
                Status="Template version saved. Cue or Update explicitly adopts it; the on-air version is unchanged."; NotifyPreview();
            } else Status="Template version saved. Your newer private edits were retained.";
            return true;
        } catch(Exception ex) when(ex is not OutOfMemoryException) {Status=ex.Message;return false;}
        finally {TemplateSaveBusy=false;Changed?.Invoke(this,EventArgs.Empty);}
    }
    public Task<bool> ImportAsync(string manifest, CancellationToken cancellation = default, string packageRoot = "") => Run(() => Send("graphics.template.install", new() { ["manifest"] = manifest, ["packageRoot"] = packageRoot }, cancellation));
    public async Task<bool> ImportPackageAsync(string path, CancellationToken cancellation = default)
    {
        if (ImportBusy) return false;
        ImportBusy = true; ImportStatus = "Validating local graphics package. Live graphic controls remain available."; Changed?.Invoke(this, EventArgs.Empty);
        try {
            var result = await Send("graphics.template.install", new() { ["packagePath"] = path }, cancellation);
            ImportStatus = Status; return result;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { ImportStatus = ex.Message; return false; }
        finally { ImportBusy = false; Changed?.Invoke(this, EventArgs.Empty); }
    }
    /// <summary>The graphics image folder this session uses (the show file service stages imported images there).</summary>
    public string AssetRootPath => AssetRoot;
    private string AssetRoot => _assetRoot ?? Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_ASSET_ROOT") ??
        CoreVideoAppData.PathOf("graphics");

    public async Task<bool> ImportDesignImageAsync(string path, CancellationToken cancellation = default)
    {
        if (ImportBusy || Busy || Draft is not { Declarative: true } original || TemplateDocument is not { } document) return false;
        ImportBusy = true;
        ImportStatus = "Checking the design image…";
        Changed?.Invoke(this, EventArgs.Empty);
        try
        {
            var edited = await GraphicsTemplateEditor.ImportImageAsync(document, path, AssetRoot, cancellation);
            if (!ReferenceEquals(Draft, original) || TemplateDocument != document)
            {
                ImportStatus = "The draft changed during import. Choose the image again.";
                return false;
            }
            var refusal = EditTemplateSynced(_ => edited.Scratch);
            if (refusal.Length > 0) { ImportStatus = refusal; return false; }
            SelectLayer(edited.Id);
            ImportStatus = "Image added to the private design.";
            return true;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { ImportStatus = ex.Message; return false; }
        finally { ImportBusy = false; Changed?.Invoke(this, EventArgs.Empty); }
    }

    public async Task<NativeGraphicsImageReference?> ImportImageAsync(string path,CancellationToken cancellation=default,bool fullCanvas=false)
    {
        if(ImportBusy) return null;ImportBusy=true;ImportStatus="Verifying local image package. Program is unchanged.";Changed?.Invoke(this,EventArgs.Empty);
        var epoch=State?.CoreEpoch;
        try {
            var root=AssetRoot;
            var staged=await GraphicsImageImport.StageAsync(path,root,cancellation,fullCanvas);
            if(State?.CoreEpoch!=epoch) {ImportStatus="Native core restarted; image import cancelled.";return null;}
            if(!await Send("graphics.template.install",new() {["manifest"]=staged.Package.Manifest,["packageRoot"]=staged.Package.PackageRoot},cancellation)) {ImportStatus=Status;return null;}
            var until=DateTime.UtcNow.AddSeconds(5);
            do {
                await Task.Delay(100,cancellation);await Send("graphics.template.list",[],cancellation);
                if(State?.CoreEpoch!=epoch) {ImportStatus="Native core restarted; no image was applied.";return null;}
                if(State?.Templates.Any(t=>t.TemplateId==staged.Reference.TemplateId && t.TemplateVersion==staged.Reference.TemplateVersion)==true) {
                    ImportStatus="Verified image package ready. Applying it to a private draft remains explicit.";return staged.Reference;
                }
            } while(DateTime.UtcNow<until);
            ImportStatus="Native image validation did not install the package. Check import diagnostics; previous look retained.";return null;
        } catch(Exception ex) when(ex is not OutOfMemoryException) {ImportStatus=ex.Message;return null;}
        finally {ImportBusy=false;Changed?.Invoke(this,EventArgs.Empty);}
    }
    public Task<bool> RefreshCatalogAsync(CancellationToken cancellation = default) => Run(() => Send("graphics.template.list", new() {["includeThumbnails"]=true}, cancellation));
    /// <summary>Lists the catalog with thumbnails rendered in <paramref name="palette"/> (graphics styles slice 11):
    /// the Builder's style cards show every look in the show's own colours. A new palette re-renders them.</summary>
    public Task<bool> RefreshCatalogAsync(IReadOnlyDictionary<string, string>? palette, CancellationToken cancellation = default) =>
        Run(() => Send("graphics.template.list", palette is { Count: > 0 } ? new() {["includeThumbnails"]=true, ["palette"]=palette} : new() {["includeThumbnails"]=true}, cancellation));
    public Task<bool> RestoreAsync(GraphicsSavedCue cue, CoreVideoPro.MediaCore.Contracts.SourceInstanceIdentity? binding = null, CancellationToken cancellation = default) => Run(async () => {
        if (cue.Draft is not { } draft) { Status = "Saved cue has no valid draft."; return false; }
        if (cue.SourceId.Length != 0 && binding is null) { Status = "Choose the current source explicitly before restoring this bound cue."; return false; }
        var id = "graphic-" + Guid.NewGuid().ToString("N");
        var body = new Dictionary<string, object?> { ["instanceId"] = id, ["templateId"] = draft.TemplateId, ["templateVersion"] = draft.TemplateVersion,
            ["scope"] = cue.Scope, ["fields"] = draft.Fields, ["style"] = draft.StyleWire(), ["palette"] = draft.PaletteWire(Palette), ["animations"] = draft.Animations, ["placement"] = draft.Placement, ["image"] = draft.Image };
        if (cue.SceneIds is { Count: > 0 }) body["sceneIds"] = cue.SceneIds; else body["sceneId"] = cue.SceneId;
        if (binding is not null) body["binding"] = binding;
        AddSlot(body, State?.Templates.FirstOrDefault(t => t.TemplateId == draft.TemplateId && t.TemplateVersion == draft.TemplateVersion));
        AddMotionStyle(body, draft.TemplateId, draft.TemplateVersion, create: true);
        if (!await Send("graphics.instance.create", body, cancellation)) return false;
        Busy = false; Select(id); Busy = true;
        Draft=draft with {Binding=binding};NotifyPreview();
        if(cue.Name.Length>0 && !await SelectedCommand("graphics.instance.update",new() {["target"]="cue",["label"]=cue.Name},cancellation)) return false;
        if (cue.ClockConfiguration is { } clock && !await SelectedCommand("graphics.clock.control",new() { ["action"]="configure",["configuration"]=clock,["expectedClockRevision"]=Selected?.ClockConfigurationRevision },cancellation)) return false;
        Status = "Restored hidden. Cue and Show remain explicit; automation is unarmed."; return true;
    });
    public Task<bool> DuplicateAsync(CancellationToken cancellation = default)
    {
        if (Selected is not { } selected || Draft is not { } draft) return Task.FromResult(false);
        return RestoreAsync(new() { Id = selected.InstanceId, Draft = draft, Scope = selected.Scope, SceneId = selected.TiedSceneIds.Count == 1 ? selected.TiedSceneIds[0] : "", SceneIds = selected.TiedSceneIds.Count > 1 ? selected.TiedSceneIds : null, SourceId = selected.SourceId, ClockConfiguration=selected.Clock is { } clock ? clock.Configuration with { RestoreRemainingSeconds=clock.Configuration.Mode=="countdown" ? clock.RemainingSeconds : null } : null }, selected.Binding, cancellation);
    }

    private async Task<bool> CommitDraft(string target, CancellationToken cancellation)
    {
        if (Draft is not { } draft || Selected is not { } selected) { Status = "Choose a cue first."; return false; }
        if(draft.Scratch is not null) { Status="Save the edited template as an immutable version before Cue or Update."; return false; }
        var fields = selected.Clock is null ? draft.Fields : JsonSerializer.SerializeToElement(draft.Fields.EnumerateObject().Where(p=>p.Name!="time").ToDictionary(p=>p.Name,p=>p.Value.Clone()),Json);
        var body = new Dictionary<string, object?> { ["instanceId"] = selected.InstanceId, ["expectedRevision"] = _draftBaseRevision,
            ["target"] = target, ["templateVersion"] = draft.TemplateVersion, ["fields"] = fields, ["style"] = draft.StyleWire(), ["palette"] = draft.PaletteWire(Palette), ["animations"] = draft.Animations, ["placement"] = draft.Placement, ["image"] = draft.Image, ["binding"] = draft.Binding };
        AddMotionStyle(body, draft.TemplateId, draft.TemplateVersion, create: false);
        var result = await SendOperation("graphics.instance.update", body, cancellation);
        if (result is {Accepted:true,CurrentRevision:>0} && result.InstanceId == selected.InstanceId)
            _draftBaseRevision = result.CurrentRevision;
        return result.Accepted;
    }
    /// <summary>#1420 Task 13 (carry T10-c1): name the pack motion style on a Cues &amp; automation command exactly as the rail does
    /// (<see cref="GraphicsPlayoutService"/>): a create carries it only when there is one; an update always says which, null = none (an absent
    /// key would keep the instance's current style). Resolved by <see cref="MotionStyleFor"/>, the path the private preview uses.</summary>
    private void AddMotionStyle(Dictionary<string, object?> body, string templateId, int templateVersion, bool create)
    {
        var style = MotionStyleFor(templateId, templateVersion);
        if (style is not null || !create) body["motionStyle"] = style;
    }
    private Task<bool> SelectedCommand(string action, Dictionary<string, object?> extra, CancellationToken cancellation)
    {
        if (Selected is not { } selected) { Status = "Choose a cue first."; return Task.FromResult(false); }
        extra["instanceId"] = selected.InstanceId; extra["expectedRevision"] = selected.Revision;
        return Send(action, extra, cancellation);
    }
    private async Task<bool> Send(string action,Dictionary<string,object?> body,CancellationToken cancellation)=>(await SendOperation(action,body,cancellation)).Accepted;
    private async Task<NativeGraphicsOperationResult> SendOperation(string action, Dictionary<string, object?> body, CancellationToken cancellation)
    {
        var epoch = State?.CoreEpoch;
        if (string.IsNullOrEmpty(epoch)) { Status = "Native Graphics is unavailable."; return new() {Reason=Status}; }
        body["schemaVersion"] = 1; body["coreEpoch"] = epoch; body["clientId"] = "graphics-workspace";
        body["requestId"] = "operator-" + Guid.NewGuid().ToString("N");
        var result = await _invoke(action, JsonSerializer.Serialize(body, Json), cancellation);
        Observe(_observe());
        if(State?.CoreEpoch!=epoch) result=new() {RequestId=result.RequestId,Reason="Native core restarted. The old operation was not replayed."};
        // Final review M2: a refusal reads in words on the status line (the 4.9 table), never the raw core code.
        Status = result.Accepted ? result.Reason
            : action == "graphics.template.install" ? GraphicsInstallReasons.Describe(result.Reason) : GraphicsCoreReasons.Describe(result.Reason);
        return result;
    }
    private async Task<bool> Run(Func<Task<bool>> action)
    {
        if (Busy) return false;
        Busy = true; Changed?.Invoke(this, EventArgs.Empty);
        try { Observe(_observe()); return await action(); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { Status = ex.Message; return false; }
        finally { Busy = false; Changed?.Invoke(this, EventArgs.Empty); }
    }
    private NativeGraphicsDraft From(NativeGraphicsInstance item, bool program)
    {
        var fields = JsonSerializer.SerializeToElement(program ? item.ProgramFields ?? item.Fields : item.Fields, Json);
        var template = State?.Templates.FirstOrDefault(t => t.TemplateId == item.TemplateId && t.TemplateVersion == (program && item.ProgramTemplateVersion>0 ? item.ProgramTemplateVersion : item.TemplateVersion));
        if (template?.Runtime == "declarative") {
            var names = template.Fields.Select(f => f.Id).ToHashSet(StringComparer.Ordinal);
            fields = JsonSerializer.SerializeToElement(fields.EnumerateObject().Where(p => names.Contains(p.Name))
                .ToDictionary(p => p.Name, p => p.Value.Clone(), StringComparer.Ordinal), Json);
        }
        return new(item.TemplateId, program && item.ProgramTemplateVersion > 0 ? item.ProgramTemplateVersion : item.TemplateVersion, fields, program ? item.ProgramStyle ?? item.Style : item.Style,
            program ? item.ProgramAnimations ?? item.Animations : item.Animations, program ? item.ProgramPlacement : item.Placement) {Binding=program ? item.ProgramBinding : item.Binding,Image=program?item.ProgramImage:item.Image};
    }
    private static bool Same(NativeGraphicsDraft a, NativeGraphicsDraft b) =>
        GraphicsPalette.SameResolved(a.BrandOverrides, b.BrandOverrides) && a.Image == b.Image && a.Binding == b.Binding && a.TemplateId == b.TemplateId && a.TemplateVersion == b.TemplateVersion && a.Style == b.Style && a.Animations == b.Animations && a.Placement == b.Placement && a.Scratch?.Hash==b.Scratch?.Hash && JsonElement.DeepEquals(a.Fields, b.Fields);
}
